/* POORIA Database — SQLite backend (vendor/sqlite, SQLite 3.55.0).
 *
 * Implements the DbBackend vtable from db_backend.h on top of the SQLite
 * C API. Safe defaults applied at open:
 *   - foreign_keys = ON
 *   - busy_timeout = 5000 ms (prevents immediate SQLITE_BUSY under contention)
 *   - journal_mode = WAL for file databases (crash-safe, concurrent readers)
 *   - extended result codes enabled (clearer errors)
 * Parameters are bound with sqlite3_bind_* (never string interpolation).
 */
#include "db_backend.h"
#include "../src/common.h"

#ifdef POR_EXT_SQLITE
#include "../vendor/sqlite/sqlite3.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct DbConn {
  sqlite3 *db;
};

struct DbStmt {
  sqlite3_stmt *st;
  DbConn *conn;
};

static void set_err(char *err, size_t errsz, const char *msg) {
  if (err && errsz) snprintf(err, errsz, "%s", msg ? msg : "database error");
}

static int sqlite_open(DbConn **out, const char *dsn, char *err, size_t errsz) {
  if (!dsn || !*dsn) { set_err(err, errsz, "empty database path"); return -1; }
  sqlite3 *db = NULL;
  int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX;
  int rc = sqlite3_open_v2(dsn, &db, flags, NULL);
  if (rc != SQLITE_OK) {
    char msg[512];
    snprintf(msg, sizeof msg, "cannot open database: %s",
             db ? sqlite3_errmsg(db) : "out of memory");
    if (db) sqlite3_close(db);
    set_err(err, errsz, msg);
    return -1;
  }
  sqlite3_extended_result_codes(db, 1);
  sqlite3_busy_timeout(db, 5000);
  /* safe defaults; failures are tolerated (e.g. read-only files) */
  sqlite3_exec(db, "PRAGMA foreign_keys = ON;", NULL, NULL, NULL);
  sqlite3_exec(db, "PRAGMA synchronous = NORMAL;", NULL, NULL, NULL);
  sqlite3_exec(db, "PRAGMA journal_mode = WAL;", NULL, NULL, NULL);
  DbConn *c = por_calloc(1, sizeof *c);
  c->db = db;
  *out = c;
  return 0;
}

static void sqlite_close(DbConn *c) {
  if (!c) return;
  if (c->db) sqlite3_close(c->db);
  free(c);
}

static void bind_cell(sqlite3_stmt *st, int pos, const DbCell *v) {
  switch (v->type) {
    case DB_INT: sqlite3_bind_int64(st, pos, v->i); break;
    case DB_FLOAT: sqlite3_bind_double(st, pos, v->d); break;
    case DB_TEXT: sqlite3_bind_text(st, pos, v->text, v->text_len, SQLITE_TRANSIENT); break;
    case DB_BLOB: sqlite3_bind_blob(st, pos, v->blob, v->blob_len, SQLITE_TRANSIENT); break;
    default: sqlite3_bind_null(st, pos); break;
  }
}

static int sqlite_exec(DbConn *c, const char *sql, const DbCell *params, int nparams,
                       int64_t *changes, int64_t *last_id, char *err, size_t errsz) {
  sqlite3_stmt *st = NULL;
  int rc = sqlite3_prepare_v2(c->db, sql, -1, &st, NULL);
  if (rc != SQLITE_OK) { set_err(err, errsz, sqlite3_errmsg(c->db)); return -1; }
  for (int i = 0; i < nparams; i++) bind_cell(st, i + 1, &params[i]);
  rc = sqlite3_step(st);
  if (rc != SQLITE_DONE && rc != SQLITE_ROW) {
    set_err(err, errsz, sqlite3_errmsg(c->db));
    sqlite3_finalize(st);
    return -1;
  }
  if (changes) *changes = sqlite3_changes(c->db);
  if (last_id) *last_id = sqlite3_last_insert_rowid(c->db);
  sqlite3_finalize(st);
  return 0;
}

static int sqlite_prepare(DbConn *c, const char *sql, DbStmt **out, char *err, size_t errsz) {
  sqlite3_stmt *st = NULL;
  int rc = sqlite3_prepare_v2(c->db, sql, -1, &st, NULL);
  if (rc != SQLITE_OK) { set_err(err, errsz, sqlite3_errmsg(c->db)); return -1; }
  DbStmt *s = por_calloc(1, sizeof *s);
  s->st = st;
  s->conn = c;
  *out = s;
  return 0;
}

static int sqlite_bind(DbStmt *s, int idx, const DbCell *v, char *err, size_t errsz) {
  if (idx < 1 || idx > sqlite3_bind_parameter_count(s->st)) {
    set_err(err, errsz, "parameter index out of range");
    return -1;
  }
  bind_cell(s->st, idx, v);
  return 0;
}

static int sqlite_bind_named(DbStmt *s, const char *name, const DbCell *v, char *err, size_t errsz) {
  int idx = sqlite3_bind_parameter_index(s->st, name);
  if (idx == 0) {
    char msg[256];
    snprintf(msg, sizeof msg, "unknown named parameter %s", name);
    set_err(err, errsz, msg);
    return -1;
  }
  bind_cell(s->st, idx, v);
  return 0;
}

static int sqlite_step(DbStmt *s, char *err, size_t errsz) {
  int rc = sqlite3_step(s->st);
  if (rc == SQLITE_ROW) return 1;
  if (rc == SQLITE_DONE) return 0;
  set_err(err, errsz, sqlite3_errmsg(s->conn->db));
  return -1;
}

static int sqlite_column_count(DbStmt *s) { return sqlite3_column_count(s->st); }

static const char *sqlite_column_name(DbStmt *s, int i) {
  const char *n = sqlite3_column_name(s->st, i);
  return n ? n : "";
}

static int sqlite_column(DbStmt *s, int i, DbCell *out) {
  int t = sqlite3_column_type(s->st, i);
  switch (t) {
    case SQLITE_INTEGER: out->type = DB_INT; out->i = sqlite3_column_int64(s->st, i); break;
    case SQLITE_FLOAT: out->type = DB_FLOAT; out->d = sqlite3_column_double(s->st, i); break;
    case SQLITE_TEXT: {
      out->type = DB_TEXT;
      const unsigned char *txt = sqlite3_column_text(s->st, i);
      out->text = (const char *)txt;
      out->text_len = sqlite3_column_bytes(s->st, i);
      break;
    }
    case SQLITE_BLOB: {
      out->type = DB_BLOB;
      out->blob = sqlite3_column_blob(s->st, i);
      out->blob_len = sqlite3_column_bytes(s->st, i);
      break;
    }
    default: out->type = DB_NULL; break;
  }
  return 0;
}

static int sqlite_reset(DbStmt *s) { return sqlite3_reset(s->st) == SQLITE_OK ? 0 : -1; }
static void sqlite_finalize(DbStmt *s) {
  if (!s) return;
  if (s->st) sqlite3_finalize(s->st);
  free(s);
}
static int sqlite_rows_affected(DbConn *c, int64_t *changes) {
  *changes = sqlite3_changes(c->db);
  return 0;
}

static const DbBackend g_sqlite = {
  "sqlite",
  sqlite_open,
  sqlite_close,
  sqlite_exec,
  sqlite_prepare,
  sqlite_bind,
  sqlite_bind_named,
  sqlite_step,
  sqlite_column_count,
  sqlite_column_name,
  sqlite_column,
  sqlite_reset,
  sqlite_finalize,
  sqlite_rows_affected,
  1
};

const DbBackend *db_backend_sqlite(void) { return &g_sqlite; }

#else

const DbBackend *db_backend_sqlite(void) { return NULL; }

#endif
