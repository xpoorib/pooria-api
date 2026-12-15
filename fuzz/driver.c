/* Deterministic mutational fuzz driver (standalone, gcc-friendly).
 *
 *   ./fuzz/pfuzz <target> [--seed S] [--iters N] [--corpus DIR] [--max-len L]
 *
 * The same seed always replays the same input sequence, so a crash is
 * reproducible with the identical command.  Before each input the driver
 * writes it to fuzz/.current; smoke.sh copies that file into
 * fuzz/crashes/ when an iteration dies.  Inputs are bounded (alarm +
 * FUZZ_MAX_INPUT); memory is bounded by setrlimit where no sanitizer
 * needs the address space.
 *
 * The "pbc" target rewrites the payload CRC after each mutation so
 * mutations reach the deserializer/verifier instead of being rejected
 * at the checksum gate (that gate has its own dedicated checks).
 */
#include "targets.h"
#include "common.h"

#include <dirent.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#define MAX_CORPUS 64
#define MAX_SEEDSZ 8192

typedef struct {
  uint8_t *data;
  size_t len;
} Input;

static Input corpus[MAX_CORPUS];
static int n_corpus = 0;

static uint64_t rng_state;
static uint64_t rng_next(void) {
  /* xorshift64* */
  uint64_t x = rng_state;
  x ^= x >> 12;
  x ^= x << 25;
  x ^= x >> 27;
  rng_state = x;
  return x * 0x2545F4914F6CDD1DULL;
}
static uint32_t rng_below(uint32_t n) {
  return n ? (uint32_t)(rng_next() % n) : 0;
}

static void load_corpus(const char *dir) {
  DIR *d = opendir(dir);
  if (!d) return;
  struct dirent *e;
  while ((e = readdir(d)) != NULL && n_corpus < MAX_CORPUS) {
    if (e->d_name[0] == '.') continue;
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
    FILE *f = fopen(path, "rb");
    if (!f) continue;
    uint8_t *buf = malloc(MAX_SEEDSZ + 1);
    if (!buf) { fclose(f); continue; }
    size_t len = fread(buf, 1, MAX_SEEDSZ, f);
    fclose(f);
    corpus[n_corpus].data = buf;
    corpus[n_corpus].len = len;
    n_corpus++;
  }
  closedir(d);
}

static void save_current(const uint8_t *d, size_t n) {
  FILE *f = fopen("fuzz/.current", "wb");
  if (!f) return;
  fwrite(d, 1, n, f);
  fclose(f);
}

/* one mutation of a copy of a corpus entry (or fresh random bytes) */
static size_t mutate(uint8_t *out, size_t max) {
  size_t len = 0;
  int fresh = (rng_below(10) == 0) || n_corpus == 0;
  if (fresh) {
    len = 1 + rng_below((uint32_t)(max - 1));
    for (size_t i = 0; i < len; i++) out[i] = (uint8_t)rng_next();
  } else {
    const Input *src = &corpus[rng_below((uint32_t)n_corpus)];
    len = src->len;
    if (len > max) len = max;
    memcpy(out, src->data, len);
    /* splice in another corpus entry */
    if (rng_below(4) == 0 && n_corpus > 1) {
      const Input *o = &corpus[rng_below((uint32_t)n_corpus)];
      size_t at = rng_below((uint32_t)(len ? len : 1));
      size_t take = o->len;
      if (at + take > max) take = max - at;
      memcpy(out + at, o->data, take);
      if (at + take > len) len = at + take;
    }
  }
  /* apply 1..8 point mutations */
  int nmut = 1 + (int)rng_below(8);
  for (int i = 0; i < nmut && len > 0; i++) {
    switch (rng_below(5)) {
      case 0: out[rng_below((uint32_t)len)] ^= (uint8_t)(1u << rng_below(8)); break;
      case 1: out[rng_below((uint32_t)len)] = (uint8_t)rng_next(); break;
      case 2: if (len > 1) len = 1 + rng_below((uint32_t)(len - 1)); break;
      case 3: { /* insert a byte */
        if (len < max) {
          size_t at = rng_below((uint32_t)len + 1);
          memmove(out + at + 1, out + at, len - at);
          out[at] = (uint8_t)rng_next();
          len++;
        }
        break;
      }
      default: { /* duplicate a chunk */
        if (len < max) {
          size_t at = rng_below((uint32_t)len);
          size_t take = len - at;
          if (take > 32) take = 32;
          if (len + take > max) take = max - len;
          memmove(out + at + take, out + at, len - at);
          len += take;
        }
        break;
      }
    }
  }
  if (len == 0) { out[0] = 0; len = 1; }
  return len;
}

/* pbc: rewrite header CRC so mutations reach the parser/verifier */
static void maybe_patch_crc(const char *target, uint8_t *d, size_t n) {
  if (strcmp(target, "pbc") != 0 || n < 16) return;
  uint32_t crc = por_crc32(d + 16, n - 16);
  d[12] = (uint8_t)(crc & 0xFF);
  d[13] = (uint8_t)((crc >> 8) & 0xFF);
  d[14] = (uint8_t)((crc >> 16) & 0xFF);
  d[15] = (uint8_t)((crc >> 24) & 0xFF);
}

int main(int argc, char **argv) {
  const char *target = NULL, *corpus_dir = NULL;
  uint64_t seed = 20261213;
  long iters = 3000;
  size_t max_len = 512;

  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) seed = strtoull(argv[++i], NULL, 0);
    else if (strcmp(argv[i], "--iters") == 0 && i + 1 < argc) iters = strtol(argv[++i], NULL, 0);
    else if (strcmp(argv[i], "--corpus") == 0 && i + 1 < argc) corpus_dir = argv[++i];
    else if (strcmp(argv[i], "--max-len") == 0 && i + 1 < argc) max_len = (size_t)strtol(argv[++i], NULL, 0);
    else if (argv[i][0] != '-') target = argv[i];
  }
  if (!target) {
    fprintf(stderr, "usage: pfuzz <lexer|parser|sema|pbc|json|zip|manifest> "
                    "[--seed S] [--iters N] [--corpus DIR] [--max-len L]\n");
    return 2;
  }
  if (max_len > FUZZ_MAX_INPUT) max_len = FUZZ_MAX_INPUT;
  if (max_len < 16) max_len = 16;

  rng_state = seed ? seed : 0x9E3779B97F4A7C15ULL;
  if (corpus_dir) load_corpus(corpus_dir);

#ifndef __SANITIZE_ADDRESS__
  /* bounded memory; skipped under ASan, which reserves a large shadow
   * mapping that RLIMIT_AS would reject */
  struct rlimit rl;
  rl.rlim_cur = rl.rlim_max = 512UL * 1024 * 1024;
  setrlimit(RLIMIT_AS, &rl);
#endif
  uint8_t *buf = malloc(max_len + 1);
  if (!buf) return 70;

  for (long i = 0; i < iters; i++) {
    size_t len = mutate(buf, max_len);
    maybe_patch_crc(target, buf, len);
    save_current(buf, len);
    if (i % 500 == 0)
      fprintf(stderr, "pfuzz: target=%s seed=%llu iter=%ld corpus=%d\n",
              target, (unsigned long long)seed, i, n_corpus);
    /* per-input wall-clock bound (re-armed every iteration): a hang is a
     * finding, not a stall */
    alarm(2);
    fuzz_execute(target, buf, len);
    alarm(0);
  }
  fprintf(stderr, "pfuzz: target=%s seed=%llu done (%ld iters, %d seeds)\n",
          target, (unsigned long long)seed, iters, n_corpus);
  free(buf);
  for (int i = 0; i < n_corpus; i++) free(corpus[i].data);
  return 0;
}
