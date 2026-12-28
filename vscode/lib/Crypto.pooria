# Crypto module: hashing, message authentication, key derivation,
# authenticated encryption, random tokens and digital signatures.
#
# All primitives are implemented by the native extension (ext/crypto_ext.c)
# on top of Mbed TLS 3.6.2 (vendor/mbedtls) — SHA-2, HMAC, PBKDF2, AES-GCM,
# ChaCha20-Poly1305, RSA/ECDSA. Randomness comes from the operating system
# CSPRNG through Mbed TLS's CTR_DRBG with prediction resistance.
#
# This module is pure POORIA on top of `native` declarations: it adds
# hex/base64 convenience wrappers, password hashing, constant-time helpers
# and token generation policies. No cryptographic algorithm is defined here.

use Strings.
use Collections.

native crypto_sha256(data as Text) as Text.
native crypto_sha512(data as Text) as Text.
native crypto_sha1(data as Text) as Text.
native crypto_hmac_sha256(key as Text, data as Text) as Text.
native crypto_hmac_sha512(key as Text, data as Text) as Text.
native crypto_ct_equal(a as Text, b as Text) as Bool.
native crypto_pbkdf2(password as Text, salt as Text, iterations as Int, out_len as Int) as Text.
native crypto_aes_gcm_encrypt(key_hex as Text, nonce_hex as Text, plaintext as Text, aad as Text) as Map[Any, Any].
native crypto_aes_gcm_decrypt(key_hex as Text, nonce_hex as Text,
                              ciphertext_hex as Text, tag_hex as Text,
                              aad as Text) as Text.
native crypto_chacha_encrypt(key_hex as Text, nonce_hex as Text, plaintext as Text, aad as Text) as Map[Any, Any].
native crypto_chacha_decrypt(key_hex as Text, nonce_hex as Text,
                             ciphertext_hex as Text, tag_hex as Text,
                             aad as Text) as Text.
native crypto_random_bytes(n as Int) as Text.
native crypto_random_int(lo as Int, hi as Int) as Int.
native crypto_sign(private_key_pem as Text, data as Text) as Text.
native crypto_verify(public_key_pem as Text, data as Text, signature_b64 as Text) as Bool.
native crypto_base64_encode(data as Text) as Text.
native crypto_base64_decode(data as Text) as Text.
native crypto_hex_encode(data as Text) as Text.
native crypto_hex_decode(hex as Text) as Text.

# ---- hashing ---------------------------------------------------------------

# Lower-case hex SHA-256 digest of `data`.
function sha256(data as Text) as Text
  return crypto_sha256(data).
end

# Lower-case hex SHA-512 digest of `data`.
function sha512(data as Text) as Text
  return crypto_sha512(data).
end

# Lower-case hex SHA-1 digest. Legacy compatibility only: use sha256 for
# anything new.
function sha1(data as Text) as Text
  return crypto_sha1(data).
end

# ---- message authentication ------------------------------------------------

function hmac_sha256(key as Text, data as Text) as Text
  return crypto_hmac_sha256(key, data).
end

function hmac_sha512(key as Text, data as Text) as Text
  return crypto_hmac_sha512(key, data).
end

# Compare two Text values without leaking timing information about where
# they first differ. Use for signature/token/HMAC comparisons.
function constant_time_equal(a as Text, b as Text) as Bool
  return crypto_ct_equal(a, b).
end

# ---- key derivation and password hashing ------------------------------------

# PBKDF2-HMAC-SHA256. `out_len` bytes, hex encoded (16..128 bytes).
# `iterations` must be at least 100000 for password storage (OWASP 2023
# guidance for PBKDF2-HMAC-SHA256 is 600000; the minimum here is 10000 to
# keep unit tests fast — production callers should use `hash_password`,
# which applies the stronger default).
function pbkdf2(password as Text, salt as Text, iterations as Int, out_bytes as Int) as Text
  if iterations < 10000 then
    raise "Crypto.pbkdf2: iterations must be at least 10000".
  end
  if out_bytes < 16 or out_bytes > 128 then
    raise "Crypto.pbkdf2: out_bytes must be 16..128".
  end
  return crypto_pbkdf2(password, salt, iterations, out_bytes).
end

# Hash a password for storage. Returns a self-describing Text:
#   pbkdf2-sha256$<iterations>$<salt_hex>$<hash_hex>
# A fresh random 16-byte salt is generated per call. The default iteration
# count is 210000 (OWASP recommends 600000 for PBKDF2-HMAC-SHA256; this
# default is a balance documented in docs/SECURITY.md and is configurable).
function hash_password(password as Text) as Text
  return hash_password_with(password, 210000, 16).
end

function hash_password_with(password as Text, iterations as Int, salt_bytes as Int) as Text
  if iterations < 10000 then
    raise "Crypto.hash_password: iterations must be at least 10000".
  end
  if salt_bytes < 8 or salt_bytes > 64 then
    raise "Crypto.hash_password: salt_bytes must be 8..64".
  end
  let salt be crypto_random_bytes(salt_bytes).
  let hash be crypto_pbkdf2(password, crypto_hex_decode(salt), iterations, 32).
  return "pbkdf2-sha256$" + to_text(iterations) + "$" + salt + "$" + hash.
end

# Verify a password against a stored hash from hash_password / _with.
# Returns false (never raises) for malformed stored values.
function verify_password(password as Text, stored as Text) as Bool
  let parts be split_char(stored, "$").
  if len(parts) != 4 then
    return false.
  end
  if to_text(parts[0]) != "pbkdf2-sha256" then
    return false.
  end
  let iters be 0.
  attempt
    set iters to to_int(to_text(parts[1])).
  rescue e as Error
    return false.
  end
  if iters < 10000 then
    return false.
  end
  let salt_hex be to_text(parts[2]).
  let expect be to_text(parts[3]).
  let got be crypto_pbkdf2(password, crypto_hex_decode(salt_hex), iters, 32).
  return crypto_ct_equal(got, expect).
end

# Split a Text on a single-character separator. Internal helper (Strings
# module's split takes a whole separator string and allocates a List[Any]).
function split_char(t as Text, sep as Text) as List[Any]
  let out be [].
  let cur be "".
  let i be 0.
  while i < len(t) do
    let ch be Strings.slice(t, i, i + 1).
    if ch == sep then
      Collections.push(out, cur).
      set cur to "".
    else
      set cur to cur + ch.
    end
    set i to i + 1.
  end
  Collections.push(out, cur).
  return out.
end

# ---- symmetric encryption ---------------------------------------------------

# AES-256-GCM. `key_hex` is 64 hex characters (32 bytes). `nonce_hex` MUST
# be 24 hex characters (12 bytes) and unique per key; `new_nonce()` makes
# one. `aad` is authenticated but not encrypted (pass "" when unused).
# Returns Map { ciphertext: hex, tag: hex }.
function aes_encrypt(key_hex as Text, nonce_hex as Text, plaintext as Text, aad as Text) as Map[Any, Any]
  return crypto_aes_gcm_encrypt(key_hex, nonce_hex, plaintext, aad).
end

# Decrypt; raises Error kind "crypto" when authentication fails.
function aes_decrypt(key_hex as Text, nonce_hex as Text, ciphertext_hex as Text, tag_hex as Text, aad as Text) as Text
  return crypto_aes_gcm_decrypt(key_hex, nonce_hex, ciphertext_hex, tag_hex, aad).
end

# ChaCha20-Poly1305 (RFC 8439). Same key/nonce sizes as AES-GCM.
function chacha_encrypt(key_hex as Text, nonce_hex as Text, plaintext as Text, aad as Text) as Map[Any, Any]
  return crypto_chacha_encrypt(key_hex, nonce_hex, plaintext, aad).
end

function chacha_decrypt(key_hex as Text, nonce_hex as Text,
                        ciphertext_hex as Text, tag_hex as Text,
                        aad as Text) as Text
  return crypto_chacha_decrypt(key_hex, nonce_hex, ciphertext_hex, tag_hex, aad).
end

# ---- random values ----------------------------------------------------------

# `n` cryptographically random bytes, hex encoded (2n hex chars).
function random_hex(n as Int) as Text
  if n < 1 or n > 1048576 then
    raise "Crypto.random_hex: n must be 1..1048576".
  end
  return crypto_random_bytes(n).
end

# Uniform random Int in [lo, hi] (inclusive) from the OS CSPRNG.
function random_int(lo as Int, hi as Int) as Int
  if lo > hi then
    raise "Crypto.random_int: lo must be <= hi".
  end
  return crypto_random_int(lo, hi).
end

# URL-safe random token (base64url characters, no padding). 32 bytes of
# entropy encoded to 43 characters when `bytes` is 32.
function token(bytes as Int) as Text
  if bytes < 16 or bytes > 128 then
    raise "Crypto.token: bytes must be 16..128".
  end
  let h be crypto_base64_encode(bytes_raw(bytes)).
  let out be "".
  let i be 0.
  while i < len(h) do
    let ch be Strings.slice(h, i, i + 1).
    if ch == "=" then
      set i to len(h).
    else if ch == "+" then
      set out to out + "-".
      set i to i + 1.
    else if ch == "/" then
      set out to out + "_".
      set i to i + 1.
    else
      set out to out + ch.
      set i to i + 1.
    end
  end
  return out.
end

# A 12-byte GCM nonce as 24 hex characters.
function new_nonce() as Text
  return crypto_random_bytes(12).
end

# A 32-byte key as 64 hex characters.
function new_key() as Text
  return crypto_random_bytes(32).
end

# Decode `n` random bytes as a Text value (raw bytes in a Text). Used by
# token() to base64-encode raw entropy.
function bytes_raw(n as Int) as Text
  return crypto_hex_decode(crypto_random_bytes(n)).
end

# ---- encoding ---------------------------------------------------------------

function base64_encode(data as Text) as Text
  return crypto_base64_encode(data).
end

function base64_decode(data as Text) as Text
  return crypto_base64_decode(data).
end

function hex_encode(data as Text) as Text
  return crypto_hex_encode(data).
end

function hex_decode(hex as Text) as Text
  return crypto_hex_decode(hex).
end

# ---- signatures -------------------------------------------------------------

# Sign `data` with a PEM-encoded RSA (PSS, SHA-256) or ECDSA (SHA-256)
# private key. Returns a base64 Text signature.
function sign(private_key_pem as Text, data as Text) as Text
  return crypto_sign(private_key_pem, data).
end

# Verify a signature from sign() with a PEM public key or certificate.
function verify(public_key_pem as Text, data as Text, signature_b64 as Text) as Bool
  return crypto_verify(public_key_pem, data, signature_b64).
end

# ---- high-level envelope ----------------------------------------------------

# Encrypt `plaintext` with a fresh random nonce under `key_hex`.
# Returns Map { nonce, ciphertext, tag } (all hex) plus `aad`.
# The nonce is returned so the caller can store it beside the ciphertext.
function seal(key_hex as Text, plaintext as Text, aad as Text) as Map[Any, Any]
  let nonce be new_nonce().
  let r be crypto_aes_gcm_encrypt(key_hex, nonce, plaintext, aad).
  return {"nonce": nonce, "ciphertext": r["ciphertext"], "tag": r["tag"], "aad": aad}.
end

# Decrypt an envelope produced by seal().
function open(key_hex as Text, sealed as Map[Any, Any]) as Text
  return crypto_aes_gcm_decrypt(key_hex, to_text(sealed["nonce"]),
                                to_text(sealed["ciphertext"]),
                                to_text(sealed["tag"]), to_text(sealed["aad"])).
end
