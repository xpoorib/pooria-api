#!/usr/bin/env bash
# PooriaDB integration guards — run from the repo root after `make`
# (CI: build-and-test job). Verifies the three promises of the
# integration: the vendored engine is SQLite-independent, the PooriaDB
# module ships in this build, and its dedicated suite passes.
set -u
cd "$(dirname "$0")/.."

fail=0

# 1) SQLite independence: the engine must not reference SQLite at all.
if grep -rni "sqlite" vendor/pooriadb --include='*.c' --include='*.h' >/dev/null 2>&1; then
  echo "FAIL: vendored PooriaDB engine references sqlite:"
  grep -rni "sqlite" vendor/pooriadb --include='*.c' --include='*.h' || true
  fail=1
else
  echo "ok: vendored PooriaDB engine has no sqlite references"
fi

# 2) this build includes the extension (module embedded + natives registered)
if ./por doctor 2>/dev/null | grep -q "\[ok\] database (pooriadb)"; then
  echo "ok: por doctor reports the pooriadb backend"
else
  echo "FAIL: por doctor does not report the pooriadb backend"
  fail=1
fi

# 3) the dedicated module suite passes (create/insert/read, rollback,
#    reopen + primary-key regression, stale handles, GC stress comes
#    from tests/stdlib.sh's POR_GC_STRESS=1 pass)
if out=$(./por test tests/pooriadb_test.pooria 2>&1); then
  echo "ok: tests/pooriadb_test.pooria passed"
  echo "$out" | tail -1
else
  echo "FAIL: tests/pooriadb_test.pooria failed:"
  echo "$out"
  fail=1
fi

if [ "$fail" = 0 ]; then
  echo "pooriadb: all guards passed"
else
  echo "pooriadb: guards FAILED"
fi
exit "$fail"
