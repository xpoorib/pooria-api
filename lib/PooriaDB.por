# PooriaDB — POORIA bindings for the standalone PooriaDB engine
# (experimental). Storage is the vendored PooriaDB engine itself
# (vendor/pooriadb) — no SQLite involved.
#
# IMPORTANT LIMITATIONS (details in docs/POORIADB.md):
#   * EXPERIMENTAL: the API may change; error kinds are "db" (engine
#     errors) and "fault" (bad handles/arguments).
#   * Statements are NOT reusable prepared statements: every execute/query
#     parses and binds the SQL from scratch (no prepare/step/reset API).
#   * NOT API-compatible with the Database module (SQLite): execute
#     returns a simple result map, there is no rowid/changes report, no
#     DSN forms (plain file paths only) and no in-memory mode.
#   * One process may hold a connection per file (exclusive advisory
#     lock); the engine needs POSIX (no Windows build by default).
#
# Import: use PooriaDB.

# ---- engine internals (registered by ext/pooriadb_ext.c when built) --------

native pdb_open(path as Text) as Int.
native pdb_close(conn as Int) as Void.
native pdb_exec(conn as Int, sql as Text, params as List[Any]) as Map[Any, Any].
native pdb_query(conn as Int, sql as Text, params as List[Any]) as List[Any].
native pdb_version() as Text.

# ---- connections -----------------------------------------------------------

# Open (creating if missing) the PooriaDB file at `path`. Raises "db"
# when the file cannot be opened (including PDB_ERR_BUSY when another
# handle already holds it) and "fault" for a bad path type.
function open(path as Text) as Int
  return pdb_open(path).
end

# Flush, checkpoint and close `conn`, releasing its file lock. Raises
# "fault" if the handle is already closed; a double close is an error.
function close(conn as Int) as Void
  pdb_close(conn).
end

# Engine version string (e.g. "0.1.0") — also a cheap way to probe that
# this build includes the PooriaDB extension.
function version() as Text
  return pdb_version().
end

# ---- statements ------------------------------------------------------------

# Execute one or more statements (no row results). `params` binds to the
# `?` placeholders — nil, Bool, Int, Num and Text bind; anything else
# raises "fault". Multi-statement text is allowed, with the same params
# bound to each statement. Returns {"ok": true}; engine errors raise "db"
# (inside an explicit transaction a failed statement also aborts it).
# Rows are discarded — use query() for SELECT.
function execute(conn as Int, sql as Text, params as List[Any]) as Map[Any, Any]
  return pdb_exec(conn, sql, params).
end

# Execute without parameters.
function execute_simple(conn as Int, sql as Text) as Map[Any, Any]
  return pdb_exec(conn, sql, []).
end

# Run exactly one statement and return its rows as List[Map] keyed by
# column name. INSERT/UPDATE/DELETE via query() report {"kind": ...} as a
# single row. Errors raise "db" / "fault" as with execute.
function query(conn as Int, sql as Text, params as List[Any]) as List[Any]
  return pdb_query(conn, sql, params).
end

# Run a single statement without parameters.
function query_simple(conn as Int, sql as Text) as List[Any]
  return pdb_query(conn, sql, []).
end

# ---- transactions ----------------------------------------------------------

# Explicit transaction via SQL. A failed statement inside an open
# transaction aborts it (the engine rolls back automatically).
function begin(conn as Int) as Void
  pdb_exec(conn, "BEGIN", []).
end

function commit(conn as Int) as Void
  pdb_exec(conn, "COMMIT", []).
end

function rollback(conn as Int) as Void
  pdb_exec(conn, "ROLLBACK", []).
end
