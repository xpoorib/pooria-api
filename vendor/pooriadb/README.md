# vendored PooriaDB engine

Snapshot of the **PooriaDB** standalone database engine from
<https://github.com/xpoorib/pooria-db>, engine directory only
(`src/database/*`).

| | |
|---|---|
| upstream | `xpoorib/pooria-db` |
| pinned commit | `d0640e66e06a90c3f00e75f7cc6b3b77adc702b7` (main, 2026-12) |
| upstream version | `PDB_VERSION_STRING "0.1.0"`, format version 1 |
| contents | the embedded C engine: B+tree, page/WAL storage, SQL lexer/parser/executor, transactions, recovery (`pdb.h` is the public API) |
| not included | the `pdb` CLI (`src/cli.c`), tests, bench — build those from the upstream checkout |
| build | compiled by the ecosystem `Makefile` into `build/libpooriadb.a` (POSIX: `flock`/`pread`/pthreads); linked into `por` when `POR_POORIADB=1` (default on POSIX, off on Windows) |
| license | see the upstream repository |

The engine has **no SQLite dependency**: storage, WAL and SQL execution
are PooriaDB's own. `tests/pooriadb.sh` fails the build if any `sqlite`
reference appears in these files.

## Local fix on top of the pinned snapshot

`schema.c` carries one local change (clearly marked in the source) that
is **not yet in upstream `d0640e6`**: `pdb_catalog_deserialize` now
recomputes `pk_count`/`pk_alias` after loading a table, exactly as
CREATE TABLE does. Upstream never restored those derived fields, so after
*any* catalog reload — opening an existing file, `ROLLBACK`, or a
statement-abort — an `INTEGER PRIMARY KEY` stopped being a rowid alias
and **duplicate primary keys were accepted silently** (reproduced in
pure C against the unmodified engine). Report/push this to
xpoorib/pooria-db and drop this note when the pin includes the fix.

## Refreshing the snapshot

```sh
git clone https://github.com/xpoorib/pooria-db /tmp/pooria-db
# pick the commit, then:
rm -f vendor/pooriadb/*.{c,h}
cp /tmp/pooria-db/src/database/*.{c,h} vendor/pooriadb/
# update the pinned commit in this file, then rebuild and run:
make clean && make -j2 && make test
```

The addon that exposes this engine to POORIA lives in this repository
(`ext/pooriadb_ext.c`, `lib/PooriaDB.pooria`); see `docs/POORIADB.md`.
