#pragma once

#include "blockbum/crypto/icrypto.hpp"
#include "blockbum/crypto/crypto_utils.hpp"
#include "monocypher.h"
#include "monocypher-ed25519.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <stdexcept>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace blockbum::crypto {

namespace detail {

inline void fill_os_csprng(std::span<uint8_t> out) {
    if (out.empty()) return;
#if defined(_WIN32)
    if (BCryptGenRandom(nullptr, out.data(), static_cast<ULONG>(out.size()),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        throw std::runtime_error("OS CSPRNG BCryptGenRandom failed");
    }
#else
    int fd = ::open("/dev/urandom", O_RDONLY);
    if (fd < 0) {
        throw std::runtime_error("Failed to open /dev/urandom for CSPRNG entropy");
    }
    size_t total = 0;
    while (total < out.size()) {
        ssize_t n = ::read(fd, out.data() + total, out.size() - total);
        if (n <= 0) {
            ::close(fd);
            throw std::runtime_error("Failed reading OS CSPRNG entropy from /dev/urandom");
        }
        total += static_cast<size_t>(n);
    }
    ::close(fd);
#endif
}

// Reject non-canonical Ed25519 encodings (y >= 2^255 - 19) and all 8 low-order torsion points.
inline bool is_canonical_high_order_point(const uint8_t pt[32]) noexcept {
    // Field prime p = 2^255 - 19 (little-endian, sign bit masked)
    static constexpr uint8_t kFieldPrime[32] = {
        0xed, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x7f
    };

    // Check y < p (strict canonical encoding)
    uint8_t y[32]{};
    std::memcpy(y, pt, 32);
    y[31] &= 0x7f;
    bool less_than_p = false;
    for (int i = 31; i >= 0; --i) {
        if (y[i] < kFieldPrime[i]) {
            less_than_p = true;
            break;
        }
        if (y[i] > kFieldPrime[i]) {
            return false;
        }
    }
    if (!less_than_p) return false;

    // Canonical encodings of all 8 small-order torsion points (ignoring sign bit on y=0 / y=±1):
    static constexpr uint8_t kLowOrder[4][32] = {
        // (0, 1) identity (order 1)
        {0x01,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
         0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
        // (0, -1) (order 2)
        {0xec,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
         0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0x7f},
        // (±sqrt(-1), 0) (order 4)
        {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
         0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
        // Order-8 torsion points y_8 (c717...037a) and -y_8 (26e8...fc05)
        {0xc7,0x17,0x6a,0x70,0x3d,0x4d,0xd8,0x4f,0xba,0x3c,0x0b,0x76,0x0d,0x10,0x67,0x0f,
         0x2a,0x20,0x53,0xfa,0x2c,0x39,0xcc,0xc6,0x4e,0xc7,0xfd,0x77,0x92,0xac,0x03,0x7a}
    };
    static constexpr uint8_t kLowOrderNeg8[32] = {
        0x26,0xe8,0x95,0x8f,0xc2,0xb2,0x27,0xb0,0x45,0xc3,0xf4,0x89,0xf2,0xef,0x98,0xf0,
        0xd5,0xdf,0xac,0x05,0xd3,0xc6,0x33,0x39,0xb1,0x38,0x02,0x88,0x6d,0x53,0xfc,0x05
    };

    for (const auto& lo : kLowOrder) {
        if (crypto_verify32(y, lo) == 0) return false;
    }
    if (crypto_verify32(y, kLowOrderNeg8) == 0) return false;

    return true;
}

inline bool is_canonical_scalar_l(const uint8_t s[32]) noexcept {
    static constexpr uint8_t kGroupOrderL[32] = {
        0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58,
        0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10
    };
    for (int i = 31; i >= 0; --i) {
        if (s[i] < kGroupOrderL[i]) return true;
        if (s[i] > kGroupOrderL[i]) return false;
    }
    return false;
}

} // namespace detail

// Standard RFC 8032 Ed25519 Cryptographic Engine
class StandardCryptoEngine : public ICryptoEngine {
public:
    StandardCryptoEngine() = default;

    [[nodiscard]] core::Hash256 hash256(std::span<const uint8_t> data) const override {
        return CryptoUtils::sha256(data);
    }

    [[nodiscard]] KeyPair generate_keypair() const override {
        std::array<uint8_t, 32> seed{};
        detail::fill_os_csprng(seed);
        KeyPair kp = derive_keypair_from_seed(seed);
        crypto_wipe(seed.data(), seed.size());
        return kp;
    }

    [[nodiscard]] KeyPair derive_keypair_from_seed(std::span<const uint8_t> seed) const {
        if (seed.size() < 16) {
            throw std::invalid_argument("Seed entropy must be at least 16 bytes");
        }

        std::array<uint8_t, 32> seed32{};
        if (seed.size() >= 32) {
            std::copy(seed.begin(), seed.begin() + 32, seed32.begin());
        } else {
            auto h = CryptoUtils::sha256(seed);
            std::copy(h.begin(), h.end(), seed32.begin());
            crypto_wipe(h.data(), h.size());
        }

        KeyPair kp{};
        crypto_ed25519_key_pair(kp.secret_key.data(), kp.public_key.data(), seed32.data());
        crypto_wipe(seed32.data(), seed32.size());
        return kp;
    }

    [[nodiscard]] Signature sign(std::span<const uint8_t> message, const SecretKey& secret_key) const override {
        Signature sig{};
        crypto_ed25519_sign(sig.data(), secret_key.data(), message.data(), message.size());
        return sig;
    }

    [[nodiscard]] bool verify(std::span<const uint8_t> message, const Signature& signature, const PublicKey& public_key) const override {
        // Strict RFC 8032 canonical encoding + low-order torsion rejection
        if (!detail::is_canonical_high_order_point(public_key.data())) {
            return false;
        }
        if (!detail::is_canonical_high_order_point(signature.data())) {
            return false;
        }
        if (!detail::is_canonical_scalar_l(signature.data() + 32)) {
            return false;
        }

        return crypto_ed25519_check(signature.data(), public_key.data(), message.data(), message.size()) == 0;
    }
};

} // namespace blockbum::crypto
