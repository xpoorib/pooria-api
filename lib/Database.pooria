# Database module: SQLite-backed connections, prepared statements,
# transactions, schema introspection and migrations.
#
# The engine is the embedded SQLite 3.55.0 amalgamation (vendor/sqlite),
# wrapped by the native extension ext/db_ext.c through the backend vtable
# in ext/db_backend.h. Parameter placeholders (`?` positional, `:name`
# named) are bound through SQLite's own prepared-statement API — SQL text
# is never built by string concatenation in this module.
#
# A connection is an Int handle. Errors raised by natives have kind "db"
# (SQL/constraint errors, with SQLite's extended code and message) or
# "fault" (bad handles/arguments). Close connections with `close` or let
# the runtime close them at exit.
#
# Result rows are Map[Any, Any] keyed by column name; use `query` for maps,
# or the helper `query_text` / `query_int` to read one column of one row.
#
# Migrations: pass a List of {version, name, sql}; each pending migration
# runs in its own transaction and is recorded in `_pooria_migrations`.
# Versions must be unique positive integers; `migrate` applies them in
# ascending order and stops at the first failure (rolling that one back).

use Strings.
use Collections.

native db_open(dsn as Text) as Int.
native db_close(conn as Int) as Void.
native db_backend() as Text.
native db_exec(conn as Int, sql as Text, params as List[Any]) as Map[Any, Any].
native db_query(conn as Int, sql as Text, params as List[Any]) as List[Any].
native db_prepare(conn as Int, sql as Text) as Int.
native db_stmt_bind(stmt as Int, index as Int, value as Any) as Void.
native db_stmt_bind_named(stmt as Int, name as Text, value as Any) as Void.
native db_stmt_step(stmt as Int) as Bool.
native db_stmt_row(stmt as Int) as Map[Any, Any].
native db_stmt_reset(stmt as Int) as Void.
native db_stmt_close(stmt as Int) as Void.
native db_begin(conn as Int) as Void.
native db_commit(conn as Int) as Void.
native db_rollback(conn as Int) as Void.
native db_tables(conn as Int) as List[Any].
native db_columns(conn as Int, table as Text) as List[Any].
native db_table_exists(conn as Int, table as Text) as Bool.
native db_migrate(conn as Int, migrations as List[Any]) as Map[Any, Any].
native db_version(conn as Int) as Int.

type DbResult { changes as Int, last_id as Int }

type DbTxnResult { ok as Bool, error as Text }

type MigrationOutcome { applied as Int, version as Int }

# ---- connections -----------------------------------------------------------

# Open a database. `dsn` forms:
#   "sqlite://path/to/file.db"  "sqlite:path/to/file.db"  "path/to/file.db"
#   ":memory:" (in-memory database)   "file:...?mode=ro" (SQLite URI)
function open(dsn as Text) as Int
  return db_open(dsn).
end

function close(conn as Int) as Void
  db_close(conn).
end

# Name of the compiled-in SQL engine ("sqlite").
function backend() as Text
  return db_backend().
end

# ---- statements ------------------------------------------------------------

# Execute a statement that returns no rows (INSERT/UPDATE/DELETE/DDL).
# `params` is a List[Any] of binding values (Text, Int, Num, Bool, Nil).
# Returns DbResult with affected row count and last insert rowid.
function exec(conn as Int, sql as Text, params as List[Any]) as DbResult
  let r be db_exec(conn, sql, params).
  return DbResult { changes: to_int(to_text(r["changes"])), last_id: to_int(to_text(r["last_id"])) }.
end

# Execute without parameters.
function exec_simple(conn as Int, sql as Text) as DbResult
  return exec(conn, sql, []).
end

# Run a SELECT and return all rows as List[Map[Any, Any]].
function query(conn as Int, sql as Text, params as List[Any]) as List[Any]
  return db_query(conn, sql, params).
end

function query_simple(conn as Int, sql as Text) as List[Any]
  return db_query(conn, sql, []).
end

# Read a single Text column from the first row, or `default` when there
# are no rows. `column` is the column name.
function query_text(conn as Int, sql as Text, params as List[Any], column as Text, default as Text) as Text
  let rows be db_query(conn, sql, params).
  if len(rows) == 0 then
    return default.
  end
  let row as Map[Any, Any] be rows[0].
  return to_text(row[column]).
end

# Read a single Int column from the first row (SQLite ints arrive as Int).
function query_int(conn as Int, sql as Text, params as List[Any], column as Text, default as Int) as Int
  let rows be db_query(conn, sql, params).
  if len(rows) == 0 then
    return default.
  end
  let row as Map[Any, Any] be rows[0].
  let v be row[column].
  if type_of(v) == "Int" then
    return to_int(to_text(v)).
  end
  if type_of(v) == "Num" then
    return to_int(to_text(v)).
  end
  return default.
end

# Number of rows affected by the last INSERT/UPDATE/DELETE on this
# connection? (Not tracked per connection beyond the returned DbResult.)
# Use exec(...).changes instead.

# ---- prepared statements ---------------------------------------------------

# Prepare a statement; returns a statement handle.
function prepare(conn as Int, sql as Text) as Int
  return db_prepare(conn, sql).
end

# Bind a value to the 1-based positional parameter `index`.
function bind(stmt as Int, index as Int, value as Any) as Void
  db_stmt_bind(stmt, index, value).
end

# Bind a value by named parameter (`:name`, `@name` or `$name` without prefix).
function bind_named(stmt as Int, name as Text, value as Any) as Void
  db_stmt_bind_named(stmt, name, value).
end

# Advance to the next row; returns true when a row is available.
function step(stmt as Int) as Bool
  return db_stmt_step(stmt).
end

# The current row as a Map keyed by column name.
function row(stmt as Int) as Map[Any, Any]
  return db_stmt_row(stmt).
end

# Reset a statement so it can be executed again (bindings are cleared).
function reset(stmt as Int) as Void
  db_stmt_reset(stmt).
end

function close_stmt(stmt as Int) as Void
  db_stmt_close(stmt).
end

# Fetch every remaining row of a prepared statement into a List.
function fetch_all(stmt as Int) as List[Any]
  let out be [].
  while db_stmt_step(stmt) do
    Collections.push(out, db_stmt_row(stmt)).
  end
  return out.
end

# Prepare, bind positional `params`, and return all rows. The statement
# is closed before returning.
function query_prepared(conn as Int, sql as Text, params as List[Any]) as List[Any]
  let st be db_prepare(conn, sql).
  let i be 1.
  for p in params do
    db_stmt_bind(st, i, p).
    set i to i + 1.
  end
  let out be fetch_all(st).
  db_stmt_close(st).
  return out.
end

# Prepare, bind, step once; returns affected changes (-1 when not a DML).
function exec_prepared(conn as Int, sql as Text, params as List[Any]) as DbResult
  let st be db_prepare(conn, sql).
  let i be 1.
  for p in params do
    db_stmt_bind(st, i, p).
    set i to i + 1.
  end
  db_stmt_step(st).
  db_stmt_close(st).
  let rr be db_query(conn, "SELECT changes() AS c, last_insert_rowid() AS l", []).
  let c be 0.
  let l be 0.
  if len(rr) > 0 then
    let r0 as Map[Any, Any] be rr[0].
    set c to to_int(to_text(r0["c"])).
    set l to to_int(to_text(r0["l"])).
  end
  return DbResult { changes: c, last_id: l }.
end

# ---- transactions ----------------------------------------------------------

function begin(conn as Int) as Void
  db_begin(conn).
end

function commit(conn as Int) as Void
  db_commit(conn).
end

function rollback(conn as Int) as Void
  db_rollback(conn).
end

# Run `body` inside a transaction. Commits when body returns normally,
# rolls back when it raises, and re-raises the error. `body` is a
# zero-argument function value (a closure).
function transaction(conn as Int, body as Func) as Any
  db_begin(conn).
  attempt
    let r be body().
    db_commit(conn).
    return r.
  rescue e as Error
    db_rollback(conn).
    raise e.
  end
end

# ---- schema introspection --------------------------------------------------

# Table names (excluding SQLite internals) as List[Map{name, sql}] rows.
function tables(conn as Int) as List[Any]
  return db_tables(conn).
end

# Column descriptions from PRAGMA table_info: [{cid, name, type, notnull,
# dflt_value, pk}].
function columns(conn as Int, table as Text) as List[Any]
  return db_columns(conn, table).
end

function table_exists(conn as Int, table as Text) as Bool
  return db_table_exists(conn, table).
end

# ---- version and migrations ------------------------------------------------

# Highest applied migration version (0 when none).
function version(conn as Int) as Int
  return db_version(conn).
end

# Ensure the migration bookkeeping table exists. db_migrate does this
# automatically; call it explicitly only when you need the table before
# any migration runs.
function init_migrations(conn as Int) as Void
  db_exec(conn, "CREATE TABLE IF NOT EXISTS _pooria_migrations " +
                "(version INTEGER PRIMARY KEY, name TEXT NOT NULL, " +
                "applied_ms INTEGER NOT NULL)", []).
end

# Apply pending migrations from `migrations` (a List of Maps with keys
# version: Int, name: Text, sql: Text). Returns MigrationOutcome.
function migrate(conn as Int, migrations as List[Any]) as MigrationOutcome
  let r be db_migrate(conn, migrations).
  return MigrationOutcome { applied: to_int(to_text(r["applied"])), version: to_int(to_text(r["version"])) }.
end

# List applied migrations as rows [{version, name, applied_ms}].
function applied_migrations(conn as Int) as List[Any]
  init_migrations(conn).
  return db_query(conn, "SELECT version, name, applied_ms FROM _pooria_migrations ORDER BY version", []).
end
