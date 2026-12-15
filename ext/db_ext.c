/* POORIA Database native extension — connection management, parameterized
 * queries, prepared statements, transactions, schema inspection and
 * migrations over the backend vtable (ext/db_backend.h).
 *
 * HANDLES (all Int; stale handles raise a catchable "fault" error):
 *   connections  slot SLOT_DB_CONN
 *   statements   slot SLOT_DB_STMT
 *
 * SECURITY
 *   - Every value passed to SQL goes through the backend's bind API
 *     (sqlite3_bind_*): the SQL text is never modified or interpolated.
 *   - Identifier interpolation (table names in schema inspection) is
 *     validated against an allowlist pattern [A-Za-z0-9_] and quoted
 *     with double quotes; anything else is rejected with "fault".
 *   - db_migrate runs each migration inside a transaction; a failing
 *     statement rolls back that migration and stops (no partial schema).
 *
 * ERRORS: kind "db" with the backend's message.
 */
#include "pooria.h"
#include "../src/common.h"
#include "db_backend.h"

#include <stdlib.h>
#include <string.h>

#define SLOT_DB_CONN 20
#define SLOT_DB_STMT 21

typedef struct {
  DbConn *conn;
  int open;
} ConnWrap;

typedef struct {
  DbStmt *stmt;
  ConnWrap *owner;
  int done;
} StmtWrap;

static ConnWrap *conn_from_handle(VM *vm, Value hv, const char *fn) {
  ConnWrap *w = (ConnWrap *)por_handle_get(SLOT_DB_CONN, (void *)(uintptr_t)hv.i);
  if (!w) {
    por_throw_msg(vm, "fault", "%s: invalid or closed connection handle", fn);
    return NULL;
  }
  return w;
}

static StmtWrap *stmt_from_handle(VM *vm, Value hv, const char *fn) {
  StmtWrap *w = (StmtWrap *)por_handle_get(SLOT_DB_STMT, (void *)(uintptr_t)hv.i);
  if (!w) {
    por_throw_msg(vm, "fault", "%s: invalid or closed statement handle", fn);
    return NULL;
  }
  return w;
}

/* Convert a POORIA value to a bind cell. Text pointers borrow the Str
 * (alive for the duration of the call because args are rooted). */
static int value_to_cell(VM *vm, Value v, DbCell *out, char *err, size_t errsz) {
  memset(out, 0, sizeof *out);
  switch (v.tag) {
    case VAL_NIL: out->type = DB_NULL; return 0;
    case VAL_BOOL: out->type = DB_INT; out->i = v.b ? 1 : 0; return 0;
    case VAL_INT: out->type = DB_INT; out->i = v.i; return 0;
    case VAL_NUM: out->type = DB_FLOAT; out->d = v.n; return 0;
    default: break;
  }
  if (is_obj(v, OBJ_STR)) {
    Str *s = (Str *)v.o;
    out->type = DB_TEXT;
    out->text = s->bytes;
    out->text_len = s->len;
    return 0;
  }
  snprintf(err, errsz, "unsupported parameter type %s", vm_type_name(vm, v));
  return -1;
}

/* Build a DbCell array from a POORIA List argument (rooted on stack). */
static DbCell *list_to_cells(VM *vm, Value listv, int *count, char *err, size_t errsz) {
  *count = 0;
  if (!is_obj(listv, OBJ_LIST)) {
    snprintf(err, errsz, "parameters must be a List");
    return NULL;
  }
  List *l = (List *)listv.o;
  DbCell *cells = por_calloc((size_t)(l->len ? l->len : 1), sizeof(DbCell));
  for (int i = 0; i < l->len; i++) {
    if (value_to_cell(vm, l->items[i], &cells[i], err, errsz) != 0) {
      free(cells);
      return NULL;
    }
  }
  *count = l->len;
  return cells;
}

/* Build a POORIA row Map from the current statement row.
 *
 * GC safety: every fresh object is on the VM stack before the next
 * allocation can run (gc_alloc collects BEFORE allocating, so a value
 * living only in a C local is freed by the key string's allocation —
 * which is exactly what happened to the column value before this was
 * restructured: under POR_GC_STRESS=1 the row value became the column
 * name because the freed Str slot was reused for the key). */
static Value row_to_map(VM *vm, DbStmt *st) {
  const DbBackend *be = db_backend_sqlite();
  if (!be) return val_nil();
  int cols = be->column_count(st);
  Map *m = map_new(vm, cols > 0 ? cols : 1);
  vm_push(vm, val_obj((Obj *)m));
  for (int i = 0; i < cols; i++) {
    const char *name = be->column_name(st, i);
    DbCell cell;
    memset(&cell, 0, sizeof cell);
    be->column(st, i, &cell);
    /* key first, rooted on the stack while the value allocates */
    Str *ks = str_new(vm, name, (int)strlen(name));
    vm_push(vm, val_obj((Obj *)ks));
    Value v;
    switch (cell.type) {
      case DB_INT: v = val_int(cell.i); break;
      case DB_FLOAT: v = val_num(cell.d); break;
      case DB_TEXT:
        v = val_obj((Obj *)str_new(vm, cell.text ? cell.text : "", cell.text_len));
        break;
      case DB_BLOB:
        v = val_obj((Obj *)str_new(vm, (const char *)(cell.blob ? cell.blob : ""), cell.blob_len));
        break;
      default: v = val_nil(); break;
    }
    vm_push(vm, v);
    Value vv = vm_pop(vm);
    Value kk = vm_pop(vm);
    map_set(vm, m, kk, vv);
    if (vm->has_error) break;
  }
  vm_pop(vm);
  return val_obj((Obj *)m);
}

static const DbBackend *backend_for(VM *vm, const char *dsn, const char *fn) {
  const DbBackend *be = db_backend_sqlite();
  if (!be) {
    por_throw_msg(vm, "db", "%s: no database backend is compiled into this build", fn);
    return NULL;
  }
  /* scheme prefixes: sqlite://path, sqlite:path; bare paths are sqlite */
  (void)dsn;
  return be;
}

static const char *strip_scheme(const char *dsn) {
  if (strncmp(dsn, "sqlite://", 9) == 0) return dsn + 9;
  if (strncmp(dsn, "sqlite:", 7) == 0) return dsn + 7;
  return dsn;
}

/* ---- connection natives -------------------------------------------------- */

static Value n_db_open(VM *vm, Value *args, int argc) {
  Value dsnv = POR_ARG_TEXT(vm, args, argc, 0, "Database.open");
  if (vm->has_error) return val_nil();
  const char *dsn = strip_scheme(((Str *)dsnv.o)->bytes);
  const DbBackend *be = backend_for(vm, dsn, "Database.open");
  if (!be) return val_nil();
  char err[512] = "";
  DbConn *conn = NULL;
  if (be->open(&conn, dsn, err, sizeof err) != 0) {
    por_throw_msg(vm, "db", "Database.open: %s", err[0] ? err : "open failed");
    return val_nil();
  }
  ConnWrap *w = por_calloc(1, sizeof *w);
  w->conn = conn;
  w->open = 1;
  void *h = por_handle_new(SLOT_DB_CONN, w);
  if (!h) { be->close(conn); free(w); por_throw_msg(vm, "fault", "Database.open: too many open connections"); return val_nil(); }
  return val_int((int64_t)(uintptr_t)h);
}

static Value n_db_close(VM *vm, Value *args, int argc) {
  Value hv = POR_ARG_INT(vm, args, argc, 0, "Database.close");
  if (vm->has_error) return val_nil();
  ConnWrap *w = (ConnWrap *)por_handle_take(SLOT_DB_CONN, (void *)(uintptr_t)hv.i);
  if (!w) { por_throw_msg(vm, "fault", "Database.close: invalid or closed connection handle"); return val_nil(); }
  const DbBackend *be = db_backend_sqlite();
  if (be && w->conn) be->close(w->conn);
  free(w);
  return val_nil();
}

static Value n_db_backend(VM *vm, Value *args, int argc) {
  (void)args; (void)argc; (void)vm;
  return val_obj((Obj *)str_new(vm, "sqlite", 6));
}

static Value exec_with_params(VM *vm, ConnWrap *w, const char *sql, Value params,
                              const char *fn, int64_t *changes, int64_t *last_id) {
  char err[512] = "";
  int nparams = 0;
  DbCell *cells = NULL;
  if (!is_nil(params)) {
    cells = list_to_cells(vm, params, &nparams, err, sizeof err);
    if (!cells) { por_throw_msg(vm, "db", "%s: %s", fn, err); return val_nil(); }
  }
  const DbBackend *be = db_backend_sqlite();
  int rc = be->exec(w->conn, sql, cells, nparams, changes, last_id, err, sizeof err);
  free(cells);
  if (rc != 0) {
    por_throw_msg(vm, "db", "%s: %s", fn, err[0] ? err : "execution failed");
    return val_nil();
  }
  return val_nil();
}

static Value n_db_exec(VM *vm, Value *args, int argc) {
  Value hv = POR_ARG_INT(vm, args, argc, 0, "Database.exec");
  Value sqlv = POR_ARG_TEXT(vm, args, argc, 1, "Database.exec");
  if (vm->has_error) return val_nil();
  Value params = argc > 2 ? args[2] : val_nil();
  ConnWrap *w = conn_from_handle(vm, hv, "Database.exec");
  if (!w) return val_nil();
  int64_t changes = 0, last_id = 0;
  Value r = exec_with_params(vm, w, ((Str *)sqlv.o)->bytes, params, "Database.exec", &changes, &last_id);
  if (vm->has_error) return r;
  Map *m = map_new(vm, 4);
  vm_push(vm, val_obj((Obj *)m));
  Str *k1 = str_new(vm, "changes", 7); vm_push(vm, val_obj((Obj *)k1));
  map_set(vm, m, vm_pop(vm), val_int(changes));
  Str *k2 = str_new(vm, "last_id", 7); vm_push(vm, val_obj((Obj *)k2));
  map_set(vm, m, vm_pop(vm), val_int(last_id));
  vm_pop(vm);
  return val_obj((Obj *)m);
}

static Value n_db_query(VM *vm, Value *args, int argc) {
  Value hv = POR_ARG_INT(vm, args, argc, 0, "Database.query");
  Value sqlv = POR_ARG_TEXT(vm, args, argc, 1, "Database.query");
  if (vm->has_error) return val_nil();
  Value params = argc > 2 ? args[2] : val_nil();
  ConnWrap *w = conn_from_handle(vm, hv, "Database.query");
  if (!w) return val_nil();
  char err[512] = "";
  int nparams = 0;
  DbCell *cells = NULL;
  if (!is_nil(params)) {
    cells = list_to_cells(vm, params, &nparams, err, sizeof err);
    if (!cells) { por_throw_msg(vm, "db", "Database.query: %s", err); return val_nil(); }
  }
  const DbBackend *be = db_backend_sqlite();
  DbStmt *st = NULL;
  int rc = be->prepare(w->conn, ((Str *)sqlv.o)->bytes, &st, err, sizeof err);
  if (rc != 0) {
    free(cells);
    por_throw_msg(vm, "db", "Database.query: %s", err[0] ? err : "prepare failed");
    return val_nil();
  }
  for (int i = 0; i < nparams; i++) be->bind(st, i + 1, &cells[i], err, sizeof err);
  free(cells);
  List *rows = list_new(vm, 8);
  vm_push(vm, val_obj((Obj *)rows));
  for (;;) {
    rc = be->step(st, err, sizeof err);
    if (rc == 0) break;
    if (rc < 0) {
      vm_pop(vm);
      be->finalize(st);
      por_throw_msg(vm, "db", "Database.query: %s", err[0] ? err : "step failed");
      return val_nil();
    }
    Value row = row_to_map(vm, st);
    if (vm->has_error) { vm_pop(vm); be->finalize(st); return val_nil(); }
    vm_push(vm, row);
    Value rv = vm_pop(vm);
    list_push_value(vm, rows, rv);
  }
  be->finalize(st);
  vm_pop(vm);
  return val_obj((Obj *)rows);
}

/* ---- prepared statements -------------------------------------------------- */

static Value n_db_prepare(VM *vm, Value *args, int argc) {
  Value hv = POR_ARG_INT(vm, args, argc, 0, "Database.prepare");
  Value sqlv = POR_ARG_TEXT(vm, args, argc, 1, "Database.prepare");
  if (vm->has_error) return val_nil();
  ConnWrap *w = conn_from_handle(vm, hv, "Database.prepare");
  if (!w) return val_nil();
  char err[512] = "";
  const DbBackend *be = db_backend_sqlite();
  DbStmt *st = NULL;
  if (be->prepare(w->conn, ((Str *)sqlv.o)->bytes, &st, err, sizeof err) != 0) {
    por_throw_msg(vm, "db", "Database.prepare: %s", err[0] ? err : "prepare failed");
    return val_nil();
  }
  StmtWrap *sw = por_calloc(1, sizeof *sw);
  sw->stmt = st;
  sw->owner = w;
  void *h = por_handle_new(SLOT_DB_STMT, sw);
  if (!h) { be->finalize(st); free(sw); por_throw_msg(vm, "fault", "Database.prepare: too many open statements"); return val_nil(); }
  return val_int((int64_t)(uintptr_t)h);
}

static Value stmt_bind_common(VM *vm, Value *args, int argc, const char *fn,
                              const char *name, int idx) {
  Value shv = POR_ARG_INT(vm, args, argc, 0, fn);
  if (vm->has_error) return val_nil();
  StmtWrap *sw = stmt_from_handle(vm, shv, fn);
  if (!sw) return val_nil();
  if (name) {
    Value nv = POR_ARG_TEXT(vm, args, argc, 1, fn);
    if (vm->has_error) return val_nil();
    Value v = argc > 2 ? args[2] : val_nil();
    if (!is_nil(v)) {
      char err[256] = "";
      DbCell cell;
      if (value_to_cell(vm, v, &cell, err, sizeof err) != 0) { por_throw_msg(vm, "db", "%s: %s", fn, err); return val_nil(); }
      const DbBackend *be = db_backend_sqlite();
      if (be->bind_named(sw->stmt, ((Str *)nv.o)->bytes, &cell, err, sizeof err) != 0) {
        por_throw_msg(vm, "db", "%s: %s", fn, err);
      }
    } else {
      DbCell nullcell; memset(&nullcell, 0, sizeof nullcell); nullcell.type = DB_NULL;
      char err[256] = "";
      const DbBackend *be = db_backend_sqlite();
      if (be->bind_named(sw->stmt, ((Str *)nv.o)->bytes, &nullcell, err, sizeof err) != 0)
        por_throw_msg(vm, "db", "%s: %s", fn, err);
    }
    return val_nil();
  }
  (void)idx;
  return val_nil();
}

static Value n_db_stmt_bind(VM *vm, Value *args, int argc) {
  Value shv = POR_ARG_INT(vm, args, argc, 0, "Database.stmt_bind");
  Value idxv = POR_ARG_INT(vm, args, argc, 1, "Database.stmt_bind");
  if (vm->has_error) return val_nil();
  StmtWrap *sw = stmt_from_handle(vm, shv, "Database.stmt_bind");
  if (!sw) return val_nil();
  if (idxv.i < 1) { por_throw_msg(vm, "fault", "Database.stmt_bind: index is 1-based"); return val_nil(); }
  Value v = argc > 2 ? args[2] : val_nil();
  DbCell cell;
  char err[256] = "";
  if (value_to_cell(vm, v, &cell, err, sizeof err) != 0) { por_throw_msg(vm, "db", "Database.stmt_bind: %s", err); return val_nil(); }
  const DbBackend *be = db_backend_sqlite();
  if (be->bind(sw->stmt, (int)idxv.i, &cell, err, sizeof err) != 0)
    por_throw_msg(vm, "db", "Database.stmt_bind: %s", err);
  return val_nil();
}

static Value n_db_stmt_bind_named(VM *vm, Value *args, int argc) {
  return stmt_bind_common(vm, args, argc, "Database.stmt_bind_named", "x", 0);
}

static Value n_db_stmt_step(VM *vm, Value *args, int argc) {
  Value shv = POR_ARG_INT(vm, args, argc, 0, "Database.stmt_step");
  if (vm->has_error) return val_nil();
  StmtWrap *sw = stmt_from_handle(vm, shv, "Database.stmt_step");
  if (!sw) return val_nil();
  char err[512] = "";
  const DbBackend *be = db_backend_sqlite();
  int rc = be->step(sw->stmt, err, sizeof err);
  if (rc < 0) { por_throw_msg(vm, "db", "Database.stmt_step: %s", err[0] ? err : "step failed"); return val_nil(); }
  sw->done = rc == 0;
  return val_bool(rc == 1);
}

static Value n_db_stmt_row(VM *vm, Value *args, int argc) {
  Value shv = POR_ARG_INT(vm, args, argc, 0, "Database.stmt_row");
  if (vm->has_error) return val_nil();
  StmtWrap *sw = stmt_from_handle(vm, shv, "Database.stmt_row");
  if (!sw) return val_nil();
  return row_to_map(vm, sw->stmt);
}

static Value n_db_stmt_reset(VM *vm, Value *args, int argc) {
  Value shv = POR_ARG_INT(vm, args, argc, 0, "Database.stmt_reset");
  if (vm->has_error) return val_nil();
  StmtWrap *sw = stmt_from_handle(vm, shv, "Database.stmt_reset");
  if (!sw) return val_nil();
  const DbBackend *be = db_backend_sqlite();
  be->reset(sw->stmt);
  return val_nil();
}

static Value n_db_stmt_close(VM *vm, Value *args, int argc) {
  Value shv = POR_ARG_INT(vm, args, argc, 0, "Database.stmt_close");
  if (vm->has_error) return val_nil();
  StmtWrap *sw = (StmtWrap *)por_handle_take(SLOT_DB_STMT, (void *)(uintptr_t)shv.i);
  if (!sw) { por_throw_msg(vm, "fault", "Database.stmt_close: invalid or closed statement handle"); return val_nil(); }
  const DbBackend *be = db_backend_sqlite();
  if (be) be->finalize(sw->stmt);
  free(sw);
  return val_nil();
}

/* ---- transactions ---------------------------------------------------------- */

static Value n_db_begin(VM *vm, Value *args, int argc) {
  Value hv = POR_ARG_INT(vm, args, argc, 0, "Database.begin");
  if (vm->has_error) return val_nil();
  ConnWrap *w = conn_from_handle(vm, hv, "Database.begin");
  if (!w) return val_nil();
  Value r = exec_with_params(vm, w, "BEGIN IMMEDIATE", val_nil(), "Database.begin", NULL, NULL);
  if (vm->has_error) return val_nil();
  return r;
}
static Value n_db_commit(VM *vm, Value *args, int argc) {
  Value hv = POR_ARG_INT(vm, args, argc, 0, "Database.commit");
  if (vm->has_error) return val_nil();
  ConnWrap *w = conn_from_handle(vm, hv, "Database.commit");
  if (!w) return val_nil();
  return exec_with_params(vm, w, "COMMIT", val_nil(), "Database.commit", NULL, NULL);
}
static Value n_db_rollback(VM *vm, Value *args, int argc) {
  Value hv = POR_ARG_INT(vm, args, argc, 0, "Database.rollback");
  if (vm->has_error) return val_nil();
  ConnWrap *w = conn_from_handle(vm, hv, "Database.rollback");
  if (!w) return val_nil();
  return exec_with_params(vm, w, "ROLLBACK", val_nil(), "Database.rollback", NULL, NULL);
}

/* ---- schema inspection ----------------------------------------------------- */

/* Validate an identifier used in schema queries; quotes it as "name". */
static int safe_ident(const char *s, char *out, size_t outsz) {
  size_t n = strlen(s);
  if (n == 0 || n > 120) return 0;
  for (size_t i = 0; i < n; i++) {
    char c = s[i];
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'))
      return 0;
  }
  if (n + 3 > outsz) return 0;
  out[0] = '"';
  memcpy(out + 1, s, n);
  out[n + 1] = '"';
  out[n + 2] = 0;
  return 1;
}

static Value n_db_tables(VM *vm, Value *args, int argc) {
  Value hv = POR_ARG_INT(vm, args, argc, 0, "Database.tables");
  if (vm->has_error) return val_nil();
  ConnWrap *w = conn_from_handle(vm, hv, "Database.tables");
  if (!w) return val_nil();
  const DbBackend *be = db_backend_sqlite();
  DbStmt *st = NULL;
  char err[512] = "";
  if (be->prepare(w->conn,
                  "SELECT name, sql FROM sqlite_master WHERE type IN ('table','view') "
                  "AND name NOT LIKE 'sqlite_%' ORDER BY name",
                  &st, err, sizeof err) != 0) {
    por_throw_msg(vm, "db", "Database.tables: %s", err);
    return val_nil();
  }
  List *rows = list_new(vm, 8);
  vm_push(vm, val_obj((Obj *)rows));
  for (;;) {
    int rc = be->step(st, err, sizeof err);
    if (rc == 0) break;
    if (rc < 0) { vm_pop(vm); be->finalize(st); por_throw_msg(vm, "db", "Database.tables: %s", err); return val_nil(); }
    Value row = row_to_map(vm, st);
    if (vm->has_error) { vm_pop(vm); be->finalize(st); return val_nil(); }
    vm_push(vm, row);
    Value rv = vm_pop(vm);
    list_push_value(vm, rows, rv);
  }
  be->finalize(st);
  vm_pop(vm);
  return val_obj((Obj *)rows);
}

static Value n_db_columns(VM *vm, Value *args, int argc) {
  Value hv = POR_ARG_INT(vm, args, argc, 0, "Database.columns");
  Value tv = POR_ARG_TEXT(vm, args, argc, 1, "Database.columns");
  if (vm->has_error) return val_nil();
  ConnWrap *w = conn_from_handle(vm, hv, "Database.columns");
  if (!w) return val_nil();
  const char *table = ((Str *)tv.o)->bytes;
  char ident[160];
  if (!safe_ident(table, ident, sizeof ident)) {
    por_throw_msg(vm, "fault", "Database.columns: invalid table name '%s'", table);
    return val_nil();
  }
  char sql[256];
  snprintf(sql, sizeof sql, "PRAGMA table_info(%s)", ident);
  const DbBackend *be = db_backend_sqlite();
  DbStmt *st = NULL;
  char err[512] = "";
  if (be->prepare(w->conn, sql, &st, err, sizeof err) != 0) {
    por_throw_msg(vm, "db", "Database.columns: %s", err);
    return val_nil();
  }
  List *rows = list_new(vm, 8);
  vm_push(vm, val_obj((Obj *)rows));
  for (;;) {
    int rc = be->step(st, err, sizeof err);
    if (rc == 0) break;
    if (rc < 0) { vm_pop(vm); be->finalize(st); por_throw_msg(vm, "db", "Database.columns: %s", err); return val_nil(); }
    Value row = row_to_map(vm, st);
    if (vm->has_error) { vm_pop(vm); be->finalize(st); return val_nil(); }
    vm_push(vm, row);
    Value rv = vm_pop(vm);
    list_push_value(vm, rows, rv);
  }
  be->finalize(st);
  vm_pop(vm);
  return val_obj((Obj *)rows);
}

static Value n_db_exists(VM *vm, Value *args, int argc) {
  Value hv = POR_ARG_INT(vm, args, argc, 0, "Database.table_exists");
  Value tv = POR_ARG_TEXT(vm, args, argc, 1, "Database.table_exists");
  if (vm->has_error) return val_nil();
  ConnWrap *w = conn_from_handle(vm, hv, "Database.table_exists");
  if (!w) return val_nil();
  const DbBackend *be = db_backend_sqlite();
  DbStmt *st = NULL;
  char err[512] = "";
  if (be->prepare(w->conn, "SELECT 1 FROM sqlite_master WHERE type IN ('table','view') AND name = ?",
                  &st, err, sizeof err) != 0) {
    por_throw_msg(vm, "db", "Database.table_exists: %s", err);
    return val_nil();
  }
  DbCell cell;
  memset(&cell, 0, sizeof cell);
  cell.type = DB_TEXT;
  cell.text = ((Str *)tv.o)->bytes;
  cell.text_len = ((Str *)tv.o)->len;
  be->bind(st, 1, &cell, err, sizeof err);
  int rc = be->step(st, err, sizeof err);
  be->finalize(st);
  if (rc < 0) { por_throw_msg(vm, "db", "Database.table_exists: %s", err); return val_nil(); }
  return val_bool(rc == 1);
}

/* ---- migrations --------------------------------------------------------------
 * db_migrate(conn, migrations) where migrations is a List of Maps:
 *   { version: Int, name: Text, sql: Text }
 * Applied versions are tracked in _pooria_migrations(version, name,
 * applied_ms). Each pending migration runs in a transaction: either the
 * whole migration applies or nothing does. Returns {applied, version}. */
static Value n_db_migrate(VM *vm, Value *args, int argc) {
  Value hv = POR_ARG_INT(vm, args, argc, 0, "Database.migrate");
  Value mv = POR_ARG_LIST(vm, args, argc, 1, "Database.migrate");
  if (vm->has_error) return val_nil();
  ConnWrap *w = conn_from_handle(vm, hv, "Database.migrate");
  if (!w) return val_nil();
  List *migs = (List *)mv.o;
  char err[512] = "";

  if (exec_with_params(vm, w, "CREATE TABLE IF NOT EXISTS _pooria_migrations ("
                               "version INTEGER PRIMARY KEY, name TEXT NOT NULL, applied_ms INTEGER NOT NULL)",
                       val_nil(), "Database.migrate", NULL, NULL), vm->has_error)
    return val_nil();

  /* current version */
  int64_t cur = 0;
  {
    const DbBackend *be = db_backend_sqlite();
    DbStmt *st = NULL;
    if (be->prepare(w->conn, "SELECT COALESCE(MAX(version), 0) FROM _pooria_migrations", &st, err, sizeof err) == 0) {
      if (be->step(st, err, sizeof err) == 1) {
        DbCell c; memset(&c, 0, sizeof c);
        be->column(st, 0, &c);
        cur = c.type == DB_INT ? c.i : 0;
      }
      be->finalize(st);
    }
  }
  /* validate the whole migration list first: sorted ascending, unique versions */
  int n = migs->len;
  struct { int64_t version; const char *name; const char *sql; } *items = por_calloc((size_t)(n ? n : 1), sizeof *items);
  for (int i = 0; i < n; i++) {
    Value m = migs->items[i];
    int ok = 0;
    Value ver = por_record_field(vm, m, "version", &ok);
    if (!ok) ver = por_map_get_text(vm, m, "version");
    int64_t version = ver.tag == VAL_INT ? ver.i : -1;
    Value nm = por_record_has_field(vm, m, "name") ? por_record_field(vm, m, "name", &ok) : por_map_get_text(vm, m, "name");
    Value sq = por_record_has_field(vm, m, "sql") ? por_record_field(vm, m, "sql", &ok) : por_map_get_text(vm, m, "sql");
    if (version <= 0 || !is_obj(nm, OBJ_STR) || !is_obj(sq, OBJ_STR)) {
      free(items);
      por_throw_msg(vm, "db", "Database.migrate: migration %d must be {version: Int >= 1, name: Text, sql: Text}", i);
      return val_nil();
    }
    items[i].version = version;
    items[i].name = ((Str *)nm.o)->bytes;
    items[i].sql = ((Str *)sq.o)->bytes;
    (void)ok;
  }
  /* sort by version (insertion sort; small lists) */
  for (int i = 1; i < n; i++) {
    for (int j = i; j > 0 && items[j].version < items[j - 1].version; j--) {
      int64_t tv = items[j].version; const char *tn = items[j].name; const char *ts = items[j].sql;
      items[j] = items[j - 1];
      items[j - 1].version = tv; items[j - 1].name = tn; items[j - 1].sql = ts;
    }
  }
  for (int i = 1; i < n; i++)
    if (items[i].version == items[i - 1].version) {
      int64_t dup = items[i].version;
      free(items);
      por_throw_msg(vm, "db", "Database.migrate: duplicate migration version %lld", (long long)dup);
      return val_nil();
    }

  int applied = 0;
  int64_t newver = cur;
  for (int i = 0; i < n; i++) {
    if (items[i].version <= cur) continue;
    char *sqlcopy = por_strdup(items[i].sql);
    char *namecopy = por_strdup(items[i].name);
    int64_t ver = items[i].version;
    if (exec_with_params(vm, w, "BEGIN IMMEDIATE", val_nil(), "Database.migrate", NULL, NULL), vm->has_error) {
      free(sqlcopy); free(namecopy); free(items);
      return val_nil();
    }
    /* run the migration script: exec supports multiple statements */
    int rc = 0;
    {
      const DbBackend *be = db_backend_sqlite();
      char e2[512] = "";
      rc = be->exec(w->conn, sqlcopy, NULL, 0, NULL, NULL, e2, sizeof e2);
      if (rc != 0) {
        be->exec(w->conn, "ROLLBACK", NULL, 0, NULL, NULL, NULL, 0);
        por_throw_msg(vm, "db", "Database.migrate: migration %lld (%s) failed: %s",
                      (long long)ver, namecopy, e2);
        free(sqlcopy); free(namecopy); free(items);
        return val_nil();
      }
    }
    {
      const DbBackend *be = db_backend_sqlite();
      DbStmt *st = NULL;
      char e2[512] = "";
      if (be->prepare(w->conn, "INSERT INTO _pooria_migrations(version, name, applied_ms) VALUES (?, ?, ?)", &st, e2, sizeof e2) == 0) {
        DbCell c1, c2, c3;
        memset(&c1, 0, sizeof c1); memset(&c2, 0, sizeof c2); memset(&c3, 0, sizeof c3);
        c1.type = DB_INT; c1.i = ver;
        c2.type = DB_TEXT; c2.text = namecopy; c2.text_len = (int)strlen(namecopy);
        c3.type = DB_INT; c3.i = por_now_ms();
        be->bind(st, 1, &c1, e2, sizeof e2);
        be->bind(st, 2, &c2, e2, sizeof e2);
        be->bind(st, 3, &c3, e2, sizeof e2);
        int st_rc = be->step(st, e2, sizeof e2);
        be->finalize(st);
        if (st_rc < 0) {
          be->exec(w->conn, "ROLLBACK", NULL, 0, NULL, NULL, NULL, 0);
          free(sqlcopy); free(namecopy); free(items);
          por_throw_msg(vm, "db", "Database.migrate: cannot record migration %lld: %s", (long long)ver, e2);
          return val_nil();
        }
      }
    }
    if (exec_with_params(vm, w, "COMMIT", val_nil(), "Database.migrate", NULL, NULL), vm->has_error) {
      free(sqlcopy); free(namecopy); free(items);
      return val_nil();
    }
    free(sqlcopy); free(namecopy);
    applied++;
    newver = ver;
  }
  free(items);
  Map *m = map_new(vm, 4);
  vm_push(vm, val_obj((Obj *)m));
  Str *k1 = str_new(vm, "applied", 7); vm_push(vm, val_obj((Obj *)k1));
  map_set(vm, m, vm_pop(vm), val_int(applied));
  Str *k2 = str_new(vm, "version", 7); vm_push(vm, val_obj((Obj *)k2));
  map_set(vm, m, vm_pop(vm), val_int(newver));
  vm_pop(vm);
  return val_obj((Obj *)m);
}

static Value n_db_version(VM *vm, Value *args, int argc) {
  Value hv = POR_ARG_INT(vm, args, argc, 0, "Database.version");
  if (vm->has_error) return val_nil();
  ConnWrap *w = conn_from_handle(vm, hv, "Database.version");
  if (!w) return val_nil();
  const DbBackend *be = db_backend_sqlite();
  DbStmt *st = NULL;
  char err[512] = "";
  int64_t cur = 0;
  if (be->prepare(w->conn, "SELECT version FROM _pooria_migrations ORDER BY version DESC LIMIT 1", &st, err, sizeof err) == 0) {
    if (be->step(st, err, sizeof err) == 1) {
      DbCell c; memset(&c, 0, sizeof c);
      be->column(st, 0, &c);
      if (c.type == DB_INT) cur = c.i;
    }
    be->finalize(st);
  }
  return val_int(cur);
}

/* ---- lifecycle hooks ------------------------------------------------------ */

static void db_free_stmt(void *ptr) {
  StmtWrap *sw = ptr;
  const DbBackend *be = db_backend_sqlite();
  if (be && sw) be->finalize(sw->stmt);
  free(sw);
}
static void db_free_conn(void *ptr) {
  ConnWrap *w = ptr;
  const DbBackend *be = db_backend_sqlite();
  if (be && w && w->conn) be->close(w->conn);
  free(w);
}

int por_ext_db_register(int abi) {
  if (abi != POR_EXT_ABI) return -1;
  int rc = 0;
  rc |= por_register("db_open", n_db_open, 1);
  rc |= por_register("db_close", n_db_close, 1);
  rc |= por_register("db_backend", n_db_backend, 0);
  rc |= por_register("db_exec", n_db_exec, -1);
  rc |= por_register("db_query", n_db_query, -1);
  rc |= por_register("db_prepare", n_db_prepare, 2);
  rc |= por_register("db_stmt_bind", n_db_stmt_bind, -1);
  rc |= por_register("db_stmt_bind_named", n_db_stmt_bind_named, -1);
  rc |= por_register("db_stmt_step", n_db_stmt_step, 1);
  rc |= por_register("db_stmt_row", n_db_stmt_row, 1);
  rc |= por_register("db_stmt_reset", n_db_stmt_reset, 1);
  rc |= por_register("db_stmt_close", n_db_stmt_close, 1);
  rc |= por_register("db_begin", n_db_begin, 1);
  rc |= por_register("db_commit", n_db_commit, 1);
  rc |= por_register("db_rollback", n_db_rollback, 1);
  rc |= por_register("db_tables", n_db_tables, 1);
  rc |= por_register("db_columns", n_db_columns, 2);
  rc |= por_register("db_table_exists", n_db_exists, 2);
  rc |= por_register("db_migrate", n_db_migrate, 2);
  rc |= por_register("db_version", n_db_version, 1);
  por_handle_set_closer(SLOT_DB_STMT, db_free_stmt);
  por_handle_set_closer(SLOT_DB_CONN, db_free_conn);
  return rc == 0 ? 0 : -1;
}
