// The encrypted transport of the ESPHome native API: the responder's side of
// Noise_NNpsk0_25519_ChaChaPoly_SHA256, and what a device needs around it.
//
// Written from the Noise specification, revision 34
// (https://noiseprotocol.org/noise.html), RFC 8439 (ChaCha20-Poly1305), RFC
// 5869 (HKDF) and FIPS 180-4 (SHA-256). X25519, ChaCha20 and Poly1305 are
// Monocypher's (lib/monocypher). No heap, no I/O.
//
// Order of work in the handshake: a client proves that it has the key before
// any elliptic curve arithmetic is done for it. A stranger costs the main
// loop a few hashes, not two X25519 operations.
#pragma once

#include <cstddef>
#include <cstdint>

namespace netdmd {
namespace ha {

// Where random numbers come from: a hardware generator on the board.
class Random {
 public:
  virtual ~Random() = default;
  // False if it cannot vouch for the bytes. The connection is then refused:
  // there is no fallback to a weaker source.
  virtual bool fill(std::uint8_t* out, std::size_t len) = 0;
};

// Where the encryption key is kept across power cycles.
class KeyStore {
 public:
  virtual ~KeyStore() = default;
  // False: no key is set.
  virtual bool load(std::uint8_t key[32]) = 0;
  // Each returns true only once the change would survive a power cut.
  virtual bool save(const std::uint8_t key[32]) = 0;
  virtual bool erase() = 0;
};

namespace noise {

constexpr std::size_t kKeyBytes = 32;
constexpr std::size_t kHashBytes = 32;
constexpr std::size_t kTagBytes = 16;
// Both handshake messages: an ephemeral public key and the tag of an empty
// payload.
constexpr std::size_t kHandshakeBytes = 48;

// The protocol's name, also the value of the discovery record.
extern const char kProtocolName[];

class Sha256 {
 public:
  Sha256();
  void update(const void* data, std::size_t len);
  void finish(std::uint8_t out[kHashBytes]);

 private:
  void block(const std::uint8_t* p);
  std::uint32_t h_[8];
  std::uint64_t total_ = 0;
  std::uint8_t buf_[64];
};

void hmacSha256(const std::uint8_t* key, std::size_t key_len, const std::uint8_t* data,
                std::size_t len, std::uint8_t out[kHashBytes]);

// ChaCha20-Poly1305 with Noise's nonce: 32 zero bits, then n little endian.
// Both work in place. open() leaves the data alone and returns false if the
// tag does not match.
void seal(const std::uint8_t key[kKeyBytes], std::uint64_t n, const std::uint8_t* ad,
          std::size_t ad_len, std::uint8_t* data, std::size_t len, std::uint8_t tag[kTagBytes]);
bool open(const std::uint8_t key[kKeyBytes], std::uint64_t n, const std::uint8_t* ad,
          std::size_t ad_len, std::uint8_t* data, std::size_t len,
          const std::uint8_t tag[kTagBytes]);

// One direction of an established session. n counts messages; the owner adds
// one for each message that was opened, or that really left.
struct CipherState {
  std::uint8_t key[kKeyBytes];
  std::uint64_t n;
};

// The handshake hash after the prologue. ESPHome's prologue is
// "NoiseAPIInit", then the length (two bytes, high first) and the content of
// the client's hello frame.
void begin(const std::uint8_t* hello, std::size_t hello_len, std::uint8_t h[kHashBytes]);

enum class Result : std::uint8_t {
  Ok,
  BadKey,    // the client has another key, or the message was altered
  NoRandom,  // Random::fill() failed
};

// Answers the client's handshake message. h is begin()'s result and is
// consumed. On Ok, reply is to be sent and the two states are ready:
// from_client opens what the client sends, to_client seals what goes back.
Result respond(std::uint8_t h[kHashBytes], const std::uint8_t psk[kKeyBytes],
               const std::uint8_t message[kHandshakeBytes], Random& random,
               std::uint8_t reply[kHandshakeBytes], CipherState& from_client,
               CipherState& to_client);

// Decodes exactly 44 characters of base64 with one "=" at the end, which is
// how Home Assistant sends a key. False for anything else.
bool decodeKey(const std::uint8_t* text, std::size_t len, std::uint8_t key[kKeyBytes]);

bool isZero(const std::uint8_t key[kKeyBytes]);

}  // namespace noise
}  // namespace ha
}  // namespace netdmd
