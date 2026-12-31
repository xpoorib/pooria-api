/* ext/pooriadb_ext.c — PooriaDB native extension (lib/PooriaDB.pooria).
 *
 * ARCHITECTURE
 *   The standalone PooriaDB engine (vendor/pooriadb, pinned snapshot of
 *   xpoorib/pooria-db @ d0640e6) is linked as build/libpooriadb.a and
 *   registered here under ABI POR_EXT_ABI via por_ext_pooriadb_register().
 *   This extension is compiled only when POR_POORIADB=1 (default on
 *   POSIX, off on Windows — the engine needs flock/pread/pthreads).
 *   It does not touch SQLite: storage, WAL and SQL execution are the
 *   engine's own (tests/pooriadb.sh enforces that).
 *
 * HANDLES
 *   Connections are pdb_db* stored in handle slot SLOT_PDB (one slot).
 *   Handles are 1-based tombstoned ids: a closed handle is never
 *   dereferenced — reuse raises a catchable "fault". Remaining handles
 *   are closed by the slot closer when the VM shuts down (pdb_close
 *   checkpoints the WAL), so an exiting program never leaks a lock.
 *
 * ERRORS
 *   Engine failures raise kind "db" ("PooriaDB.<fn>: <message>").
 *   Bad arguments, stale/closed handles and unsupported parameter
 *   types raise kind "fault".
 *
 * GC
 *   Results are built with the rooted push/pop pattern (park every
 *   fresh object on the VM stack before the next allocation); the
 *   engine's pdb_result is plain C memory, freed before returning and
 *   never exposed to POORIA.
 *
 * CONCURRENCY
 *   The VM is single-threaded and every native runs to completion, so
 *   a handle is used by at most one call at a time. The engine itself
 *   is NOT thread-safe and takes an exclusive advisory flock per open
 *   handle: opening the same file twice (even read-only) fails with
 *   PDB_ERR_BUSY — see docs/POORIADB.md.
 */
#include "pooria.h"
#include "../vendor/pooriadb/pdb.h"   /* relative: survives
    command-line CFLAGS overrides (test-asan), like db_sqlite.c */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define SLOT_PDB 22

/* POR_EXT_POORIADB is set by the Makefile when the engine is linked
 * (POR_POORIADB=1). Without it this file still compiles and registers
 * raising stubs under the same names/arities, so `use PooriaDB.` loads
 * on every build and every call fails with a clear catchable fault —
 * which is how tests/pooriadb_test.pooria detects and skips itself. */
#ifndef POR_EXT_POORIADB

static Value stub_fault(VM *vm, const char *fn) {
  por_throw_msg(vm, "fault",
                "%s: this build has no PooriaDB engine (POR_POORIADB=0)", fn);
  return val_nil();
}
static Value n_pdb_open(VM *vm, Value *a, int n) {
  (void)a; (void)n; return stub_fault(vm, "PooriaDB.open");
}
static Value n_pdb_close(VM *vm, Value *a, int n) {
  (void)a; (void)n; return stub_fault(vm, "PooriaDB.close");
}
static Value n_pdb_exec(VM *vm, Value *a, int n) {
  (void)a; (void)n; return stub_fault(vm, "PooriaDB.execute");
}
static Value n_pdb_query(VM *vm, Value *a, int n) {
  (void)a; (void)n; return stub_fault(vm, "PooriaDB.query");
}
static Value n_pdb_version(VM *vm, Value *a, int n) {
  (void)a; (void)n; return stub_fault(vm, "PooriaDB.version");
}

int por_ext_pooriadb_register(int abi) {
  if (abi != POR_EXT_ABI) return -1;
  int rc = 0;
  rc |= por_register("pdb_open", n_pdb_open, 1);
  rc |= por_register("pdb_close", n_pdb_close, 1);
  rc |= por_register("pdb_exec", n_pdb_exec, 3);
  rc |= por_register("pdb_query", n_pdb_query, 3);
  rc |= por_register("pdb_version", n_pdb_version, 0);
  return rc;
}

#else /* POR_EXT_POORIADB: the real engine-backed implementation */

/* ---- handle plumbing ----------------------------------------------------- */

static void pooriadb_close_handle(void *p) {
  pdb_close((pdb_db *)p); /* NULL is a no-op in the engine */
}

static pdb_db *handle_of(VM *vm, Value hv, const char *fn) {
  pdb_db *db = (pdb_db *)por_handle_get(SLOT_PDB, (void *)(uintptr_t)hv.i);
  if (!db) {
    por_throw_msg(vm, "fault", "%s: invalid or closed connection handle", fn);
    return NULL;
  }
  return db;
}

static void throw_db(VM *vm, const char *fn, const pdb_error *err) {
  const char *msg = err->msg[0] ? err->msg : pdb_strerror(err->code);
  por_throw_msg(vm, "db", "%s: %s", fn, msg);
}

/* ---- parameter binding: POORIA List[Any] -> pdb_value[] ------------------ */

static void params_free(pdb_value *vals, int n) {
  if (!vals) return;
  for (int i = 0; i < n; i++) pdb_value_free(&vals[i]);
  free(vals);
}

/* Returns 0 on success, -1 after throwing (vals owned by caller on
 * failure too — caller frees). Only nil/bool/int/num/text bind; records,
 * lists and maps are rejected rather than stringified. */
static int params_from(VM *vm, Value pv, pdb_value **out, int *out_n,
                       const char *fn) {
  *out = NULL;
  *out_n = 0;
  if (!is_obj(pv, OBJ_LIST)) {
    por_throw_msg(vm, "fault", "%s: params must be a List", fn);
    return -1;
  }
  List *l = (List *)pv.o;
  if (l->len == 0) return 0;
  pdb_value *vals = (pdb_value *)calloc((size_t)l->len, sizeof(pdb_value));
  if (!vals) {
    por_throw_msg(vm, "fault", "%s: out of memory binding parameters", fn);
    return -1;
  }
  for (int i = 0; i < l->len; i++) {
    Value v = l->items[i];
    switch (v.tag) {
      case VAL_NIL: vals[i] = pdb_nil(); break;
      case VAL_BOOL: vals[i] = pdb_bool(v.b); break;
      case VAL_INT: vals[i] = pdb_int(v.i); break;
      case VAL_NUM: vals[i] = pdb_num(v.n); break;
      case VAL_OBJ:
        if (is_obj(v, OBJ_STR)) {
          Str *s = (Str *)v.o;
          vals[i] = pdb_text_len(s->bytes, s->len);
          if (vals[i].type == PDB_T_TEXT && !vals[i].v.t.data) {
            params_free(vals, i + 1);
            por_throw_msg(vm, "fault", "%s: out of memory binding parameters", fn);
            return -1;
          }
          break;
        }
        /* fallthrough */
      default:
        params_free(vals, i);
        por_throw_msg(vm, "fault",
                      "%s: parameter %d has unsupported type (need nil, "
                      "bool, int, num or text)",
                      fn, i + 1);
        return -1;
    }
  }
  *out = vals;
  *out_n = l->len;
  return 0;
}

/* ---- result conversion: pdb_result -> List[Map] (rooted) ------------------ */

static Value cell_value(VM *vm, const pdb_value *c) {
  switch (c->type) {
    case PDB_T_BOOL: return val_bool(c->v.b);
    case PDB_T_INT: return val_int(c->v.i);
    case PDB_T_NUM: return val_num(c->v.n);
    case PDB_T_TEXT:
      return val_obj((Obj *)str_new(vm, c->v.t.data ? c->v.t.data : "",
                                    c->v.t.len));
    default: return val_nil();
  }
}

/* Caller must have already rooted nothing: this builds and returns a
 * fresh list; the return slot of the native roots it. Every intermediate
 * object is parked on the VM stack before the next allocation. */
static Value result_to_list(VM *vm, const pdb_result *r) {
  List *rows = list_new(vm, r->nrows > 0 ? r->nrows : 1);
  vm_push(vm, val_obj((Obj *)rows));
  for (int row = 0; row < r->nrows; row++) {
    Map *m = map_new(vm, r->ncols > 0 ? r->ncols : 1);
    vm_push(vm, val_obj((Obj *)m));
    for (int col = 0; col < r->ncols; col++) {
      const char *cname = r->colnames[col];
      Str *k = str_new(vm, cname, (int)strlen(cname));
      vm_push(vm, val_obj((Obj *)k));
      Value v = cell_value(vm, &r->cells[row * r->ncols + col]);
      vm_push(vm, v);
      Value vv = vm_pop(vm);
      Value kk = vm_pop(vm);
      map_set(vm, m, kk, vv);
    }
    por_list_add(vm, val_obj((Obj *)rows), val_obj((Obj *)m));
    vm_pop(vm); /* the row map — now owned by the list */
  }
  return vm_pop(vm); /* the list */
}

/* ---- natives -------------------------------------------------------------- */

static Value n_pdb_open(VM *vm, Value *args, int argc) {
  Value pathv = POR_ARG_TEXT(vm, args, argc, 0, "PooriaDB.open");
  if (vm->has_error) return val_nil();
  Str *sp = (Str *)pathv.o;
  pdb_error err;
  memset(&err, 0, sizeof err);
  pdb_db *db = pdb_open(sp->bytes,
                        PDB_OPEN_READ | PDB_OPEN_WRITE | PDB_OPEN_CREATE,
                        &err);
  if (!db) {
    throw_db(vm, "PooriaDB.open", &err);
    return val_nil();
  }
  void *h = por_handle_new(SLOT_PDB, db);
  if (!h) {
    pdb_close(db);
    por_throw_msg(vm, "fault", "PooriaDB.open: too many open connections");
    return val_nil();
  }
  return val_int((int64_t)(uintptr_t)h);
}

static Value n_pdb_close(VM *vm, Value *args, int argc) {
  Value hv = POR_ARG_INT(vm, args, argc, 0, "PooriaDB.close");
  if (vm->has_error) return val_nil();
  pdb_db *db = (pdb_db *)por_handle_take(SLOT_PDB, (void *)(uintptr_t)hv.i);
  if (!db) {
    por_throw_msg(vm, "fault",
                  "PooriaDB.close: invalid or closed connection handle");
    return val_nil();
  }
  pdb_close(db); /* flush/checkpoint + release the file lock */
  return val_nil();
}

static Value n_pdb_exec(VM *vm, Value *args, int argc) {
  Value hv = POR_ARG_INT(vm, args, argc, 0, "PooriaDB.execute");
  Value sv = POR_ARG_TEXT(vm, args, argc, 1, "PooriaDB.execute");
  Value pv = POR_ARG_LIST(vm, args, argc, 2, "PooriaDB.execute");
  if (vm->has_error) return val_nil();
  pdb_db *db = handle_of(vm, hv, "PooriaDB.execute");
  if (!db) return val_nil();
  pdb_value *vals = NULL;
  int nvals = 0;
  if (params_from(vm, pv, &vals, &nvals, "PooriaDB.execute") != 0)
    return val_nil();
  pdb_error err;
  memset(&err, 0, sizeof err);
  int rc = pdb_exec_params(db, ((Str *)sv.o)->bytes, vals, nvals, &err);
  params_free(vals, nvals);
  if (rc != 0) {
    throw_db(vm, "PooriaDB.execute", &err);
    return val_nil();
  }
  /* Row results are discarded by the engine; report success only. */
  Map *m = map_new(vm, 2);
  vm_push(vm, val_obj((Obj *)m));
  Str *k = str_new(vm, "ok", 2);
  vm_push(vm, val_obj((Obj *)k));
  vm_push(vm, val_bool(1));
  Value vv = vm_pop(vm);
  Value kk = vm_pop(vm);
  map_set(vm, m, kk, vv);
  return vm_pop(vm);
}

static Value n_pdb_query(VM *vm, Value *args, int argc) {
  Value hv = POR_ARG_INT(vm, args, argc, 0, "PooriaDB.query");
  Value sv = POR_ARG_TEXT(vm, args, argc, 1, "PooriaDB.query");
  Value pv = POR_ARG_LIST(vm, args, argc, 2, "PooriaDB.query");
  if (vm->has_error) return val_nil();
  pdb_db *db = handle_of(vm, hv, "PooriaDB.query");
  if (!db) return val_nil();
  pdb_value *vals = NULL;
  int nvals = 0;
  if (params_from(vm, pv, &vals, &nvals, "PooriaDB.query") != 0)
    return val_nil();
  pdb_result out;
  memset(&out, 0, sizeof out);
  pdb_error err;
  memset(&err, 0, sizeof err);
  int rc = pdb_query_params(db, ((Str *)sv.o)->bytes, vals, nvals, &out, &err);
  params_free(vals, nvals);
  if (rc != 0) {
    /* the engine already released `out` on failure */
    throw_db(vm, "PooriaDB.query", &err);
    return val_nil();
  }
  Value rows = result_to_list(vm, &out);
  pdb_result_free(&out);
  return rows;
}

static Value n_pdb_version(VM *vm, Value *args, int argc) {
  (void)args;
  (void)argc;
  const char *v = pdb_version();
  return val_obj((Obj *)str_new(vm, v ? v : "", v ? (int)strlen(v) : 0));
}

/* ---- registration ---------------------------------------------------------- */

int por_ext_pooriadb_register(int abi) {
  if (abi != POR_EXT_ABI) return -1;
  int rc = 0;
  rc |= por_register("pdb_open", n_pdb_open, 1);
  rc |= por_register("pdb_close", n_pdb_close, 1);
  rc |= por_register("pdb_exec", n_pdb_exec, 3);
  rc |= por_register("pdb_query", n_pdb_query, 3);
  rc |= por_register("pdb_version", n_pdb_version, 0);
  por_handle_set_closer(SLOT_PDB, pooriadb_close_handle);
  return rc;
}
#endif /* POR_EXT_POORIADB */
