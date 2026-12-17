# PooriaDB module tests — run with:  por test tests
# Skips itself when the binary was built with POR_POORIADB=0.
use PooriaDB.
use System.
use Files.

function expect(cond as Bool, msg as Text) as Void
  if not cond then
    raise "assertion failed: " + msg.
  end
end

# Availability probe: with POR_POORIADB=0 the pdb_* natives are not
# registered, so version() raises a catchable fault.
let available be true.
attempt
  PooriaDB.version().
rescue e as Error
  set available to false.
end

if available then
  let dir be System.env_or("TMPDIR", "/tmp").
  let base be dir + "/pooriadb-test-" + to_text(System.pid()).
  let path be base + ".pdb".
  let wal be base + ".pdb-wal".
  let journal be base + ".pdb-journal".

  # best-effort cleanup of leftovers from an interrupted run
  attempt
    Files.remove(path).
  rescue e as Error
  end
  attempt
    Files.remove(wal).
  rescue e as Error
  end
  attempt
    Files.remove(journal).
  rescue e as Error
  end

  # ---- open / schema ------------------------------------------------------
  let db be PooriaDB.open(path).
  expect(PooriaDB.version() != "", "engine version reported").
  PooriaDB.execute(db, "CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT, score NUM, active BOOL, note NIL)", []).
  PooriaDB.execute(db, "CREATE TABLE audit (id INTEGER PRIMARY KEY, msg TEXT)", []).

  # ---- insert with ? parameters + read back --------------------------------
  let user_insert be "INSERT INTO users (id, name, score, active, note)" +
    " VALUES (?, ?, ?, ?, ?)".
  let payload be "O'Brien'; DROP TABLE users; --".
  let ins be PooriaDB.execute(db, user_insert, [1, payload, 9.5, true, nil]).
  expect(ins["ok"] == true, "execute reports ok").
  let rows be PooriaDB.query(db, "SELECT id, name, score, active, note FROM users WHERE id = ?", [1]).
  expect(len(rows) == 1, "one row returned").
  let row as Map[Any, Any] be rows[0].
  expect(to_text(row["id"]) == "1", "int round-trip").
  expect(to_text(row["name"]) == payload, "text round-trip (quoting is data)").
  expect(to_text(row["score"]) == "9.5", "num round-trip").
  expect(to_text(row["active"]) == "true", "bool round-trip").
  expect(to_text(row["note"]) == "nil", "nil round-trip").
  expect(len(PooriaDB.query(db, "SELECT id FROM users", [])) == 1, "injection did not drop the table").

  # a second row, ordered read
  PooriaDB.execute(db, user_insert, [2, "bolt", 1.0, false, nil]).
  let ordered be PooriaDB.query(db, "SELECT id FROM users ORDER BY id", []).
  expect(len(ordered) == 2, "two rows after second insert").

  # UPDATE through execute
  PooriaDB.execute(db, "UPDATE users SET score = ? WHERE id = ?", [7.25, 1]).
  let upd as Map[Any, Any] be PooriaDB.query(db, "SELECT score FROM users WHERE id = ?", [1])[0].
  expect(to_text(upd["score"]) == "7.25", "update applied").

  # ---- parameter and SQL errors --------------------------------------------
  let kind be "".
  attempt
    PooriaDB.query(db, "SELECT id FROM users", [99]).
  rescue e as Error
    set kind to e.kind.
  end
  expect(kind == "db", "extra parameter raises db").

  set kind to "".
  attempt
    PooriaDB.query(db, "SELECT id FROM users WHERE id = ?", []).
  rescue e as Error
    set kind to e.kind.
  end
  expect(kind == "db", "missing parameter raises db").

  set kind to "".
  attempt
    PooriaDB.query(db, "SELECT id FROM users WHERE id = ?", [[1, 2]]).
  rescue e as Error
    set kind to e.kind.
  end
  expect(kind == "fault", "unsupported parameter type raises fault").

  set kind to "".
  attempt
    PooriaDB.execute(db, "INSRT INTO users (id) VALUES (9)", []).
  rescue e as Error
    set kind to e.kind.
  end
  expect(kind == "db", "bad SQL raises db").

  set kind to "".
  attempt
    PooriaDB.query(db, "SELECT * FROM nope", []).
  rescue e as Error
    set kind to e.kind.
  end
  expect(kind == "db", "unknown table raises db").

  # ---- multi-statement execute --------------------------------------------
  PooriaDB.execute(db, "INSERT INTO audit (id, msg) VALUES (1, 'a'); INSERT INTO audit (id, msg) VALUES (2, 'b')", []).
  expect(len(PooriaDB.query(db, "SELECT id FROM audit", [])) == 2, "multi-statement execute").

  # ---- transactions ---------------------------------------------------------
  PooriaDB.begin(db).
  PooriaDB.execute(db, "INSERT INTO audit (id, msg) VALUES (3, 'rolled back')", []).
  PooriaDB.rollback(db).
  expect(len(PooriaDB.query(db, "SELECT id FROM audit WHERE id = 3", [])) == 0, "rollback discards rows").

  PooriaDB.begin(db).
  PooriaDB.execute(db, "INSERT INTO audit (id, msg) VALUES (3, 'committed')", []).
  PooriaDB.commit(db).
  expect(len(PooriaDB.query(db, "SELECT id FROM audit WHERE id = 3", [])) == 1, "commit keeps rows").

  # a failed statement aborts the open transaction (fresh key, then dup)
  PooriaDB.begin(db).
  PooriaDB.execute(db, "INSERT INTO audit (id, msg) VALUES (4, 'in tx')", []).
  set kind to "".
  attempt
    PooriaDB.execute(db, "INSERT INTO audit (id, msg) VALUES (4, 'dup')", []).
  rescue e as Error
    set kind to e.kind.
  end
  expect(kind == "db", "primary-key violation raises db").
  let aborted be len(PooriaDB.query(db, "SELECT id FROM audit WHERE id = 4", [])).
  expect(aborted == 0, "failed statement aborted the transaction").
  expect(len(PooriaDB.query(db, "SELECT id FROM audit WHERE id = 3", [])) == 1, "committed rows survive the abort").

  # ---- larger result set (GC rooting of many rows) ---------------------------
  let i be 100.
  while i < 150 do
    PooriaDB.execute(db, user_insert, [i, "u" + to_text(i), 0.5, false, nil]).
    set i to i + 1.
  end
  let many be PooriaDB.query(db, "SELECT id, name FROM users ORDER BY id", []).
  expect(len(many) == 52, "bulk rows returned").
  let spot as Map[Any, Any] be many[49].
  expect(to_text(spot["name"]) == "u147", "row 50 spot-check").

  # ---- one connection per file (exclusive lock) ------------------------------
  set kind to "".
  attempt
    let other be PooriaDB.open(path).
    PooriaDB.close(other).
  rescue e as Error
    set kind to e.kind.
  end
  expect(kind == "db", "second open of a held file raises db (BUSY)").

  # ---- close, reopen, persistence --------------------------------------------
  PooriaDB.close(db).
  let db2 be PooriaDB.open(path).
  expect(len(PooriaDB.query(db2, "SELECT id FROM audit", [])) == 3, "data persists across reopen").
  expect(len(PooriaDB.query(db2, "SELECT id FROM users", [])) == 52, "bulk data persists across reopen").

  # regression: after a catalog reload (reopen) an INTEGER PRIMARY KEY
  # must still reject duplicates (local fix in vendor/pooriadb/schema.c)
  set kind to "".
  attempt
    PooriaDB.execute(db2, "INSERT INTO audit (id, msg) VALUES (1, 'dup after reopen')", []).
  rescue e as Error
    set kind to e.kind.
  end
  expect(kind == "db", "primary key enforced after reopen").
  expect(len(PooriaDB.query(db2, "SELECT id FROM audit", [])) == 3, "duplicate did not land after reopen").

  # ---- stale handles ----------------------------------------------------------
  set kind to "".
  attempt
    PooriaDB.query(db, "SELECT id FROM users", []).
  rescue e as Error
    set kind to e.kind.
  end
  expect(kind == "fault", "query on closed handle raises fault").

  set kind to "".
  attempt
    PooriaDB.close(db).
  rescue e as Error
    set kind to e.kind.
  end
  expect(kind == "fault", "double close raises fault").

  PooriaDB.close(db2).

  # ---- cleanup -----------------------------------------------------------------
  attempt
    Files.remove(path).
  rescue e as Error
  end
  attempt
    Files.remove(wal).
  rescue e as Error
  end
  attempt
    Files.remove(journal).
  rescue e as Error
  end
  expect(not Files.exists(path), "temp database removed").

  print("pooriadb_test: all assertions passed").
else
  print("pooriadb_test: SKIPPED (this build has no PooriaDB extension)").
end
