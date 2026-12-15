# Crypto module tests — run with:  por test tests
use Crypto.

function expect(cond as Bool, msg as Text) as Void
  if not cond then
    raise "assertion failed: " + msg.
  end
end

let abc_hash be Crypto.sha256("abc").
expect(abc_hash == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "sha256 abc").
let empty_hash be Crypto.sha256("").
expect(empty_hash == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "sha256 empty").
expect(len(Crypto.sha512("abc")) == 128, "sha512 length").
let fox be "The quick brown fox jumps over the lazy dog".
let fox_hmac be Crypto.hmac_sha256("key", fox).
expect(fox_hmac == "f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8", "hmac rfc4231").
expect(Crypto.constant_time_equal("abc", "abc"), "ct equal same").
expect(not Crypto.constant_time_equal("abc", "abd"), "ct equal diff").
expect(not Crypto.constant_time_equal("abc", "abcd"), "ct equal len diff").

let stored be Crypto.hash_password_with("correct horse", 10000, 16).
expect(Crypto.verify_password("correct horse", stored), "pw verify ok").
expect(not Crypto.verify_password("wrong horse", stored), "pw verify bad").
expect(not Crypto.verify_password("x", "not-a-hash"), "pw verify malformed").
expect(not Crypto.verify_password("x", "pbkdf2-sha256$1000$aa$bb"), "pw verify low iterations rejected").

let key be Crypto.new_key().
let nonce be Crypto.new_nonce().
let sealed be Crypto.seal(key, "secret message", "header").
expect(Crypto.open(key, sealed) == "secret message", "seal/open roundtrip").
let nonce2 be Crypto.new_nonce().
let ct be to_text(sealed["ciphertext"]).
let tag be to_text(sealed["tag"]).
let aad be to_text(sealed["aad"]).
let bad be true.
attempt
  let x be Crypto.aes_decrypt(key, nonce2, ct, tag, aad).
  set bad to false.
rescue e as Error
  set bad to true.
end
expect(bad, "wrong nonce rejected").

let t1 be Crypto.token(16).
let t2 be Crypto.token(16).
expect(t1 != t2, "tokens differ").
expect(len(t1) >= 22, "token length").
expect(Crypto.base64_decode(Crypto.base64_encode("hello world")) == "hello world", "base64 roundtrip").
expect(Crypto.hex_encode("AB") == "4142", "hex encode").
expect(Crypto.hex_decode("4142") == "AB", "hex decode").
print("crypto_test: all assertions passed").
