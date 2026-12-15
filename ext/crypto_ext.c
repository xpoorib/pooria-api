/* POORIA Security native extension — cryptography backed by Mbed TLS 3.6.2
 * (vendored, see vendor/mbedtls, configured by ext/mbedtls_cfg).
 *
 * No cryptographic algorithms are implemented here: every primitive is a
 * call into Mbed TLS's audited implementations:
 *   - SHA-256 / SHA-512 / SHA-1 digests (FIPS 180-4)
 *   - HMAC-SHA256 / HMAC-SHA512 (RFC 2104)
 *   - PBKDF2-HMAC-SHA256 password hashing (RFC 8018, PKCS#5 v2.1)
 *   - AES-256-GCM authenticated encryption (NIST SP 800-38D)
 *   - ChaCha20-Poly1305 AEAD (RFC 8439)
 *   - CT_RNG random bytes (Mbed TLS CTR_DRBG + entropy)
 *   - RSA-PSS / ECDSA signature verification and generation (PKCS#1 v2.1, FIPS 186-4)
 *
 * Binary data crossing the POORIA boundary is always hex or base64 Text,
 * so POORIA Text stays valid UTF-8 for user code; the text codecs are
 * exact (decode rejects invalid characters and wrong lengths).
 *
 * Every failure raises a catchable POORIA Error of kind "crypto"
 * (argument/format problems) or "fault" (wrong argument types).
 */
#include "pooria.h"
#include "../src/common.h"

#include <stdlib.h>
#include <string.h>

#include "mbedtls/build_info.h"
#include "mbedtls/md.h"
#include "mbedtls/pkcs5.h"
#include "mbedtls/gcm.h"
#include "mbedtls/chachapoly.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/base64.h"
#include "mbedtls/pk.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/sha256.h"
#include "mbedtls/constant_time.h"

/* ---- codecs ------------------------------------------------------------- */

static const char HEXDIG[] = "0123456789abcdef";

static void hex_encode(const unsigned char *in, size_t n, char *out) {
  for (size_t i = 0; i < n; i++) {
    out[2 * i] = HEXDIG[in[i] >> 4];
    out[2 * i + 1] = HEXDIG[in[i] & 15];
  }
  out[2 * n] = 0;
}

static int hex_val(int c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

/* Decode hex into a fresh malloc'd buffer. Returns NULL on bad input. */
static unsigned char *hex_decode(const char *s, size_t len, size_t *out_len) {
  if (len % 2 != 0) return NULL;
  size_t n = len / 2;
  unsigned char *out = por_alloc(n ? n : 1);
  for (size_t i = 0; i < n; i++) {
    int hi = hex_val((unsigned char)s[2 * i]);
    int lo = hex_val((unsigned char)s[2 * i + 1]);
    if (hi < 0 || lo < 0) { free(out); return NULL; }
    out[i] = (unsigned char)((hi << 4) | lo);
  }
  *out_len = n;
  return out;
}

static Value hex_text(VM *vm, const unsigned char *in, size_t n) {
  char *h = por_alloc(2 * n + 1);
  hex_encode(in, n, h);
  Value v = val_obj((Obj *)str_new(vm, h, (int)(2 * n)));
  free(h);
  return v;
}

/* ---- random: one shared CTR_DRBG for the process ------------------------ */

static mbedtls_ctr_drbg_context g_drbg;
static mbedtls_entropy_context g_entropy;
static int g_rng_ready = 0;

static int rng_ensure(void) {
  if (g_rng_ready) return 0;
  mbedtls_ctr_drbg_init(&g_drbg);
  mbedtls_entropy_init(&g_entropy);
  static const char pers[] = "pooria-ecosystem-rng-v1";
  int rc = mbedtls_ctr_drbg_seed(&g_drbg, mbedtls_entropy_func, &g_entropy,
                                 (const unsigned char *)pers, sizeof(pers) - 1);
  if (rc != 0) return -1;
  mbedtls_ctr_drbg_set_prediction_resistance(&g_drbg, MBEDTLS_CTR_DRBG_PR_ON);
  mbedtls_ctr_drbg_set_reseed_interval(&g_drbg, 1024);
  g_rng_ready = 1;
  return 0;
}

/* ---- digests / hmac ------------------------------------------------------ */

static Value digest_hex(VM *vm, Value *args, int argc, const char *fn,
                        mbedtls_md_type_t type) {
  Value data = POR_ARG_TEXT(vm, args, argc, 0, fn);
  if (vm->has_error) return val_nil();
  Str *s = (Str *)data.o;
  const mbedtls_md_info_t *info = mbedtls_md_info_from_type(type);
  if (!info) { por_throw_msg(vm, "crypto", "%s: digest unavailable", fn); return val_nil(); }
  unsigned char out[64];
  int rc = mbedtls_md(info, (const unsigned char *)s->bytes, (size_t)s->len, out);
  if (rc != 0) { por_throw_msg(vm, "crypto", "%s: digest failed (%d)", fn, rc); return val_nil(); }
  return hex_text(vm, out, mbedtls_md_get_size(info));
}

static Value n_crypto_sha256(VM *vm, Value *args, int argc) {
  return digest_hex(vm, args, argc, "crypto_sha256", MBEDTLS_MD_SHA256);
}
static Value n_crypto_sha512(VM *vm, Value *args, int argc) {
  return digest_hex(vm, args, argc, "crypto_sha512", MBEDTLS_MD_SHA512);
}
static Value n_crypto_sha1(VM *vm, Value *args, int argc) {
  /* legacy verification only (documented); also used by Web.signed_url */
  return digest_hex(vm, args, argc, "crypto_sha1", MBEDTLS_MD_SHA1);
}

static Value hmac_hex(VM *vm, Value *args, int argc, const char *fn,
                      mbedtls_md_type_t type) {
  Value key = POR_ARG_TEXT(vm, args, argc, 0, fn);
  Value data = POR_ARG_TEXT(vm, args, argc, 1, fn);
  if (vm->has_error) return val_nil();
  Str *k = (Str *)key.o, *d = (Str *)data.o;
  const mbedtls_md_info_t *info = mbedtls_md_info_from_type(type);
  if (!info) { por_throw_msg(vm, "crypto", "%s: digest unavailable", fn); return val_nil(); }
  unsigned char out[64];
  int rc = mbedtls_md_hmac(info, (const unsigned char *)k->bytes, (size_t)k->len,
                           (const unsigned char *)d->bytes, (size_t)d->len, out);
  if (rc != 0) { por_throw_msg(vm, "crypto", "%s: hmac failed (%d)", fn, rc); return val_nil(); }
  return hex_text(vm, out, mbedtls_md_get_size(info));
}

static Value n_crypto_hmac_sha256(VM *vm, Value *args, int argc) {
  return hmac_hex(vm, args, argc, "crypto_hmac_sha256", MBEDTLS_MD_SHA256);
}
static Value n_crypto_hmac_sha512(VM *vm, Value *args, int argc) {
  return hmac_hex(vm, args, argc, "crypto_hmac_sha512", MBEDTLS_MD_SHA512);
}

/* constant-time compare of two hex strings of equal length */
static Value n_crypto_ct_equal(VM *vm, Value *args, int argc) {
  Value a = POR_ARG_TEXT(vm, args, argc, 0, "crypto_ct_equal");
  Value b = POR_ARG_TEXT(vm, args, argc, 1, "crypto_ct_equal");
  if (vm->has_error) return val_nil();
  Str *x = (Str *)a.o, *y = (Str *)b.o;
  if (x->len != y->len) return val_bool(0);
  return val_bool(mbedtls_ct_memcmp(x->bytes, y->bytes, (size_t)x->len) == 0);
}

/* ---- password hashing (PBKDF2-HMAC-SHA256) ------------------------------- */

static Value n_crypto_pbkdf2(VM *vm, Value *args, int argc) {
  Value pw = POR_ARG_TEXT(vm, args, argc, 0, "crypto_pbkdf2");
  Value salt = POR_ARG_TEXT(vm, args, argc, 1, "crypto_pbkdf2");
  Value itv = POR_ARG_INT(vm, args, argc, 2, "crypto_pbkdf2");
  Value lenv = POR_ARG_INT(vm, args, argc, 3, "crypto_pbkdf2");
  if (vm->has_error) return val_nil();
  if (itv.i < 1 || itv.i > 10000000) {
    por_throw_msg(vm, "crypto", "crypto_pbkdf2: iterations must be in 1..10000000");
    return val_nil();
  }
  if (lenv.i < 16 || lenv.i > 128) {
    por_throw_msg(vm, "crypto", "crypto_pbkdf2: output length must be in 16..128 bytes");
    return val_nil();
  }
  Str *p = (Str *)pw.o, *s = (Str *)salt.o;
  unsigned char out[128];
  const mbedtls_md_info_t *info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  int rc = mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256,
                                         (const unsigned char *)p->bytes, (size_t)p->len,
                                         (const unsigned char *)s->bytes, (size_t)s->len,
                                         (uint32_t)itv.i, (uint32_t)lenv.i, out);
  (void)info;
  if (rc != 0) { por_throw_msg(vm, "crypto", "crypto_pbkdf2: derivation failed (%d)", rc); return val_nil(); }
  return hex_text(vm, out, (size_t)lenv.i);
}

/* ---- AEAD: AES-256-GCM and ChaCha20-Poly1305 ---------------------------- */

/* encrypt: key(hex), nonce(hex), plaintext(Text), aad(Text) -> {ciphertext, tag}
 * (both hex). Plaintext Text bytes are encrypted verbatim. */
static Value n_crypto_aes_gcm_encrypt(VM *vm, Value *args, int argc) {
  Value keyv = POR_ARG_TEXT(vm, args, argc, 0, "crypto_aes_gcm_encrypt");
  Value noncev = POR_ARG_TEXT(vm, args, argc, 1, "crypto_aes_gcm_encrypt");
  Value ptv = POR_ARG_TEXT(vm, args, argc, 2, "crypto_aes_gcm_encrypt");
  Value aadv = POR_ARG_TEXT(vm, args, argc, 3, "crypto_aes_gcm_encrypt");
  if (vm->has_error) return val_nil();
  Str *ks = (Str *)keyv.o, *ns = (Str *)noncev.o, *ps = (Str *)ptv.o, *as = (Str *)aadv.o;
  size_t klen = 0, nlen = 0;
  unsigned char *key = hex_decode(ks->bytes, (size_t)ks->len, &klen);
  unsigned char *nonce = hex_decode(ns->bytes, (size_t)ns->len, &nlen);
  if (!key || !nonce) {
    free(key); free(nonce);
    por_throw_msg(vm, "crypto", "crypto_aes_gcm_encrypt: key and nonce must be hex");
    return val_nil();
  }
  if (!(klen == 16 || klen == 24 || klen == 32)) {
    free(key); free(nonce);
    por_throw_msg(vm, "crypto", "crypto_aes_gcm_encrypt: key must be 16, 24 or 32 bytes (hex)");
    return val_nil();
  }
  if (nlen != 12) {
    free(key); free(nonce);
    por_throw_msg(vm, "crypto", "crypto_aes_gcm_encrypt: nonce must be 12 bytes (24 hex chars)");
    return val_nil();
  }
  size_t ptlen = (size_t)ps->len;
  size_t ctcap = ptlen + 16;
  unsigned char *ct = por_alloc(ctcap ? ctcap : 1);
  unsigned char tag[16];
  mbedtls_gcm_context g;
  mbedtls_gcm_init(&g);
  int rc = mbedtls_gcm_setkey(&g, MBEDTLS_CIPHER_ID_AES, key, (unsigned)(klen * 8));
  if (rc == 0)
    rc = mbedtls_gcm_crypt_and_tag(&g, MBEDTLS_GCM_ENCRYPT, ptlen, nonce, nlen,
                                   (const unsigned char *)as->bytes, (size_t)as->len,
                                   (const unsigned char *)ps->bytes, ct, sizeof tag, tag);
  mbedtls_gcm_free(&g);
  free(key); free(nonce);
  if (rc != 0) {
    free(ct);
    por_throw_msg(vm, "crypto", "crypto_aes_gcm_encrypt: encryption failed (%d)", rc);
    return val_nil();
  }
  Map *m = map_new(vm, 4);
  vm_push(vm, val_obj((Obj *)m));
  Str *k1 = str_new(vm, "ciphertext", 10);
  vm_push(vm, val_obj((Obj *)k1));
  Value ctv = hex_text(vm, ct, ptlen);
  vm_push(vm, ctv);
  do { Value _v_ = vm_pop(vm); Value _k_ = vm_pop(vm); map_set(vm, m, _k_, _v_); } while (0);
  Str *k2 = str_new(vm, "tag", 3);
  vm_push(vm, val_obj((Obj *)k2));
  Value tagv = hex_text(vm, tag, 16);
  vm_push(vm, tagv);
  do { Value _v_ = vm_pop(vm); Value _k_ = vm_pop(vm); map_set(vm, m, _k_, _v_); } while (0);
  vm_pop(vm);
  free(ct);
  return val_obj((Obj *)m);
}

static Value n_crypto_aes_gcm_decrypt(VM *vm, Value *args, int argc) {
  Value keyv = POR_ARG_TEXT(vm, args, argc, 0, "crypto_aes_gcm_decrypt");
  Value noncev = POR_ARG_TEXT(vm, args, argc, 1, "crypto_aes_gcm_decrypt");
  Value ctv = POR_ARG_TEXT(vm, args, argc, 2, "crypto_aes_gcm_decrypt");
  Value tagv = POR_ARG_TEXT(vm, args, argc, 3, "crypto_aes_gcm_decrypt");
  Value aadv = POR_ARG_TEXT(vm, args, argc, 4, "crypto_aes_gcm_decrypt");
  if (vm->has_error) return val_nil();
  Str *ks = (Str *)keyv.o, *ns = (Str *)noncev.o, *cs = (Str *)ctv.o, *ts = (Str *)tagv.o, *as = (Str *)aadv.o;
  size_t klen = 0, nlen = 0, ctlen = 0, taglen = 0;
  unsigned char *key = hex_decode(ks->bytes, (size_t)ks->len, &klen);
  unsigned char *nonce = hex_decode(ns->bytes, (size_t)ns->len, &nlen);
  unsigned char *ct = hex_decode(cs->bytes, (size_t)cs->len, &ctlen);
  unsigned char *tag = hex_decode(ts->bytes, (size_t)ts->len, &taglen);
  if (!key || !nonce || !ct || !tag) {
    free(key); free(nonce); free(ct); free(tag);
    por_throw_msg(vm, "crypto", "crypto_aes_gcm_decrypt: key, nonce, ciphertext and tag must be hex");
    return val_nil();
  }
  if (!(klen == 16 || klen == 24 || klen == 32) || nlen != 12 || taglen != 16) {
    free(key); free(nonce); free(ct); free(tag);
    por_throw_msg(vm, "crypto", "crypto_aes_gcm_decrypt: bad key/nonce/tag size");
    return val_nil();
  }
  unsigned char *pt = por_alloc(ctlen ? ctlen : 1);
  mbedtls_gcm_context g;
  mbedtls_gcm_init(&g);
  int rc = mbedtls_gcm_setkey(&g, MBEDTLS_CIPHER_ID_AES, key, (unsigned)(klen * 8));
  if (rc == 0)
    rc = mbedtls_gcm_auth_decrypt(&g, ctlen, nonce, nlen,
                                  (const unsigned char *)as->bytes, (size_t)as->len,
                                  tag, taglen, ct, pt);
  mbedtls_gcm_free(&g);
  free(key); free(nonce); free(tag);
  if (rc != 0) {
    free(ct); free(pt);
    por_throw_msg(vm, "crypto", "crypto_aes_gcm_decrypt: authentication failed");
    return val_nil();
  }
  Value r = val_obj((Obj *)str_new(vm, (const char *)pt, (int)ctlen));
  free(ct); free(pt);
  return r;
}

static Value n_crypto_chacha_encrypt(VM *vm, Value *args, int argc) {
  Value keyv = POR_ARG_TEXT(vm, args, argc, 0, "crypto_chacha_encrypt");
  Value noncev = POR_ARG_TEXT(vm, args, argc, 1, "crypto_chacha_encrypt");
  Value ptv = POR_ARG_TEXT(vm, args, argc, 2, "crypto_chacha_encrypt");
  Value aadv = POR_ARG_TEXT(vm, args, argc, 3, "crypto_chacha_encrypt");
  if (vm->has_error) return val_nil();
  Str *ks = (Str *)keyv.o, *ns = (Str *)noncev.o, *ps = (Str *)ptv.o, *as = (Str *)aadv.o;
  size_t klen = 0, nlen = 0;
  unsigned char *key = hex_decode(ks->bytes, (size_t)ks->len, &klen);
  unsigned char *nonce = hex_decode(ns->bytes, (size_t)ns->len, &nlen);
  if (!key || !nonce) {
    free(key); free(nonce);
    por_throw_msg(vm, "crypto", "crypto_chacha_encrypt: key and nonce must be hex");
    return val_nil();
  }
  if (klen != 32 || nlen != 12) {
    free(key); free(nonce);
    por_throw_msg(vm, "crypto", "crypto_chacha_encrypt: key must be 32 bytes, nonce 12 bytes");
    return val_nil();
  }
  size_t ptlen = (size_t)ps->len;
  unsigned char *ct = por_alloc(ptlen + 16);
  unsigned char tag[16];
  mbedtls_chachapoly_context c;
  mbedtls_chachapoly_init(&c);
  int rc = mbedtls_chachapoly_setkey(&c, key);
  if (rc == 0)
    rc = mbedtls_chachapoly_encrypt_and_tag(&c, ptlen, nonce,
                                            (const unsigned char *)as->bytes, (size_t)as->len,
                                            (const unsigned char *)ps->bytes, ct, tag);
  mbedtls_chachapoly_free(&c);
  free(key); free(nonce);
  if (rc != 0) {
    free(ct);
    por_throw_msg(vm, "crypto", "crypto_chacha_encrypt: encryption failed (%d)", rc);
    return val_nil();
  }
  Map *m = map_new(vm, 4);
  vm_push(vm, val_obj((Obj *)m));
  Str *k1 = str_new(vm, "ciphertext", 10);
  vm_push(vm, val_obj((Obj *)k1));
  Value ctv = hex_text(vm, ct, ptlen);
  vm_push(vm, ctv);
  do { Value _v_ = vm_pop(vm); Value _k_ = vm_pop(vm); map_set(vm, m, _k_, _v_); } while (0);
  Str *k2 = str_new(vm, "tag", 3);
  vm_push(vm, val_obj((Obj *)k2));
  Value tagv = hex_text(vm, tag, 16);
  vm_push(vm, tagv);
  do { Value _v_ = vm_pop(vm); Value _k_ = vm_pop(vm); map_set(vm, m, _k_, _v_); } while (0);
  vm_pop(vm);
  free(ct);
  return val_obj((Obj *)m);
}

static Value n_crypto_chacha_decrypt(VM *vm, Value *args, int argc) {
  Value keyv = POR_ARG_TEXT(vm, args, argc, 0, "crypto_chacha_decrypt");
  Value noncev = POR_ARG_TEXT(vm, args, argc, 1, "crypto_chacha_decrypt");
  Value ctv = POR_ARG_TEXT(vm, args, argc, 2, "crypto_chacha_decrypt");
  Value tagv = POR_ARG_TEXT(vm, args, argc, 3, "crypto_chacha_decrypt");
  Value aadv = POR_ARG_TEXT(vm, args, argc, 4, "crypto_chacha_decrypt");
  if (vm->has_error) return val_nil();
  Str *ks = (Str *)keyv.o, *ns = (Str *)noncev.o, *cs = (Str *)ctv.o, *ts = (Str *)tagv.o, *as = (Str *)aadv.o;
  size_t klen = 0, nlen = 0, ctlen = 0, taglen = 0;
  unsigned char *key = hex_decode(ks->bytes, (size_t)ks->len, &klen);
  unsigned char *nonce = hex_decode(ns->bytes, (size_t)ns->len, &nlen);
  unsigned char *ct = hex_decode(cs->bytes, (size_t)cs->len, &ctlen);
  unsigned char *tag = hex_decode(ts->bytes, (size_t)ts->len, &taglen);
  if (!key || !nonce || !ct || !tag) {
    free(key); free(nonce); free(ct); free(tag);
    por_throw_msg(vm, "crypto", "crypto_chacha_decrypt: key, nonce, ciphertext and tag must be hex");
    return val_nil();
  }
  if (klen != 32 || nlen != 12 || taglen != 16) {
    free(key); free(nonce); free(ct); free(tag);
    por_throw_msg(vm, "crypto", "crypto_chacha_decrypt: bad key/nonce/tag size");
    return val_nil();
  }
  unsigned char *pt = por_alloc(ctlen ? ctlen : 1);
  mbedtls_chachapoly_context c;
  mbedtls_chachapoly_init(&c);
  int rc = mbedtls_chachapoly_setkey(&c, key);
  if (rc == 0)
    rc = mbedtls_chachapoly_auth_decrypt(&c, ctlen, nonce,
                                         (const unsigned char *)as->bytes, (size_t)as->len,
                                         tag, ct, pt);
  mbedtls_chachapoly_free(&c);
  free(key); free(nonce); free(tag);
  if (rc != 0) {
    free(ct); free(pt);
    por_throw_msg(vm, "crypto", "crypto_chacha_decrypt: authentication failed");
    return val_nil();
  }
  Value r = val_obj((Obj *)str_new(vm, (const char *)pt, (int)ctlen));
  free(ct); free(pt);
  return r;
}

/* ---- random -------------------------------------------------------------- */

static Value n_crypto_random_bytes(VM *vm, Value *args, int argc) {
  Value nv = POR_ARG_INT(vm, args, argc, 0, "crypto_random_bytes");
  if (vm->has_error) return val_nil();
  if (nv.i < 0 || nv.i > 1024 * 1024) {
    por_throw_msg(vm, "crypto", "crypto_random_bytes: length must be 0..1048576");
    return val_nil();
  }
  if (rng_ensure() != 0) { por_throw_msg(vm, "crypto", "crypto_random_bytes: RNG unavailable"); return val_nil(); }
  size_t n = (size_t)nv.i;
  unsigned char *buf = por_alloc(n ? n : 1);
  if (n && mbedtls_ctr_drbg_random(&g_drbg, buf, n) != 0) {
    free(buf);
    por_throw_msg(vm, "crypto", "crypto_random_bytes: RNG failure");
    return val_nil();
  }
  Value r = hex_text(vm, buf, n);
  free(buf);
  return r;
}

/* unbiased random integer in [0, bound) using rejection sampling */
static Value n_crypto_random_int(VM *vm, Value *args, int argc) {
  Value lov = POR_ARG_INT(vm, args, argc, 0, "crypto_random_int");
  Value hiv = POR_ARG_INT(vm, args, argc, 1, "crypto_random_int");
  if (vm->has_error) return val_nil();
  if (lov.i > hiv.i) { por_throw_msg(vm, "fault", "crypto_random_int: low > high"); return val_nil(); }
  if (rng_ensure() != 0) { por_throw_msg(vm, "crypto", "crypto_random_int: RNG unavailable"); return val_nil(); }
  uint64_t span = (uint64_t)(hiv.i - lov.i) + 1;
  if (span == 0) { /* full int64 range: mask off sign */ span = UINT64_MAX; }
  uint64_t limit = UINT64_MAX - (UINT64_MAX % span);
  uint64_t x = 0;
  do {
    if (mbedtls_ctr_drbg_random(&g_drbg, (unsigned char *)&x, sizeof x) != 0) {
      por_throw_msg(vm, "crypto", "crypto_random_int: RNG failure");
      return val_nil();
    }
  } while (x >= limit);
  return val_int((int64_t)(lov.i + (int64_t)(x % span)));
}

/* ---- signatures (RSA-PSS / ECDSA over SHA-256) --------------------------- */

static Value n_crypto_sign(VM *vm, Value *args, int argc) {
  Value keyv = POR_ARG_TEXT(vm, args, argc, 0, "crypto_sign");
  Value datav = POR_ARG_TEXT(vm, args, argc, 1, "crypto_sign");
  if (vm->has_error) return val_nil();
  Str *k = (Str *)keyv.o, *d = (Str *)datav.o;
  if (rng_ensure() != 0) { por_throw_msg(vm, "crypto", "crypto_sign: RNG unavailable"); return val_nil(); }
  mbedtls_pk_context pk;
  mbedtls_pk_init(&pk);
  int rc = mbedtls_pk_parse_key(&pk, (const unsigned char *)k->bytes, (size_t)k->len + 1, NULL, 0,
                                mbedtls_ctr_drbg_random, &g_drbg);
  if (rc != 0) {
    mbedtls_pk_free(&pk);
    por_throw_msg(vm, "crypto", "crypto_sign: cannot parse private key (PEM) (%d)", rc);
    return val_nil();
  }
  unsigned char hash[32];
  mbedtls_md(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256),
             (const unsigned char *)d->bytes, (size_t)d->len, hash);
  size_t sigcap = mbedtls_pk_get_len(&pk) * 2 + 64;
  unsigned char *sig = por_alloc(sigcap);
  size_t siglen = 0;
  rc = mbedtls_pk_sign(&pk, MBEDTLS_MD_SHA256, hash, sizeof hash, sig, sigcap, &siglen,
                       mbedtls_ctr_drbg_random, &g_drbg);
  mbedtls_pk_free(&pk);
  if (rc != 0) {
    free(sig);
    por_throw_msg(vm, "crypto", "crypto_sign: signing failed (%d)", rc);
    return val_nil();
  }
  size_t b64cap = 4 * ((siglen + 2) / 3) + 4;
  unsigned char *b64 = por_alloc(b64cap);
  size_t b64len = 0;
  if (mbedtls_base64_encode(b64, b64cap, &b64len, sig, siglen) != 0) {
    free(sig); free(b64);
    por_throw_msg(vm, "crypto", "crypto_sign: base64 failed");
    return val_nil();
  }
  Value r = val_obj((Obj *)str_new(vm, (const char *)b64, (int)b64len));
  free(sig); free(b64);
  return r;
}

/* Copy a certificate's public key into a fresh pk context by re-encoding
 * the SubjectPublicKeyInfo: write the parsed key as PEM then parse it. */
static int mbedtls_pk_parse_subpubkey_from_crt(mbedtls_pk_context *pk, const mbedtls_x509_crt *crt) {
  unsigned char der[4096];
  int n = mbedtls_pk_write_pubkey_der((mbedtls_pk_context *)&crt->pk, der, sizeof der);
  if (n <= 0) return -1;
  return mbedtls_pk_parse_public_key(pk, der + sizeof der - (size_t)n, (size_t)n);
}

static Value n_crypto_verify(VM *vm, Value *args, int argc) {
  Value keyv = POR_ARG_TEXT(vm, args, argc, 0, "crypto_verify");  /* public key or certificate PEM */
  Value datav = POR_ARG_TEXT(vm, args, argc, 1, "crypto_verify");
  Value sigv = POR_ARG_TEXT(vm, args, argc, 2, "crypto_verify");  /* base64 signature */
  if (vm->has_error) return val_nil();
  Str *k = (Str *)keyv.o, *d = (Str *)datav.o, *s = (Str *)sigv.o;
  size_t siglen = 0;
  unsigned char *sig = por_alloc((size_t)s->len + 1);
  int rc = mbedtls_base64_decode(sig, (size_t)s->len + 1, &siglen,
                                 (const unsigned char *)s->bytes, (size_t)s->len);
  if (rc != 0) {
    free(sig);
    por_throw_msg(vm, "crypto", "crypto_verify: signature is not valid base64");
    return val_nil();
  }
  mbedtls_pk_context pk;
  mbedtls_pk_init(&pk);
  /* accept either a public key PEM or an X.509 certificate PEM */
  rc = mbedtls_pk_parse_public_key(&pk, (const unsigned char *)k->bytes, (size_t)k->len + 1);
  if (rc != 0 && strstr(k->bytes, "BEGIN CERTIFICATE")) {
    mbedtls_pk_free(&pk);
    mbedtls_pk_init(&pk);
    mbedtls_x509_crt crt;
    mbedtls_x509_crt_init(&crt);
    if (mbedtls_x509_crt_parse(&crt, (const unsigned char *)k->bytes, (size_t)k->len + 1) == 0) {
      /* import the certificate's public key via its SubjectPublicKeyInfo */
      rc = mbedtls_pk_parse_subpubkey_from_crt(&pk, &crt);
    } else rc = -1;
    mbedtls_x509_crt_free(&crt);
  }
  if (rc != 0) {
    mbedtls_pk_free(&pk);
    free(sig);
    por_throw_msg(vm, "crypto", "crypto_verify: cannot parse public key/certificate (%d)", rc);
    return val_nil();
  }
  unsigned char hash[32];
  mbedtls_md(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256),
             (const unsigned char *)d->bytes, (size_t)d->len, hash);
  rc = mbedtls_pk_verify(&pk, MBEDTLS_MD_SHA256, hash, sizeof hash, sig, siglen);
  mbedtls_pk_free(&pk);
  free(sig);
  return val_bool(rc == 0);
}

/* ---- base64 / hex codecs for POORIA ------------------------------------- */

static Value n_crypto_base64_encode(VM *vm, Value *args, int argc) {
  Value datav = POR_ARG_TEXT(vm, args, argc, 0, "crypto_base64_encode");
  if (vm->has_error) return val_nil();
  Str *s = (Str *)datav.o;
  size_t cap = 4 * (((size_t)s->len + 2) / 3) + 4;
  unsigned char *out = por_alloc(cap);
  size_t outlen = 0;
  int rc = mbedtls_base64_encode(out, cap, &outlen, (const unsigned char *)s->bytes, (size_t)s->len);
  if (rc != 0) { free(out); por_throw_msg(vm, "crypto", "crypto_base64_encode: failed"); return val_nil(); }
  Value r = val_obj((Obj *)str_new(vm, (const char *)out, (int)outlen));
  free(out);
  return r;
}

static Value n_crypto_base64_decode(VM *vm, Value *args, int argc) {
  Value datav = POR_ARG_TEXT(vm, args, argc, 0, "crypto_base64_decode");
  if (vm->has_error) return val_nil();
  Str *s = (Str *)datav.o;
  size_t cap = ((size_t)s->len / 4 + 1) * 3;
  unsigned char *out = por_alloc(cap ? cap : 1);
  size_t outlen = 0;
  int rc = mbedtls_base64_decode(out, cap ? cap : 1, &outlen, (const unsigned char *)s->bytes, (size_t)s->len);
  if (rc != 0) { free(out); por_throw_msg(vm, "crypto", "crypto_base64_decode: invalid base64"); return val_nil(); }
  Value r = val_obj((Obj *)str_new(vm, (const char *)out, (int)outlen));
  free(out);
  return r;
}

static Value n_crypto_hex_encode(VM *vm, Value *args, int argc) {
  Value datav = POR_ARG_TEXT(vm, args, argc, 0, "crypto_hex_encode");
  if (vm->has_error) return val_nil();
  Str *s = (Str *)datav.o;
  return hex_text(vm, (const unsigned char *)s->bytes, (size_t)s->len);
}

static Value n_crypto_hex_decode(VM *vm, Value *args, int argc) {
  Value datav = POR_ARG_TEXT(vm, args, argc, 0, "crypto_hex_decode");
  if (vm->has_error) return val_nil();
  Str *s = (Str *)datav.o;
  size_t n = 0;
  unsigned char *out = hex_decode(s->bytes, (size_t)s->len, &n);
  if (!out) { por_throw_msg(vm, "crypto", "crypto_hex_decode: invalid hex"); return val_nil(); }
  Value r = val_obj((Obj *)str_new(vm, (const char *)out, (int)n));
  free(out);
  return r;
}

/* ---- registration -------------------------------------------------------- */

int por_ext_crypto_register(int abi) {
  if (abi != POR_EXT_ABI) return -1;
  int rc = 0;
  rc |= por_register("crypto_sha256", n_crypto_sha256, 1);
  rc |= por_register("crypto_sha512", n_crypto_sha512, 1);
  rc |= por_register("crypto_sha1", n_crypto_sha1, 1);
  rc |= por_register("crypto_hmac_sha256", n_crypto_hmac_sha256, 2);
  rc |= por_register("crypto_hmac_sha512", n_crypto_hmac_sha512, 2);
  rc |= por_register("crypto_ct_equal", n_crypto_ct_equal, 2);
  rc |= por_register("crypto_pbkdf2", n_crypto_pbkdf2, 4);
  rc |= por_register("crypto_aes_gcm_encrypt", n_crypto_aes_gcm_encrypt, 4);
  rc |= por_register("crypto_aes_gcm_decrypt", n_crypto_aes_gcm_decrypt, 5);
  rc |= por_register("crypto_chacha_encrypt", n_crypto_chacha_encrypt, 4);
  rc |= por_register("crypto_chacha_decrypt", n_crypto_chacha_decrypt, 5);
  rc |= por_register("crypto_random_bytes", n_crypto_random_bytes, 1);
  rc |= por_register("crypto_random_int", n_crypto_random_int, 2);
  rc |= por_register("crypto_sign", n_crypto_sign, 2);
  rc |= por_register("crypto_verify", n_crypto_verify, 3);
  rc |= por_register("crypto_base64_encode", n_crypto_base64_encode, 1);
  rc |= por_register("crypto_base64_decode", n_crypto_base64_decode, 1);
  rc |= por_register("crypto_hex_encode", n_crypto_hex_encode, 1);
  rc |= por_register("crypto_hex_decode", n_crypto_hex_decode, 1);
  return rc == 0 ? 0 : -1;
}
