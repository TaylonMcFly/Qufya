#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace aidu::crypto {

using Sha256Digest = std::array<uint8_t, 32>;
using Sha512Digest = std::array<uint8_t, 64>;
using Ed25519PublicKey = std::array<uint8_t, 32>;
using Ed25519SecretKey = std::array<uint8_t, 64>; // seed(32) || pub(32)
using Ed25519Signature = std::array<uint8_t, 64>;
using X25519Key = std::array<uint8_t, 32>;

// CSPRNG
bool random_bytes(std::span<uint8_t> out);

// Hex / Base64 helpers
std::string to_hex(std::span<const uint8_t> data);
std::vector<uint8_t> from_hex(std::string_view hex);

// Hashing & MAC
Sha256Digest sha256(std::span<const uint8_t> data);
Sha256Digest sha256_str(std::string_view text);
std::string sha256_hex(std::span<const uint8_t> data);
Sha512Digest sha512(std::span<const uint8_t> data);
Sha256Digest hmac_sha256(std::span<const uint8_t> key, std::span<const uint8_t> data);

// Constant-time comparison
bool constant_time_eq(std::span<const uint8_t> a, std::span<const uint8_t> b);

// X25519 (RFC 7748)
X25519Key x25519_public_from_private(const X25519Key& priv);
X25519Key x25519_scalarmult(const X25519Key& scalar, const X25519Key& u_coord);

// Ed25519 (RFC 8032)
void ed25519_keypair_from_seed(const std::array<uint8_t, 32>& seed,
                               Ed25519PublicKey& pub_out,
                               Ed25519SecretKey& sec_out);
Ed25519Signature ed25519_sign(std::span<const uint8_t> message,
                              const Ed25519SecretKey& sec);
bool ed25519_verify(std::span<const uint8_t> message,
                    const Ed25519Signature& sig,
                    const Ed25519PublicKey& pub);

// ChaCha20-Poly1305 & XChaCha20-Poly1305 (RFC 8439 + HChaCha20)
std::vector<uint8_t> chacha20_poly1305_encrypt(
    std::span<const uint8_t, 32> key,
    std::span<const uint8_t, 12> nonce,
    std::span<const uint8_t> aad,
    std::span<const uint8_t> plaintext);

bool chacha20_poly1305_decrypt(
    std::span<const uint8_t, 32> key,
    std::span<const uint8_t, 12> nonce,
    std::span<const uint8_t> aad,
    std::span<const uint8_t> ciphertext_and_tag,
    std::vector<uint8_t>& plaintext_out);

std::vector<uint8_t> xchacha20_poly1305_encrypt(
    std::span<const uint8_t, 32> key,
    std::span<const uint8_t, 24> nonce,
    std::span<const uint8_t> aad,
    std::span<const uint8_t> plaintext);

bool xchacha20_poly1305_decrypt(
    std::span<const uint8_t, 32> key,
    std::span<const uint8_t, 24> nonce,
    std::span<const uint8_t> aad,
    std::span<const uint8_t> ciphertext_and_tag,
    std::vector<uint8_t>& plaintext_out);

} // namespace aidu::crypto
