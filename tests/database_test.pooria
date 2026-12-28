# Database module tests — run with:  por test tests
use Database.

function expect(cond as Bool, msg as Text) as Void
  if not cond then
    raise "assertion failed: " + msg.
  end
end

let c be Database.open(":memory:").
expect(Database.backend() == "sqlite", "backend is sqlite").

Database.exec_simple(c, "CREATE TABLE items(id INTEGER PRIMARY KEY, name TEXT NOT NULL, qty INTEGER DEFAULT 0)").
let r1 be Database.exec(c, "INSERT INTO items(name, qty) VALUES (?, ?)", ["bolt", 10]).
let r2 be Database.exec(c, "INSERT INTO items(name, qty) VALUES (?, ?)", ["nut", 25]).
expect(r1.last_id == 1 and r2.last_id == 2, "last_id sequence").
expect(r1.changes == 1, "changes count").

let all be Database.query_simple(c, "SELECT name FROM items ORDER BY name").
expect(len(all) == 2, "two rows").
let first as Map[Any, Any] be all[0].
expect(to_text(first["name"]) == "bolt", "order by name").

expect(Database.query_int(c, "SELECT COUNT(*) AS n FROM items", [], "n", 0) == 2, "count int").
expect(Database.query_text(c, "SELECT name FROM items WHERE id = ?", [2], "name", "none") == "nut", "query text").
let missing be Database.query_text(c, "SELECT name FROM items WHERE id = ?", [99], "name", "none").
expect(missing == "none", "query text default").

let u be Database.exec(c, "UPDATE items SET qty = qty + ? WHERE name = ?", [5, "bolt"]).
expect(u.changes == 1, "update changes").
expect(Database.query_int(c, "SELECT qty FROM items WHERE name = ?", ["bolt"], "qty", 0) == 15, "update applied").

# prepared statements
let st be Database.prepare(c, "SELECT name, qty FROM items WHERE qty > ? ORDER BY qty DESC").
Database.bind(st, 1, 20).
let rows be Database.fetch_all(st).
expect(len(rows) == 1, "prepared fetch one").
Database.close_stmt(st).

# parameterised SQL injection safety: a value with quotes is data, not SQL
Database.exec(c, "INSERT INTO items(name, qty) VALUES (?, ?)", ["x'); DROP TABLE items; --", 1]).
expect(Database.query_int(c, "SELECT COUNT(*) AS n FROM items", [], "n", 0) == 3, "quoted value stored as data").
expect(Database.table_exists(c, "items"), "table still exists").

# transactions: commit
Database.transaction(c, function() as Any
  Database.exec(c, "INSERT INTO items(name, qty) VALUES (?, ?)", ["washer", 4]).
  return 0.
end).
expect(Database.query_int(c, "SELECT COUNT(*) AS n FROM items", [], "n", 0) == 4, "transaction committed").

# transactions: rollback on raise
attempt
  Database.transaction(c, function() as Any
    Database.exec(c, "INSERT INTO items(name, qty) VALUES (?, ?)", ["ghost", 1]).
    raise "boom".
    return 0.
  end).
rescue e as Error
  print("rollback caught: " + e.message).
end
expect(Database.query_int(c, "SELECT COUNT(*) AS n FROM items", [], "n", 0) == 4, "transaction rolled back").
expect(not Database.table_exists(c, "ghost"), "ghost table absent").

# constraint errors are catchable
let caught be false.
attempt
  Database.exec(c, "INSERT INTO items(id, name) VALUES (?, ?)", [1, "duplicate"]).
rescue e as Error
  set caught to true.
end
expect(caught, "primary key violation raised").

# migrations
let migs be [{"version": 1, "name": "t1", "sql": "CREATE TABLE t1(a INTEGER)"},
             {"version": 2, "name": "t2", "sql": "CREATE TABLE t2(b TEXT)"}].
let m1 be Database.migrate(c, migs).
expect(m1.applied == 2 and m1.version == 2, "two migrations applied").
let m2 be Database.migrate(c, migs).
expect(m2.applied == 0, "migrations idempotent").
expect(len(Database.applied_migrations(c)) == 2, "applied list").
expect(Database.version(c) == 2, "version").

# duplicate version in one batch raises
let dup be false.
attempt
  let dup_migs be [{"version": 3, "name": "a", "sql": "CREATE TABLE d1(x)"},
                   {"version": 3, "name": "b", "sql": "CREATE TABLE d2(x)"}].
  Database.migrate(c, dup_migs).
rescue e as Error
  set dup to true.
end
expect(dup, "duplicate migration version rejected").

let cols be Database.columns(c, "items").
expect(len(cols) >= 3, "columns introspection").
Database.close(c).
print("database_test: all assertions passed").
