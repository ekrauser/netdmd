#include "netdmd/ha/esphome/noise.h"

#include <cstring>

#include "monocypher.h"

namespace netdmd {
namespace ha {
namespace noise {

const char kProtocolName[] = "Noise_NNpsk0_25519_ChaChaPoly_SHA256";

// ---- SHA-256 (FIPS 180-4) ----------------------------------------------

namespace {

const std::uint32_t kRound[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

std::uint32_t rotr(std::uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

}  // namespace

Sha256::Sha256()
    : h_{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab,
         0x5be0cd19} {}

void Sha256::block(const std::uint8_t* p) {
  std::uint32_t w[64];
  for (int i = 0; i < 16; ++i) {
    w[i] = static_cast<std::uint32_t>(p[4 * i]) << 24 | static_cast<std::uint32_t>(p[4 * i + 1]) << 16 |
           static_cast<std::uint32_t>(p[4 * i + 2]) << 8 | p[4 * i + 3];
  }
  for (int i = 16; i < 64; ++i) {
    const std::uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
    const std::uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }
  std::uint32_t a = h_[0], b = h_[1], c = h_[2], d = h_[3];
  std::uint32_t e = h_[4], f = h_[5], g = h_[6], h = h_[7];
  for (int i = 0; i < 64; ++i) {
    const std::uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
    const std::uint32_t t1 = h + s1 + ((e & f) ^ (~e & g)) + kRound[i] + w[i];
    const std::uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
    const std::uint32_t t2 = s0 + ((a & b) ^ (a & c) ^ (b & c));
    h = g;
    g = f;
    f = e;
    e = d + t1;
    d = c;
    c = b;
    b = a;
    a = t1 + t2;
  }
  h_[0] += a;
  h_[1] += b;
  h_[2] += c;
  h_[3] += d;
  h_[4] += e;
  h_[5] += f;
  h_[6] += g;
  h_[7] += h;
  crypto_wipe(w, sizeof(w));
}

void Sha256::update(const void* data, std::size_t len) {
  const std::uint8_t* p = static_cast<const std::uint8_t*>(data);
  std::size_t used = static_cast<std::size_t>(total_ % 64);
  total_ += len;
  while (len != 0) {
    std::size_t n = 64 - used;
    if (n > len) n = len;
    std::memcpy(buf_ + used, p, n);
    p += n;
    len -= n;
    used += n;
    if (used == 64) {
      block(buf_);
      used = 0;
    }
  }
}

void Sha256::finish(std::uint8_t out[kHashBytes]) {
  const std::uint64_t bits = total_ * 8;
  static const std::uint8_t kPad[64] = {0x80};
  const std::size_t used = static_cast<std::size_t>(total_ % 64);
  update(kPad, used < 56 ? 56 - used : 120 - used);
  std::uint8_t length[8];
  for (int i = 0; i < 8; ++i) length[i] = static_cast<std::uint8_t>(bits >> (56 - 8 * i));
  update(length, sizeof(length));
  for (int i = 0; i < 8; ++i) {
    out[4 * i] = static_cast<std::uint8_t>(h_[i] >> 24);
    out[4 * i + 1] = static_cast<std::uint8_t>(h_[i] >> 16);
    out[4 * i + 2] = static_cast<std::uint8_t>(h_[i] >> 8);
    out[4 * i + 3] = static_cast<std::uint8_t>(h_[i]);
  }
  crypto_wipe(buf_, sizeof(buf_));
  crypto_wipe(h_, sizeof(h_));
}

// ---- HMAC and Noise's HKDF ---------------------------------------------

void hmacSha256(const std::uint8_t* key, std::size_t key_len, const std::uint8_t* data,
                std::size_t len, std::uint8_t out[kHashBytes]) {
  std::uint8_t pad[64] = {0};
  if (key_len > sizeof(pad)) {
    Sha256 k;
    k.update(key, key_len);
    k.finish(pad);
  } else if (key_len != 0) {
    std::memcpy(pad, key, key_len);
  }
  for (std::uint8_t& b : pad) b ^= 0x36;
  Sha256 inner;
  inner.update(pad, sizeof(pad));
  inner.update(data, len);
  std::uint8_t digest[kHashBytes];
  inner.finish(digest);
  for (std::uint8_t& b : pad) b ^= 0x36 ^ 0x5c;
  Sha256 outer;
  outer.update(pad, sizeof(pad));
  outer.update(digest, sizeof(digest));
  outer.finish(out);
  crypto_wipe(pad, sizeof(pad));
  crypto_wipe(digest, sizeof(digest));
}

namespace {

// HKDF(ck, input) with two or three outputs (Noise, 4.3). out1 may be ck;
// out3 may be null.
void hkdf(const std::uint8_t ck[kHashBytes], const std::uint8_t* input, std::size_t len,
          std::uint8_t* out1, std::uint8_t* out2, std::uint8_t* out3) {
  std::uint8_t temp[kHashBytes];
  std::uint8_t t[kHashBytes + 1];
  hmacSha256(ck, kHashBytes, input, len, temp);
  t[0] = 1;
  hmacSha256(temp, kHashBytes, t, 1, t);
  std::memcpy(out1, t, kHashBytes);
  t[kHashBytes] = 2;
  hmacSha256(temp, kHashBytes, t, kHashBytes + 1, t);
  std::memcpy(out2, t, kHashBytes);
  if (out3 != nullptr) {
    t[kHashBytes] = 3;
    hmacSha256(temp, kHashBytes, t, kHashBytes + 1, t);
    std::memcpy(out3, t, kHashBytes);
  }
  crypto_wipe(temp, sizeof(temp));
  crypto_wipe(t, sizeof(t));
}

void mixHash(std::uint8_t h[kHashBytes], const std::uint8_t* data, std::size_t len) {
  Sha256 s;
  s.update(h, kHashBytes);
  s.update(data, len);
  s.finish(h);
}

// The tag of RFC 8439, 2.8: over the additional data and the ciphertext,
// each padded to 16 bytes, and both lengths.
void aeadTag(const std::uint8_t key[kKeyBytes], const std::uint8_t nonce[12],
             const std::uint8_t* ad, std::size_t ad_len, const std::uint8_t* data,
             std::size_t len, std::uint8_t tag[kTagBytes]) {
  static const std::uint8_t kZero[16] = {0};
  std::uint8_t one_time[64];
  crypto_chacha20_ietf(one_time, nullptr, sizeof(one_time), key, nonce, 0);
  crypto_poly1305_ctx ctx;
  crypto_poly1305_init(&ctx, one_time);
  if (ad_len != 0) crypto_poly1305_update(&ctx, ad, ad_len);
  crypto_poly1305_update(&ctx, kZero, (16 - ad_len % 16) % 16);
  if (len != 0) crypto_poly1305_update(&ctx, data, len);
  crypto_poly1305_update(&ctx, kZero, (16 - len % 16) % 16);
  std::uint8_t lengths[16];
  for (int i = 0; i < 8; ++i) {
    lengths[i] = static_cast<std::uint8_t>(static_cast<std::uint64_t>(ad_len) >> (8 * i));
    lengths[8 + i] = static_cast<std::uint8_t>(static_cast<std::uint64_t>(len) >> (8 * i));
  }
  crypto_poly1305_update(&ctx, lengths, sizeof(lengths));
  crypto_poly1305_final(&ctx, tag);
  crypto_wipe(one_time, sizeof(one_time));
}

void makeNonce(std::uint64_t n, std::uint8_t nonce[12]) {
  std::memset(nonce, 0, 4);
  for (int i = 0; i < 8; ++i) nonce[4 + i] = static_cast<std::uint8_t>(n >> (8 * i));
}

}  // namespace

// ---- ChaCha20-Poly1305 --------------------------------------------------

void seal(const std::uint8_t key[kKeyBytes], std::uint64_t n, const std::uint8_t* ad,
          std::size_t ad_len, std::uint8_t* data, std::size_t len, std::uint8_t tag[kTagBytes]) {
  std::uint8_t nonce[12];
  makeNonce(n, nonce);
  if (len != 0) crypto_chacha20_ietf(data, data, len, key, nonce, 1);
  aeadTag(key, nonce, ad, ad_len, data, len, tag);
}

bool open(const std::uint8_t key[kKeyBytes], std::uint64_t n, const std::uint8_t* ad,
          std::size_t ad_len, std::uint8_t* data, std::size_t len,
          const std::uint8_t tag[kTagBytes]) {
  std::uint8_t nonce[12];
  makeNonce(n, nonce);
  std::uint8_t want[kTagBytes];
  aeadTag(key, nonce, ad, ad_len, data, len, want);
  const bool ok = crypto_verify16(want, tag) == 0;
  crypto_wipe(want, sizeof(want));
  if (ok && len != 0) crypto_chacha20_ietf(data, data, len, key, nonce, 1);
  return ok;
}

// ---- the handshake ------------------------------------------------------

void begin(const std::uint8_t* hello, std::size_t hello_len, std::uint8_t h[kHashBytes]) {
  // The name is longer than a hash, so h starts as its hash (Noise, 5.2).
  Sha256 name;
  name.update(kProtocolName, sizeof(kProtocolName) - 1);
  name.finish(h);
  // MixHash(prologue).
  const std::uint8_t length[2] = {static_cast<std::uint8_t>(hello_len >> 8),
                                  static_cast<std::uint8_t>(hello_len)};
  Sha256 s;
  s.update(h, kHashBytes);
  s.update("NoiseAPIInit", 12);
  s.update(length, sizeof(length));
  if (hello_len != 0) s.update(hello, hello_len);
  s.finish(h);
}

Result respond(std::uint8_t h[kHashBytes], const std::uint8_t psk[kKeyBytes],
               const std::uint8_t message[kHandshakeBytes], Random& random,
               std::uint8_t reply[kHandshakeBytes], CipherState& from_client,
               CipherState& to_client) {
  // The chaining key starts as h before the prologue: the hash of the name.
  std::uint8_t ck[kHashBytes];
  std::uint8_t k[kHashBytes];
  std::uint8_t temp[kHashBytes];
  std::uint8_t tag[kTagBytes];
  std::uint8_t secret[kKeyBytes];
  Sha256 name;
  name.update(kProtocolName, sizeof(kProtocolName) - 1);
  name.finish(ck);

  Result result = Result::BadKey;
  do {
    // -> psk, e
    hkdf(ck, psk, kKeyBytes, ck, temp, k);  // MixKeyAndHash(psk)
    mixHash(h, temp, kHashBytes);
    const std::uint8_t* re = message;
    mixHash(h, re, 32);
    hkdf(ck, re, 32, ck, k, nullptr);  // e is mixed into the key in PSK modes
    std::memcpy(tag, message + 32, kTagBytes);
    if (!open(k, 0, h, kHashBytes, nullptr, 0, tag)) break;
    mixHash(h, message + 32, kTagBytes);

    // <- e, ee
    if (!random.fill(secret, sizeof(secret))) {
      result = Result::NoRandom;
      break;
    }
    crypto_x25519_public_key(reply, secret);
    mixHash(h, reply, 32);
    hkdf(ck, reply, 32, ck, k, nullptr);
    crypto_x25519(temp, secret, re);
    // A public key of low order gives an all-zero result whatever the secret
    // is. No honest client sends one.
    if (isZero(temp)) break;
    hkdf(ck, temp, 32, ck, k, nullptr);
    seal(k, 0, h, kHashBytes, nullptr, 0, reply + 32);

    // Split(): the first key is the initiator's sending key.
    hkdf(ck, nullptr, 0, from_client.key, to_client.key, nullptr);
    from_client.n = 0;
    to_client.n = 0;
    result = Result::Ok;
  } while (false);

  crypto_wipe(h, kHashBytes);
  crypto_wipe(ck, sizeof(ck));
  crypto_wipe(k, sizeof(k));
  crypto_wipe(temp, sizeof(temp));
  crypto_wipe(secret, sizeof(secret));
  return result;
}

// ---- keys ----------------------------------------------------------------

bool decodeKey(const std::uint8_t* text, std::size_t len, std::uint8_t key[kKeyBytes]) {
  if (text == nullptr || len != 44 || text[43] != '=') return false;
  std::uint32_t bits = 0;
  int have = 0;
  std::size_t out = 0;
  bool ok = true;
  for (std::size_t i = 0; i < 43; ++i) {
    const std::uint8_t c = text[i];
    std::uint32_t v = 0;
    if (c >= 'A' && c <= 'Z') v = c - 'A';
    else if (c >= 'a' && c <= 'z') v = c - 'a' + 26u;
    else if (c >= '0' && c <= '9') v = c - '0' + 52u;
    else if (c == '+') v = 62;
    else if (c == '/') v = 63;
    else ok = false;
    bits = bits << 6 | v;
    have += 6;
    if (have >= 8) {
      have -= 8;
      key[out++] = static_cast<std::uint8_t>(bits >> have);
    }
  }
  // 43 characters carry 258 bits: the last two must be zero.
  if (!ok || (bits & 3u) != 0) {
    crypto_wipe(key, kKeyBytes);
    return false;
  }
  return true;
}

bool isZero(const std::uint8_t key[kKeyBytes]) {
  std::uint8_t any = 0;
  for (std::size_t i = 0; i < kKeyBytes; ++i) any |= key[i];
  return any == 0;
}

}  // namespace noise
}  // namespace ha
}  // namespace netdmd
