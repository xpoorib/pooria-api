#ifndef POR_EXT_DB_BACKEND_H
#define POR_EXT_DB_BACKEND_H
/* POORIA Database — backend interface.
 *
 * The Database API (lib/Database.pooria + ext/db_ext.c) talks to a storage
 * engine only through this vtable, so adding PostgreSQL or MySQL means
 * implementing these functions in a new file and registering the scheme
 * in db_ext.c's backend table. The SQL text is passed through verbatim;
 * binding is always parameterized (the backend never interpolates values
 * into SQL).
 *
 * Error convention: every function returns 0 on success. On failure it
 * writes a malloc'd-free (static buffer) message into err and returns -1.
 * SQLite (ext/db_sqlite.c) is the reference implementation.
 */
#include <stddef.h>
#include <stdint.h>

typedef struct DbBackend DbBackend;
typedef struct DbConn DbConn;
typedef struct DbStmt DbStmt;

/* Column value types as reported by the backend. */
enum { DB_INT = 1, DB_FLOAT = 2, DB_TEXT = 3, DB_BLOB = 4, DB_NULL = 5 };

typedef struct {
  int type;
  int64_t i;
  double d;
  const char *text; /* valid for TEXT; byte length in text_len */
  int text_len;
  const void *blob; /* valid for BLOB */
  int blob_len;
} DbCell;

struct DbBackend {
  const char *name; /* "sqlite" */
  /* Open a connection. `dsn` is the backend-specific location
   * (a filesystem path for sqlite; ":memory:" is supported). */
  int (*open)(DbConn **out, const char *dsn, char *err, size_t errsz);
  void (*close)(DbConn *c);
  /* Execute one statement with positional parameters (0-based, ? or :name
   * for named). `params` may be NULL when nparams == 0. Parameter values
   * use the same DbCell layout; only i/d/text/blob are read. */
  int (*exec)(DbConn *c, const char *sql, const DbCell *params, int nparams,
              int64_t *changes, int64_t *last_id, char *err, size_t errsz);
  /* Prepare a statement. */
  int (*prepare)(DbConn *c, const char *sql, DbStmt **out, char *err, size_t errsz);
  int (*bind)(DbStmt *s, int idx, const DbCell *v, char *err, size_t errsz);
  int (*bind_named)(DbStmt *s, const char *name, const DbCell *v, char *err, size_t errsz);
  /* Step: 1 = row available, 0 = done, -1 = error. */
  int (*step)(DbStmt *s, char *err, size_t errsz);
  int (*column_count)(DbStmt *s);
  const char *(*column_name)(DbStmt *s, int i);
  int (*column)(DbStmt *s, int i, DbCell *out);
  int (*reset)(DbStmt *s);
  void (*finalize)(DbStmt *s);
  /* Schema inspection helpers, executed as backend-appropriate queries by
   * db_ext.c via prepare/step; the backend only needs to answer SQL. The
   * optional `quote_ident` returns the backend's identifier quoting. */
  int (*rows_affected)(DbConn *c, int64_t *changes);
  /* Backend capability flags (documented in Database module). */
  int supports_returning;
};

/* The SQLite backend vtable (NULL when built with POR_SQLITE=0). */
const DbBackend *db_backend_sqlite(void);

/* SQLSTATE-like error codes: the backend writes the engine's native
 * message; db_ext adds the "constraint"/"unique"/"busy" classification
 * itself from the message text (documented, dependency-free). */

#endif
