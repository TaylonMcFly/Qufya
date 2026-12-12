#include "core/crypto/crypto.hpp"

#include <algorithm>
#include <cstring>
#include <stdexcept>

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace aidu::crypto {

namespace {

inline uint32_t load32_le(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline void store32_le(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xff);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xff);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xff);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xff);
}

inline uint32_t load32_be(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

inline void store32_be(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>((v >> 24) & 0xff);
    p[1] = static_cast<uint8_t>((v >> 16) & 0xff);
    p[2] = static_cast<uint8_t>((v >> 8) & 0xff);
    p[3] = static_cast<uint8_t>(v & 0xff);
}

inline uint64_t load64_be(const uint8_t* p) {
    return (static_cast<uint64_t>(load32_be(p)) << 32) | load32_be(p + 4);
}

inline void store64_be(uint8_t* p, uint64_t v) {
    store32_be(p, static_cast<uint32_t>(v >> 32));
    store32_be(p + 4, static_cast<uint32_t>(v & 0xffffffffULL));
}

inline void store64_le(uint8_t* p, uint64_t v) {
    store32_le(p, static_cast<uint32_t>(v & 0xffffffffULL));
    store32_le(p + 4, static_cast<uint32_t>(v >> 32));
}

inline uint32_t rotl32(uint32_t x, int n) {
    return (x << n) | (x >> (32 - n));
}

inline uint32_t rotr32(uint32_t x, int n) {
    return (x >> n) | (x << (32 - n));
}

inline uint64_t rotr64(uint64_t x, int n) {
    return (x >> n) | (x << (64 - n));
}

// ---- SHA-256 ----
constexpr uint32_t kSha256K[64] = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
    0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
    0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
    0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U, 0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
};

struct Sha256Ctx {
    uint32_t state[8] = {
        0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
        0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U
    };
    uint64_t bitlen = 0;
    uint8_t buf[64]{};
    size_t buflen = 0;

    void transform(const uint8_t block[64]) {
        uint32_t w[64];
        for (int i = 0; i < 16; ++i) w[i] = load32_be(block + i * 4);
        for (int i = 16; i < 64; ++i) {
            uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
        uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
        for (int i = 0; i < 64; ++i) {
            uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
            uint32_t ch = (e & f) ^ ((~e) & g);
            uint32_t temp1 = h + S1 + ch + kSha256K[i] + w[i];
            uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t temp2 = S0 + maj;
            h = g; g = f; f = e; e = d + temp1;
            d = c; c = b; b = a; a = temp1 + temp2;
        }
        state[0] += a; state[1] += b; state[2] += c; state[3] += d;
        state[4] += e; state[5] += f; state[6] += g; state[7] += h;
    }

    void update(std::span<const uint8_t> data) {
        for (uint8_t byte : data) {
            buf[buflen++] = byte;
            if (buflen == 64) {
                transform(buf);
                bitlen += 512;
                buflen = 0;
            }
        }
    }

    Sha256Digest finish() {
        uint64_t total_bits = bitlen + static_cast<uint64_t>(buflen) * 8ULL;
        buf[buflen++] = 0x80;
        if (buflen > 56) {
            while (buflen < 64) buf[buflen++] = 0;
            transform(buf);
            buflen = 0;
        }
        while (buflen < 56) buf[buflen++] = 0;
        store64_be(buf + 56, total_bits);
        transform(buf);
        Sha256Digest out{};
        for (int i = 0; i < 8; ++i) store32_be(out.data() + i * 4, state[i]);
        return out;
    }
};

// ---- SHA-512 (RFC 6234, needed for Ed25519) ----
constexpr uint64_t kSha512K[80] = {
    0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL, 0xb5c0fbcfec4d3b2fULL, 0xe9b5dba58189dbbcULL,
    0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL, 0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL,
    0xd807aa98a3030242ULL, 0x12835b0145706fbeULL, 0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
    0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL, 0x9bdc06a725c71235ULL, 0xc19bf174cf692694ULL,
    0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL, 0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL,
    0x2de92c6f592b0275ULL, 0x4a7484aa6ea6e483ULL, 0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
    0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL, 0xb00327c898fb213fULL, 0xbf597fc7beef0ee4ULL,
    0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL, 0x06ca6351e003826fULL, 0x142929670a0e6e70ULL,
    0x27b70a8546d22ffcULL, 0x2e1b21385c26c926ULL, 0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
    0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL, 0x81c2c92e47edaee6ULL, 0x92722c851482353bULL,
    0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL, 0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL,
    0xd192e819d6ef5218ULL, 0xd69906245565a910ULL, 0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
    0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL, 0x2748774cdf8eeb99ULL, 0x34b0bcb5e19b48a8ULL,
    0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL, 0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL,
    0x748f82ee5defb2fcULL, 0x78a5636f43172f60ULL, 0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
    0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL, 0xbef9a3f7b2c67915ULL, 0xc67178f2e372532bULL,
    0xca273eceea26619cULL, 0xd186b8c721c0c207ULL, 0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL,
    0x06f067aa72176fbaULL, 0x0a637dc5a2c898a6ULL, 0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
    0x28db77f523047d84ULL, 0x32caab7b40c72493ULL, 0x3c9ebe0a15c9bebcULL, 0x431d67c49c100d4cULL,
    0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL, 0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL
};

struct Sha512Ctx {
    uint64_t state[8] = {
        0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL, 0x3c6ef372fe94f82bULL, 0xa54ff53a5f1d36f1ULL,
        0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL, 0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL
    };
    uint64_t lo_len = 0;
    uint64_t hi_len = 0;
    uint8_t buf[128]{};
    size_t buflen = 0;

    void transform(const uint8_t block[128]) {
        uint64_t w[80];
        for (int i = 0; i < 16; ++i) w[i] = load64_be(block + i * 8);
        for (int i = 16; i < 80; ++i) {
            uint64_t s0 = rotr64(w[i - 15], 1) ^ rotr64(w[i - 15], 8) ^ (w[i - 15] >> 7);
            uint64_t s1 = rotr64(w[i - 2], 19) ^ rotr64(w[i - 2], 61) ^ (w[i - 2] >> 6);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint64_t a = state[0], b = state[1], c = state[2], d = state[3];
        uint64_t e = state[4], f = state[5], g = state[6], h = state[7];
        for (int i = 0; i < 80; ++i) {
            uint64_t S1 = rotr64(e, 14) ^ rotr64(e, 18) ^ rotr64(e, 41);
            uint64_t ch = (e & f) ^ ((~e) & g);
            uint64_t temp1 = h + S1 + ch + kSha512K[i] + w[i];
            uint64_t S0 = rotr64(a, 28) ^ rotr64(a, 34) ^ rotr64(a, 39);
            uint64_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint64_t temp2 = S0 + maj;
            h = g; g = f; f = e; e = d + temp1;
            d = c; c = b; b = a; a = temp1 + temp2;
        }
        state[0] += a; state[1] += b; state[2] += c; state[3] += d;
        state[4] += e; state[5] += f; state[6] += g; state[7] += h;
    }

    void add_bits(uint64_t bits) {
        uint64_t prev = lo_len;
        lo_len += bits;
        if (lo_len < prev) ++hi_len;
    }

    void update(std::span<const uint8_t> data) {
        for (uint8_t byte : data) {
            buf[buflen++] = byte;
            if (buflen == 128) {
                transform(buf);
                add_bits(1024);
                buflen = 0;
            }
        }
    }

    Sha512Digest finish() {
        add_bits(static_cast<uint64_t>(buflen) * 8ULL);
        buf[buflen++] = 0x80;
        if (buflen > 112) {
            while (buflen < 128) buf[buflen++] = 0;
            transform(buf);
            buflen = 0;
        }
        while (buflen < 112) buf[buflen++] = 0;
        store64_be(buf + 112, hi_len);
        store64_be(buf + 120, lo_len);
        transform(buf);
        Sha512Digest out{};
        for (int i = 0; i < 8; ++i) store64_be(out.data() + i * 8, state[i]);
        return out;
    }
};

// ---- Curve25519 / Ed25519 Field & Group Arithmetic (TweetNaCl 16x16-bit-limb gf) ----
using gf = int64_t[16];

constexpr gf kGf0 = {0};
constexpr gf kGf1 = {1};
constexpr gf kD   = {0x78a3, 0x1359, 0x4dca, 0x75eb, 0xd8ab, 0x4141, 0x0a4d, 0x0070,
                     0xe898, 0x7779, 0x4079, 0x8cc7, 0xfe73, 0x2b6f, 0x6cee, 0x5203};
constexpr gf kD2  = {0xf159, 0x26b2, 0x9b94, 0xebd6, 0xb156, 0x8283, 0x149a, 0x00e0,
                     0xd130, 0xeef3, 0x80f2, 0x198e, 0xfce7, 0x56df, 0xd9dc, 0x2406};
constexpr gf kX   = {0xd51a, 0x8f25, 0x2d60, 0xc956, 0xa7b2, 0x9525, 0xc760, 0x692c,
                     0xdc5c, 0xfdd6, 0xe231, 0xc0a4, 0x53fe, 0xcd6e, 0x36d3, 0x2169};
constexpr gf kY   = {0x6658, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666,
                     0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666};
constexpr gf kI   = {0xa0b0, 0x4a0e, 0x1b27, 0xc4ee, 0xe478, 0xad2f, 0x1806, 0x2f43,
                     0xd7a7, 0x3dfb, 0x0099, 0x2b4d, 0xdf0b, 0x4fc1, 0x2480, 0x2b83};
constexpr gf k121665 = {0xdb41, 1};

void set25519(gf r, const gf a) {
    for (int i = 0; i < 16; ++i) r[i] = a[i];
}

void car25519(gf o) {
    for (int i = 0; i < 16; ++i) {
        o[i] += (1LL << 16);
        int64_t c = o[i] >> 16;
        o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
        o[i] -= c << 16;
    }
}

void sel25519(gf p, gf q, int b) {
    int64_t c = ~(b - 1);
    for (int i = 0; i < 16; ++i) {
        int64_t t = c & (p[i] ^ q[i]);
        p[i] ^= t;
        q[i] ^= t;
    }
}

void pack25519(uint8_t* o, const gf n) {
    gf m, t;
    for (int i = 0; i < 16; ++i) t[i] = n[i];
    car25519(t);
    car25519(t);
    car25519(t);
    for (int j = 0; j < 2; ++j) {
        m[0] = t[0] - 0xffed;
        for (int i = 1; i < 15; ++i) {
            m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xffff;
        }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        int b = static_cast<int>((m[15] >> 16) & 1);
        m[14] &= 0xffff;
        sel25519(t, m, 1 - b);
    }
    for (int i = 0; i < 16; ++i) {
        o[2 * i] = static_cast<uint8_t>(t[i] & 0xff);
        o[2 * i + 1] = static_cast<uint8_t>(t[i] >> 8);
    }
}

int neq25519(const gf a, const gf b) {
    uint8_t c[32], d[32];
    pack25519(c, a);
    pack25519(d, b);
    return !constant_time_eq(c, d);
}

int par25519(const gf a) {
    uint8_t d[32];
    pack25519(d, a);
    return d[0] & 1;
}

void unpack25519(gf o, const uint8_t* n) {
    for (int i = 0; i < 16; ++i) {
        o[i] = static_cast<int64_t>(n[2 * i]) + (static_cast<int64_t>(n[2 * i + 1]) << 8);
    }
    o[15] &= 0x7fff;
}

void A(gf o, const gf a, const gf b) {
    for (int i = 0; i < 16; ++i) o[i] = a[i] + b[i];
}

void Z(gf o, const gf a, const gf b) {
    for (int i = 0; i < 16; ++i) o[i] = a[i] - b[i];
}

void M(gf o, const gf a, const gf b) {
    int64_t t[31]{};
    for (int i = 0; i < 16; ++i) {
        for (int j = 0; j < 16; ++j) t[i + j] += a[i] * b[j];
    }
    for (int i = 0; i < 15; ++i) t[i] += 38 * t[i + 16];
    for (int i = 0; i < 16; ++i) o[i] = t[i];
    car25519(o);
    car25519(o);
}

void S(gf o, const gf a) { M(o, a, a); }

void inv25519(gf o, const gf i) {
    gf c;
    for (int a = 0; a < 16; ++a) c[a] = i[a];
    for (int a = 253; a >= 0; --a) {
        S(c, c);
        if (a != 2 && a != 4) M(c, c, i);
    }
    for (int a = 0; a < 16; ++a) o[a] = c[a];
}

void pow2523(gf o, const gf i) {
    gf c;
    for (int a = 0; a < 16; ++a) c[a] = i[a];
    for (int a = 250; a >= 0; --a) {
        S(c, c);
        if (a != 1) M(c, c, i);
    }
    for (int a = 0; a < 16; ++a) o[a] = c[a];
}

void add(gf p[4], gf q[4]) {
    gf a, b, c, d, t, e, f, g, h;
    Z(a, p[1], p[0]);
    Z(t, q[1], q[0]);
    M(a, a, t);
    A(b, p[0], p[1]);
    A(t, q[0], q[1]);
    M(b, b, t);
    M(c, p[3], q[3]);
    M(c, c, kD2);
    M(d, p[2], q[2]);
    A(d, d, d);
    Z(e, b, a);
    Z(f, d, c);
    A(g, d, c);
    A(h, b, a);
    M(p[0], e, f);
    M(p[1], h, g);
    M(p[2], g, f);
    M(p[3], e, h);
}

void cswap(gf p[4], gf q[4], uint8_t b) {
    for (int i = 0; i < 4; ++i) sel25519(p[i], q[i], b);
}

void pack(uint8_t* r, gf p[4]) {
    gf tx, ty, zi;
    inv25519(zi, p[2]);
    M(tx, p[0], zi);
    M(ty, p[1], zi);
    pack25519(r, ty);
    r[31] ^= static_cast<uint8_t>(par25519(tx) << 7);
}

void scalarmult_ed(gf p[4], gf q[4], const uint8_t* s) {
    set25519(p[0], kGf0);
    set25519(p[1], kGf1);
    set25519(p[2], kGf1);
    set25519(p[3], kGf0);
    for (int i = 255; i >= 0; --i) {
        uint8_t b = (s[i / 8] >> (i & 7)) & 1;
        cswap(p, q, b);
        add(q, p);
        add(p, p);
        cswap(p, q, b);
    }
}

void scalarbase(gf p[4], const uint8_t* s) {
    gf q[4];
    set25519(q[0], kX);
    set25519(q[1], kY);
    set25519(q[2], kGf1);
    M(q[3], kX, kY);
    scalarmult_ed(p, q, s);
}

int unpackneg(gf r[4], const uint8_t p[32]) {
    gf t, chk, num, den, den2, den4, den6;
    set25519(r[2], kGf1);
    unpack25519(r[1], p);
    S(num, r[1]);
    M(den, num, kD);
    Z(num, num, r[2]);
    A(den, r[2], den);
    S(den2, den);
    S(den4, den2);
    M(den6, den4, den2);
    M(t, den6, num);
    M(t, t, den);
    pow2523(t, t);
    M(t, t, num);
    M(t, t, den);
    M(t, t, den);
    M(r[0], t, den);
    S(chk, r[0]);
    M(chk, chk, den);
    if (neq25519(chk, num)) M(r[0], r[0], kI);
    S(chk, r[0]);
    M(chk, chk, den);
    if (neq25519(chk, num)) return -1;
    if (par25519(r[0]) == (p[31] >> 7)) Z(r[0], kGf0, r[0]);
    M(r[3], r[0], r[1]);
    return 0;
}

constexpr uint64_t kL[32] = {
    0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58, 0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x10
};

void modL(uint8_t* r, int64_t x[64]) {
    int64_t carry;
    for (int i = 63; i >= 32; --i) {
        carry = 0;
        int j = i - 32;
        int k = i - 12;
        for (; j < k; ++j) {
            x[j] += carry - 16 * x[i] * static_cast<int64_t>(kL[j - (i - 32)]);
            carry = (x[j] + 128) >> 8;
            x[j] -= carry << 8;
        }
        x[j] += carry;
        x[i] = 0;
    }
    carry = 0;
    for (int j = 0; j < 32; ++j) {
        x[j] += carry - (x[31] >> 4) * static_cast<int64_t>(kL[j]);
        carry = x[j] >> 8;
        x[j] &= 255;
    }
    for (int j = 0; j < 32; ++j) x[j] -= carry * static_cast<int64_t>(kL[j]);
    for (int i = 0; i < 32; ++i) {
        x[i + 1] += x[i] >> 8;
        r[i] = static_cast<uint8_t>(x[i] & 255);
    }
}

void reduce(uint8_t* r) {
    int64_t x[64]{};
    for (int i = 0; i < 64; ++i) x[i] = r[i];
    std::memset(r, 0, 64);
    modL(r, x);
}

// ---- ChaCha20 & Poly1305 (RFC 8439) ----
inline void quarter_round(uint32_t s[16], int a, int b, int c, int d) {
    s[a] += s[b]; s[d] = rotl32(s[d] ^ s[a], 16);
    s[c] += s[d]; s[b] = rotl32(s[b] ^ s[c], 12);
    s[a] += s[b]; s[d] = rotl32(s[d] ^ s[a], 8);
    s[c] += s[d]; s[b] = rotl32(s[b] ^ s[c], 7);
}

void chacha20_block(const uint8_t key[32], uint32_t counter, const uint8_t nonce[12], uint8_t out[64]) {
    uint32_t state[16] = {
        0x61707865U, 0x3320646eU, 0x79622d32U, 0x6b206574U,
        load32_le(key + 0), load32_le(key + 4), load32_le(key + 8), load32_le(key + 12),
        load32_le(key + 16), load32_le(key + 20), load32_le(key + 24), load32_le(key + 28),
        counter,
        load32_le(nonce + 0), load32_le(nonce + 4), load32_le(nonce + 8)
    };
    uint32_t x[16];
    std::memcpy(x, state, sizeof(x));
    for (int i = 0; i < 10; ++i) {
        quarter_round(x, 0, 4, 8, 12);
        quarter_round(x, 1, 5, 9, 13);
        quarter_round(x, 2, 6, 10, 14);
        quarter_round(x, 3, 7, 11, 15);
        quarter_round(x, 0, 5, 10, 15);
        quarter_round(x, 1, 6, 11, 12);
        quarter_round(x, 2, 7, 8, 13);
        quarter_round(x, 3, 4, 9, 14);
    }
    for (int i = 0; i < 16; ++i) store32_le(out + i * 4, x[i] + state[i]);
}

void hchacha20(const uint8_t key[32], const uint8_t nonce16[16], uint8_t out32[32]) {
    uint32_t x[16] = {
        0x61707865U, 0x3320646eU, 0x79622d32U, 0x6b206574U,
        load32_le(key + 0), load32_le(key + 4), load32_le(key + 8), load32_le(key + 12),
        load32_le(key + 16), load32_le(key + 20), load32_le(key + 24), load32_le(key + 28),
        load32_le(nonce16 + 0), load32_le(nonce16 + 4), load32_le(nonce16 + 8), load32_le(nonce16 + 12)
    };
    for (int i = 0; i < 10; ++i) {
        quarter_round(x, 0, 4, 8, 12);
        quarter_round(x, 1, 5, 9, 13);
        quarter_round(x, 2, 6, 10, 14);
        quarter_round(x, 3, 7, 11, 15);
        quarter_round(x, 0, 5, 10, 15);
        quarter_round(x, 1, 6, 11, 12);
        quarter_round(x, 2, 7, 8, 13);
        quarter_round(x, 3, 4, 9, 14);
    }
    for (int i = 0; i < 4; ++i) store32_le(out32 + i * 4, x[i]);
    for (int i = 0; i < 4; ++i) store32_le(out32 + 16 + i * 4, x[12 + i]);
}

void chacha20_xor(const uint8_t key[32], uint32_t counter, const uint8_t nonce[12],
                  std::span<const uint8_t> in, uint8_t* out) {
    uint8_t block[64];
    size_t offset = 0;
    while (offset < in.size()) {
        chacha20_block(key, counter++, nonce, block);
        size_t chunk = std::min<size_t>(64, in.size() - offset);
        for (size_t i = 0; i < chunk; ++i) out[offset + i] = in[offset + i] ^ block[i];
        offset += chunk;
    }
}

// Poly1305 (radix 2^26 limbs in uint64_t, fully portable)
struct Poly1305 {
    uint32_t r[5]{};
    uint32_t h[5]{};
    uint32_t pad[4]{};

    explicit Poly1305(const uint8_t key[32]) {
        uint32_t t0 = load32_le(key + 0) & 0x0fffffffU;
        uint32_t t1 = load32_le(key + 4) & 0x0ffffffcU;
        uint32_t t2 = load32_le(key + 8) & 0x0ffffffcU;
        uint32_t t3 = load32_le(key + 12) & 0x0ffffffcU;
        r[0] = t0 & 0x3ffffffU;
        r[1] = ((t0 >> 26) | (t1 << 6)) & 0x3ffffffU;
        r[2] = ((t1 >> 20) | (t2 << 12)) & 0x3ffffffU;
        r[3] = ((t2 >> 14) | (t3 << 18)) & 0x3ffffffU;
        r[4] = (t3 >> 8) & 0x3ffffffU;
        for (int i = 0; i < 4; ++i) pad[i] = load32_le(key + 16 + i * 4);
    }

    void block(const uint8_t* m, size_t bytes, bool final_block = false) {
        uint8_t buf[16]{};
        std::memcpy(buf, m, bytes);
        if (bytes < 16) buf[bytes] = 1;
        uint32_t hibit = (bytes == 16 && !final_block) ? (1U << 24) : (bytes == 16 ? (1U << 24) : 0U);
        if (bytes == 0) return;

        uint32_t t0 = load32_le(buf + 0);
        uint32_t t1 = load32_le(buf + 4);
        uint32_t t2 = load32_le(buf + 8);
        uint32_t t3 = load32_le(buf + 12);

        h[0] += t0 & 0x3ffffffU;
        h[1] += ((t0 >> 26) | (t1 << 6)) & 0x3ffffffU;
        h[2] += ((t1 >> 20) | (t2 << 12)) & 0x3ffffffU;
        h[3] += ((t2 >> 14) | (t3 << 18)) & 0x3ffffffU;
        h[4] += (t3 >> 8) | hibit;

        uint64_t r0 = r[0], r1 = r[1], r2 = r[2], r3 = r[3], r4 = r[4];
        uint64_t s1 = r1 * 5, s2 = r2 * 5, s3 = r3 * 5, s4 = r4 * 5;
        uint64_t h0 = h[0], h1 = h[1], h2 = h[2], h3 = h[3], h4 = h[4];

        uint64_t d0 = h0 * r0 + h1 * s4 + h2 * s3 + h3 * s2 + h4 * s1;
        uint64_t d1 = h0 * r1 + h1 * r0 + h2 * s4 + h3 * s3 + h4 * s2;
        uint64_t d2 = h0 * r2 + h1 * r1 + h2 * r0 + h3 * s4 + h4 * s3;
        uint64_t d3 = h0 * r3 + h1 * r2 + h2 * r1 + h3 * r0 + h4 * s4;
        uint64_t d4 = h0 * r4 + h1 * r3 + h2 * r2 + h3 * r1 + h4 * r0;

        uint64_t c = d0 >> 26; h[0] = static_cast<uint32_t>(d0 & 0x3ffffffU); d1 += c;
        c = d1 >> 26; h[1] = static_cast<uint32_t>(d1 & 0x3ffffffU); d2 += c;
        c = d2 >> 26; h[2] = static_cast<uint32_t>(d2 & 0x3ffffffU); d3 += c;
        c = d3 >> 26; h[3] = static_cast<uint32_t>(d3 & 0x3ffffffU); d4 += c;
        c = d4 >> 26; h[4] = static_cast<uint32_t>(d4 & 0x3ffffffU); h[0] += static_cast<uint32_t>(c * 5);
        c = h[0] >> 26; h[0] &= 0x3ffffffU; h[1] += static_cast<uint32_t>(c);
    }

    void update(std::span<const uint8_t> data) {
        size_t off = 0;
        while (off + 16 <= data.size()) {
            block(data.data() + off, 16, false);
            off += 16;
        }
        if (off < data.size()) {
            block(data.data() + off, data.size() - off, true);
        }
    }

    void update_padded16(std::span<const uint8_t> data) {
        update(data);
        size_t rem = data.size() % 16;
        if (rem != 0) {
            uint8_t zeros[16]{};
            // Feed full 16-byte padded block? Wait: Poly1305 RFC 8439 feeds aad || pad16(aad),
            // so partial aad wasn't supposed to use hibit=0! Let's feed contiguous padded stream cleanly.
            (void)zeros;
        }
    }

    std::array<uint8_t, 16> finish() {
        uint32_t c = h[1] >> 26; h[1] &= 0x3ffffffU;
        h[2] += c; c = h[2] >> 26; h[2] &= 0x3ffffffU;
        h[3] += c; c = h[3] >> 26; h[3] &= 0x3ffffffU;
        h[4] += c; c = h[4] >> 26; h[4] &= 0x3ffffffU;
        h[0] += c * 5; c = h[0] >> 26; h[0] &= 0x3ffffffU;
        h[1] += c;

        uint32_t g[5];
        g[0] = h[0] + 5; c = g[0] >> 26; g[0] &= 0x3ffffffU;
        g[1] = h[1] + c; c = g[1] >> 26; g[1] &= 0x3ffffffU;
        g[2] = h[2] + c; c = g[2] >> 26; g[2] &= 0x3ffffffU;
        g[3] = h[3] + c; c = g[3] >> 26; g[3] &= 0x3ffffffU;
        g[4] = h[4] + c - (1U << 26);

        uint32_t mask = (g[4] >> 31) - 1;
        for (int i = 0; i < 5; ++i) h[i] = (h[i] & ~mask) | (g[i] & mask);

        uint64_t f0 = (static_cast<uint64_t>(h[0]) | (static_cast<uint64_t>(h[1]) << 26)) & 0xffffffffULL;
        uint64_t f1 = ((static_cast<uint64_t>(h[1]) >> 6) | (static_cast<uint64_t>(h[2]) << 20)) & 0xffffffffULL;
        uint64_t f2 = ((static_cast<uint64_t>(h[2]) >> 12) | (static_cast<uint64_t>(h[3]) << 14)) & 0xffffffffULL;
        uint64_t f3 = ((static_cast<uint64_t>(h[3]) >> 18) | (static_cast<uint64_t>(h[4]) << 8)) & 0xffffffffULL;

        f0 += pad[0];
        f1 += pad[1] + (f0 >> 32);
        f2 += pad[2] + (f1 >> 32);
        f3 += pad[3] + (f2 >> 32);

        std::array<uint8_t, 16> tag{};
        store32_le(tag.data() + 0, static_cast<uint32_t>(f0));
        store32_le(tag.data() + 4, static_cast<uint32_t>(f1));
        store32_le(tag.data() + 8, static_cast<uint32_t>(f2));
        store32_le(tag.data() + 12, static_cast<uint32_t>(f3));
        return tag;
    }
};

std::array<uint8_t, 16> poly1305_aead_tag(const uint8_t key[32],
                                          std::span<const uint8_t> aad,
                                          std::span<const uint8_t> ct) {
    // Build RFC 8439 mac_data = aad || pad16(aad) || ct || pad16(ct) || le64(len(aad)) || le64(len(ct))
    std::vector<uint8_t> mac_data;
    size_t aad_pad = (16 - (aad.size() % 16)) % 16;
    size_t ct_pad = (16 - (ct.size() % 16)) % 16;
    mac_data.reserve(aad.size() + aad_pad + ct.size() + ct_pad + 16);
    mac_data.insert(mac_data.end(), aad.begin(), aad.end());
    mac_data.insert(mac_data.end(), aad_pad, 0);
    mac_data.insert(mac_data.end(), ct.begin(), ct.end());
    mac_data.insert(mac_data.end(), ct_pad, 0);
    uint8_t lens[16];
    store64_le(lens, static_cast<uint64_t>(aad.size()));
    store64_le(lens + 8, static_cast<uint64_t>(ct.size()));
    mac_data.insert(mac_data.end(), lens, lens + 16);

    Poly1305 p(key);
    p.update(mac_data);
    return p.finish();
}

} // namespace

bool random_bytes(std::span<uint8_t> out) {
    if (out.empty()) return true;
#ifdef _WIN32
    return BCryptGenRandom(nullptr, out.data(), static_cast<ULONG>(out.size()),
                           BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
#else
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0) return false;
    size_t off = 0;
    while (off < out.size()) {
        ssize_t n = read(fd, out.data() + off, out.size() - off);
        if (n <= 0) {
            close(fd);
            return false;
        }
        off += static_cast<size_t>(n);
    }
    close(fd);
    return true;
#endif
}

std::string to_hex(std::span<const uint8_t> data) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(data.size() * 2);
    for (uint8_t b : data) {
        out.push_back(kHex[b >> 4]);
        out.push_back(kHex[b & 0x0f]);
    }
    return out;
}

std::vector<uint8_t> from_hex(std::string_view hex) {
    if (hex.size() % 2 != 0) throw std::invalid_argument("odd hex length");
    auto nibble = [](char c) -> uint8_t {
        if (c >= '0' && c <= '9') return static_cast<uint8_t>(c - '0');
        if (c >= 'a' && c <= 'f') return static_cast<uint8_t>(c - 'a' + 10);
        if (c >= 'A' && c <= 'F') return static_cast<uint8_t>(c - 'A' + 10);
        throw std::invalid_argument("invalid hex char");
    };
    std::vector<uint8_t> out;
    out.reserve(hex.size() / 2);
    for (size_t i = 0; i < hex.size(); i += 2) {
        out.push_back(static_cast<uint8_t>((nibble(hex[i]) << 4) | nibble(hex[i + 1])));
    }
    return out;
}

Sha256Digest sha256(std::span<const uint8_t> data) {
    Sha256Ctx ctx;
    ctx.update(data);
    return ctx.finish();
}

Sha256Digest sha256_str(std::string_view text) {
    return sha256(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(text.data()), text.size()));
}

std::string sha256_hex(std::span<const uint8_t> data) {
    auto d = sha256(data);
    return to_hex(d);
}

Sha512Digest sha512(std::span<const uint8_t> data) {
    Sha512Ctx ctx;
    ctx.update(data);
    return ctx.finish();
}

Sha256Digest hmac_sha256(std::span<const uint8_t> key, std::span<const uint8_t> data) {
    uint8_t k_block[64]{};
    if (key.size() > 64) {
        auto kh = sha256(key);
        std::memcpy(k_block, kh.data(), 32);
    } else if (!key.empty()) {
        std::memcpy(k_block, key.data(), key.size());
    }
    uint8_t ipad[64], opad[64];
    for (int i = 0; i < 64; ++i) {
        ipad[i] = k_block[i] ^ 0x36;
        opad[i] = k_block[i] ^ 0x5c;
    }
    Sha256Ctx inner;
    inner.update(ipad);
    inner.update(data);
    auto ih = inner.finish();

    Sha256Ctx outer;
    outer.update(opad);
    outer.update(ih);
    return outer.finish();
}

bool constant_time_eq(std::span<const uint8_t> a, std::span<const uint8_t> b) {
    if (a.size() != b.size()) return false;
    uint8_t diff = 0;
    for (size_t i = 0; i < a.size(); ++i) diff |= static_cast<uint8_t>(a[i] ^ b[i]);
    return diff == 0;
}

X25519Key x25519_scalarmult(const X25519Key& scalar, const X25519Key& u_coord) {
    uint8_t z[32];
    std::memcpy(z, scalar.data(), 32);
    z[0] &= 248;
    z[31] = static_cast<uint8_t>((z[31] & 127) | 64);

    gf x, a, b, c, d, e, f;
    unpack25519(x, u_coord.data());
    for (int i = 0; i < 16; ++i) {
        b[i] = x[i];
        d[i] = a[i] = c[i] = 0;
    }
    a[0] = d[0] = 1;
    for (int i = 254; i >= 0; --i) {
        int r = (z[i >> 3] >> (i & 7)) & 1;
        sel25519(a, b, r);
        sel25519(c, d, r);
        A(e, a, c);
        Z(a, a, c);
        A(c, b, d);
        Z(b, b, d);
        S(d, e);
        S(f, a);
        M(a, c, a);
        M(c, b, e);
        A(e, a, c);
        Z(a, a, c);
        S(b, a);
        Z(c, d, f);
        M(a, c, k121665);
        A(a, a, d);
        M(c, c, a);
        M(a, d, f);
        M(d, b, x);
        S(b, e);
        sel25519(a, b, r);
        sel25519(c, d, r);
    }
    inv25519(c, c);
    M(a, a, c);
    X25519Key out{};
    pack25519(out.data(), a);
    return out;
}

X25519Key x25519_public_from_private(const X25519Key& priv) {
    X25519Key base{};
    base[0] = 9;
    return x25519_scalarmult(priv, base);
}

void ed25519_keypair_from_seed(const std::array<uint8_t, 32>& seed,
                               Ed25519PublicKey& pub_out,
                               Ed25519SecretKey& sec_out) {
    auto d = sha512(seed);
    d[0] &= 248;
    d[31] &= 127;
    d[31] |= 64;

    gf p[4];
    scalarbase(p, d.data());
    pack(pub_out.data(), p);
    std::memcpy(sec_out.data(), seed.data(), 32);
    std::memcpy(sec_out.data() + 32, pub_out.data(), 32);
}

Ed25519Signature ed25519_sign(std::span<const uint8_t> message,
                              const Ed25519SecretKey& sec) {
    auto d = sha512(std::span<const uint8_t>(sec.data(), 32));
    d[0] &= 248;
    d[31] &= 127;
    d[31] |= 64;

    Sha512Ctx r_ctx;
    r_ctx.update(std::span<const uint8_t>(d.data() + 32, 32));
    r_ctx.update(message);
    auto r_hash = r_ctx.finish();
    reduce(r_hash.data());

    gf p[4];
    scalarbase(p, r_hash.data());
    Ed25519Signature sig{};
    pack(sig.data(), p);

    Sha512Ctx h_ctx;
    h_ctx.update(std::span<const uint8_t>(sig.data(), 32));
    h_ctx.update(std::span<const uint8_t>(sec.data() + 32, 32));
    h_ctx.update(message);
    auto h = h_ctx.finish();
    reduce(h.data());

    int64_t x[64]{};
    for (int i = 0; i < 32; ++i) x[i] = r_hash[i];
    for (int i = 0; i < 32; ++i) {
        for (int j = 0; j < 32; ++j) {
            x[i + j] += static_cast<int64_t>(h[i]) * static_cast<int64_t>(d[j]);
        }
    }
    modL(sig.data() + 32, x);
    return sig;
}

bool ed25519_verify(std::span<const uint8_t> message,
                    const Ed25519Signature& sig,
                    const Ed25519PublicKey& pub) {
    gf p[4], q[4];
    if (unpackneg(q, pub.data()) != 0) return false;
    // RFC 8032: s must be < L (canonical check on sig[63] & 224 == 0 fast filter + full check)
    uint8_t s_check[64]{};
    std::memcpy(s_check, sig.data() + 32, 32);
    int64_t x[64]{};
    for (int i = 0; i < 32; ++i) x[i] = s_check[i];
    // Compare s < L cleanly
    static constexpr uint8_t kLBytes[32] = {
        0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58, 0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10
    };
    bool less_than_L = false;
    for (int i = 31; i >= 0; --i) {
        if (sig[32 + i] < kLBytes[i]) { less_than_L = true; break; }
        if (sig[32 + i] > kLBytes[i]) return false;
    }
    if (!less_than_L) return false;

    Sha512Ctx h_ctx;
    h_ctx.update(std::span<const uint8_t>(sig.data(), 32));
    h_ctx.update(pub);
    h_ctx.update(message);
    auto h = h_ctx.finish();
    reduce(h.data());

    scalarmult_ed(p, q, h.data());
    scalarbase(q, sig.data() + 32);
    add(p, q);
    uint8_t t[32];
    pack(t, p);
    return constant_time_eq(t, std::span<const uint8_t>(sig.data(), 32));
}

std::vector<uint8_t> chacha20_poly1305_encrypt(
    std::span<const uint8_t, 32> key,
    std::span<const uint8_t, 12> nonce,
    std::span<const uint8_t> aad,
    std::span<const uint8_t> plaintext) {
    uint8_t poly_key_block[64];
    chacha20_block(key.data(), 0, nonce.data(), poly_key_block);

    std::vector<uint8_t> out(plaintext.size() + 16);
    if (!plaintext.empty()) {
        chacha20_xor(key.data(), 1, nonce.data(), plaintext, out.data());
    }
    auto tag = poly1305_aead_tag(
        poly_key_block, aad, std::span<const uint8_t>(out.data(), plaintext.size()));
    std::memcpy(out.data() + plaintext.size(), tag.data(), 16);
    return out;
}

bool chacha20_poly1305_decrypt(
    std::span<const uint8_t, 32> key,
    std::span<const uint8_t, 12> nonce,
    std::span<const uint8_t> aad,
    std::span<const uint8_t> ciphertext_and_tag,
    std::vector<uint8_t>& plaintext_out) {
    if (ciphertext_and_tag.size() < 16) return false;
    size_t ct_len = ciphertext_and_tag.size() - 16;
    auto ct = ciphertext_and_tag.subspan(0, ct_len);
    auto recv_tag = ciphertext_and_tag.subspan(ct_len, 16);

    uint8_t poly_key_block[64];
    chacha20_block(key.data(), 0, nonce.data(), poly_key_block);
    auto expected_tag = poly1305_aead_tag(poly_key_block, aad, ct);
    if (!constant_time_eq(expected_tag, recv_tag)) return false;

    plaintext_out.resize(ct_len);
    if (ct_len > 0) {
        chacha20_xor(key.data(), 1, nonce.data(), ct, plaintext_out.data());
    }
    return true;
}

std::vector<uint8_t> xchacha20_poly1305_encrypt(
    std::span<const uint8_t, 32> key,
    std::span<const uint8_t, 24> nonce,
    std::span<const uint8_t> aad,
    std::span<const uint8_t> plaintext) {
    uint8_t subkey[32];
    hchacha20(key.data(), nonce.data(), subkey);
    uint8_t subnonce[12]{};
    std::memcpy(subnonce + 4, nonce.data() + 16, 8);
    return chacha20_poly1305_encrypt(subkey, subnonce, aad, plaintext);
}

bool xchacha20_poly1305_decrypt(
    std::span<const uint8_t, 32> key,
    std::span<const uint8_t, 24> nonce,
    std::span<const uint8_t> aad,
    std::span<const uint8_t> ciphertext_and_tag,
    std::vector<uint8_t>& plaintext_out) {
    uint8_t subkey[32];
    hchacha20(key.data(), nonce.data(), subkey);
    uint8_t subnonce[12]{};
    std::memcpy(subnonce + 4, nonce.data() + 16, 8);
    return chacha20_poly1305_decrypt(subkey, subnonce, aad, ciphertext_and_tag, plaintext_out);
}

} // namespace aidu::crypto
