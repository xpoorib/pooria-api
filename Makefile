# POORIA build
CC      ?= gcc
PYTHON  ?= python3
# Windows (MinGW/MSYS2) links produce .exe; bash will not execute
# "./tests/unit" when the file on disk is "tests/unit.exe".
# Windows detection: the OS env var, or MSYS2/MinGW uname (…_NT-…).
# Windows threads default to a 1 MB stack; the documented nesting guards
# (spec section 9: 12000/16000/10000) are tuned against the 8 MB default
# on POSIX. Reserve 32 MB on Windows so the same thresholds produce the
# documented diagnostic instead of exhausting the C stack first (the
# UCRT toolchain's frames run larger than the Linux build's).
EXEEXT  :=
IS_WINDOWS := $(filter Windows_NT,$(OS))
ifneq (,$(IS_WINDOWS)$(findstring _NT,$(shell uname -s 2>/dev/null)))
EXEEXT  := .exe
# 32 MB stack for the documented recursion thresholds; ws2_32 provides the
# Winsock symbols (socket/send/recv/WSAStartup/closesocket) that web/net
# extensions need — on POSIX these live in libc.
LDFLAGS += -Wl,--stack,33554432 -lws2_32 -lbcrypt
endif
CFLAGS  ?= -std=c11 -Wall -Wextra -O2 -g
CFLAGS  += -Isrc -Iext
LDFLAGS ?= -lm

CORE_SRC = src/common.c src/source.c src/lexer.c src/type.c src/parser.c \
           src/sema.c src/codegen.c src/lower.c src/bc.c \
           src/format.c src/verify.c src/value.c src/gc.c src/vm.c \
           src/natives.c src/stdlib_gen.c src/compile.c src/disasm.c \
           src/cmd_test.c src/fmt.c src/semquery.c

CLI_SRC  = src/cli.c src/repl.c src/sdk.c

# package manager (linked into `por` and the package test binary)
PKG_SRC  = src/fs.c src/sha256.c src/json.c src/semver.c src/manifest.c \
           src/lockfile.c src/zip.c src/http.c src/registry.c \
           src/resolver.c src/pkgman.c src/publish.c src/cmd_pkg.c

HDRS     = $(wildcard src/*.h) $(wildcard ext/*.h) $(wildcard vendor/pooriadb/*.h)

# ---- vendored backends (opt-in per subsystem so a minimal build works) ----
# SQLITE: embedded SQLite 3.55.0 amalgamation (vendor/sqlite).
# MBEDTLS: Mbed TLS 3.6.2 sources built as a static archive with the
#          ecosystem configuration in ext/mbedtls_cfg.
# EXT_SRC is the native extension set; each subsystem appends its source.
POR_SQLITE ?= 1
POR_TLS    ?= 1

SQLITE_OBJ = vendor/sqlite/sqlite3.o
MBEDTLS_DIR = vendor/mbedtls
MBEDTLS_CFG = -DMBEDTLS_CONFIG_FILE='"mbedtls_config.h"' -Iext/mbedtls_cfg -I$(MBEDTLS_DIR)/include -I$(MBEDTLS_DIR)/library
MBEDTLS_SRCS = $(wildcard $(MBEDTLS_DIR)/library/*.c)
MBEDTLS_OBJS = $(patsubst $(MBEDTLS_DIR)/library/%.c,build/mbedtls/%.o,$(MBEDTLS_SRCS))
MBEDTLS_LIB  = build/libmbedtls.a

# POORIA ecosystem: native extensions (ext/*.c) and vendored backends.
EXT_SRC  = ext/runtime.c ext/fs_ext.c ext/async_ext.c ext/crypto_ext.c \
           ext/db_ext.c ext/db_sqlite.c ext/net_ext.c ext/web_ext.c \
           ext/web_server.c ext/ui_ext.c ext/sys_ext.c ext/sem_ext.c
BACKEND_OBJS =
BACKEND_LIBS = -lpthread
EXT_DEFS = -DPOR_EXT_TLS -DPOR_EXT_SQLITE -DPOR_EXT_FS

ifeq ($(POR_TLS),1)
BACKEND_OBJS += $(MBEDTLS_LIB)
else
EXT_DEFS := $(filter-out -DPOR_EXT_TLS,$(EXT_DEFS))
endif

ifeq ($(POR_SQLITE),1)
BACKEND_OBJS += $(SQLITE_OBJ)
else
EXT_DEFS := $(filter-out -DPOR_EXT_SQLITE,$(EXT_DEFS))
endif

# POORIADB: the standalone PooriaDB engine (vendor/pooriadb, pinned
# snapshot of xpoorib/pooria-db) linked as a static library and exposed
# through ext/pooriadb_ext.c + lib/PooriaDB.pooria. The engine is POSIX-only
# (flock/pread/pthreads), so it defaults off on Windows; `make
# POR_POORIADB=1` opts in where the toolchain supports it. Storage is
# PooriaDB's own -- no SQLite involved (docs/POORIADB.md).
ifneq (,$(IS_WINDOWS)$(findstring _NT,$(shell uname -s 2>/dev/null)))
POR_POORIADB ?= 0
else
POR_POORIADB ?= 1
endif
POORIADB_DIR = vendor/pooriadb
# server.c/client.c implement the standalone `pdb serve` protocol and are
# unused by the addon; server.c also needs pthread_mutex_timedlock, which
# macOS does not provide — keep them in the snapshot, out of the build.
POORIADB_SRCS = $(filter-out $(POORIADB_DIR)/server.c $(POORIADB_DIR)/client.c,$(wildcard $(POORIADB_DIR)/*.c))
POORIADB_OBJS = $(patsubst $(POORIADB_DIR)/%.c,build/pooriadb/%.o,$(POORIADB_SRCS))
POORIADB_LIB  = build/libpooriadb.a

# The addon itself always compiles: with the engine it registers the real
# natives, without it (POR_POORIADB=0 / Windows) it registers raising
# stubs so `use PooriaDB.` loads and every call fails with a clear,
# catchable fault (the test suite skips itself on such builds).
EXT_SRC += ext/pooriadb_ext.c
ifeq ($(POR_POORIADB),1)
BACKEND_OBJS += $(POORIADB_LIB)
EXT_DEFS += -DPOR_EXT_POORIADB
endif

CFLAGS  += $(EXT_DEFS)
CFLAGS  += -I$(MBEDTLS_DIR)/include -Iext/mbedtls_cfg

all: por

build/mbedtls/%.o: $(MBEDTLS_DIR)/library/%.c $(MBEDTLS_DIR)/include/mbedtls/mbedtls_config.h ext/mbedtls_cfg/mbedtls_config.h
	@mkdir -p build/mbedtls
	$(CC) $(CFLAGS) $(MBEDTLS_CFG) -c $< -o $@

$(MBEDTLS_LIB): $(MBEDTLS_OBJS)
	@mkdir -p build
	ar rcs $@ $(MBEDTLS_OBJS)

$(SQLITE_OBJ): vendor/sqlite/sqlite3.c vendor/sqlite/sqlite3.h
	$(CC) $(CFLAGS) -w -c $< -o $@

# PooriaDB engine: upstream builds it with -std=gnu11 (POSIX symbols such
# as pread/flock are hidden under strict -std=c11) and without
# -Wextra-unused-parameter, so keep those flags here while inheriting
# everything else from $(CFLAGS) (incl. ASan/UBSan in test-asan).
build/pooriadb/%.o: $(POORIADB_DIR)/%.c
	@mkdir -p build/pooriadb
	$(CC) $(filter-out -std=c11,$(CFLAGS)) -std=gnu11 -Wno-unused-parameter -c $< -o $@

$(POORIADB_LIB): $(POORIADB_OBJS)
	@mkdir -p build
	ar rcs $@ $(POORIADB_OBJS)

# embedded standard-library sources (generated from current and legacy lib sources)
src/stdlib_gen.c: $(wildcard lib/*.pooria lib/*.por) tools/embed.py
	$(PYTHON) tools/embed.py lib src/stdlib_gen.c

src/stdlib_gen.h: src/stdlib_gen.c
	@touch src/stdlib_gen.h

por: $(CORE_SRC) $(CLI_SRC) $(PKG_SRC) $(EXT_SRC) $(BACKEND_OBJS) $(HDRS) src/stdlib_gen.c Makefile
	$(CC) $(CFLAGS) -o $@ $(CORE_SRC) $(CLI_SRC) $(PKG_SRC) $(EXT_SRC) $(BACKEND_OBJS) $(BACKEND_LIBS) $(LDFLAGS)

tests/unit: $(CORE_SRC) $(PKG_SRC) $(EXT_SRC) $(BACKEND_OBJS) tests/unit.c $(HDRS) src/stdlib_gen.c
	$(CC) $(CFLAGS) -o $@ $(CORE_SRC) $(PKG_SRC) $(EXT_SRC) $(BACKEND_OBJS) $(BACKEND_LIBS) tests/unit.c $(LDFLAGS)

tests/pkg: $(CORE_SRC) $(PKG_SRC) $(EXT_SRC) $(BACKEND_OBJS) tests/pkg.c $(HDRS) src/stdlib_gen.c
	$(CC) $(CFLAGS) -o $@ $(CORE_SRC) $(PKG_SRC) $(EXT_SRC) $(BACKEND_OBJS) $(BACKEND_LIBS) tests/pkg.c $(LDFLAGS)

# ---- fuzzing (POSIX only: the driver uses alarm/setrlimit/opendir) ------
fuzz/pfuzz: fuzz/targets.c fuzz/driver.c fuzz/targets.h $(HDRS) src/stdlib_gen.c
	$(CC) $(CFLAGS) -o $@ fuzz/targets.c fuzz/driver.c $(CORE_SRC) $(PKG_SRC) $(EXT_SRC) $(BACKEND_OBJS) $(BACKEND_LIBS) $(LDFLAGS)

fuzz/pfuzz-asan: fuzz/targets.c fuzz/driver.c fuzz/targets.h $(HDRS) src/stdlib_gen.c
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
	      -o $@ fuzz/targets.c fuzz/driver.c $(CORE_SRC) $(PKG_SRC) $(EXT_SRC) $(BACKEND_OBJS) $(BACKEND_LIBS) $(LDFLAGS)

fuzz-smoke: fuzz/pfuzz
	bash fuzz/smoke.sh

fuzz-smoke-asan: fuzz/pfuzz-asan
	FUZZ_BIN=./fuzz/pfuzz-asan bash fuzz/smoke.sh

ifneq (,$(IS_WINDOWS)$(findstring _NT,$(shell uname -s 2>/dev/null)))
TEST_EXTRA =
else
TEST_EXTRA = fuzz-smoke
endif

test: por tests/unit tests/pkg $(TEST_EXTRA)
	./tests/unit$(EXEEXT)
	./tests/pkg$(EXEEXT)
	bash tests/integration.sh
	bash tests/package.sh
	bash tests/examples.sh
	bash tests/stdlib.sh
	bash tests/api.sh

# Reproducible micro-benchmarks (see bench/README.md; measure before
# optimizing, never quote these as cross-language claims)
.PHONY: bench
bench: por
	bash bench/run.sh

# Full suite under AddressSanitizer + UndefinedBehaviorSanitizer
# (leak detection is on: any leak fails the run).
ASAN_CFLAGS = -std=c11 -Wall -Wextra -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Isrc -Iext $(EXT_DEFS) -Ivendor/mbedtls/include -Iext/mbedtls_cfg
ASAN_LDFLAGS = $(BACKEND_LIBS) -lm -fsanitize=address,undefined
test-asan:
	$(MAKE) clean
	$(MAKE) CFLAGS="$(ASAN_CFLAGS)" LDFLAGS="$(ASAN_LDFLAGS)" por tests/unit tests/pkg fuzz/pfuzz-asan
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=print_stacktrace=1 ./tests/unit$(EXEEXT)
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=print_stacktrace=1 ./tests/pkg$(EXEEXT)
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=print_stacktrace=1 bash tests/integration.sh
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=print_stacktrace=1 bash tests/package.sh
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=print_stacktrace=1 bash tests/examples.sh
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=print_stacktrace=1 bash tests/stdlib.sh
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=print_stacktrace=1 bash tests/api.sh
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=print_stacktrace=1 FUZZ_BIN=./fuzz/pfuzz-asan bash fuzz/smoke.sh
	$(MAKE) distclean
	$(MAKE)

clean:
	rm -f por tests/unit tests/pkg src/stdlib_gen.c

.PHONY: all test test-asan fuzz-smoke fuzz-smoke-asan clean

# Build directory cleanup (objects for vendored backends)
distclean: clean
	rm -rf build
	rm -f vendor/sqlite/sqlite3.o
