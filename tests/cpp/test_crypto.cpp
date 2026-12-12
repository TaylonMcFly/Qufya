#include "tests/cpp/test_harness.hpp"
#include "core/crypto/crypto.hpp"

#include <array>
#include <cstring>

using namespace aidu::crypto;

AIDU_TEST(sha256_nist_vector) {
    auto d = sha256_str("abc");
    AIDU_ASSERT(to_hex(d) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

AIDU_TEST(x25519_rfc7748_vector) {
    // RFC 7748 Section 5.2 Alice & Bob
    auto a_priv_v = from_hex("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a");
    auto b_priv_v = from_hex("5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb");
    X25519Key a_priv{}, b_priv{};
    std::memcpy(a_priv.data(), a_priv_v.data(), 32);
    std::memcpy(b_priv.data(), b_priv_v.data(), 32);

    auto a_pub = x25519_public_from_private(a_priv);
    auto b_pub = x25519_public_from_private(b_priv);
    AIDU_ASSERT(to_hex(a_pub) == "8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a");
    AIDU_ASSERT(to_hex(b_pub) == "de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f");

    auto ss_a = x25519_scalarmult(a_priv, b_pub);
    auto ss_b = x25519_scalarmult(b_priv, a_pub);
    AIDU_ASSERT(ss_a == ss_b);
    AIDU_ASSERT(to_hex(ss_a) == "4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742");
}

AIDU_TEST(ed25519_rfc8032_vector1) {
    // RFC 8032 Section 7.1 TEST 1 (empty message)
    auto seed_v = from_hex("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60");
    std::array<uint8_t, 32> seed{};
    std::memcpy(seed.data(), seed_v.data(), 32);

    Ed25519PublicKey pub{};
    Ed25519SecretKey sec{};
    ed25519_keypair_from_seed(seed, pub, sec);
    AIDU_ASSERT(to_hex(pub) == "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a");

    auto sig = ed25519_sign({}, sec);
    AIDU_ASSERT(to_hex(sig) ==
        "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
        "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b");
    AIDU_ASSERT(ed25519_verify({}, sig, pub));

    uint8_t bad_msg[1] = {0x42};
    AIDU_ASSERT(!ed25519_verify(bad_msg, sig, pub));
}

AIDU_TEST(xchacha20_poly1305_roundtrip_and_tamper) {
    std::array<uint8_t, 32> key{};
    std::array<uint8_t, 24> nonce{};
    AIDU_ASSERT(random_bytes(key));
    AIDU_ASSERT(random_bytes(nonce));

    std::string msg = "AiDualOS zero-trust relay payload";
    std::string aad = "task-123";
    auto ct = xchacha20_poly1305_encrypt(
        key, nonce,
        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(aad.data()), aad.size()),
        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(msg.data()), msg.size()));

    std::vector<uint8_t> pt;
    AIDU_ASSERT(xchacha20_poly1305_decrypt(
        key, nonce,
        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(aad.data()), aad.size()),
        ct, pt));
    AIDU_ASSERT(std::string(pt.begin(), pt.end()) == msg);

    ct[0] ^= 0x01;
    AIDU_ASSERT(!xchacha20_poly1305_decrypt(
        key, nonce,
        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(aad.data()), aad.size()),
        ct, pt));
}
