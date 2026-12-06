#pragma once

#include "blockbum/crypto/bip39_wordlist.hpp"
#include "blockbum/crypto/crypto_utils.hpp"
#include "blockbum/core/types.hpp"
#include "monocypher.h"
#include "monocypher-ed25519.h"
#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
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

enum class MnemonicStatus : uint8_t {
    Valid = 0,
    InvalidWordCount = 1,
    UnknownWord = 2,
    InvalidChecksum = 3
};

struct MnemonicValidationResult {
    bool is_valid{false};
    MnemonicStatus status{MnemonicStatus::InvalidWordCount};
    size_t word_count{0};
    std::string detail;
};

/// Secure RAII buffer wipe helper for sensitive key/entropy materials
inline void secure_wipe(void* ptr, size_t size) noexcept {
    if (ptr != nullptr && size > 0) {
        crypto_wipe(ptr, size);
    }
}

/// Cryptographically secure OS CSPRNG bytes generator
inline void csprng_bytes(std::span<uint8_t> out) {
    if (out.empty()) return;
#if defined(_WIN32)
    NTSTATUS status = BCryptGenRandom(
        nullptr,
        out.data(),
        static_cast<ULONG>(out.size()),
        BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (status != 0) {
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

/// Safe HMAC-SHA512 wrapper guarding zero-length spans against UBSan nonnull checks
inline std::array<uint8_t, 64> hmac_sha512(std::span<const uint8_t> key,
                                            std::span<const uint8_t> data) {
    static constexpr uint8_t kEmptyByte = 0;
    const uint8_t* k_ptr = key.empty() ? &kEmptyByte : key.data();
    const uint8_t* d_ptr = data.empty() ? &kEmptyByte : data.data();

    std::array<uint8_t, 64> out{};
    crypto_sha512_hmac(out.data(), k_ptr, key.size(), d_ptr, data.size());
    return out;
}

/// RFC 2898 / RFC 8018 PBKDF2-HMAC-SHA512
inline void pbkdf2_hmac_sha512(std::span<const uint8_t> password,
                               std::span<const uint8_t> salt,
                               uint32_t iterations,
                               std::span<uint8_t> derived_key) {
    if (iterations == 0 || derived_key.empty()) {
        throw std::invalid_argument("Invalid PBKDF2 parameters");
    }

    static constexpr uint8_t kEmptyByte = 0;
    const uint8_t* p_ptr = password.empty() ? &kEmptyByte : password.data();
    const uint8_t* s_ptr = salt.empty() ? &kEmptyByte : salt.data();

    constexpr size_t hlen = 64;
    size_t blocks = (derived_key.size() + hlen - 1) / hlen;

    std::array<uint8_t, 64> u{};
    std::array<uint8_t, 64> t{};
    crypto_sha512_hmac_ctx ctx{};

    for (size_t block_idx = 1; block_idx <= blocks; ++block_idx) {
        uint8_t be_idx[4] = {
            static_cast<uint8_t>((block_idx >> 24) & 0xFFU),
            static_cast<uint8_t>((block_idx >> 16) & 0xFFU),
            static_cast<uint8_t>((block_idx >> 8) & 0xFFU),
            static_cast<uint8_t>(block_idx & 0xFFU)
        };

        crypto_sha512_hmac_init(&ctx, p_ptr, password.size());
        if (!salt.empty()) {
            crypto_sha512_hmac_update(&ctx, s_ptr, salt.size());
        }
        crypto_sha512_hmac_update(&ctx, be_idx, 4);
        crypto_sha512_hmac_final(&ctx, u.data());

        t = u;

        for (uint32_t iter = 1; iter < iterations; ++iter) {
            crypto_sha512_hmac(u.data(), p_ptr, password.size(), u.data(), hlen);
            for (size_t k = 0; k < hlen; ++k) {
                t[k] ^= u[k];
            }
        }

        size_t offset = (block_idx - 1) * hlen;
        size_t copy_len = (std::min)(hlen, derived_key.size() - offset);
        std::memcpy(derived_key.data() + offset, t.data(), copy_len);
    }

    secure_wipe(u.data(), u.size());
    secure_wipe(t.data(), t.size());
    secure_wipe(&ctx, sizeof(ctx));
}

/// Complete BIP-39 Mnemonic & Master Seed Implementation
class Bip39 {
public:
    static constexpr uint32_t PBKDF2_ITERATIONS = 2048;

    /// Normalize whitespace & lowercase ASCII dictionary words
    [[nodiscard]] static std::vector<std::string> split_words(std::string_view mnemonic) {
        std::vector<std::string> words;
        std::string current;
        for (char raw_ch : mnemonic) {
            unsigned char ch = static_cast<unsigned char>(raw_ch);
            if (std::isspace(ch)) {
                if (!current.empty()) {
                    words.push_back(std::move(current));
                    current.clear();
                }
            } else {
                current.push_back(static_cast<char>(std::tolower(ch)));
            }
        }
        if (!current.empty()) {
            words.push_back(std::move(current));
        }
        return words;
    }

    /// Encode 16, 20, 24, 28, or 32 bytes of entropy into a canonical BIP-39 mnemonic phrase
    [[nodiscard]] static std::string entropy_to_mnemonic(std::span<const uint8_t> entropy) {
        const size_t ent_bytes = entropy.size();
        if (ent_bytes != 16 && ent_bytes != 20 && ent_bytes != 24 && ent_bytes != 28 && ent_bytes != 32) {
            throw std::invalid_argument("BIP-39 entropy must be 16, 20, 24, 28, or 32 bytes");
        }

        const size_t ent_bits = ent_bytes * 8;
        const size_t cs_bits = ent_bits / 32; // 4..8 bits (fits in checksum[0])
        const size_t total_bits = ent_bits + cs_bits;
        const size_t word_count = total_bits / 11;

        core::Hash256 checksum = CryptoUtils::sha256(entropy);

        auto read_bit = [&](size_t bit_pos) -> uint32_t {
            if (bit_pos < ent_bits) {
                uint8_t byte = entropy[bit_pos / 8];
                size_t shift = 7 - (bit_pos % 8);
                return static_cast<uint32_t>((byte >> shift) & 1U);
            } else {
                size_t cs_pos = bit_pos - ent_bits;
                uint8_t byte = checksum[cs_pos / 8];
                size_t shift = 7 - (cs_pos % 8);
                return static_cast<uint32_t>((byte >> shift) & 1U);
            }
        };

        std::string phrase;
        for (size_t w = 0; w < word_count; ++w) {
            uint32_t idx = 0;
            for (size_t b = 0; b < 11; ++b) {
                idx = (idx << 1U) | read_bit(w * 11 + b);
            }
            if (w > 0) phrase.push_back(' ');
            phrase.append(BIP39_ENGLISH_WORDS[idx]);
        }

        secure_wipe(checksum.data(), checksum.size());
        return phrase;
    }

    /// Generate a fresh BIP-39 mnemonic phrase (12 or 24 words recommended) using OS CSPRNG
    [[nodiscard]] static std::string generate_mnemonic(size_t word_count = 24) {
        size_t ent_bytes = 0;
        switch (word_count) {
            case 12: ent_bytes = 16; break;
            case 15: ent_bytes = 20; break;
            case 18: ent_bytes = 24; break;
            case 21: ent_bytes = 28; break;
            case 24: ent_bytes = 32; break;
            default:
                throw std::invalid_argument("Unsupported BIP-39 word count (must be 12, 15, 18, 21, or 24)");
        }

        std::vector<uint8_t> entropy(ent_bytes);
        csprng_bytes(entropy);
        std::string phrase = entropy_to_mnemonic(entropy);
        secure_wipe(entropy.data(), entropy.size());
        return phrase;
    }

    /// Validate BIP-39 wordlist membership and SHA-256 entropy checksum
    [[nodiscard]] static MnemonicValidationResult validate_mnemonic(std::string_view phrase) {
        auto words = split_words(phrase);
        size_t wc = words.size();
        if (wc != 12 && wc != 15 && wc != 18 && wc != 21 && wc != 24) {
            return {false, MnemonicStatus::InvalidWordCount, wc, "Word count must be 12, 15, 18, 21, or 24"};
        }

        std::vector<uint16_t> indices;
        indices.reserve(wc);

        for (size_t i = 0; i < wc; ++i) {
            auto it = std::lower_bound(BIP39_ENGLISH_WORDS.begin(), BIP39_ENGLISH_WORDS.end(), std::string_view(words[i]));
            if (it == BIP39_ENGLISH_WORDS.end() || *it != words[i]) {
                return {false, MnemonicStatus::UnknownWord, wc, "Word not found in BIP-39 English wordlist at position " + std::to_string(i + 1)};
            }
            indices.push_back(static_cast<uint16_t>(std::distance(BIP39_ENGLISH_WORDS.begin(), it)));
        }

        const size_t total_bits = wc * 11;
        const size_t cs_bits = wc / 3;
        const size_t ent_bits = total_bits - cs_bits;
        const size_t ent_bytes = ent_bits / 8;

        std::vector<uint8_t> entropy(ent_bytes, 0);
        uint8_t checksum_extracted = 0;

        for (size_t w = 0; w < wc; ++w) {
            uint16_t idx = indices[w];
            for (size_t b = 0; b < 11; ++b) {
                size_t bit_pos = w * 11 + b;
                uint8_t bit = static_cast<uint8_t>((idx >> (10 - b)) & 1U);
                if (bit_pos < ent_bits) {
                    size_t byte_idx = bit_pos / 8;
                    size_t bit_in_byte = 7 - (bit_pos % 8);
                    entropy[byte_idx] |= static_cast<uint8_t>(bit << bit_in_byte);
                } else {
                    size_t cs_pos = bit_pos - ent_bits;
                    checksum_extracted = static_cast<uint8_t>((checksum_extracted << 1U) | bit);
                    (void)cs_pos;
                }
            }
        }

        core::Hash256 digest = CryptoUtils::sha256(entropy);
        uint8_t expected_cs = static_cast<uint8_t>(digest[0] >> (8 - cs_bits));
        bool cs_ok = (checksum_extracted == expected_cs);

        secure_wipe(entropy.data(), entropy.size());
        secure_wipe(digest.data(), digest.size());

        if (!cs_ok) {
            return {false, MnemonicStatus::InvalidChecksum, wc, "BIP-39 checksum mismatch"};
        }

        return {true, MnemonicStatus::Valid, wc, "Valid BIP-39 mnemonic"};
    }

    /// Decode a validated BIP-39 mnemonic back into its raw entropy bytes
    [[nodiscard]] static std::vector<uint8_t> mnemonic_to_entropy(std::string_view phrase) {
        auto val = validate_mnemonic(phrase);
        if (!val.is_valid) {
            throw std::invalid_argument("Invalid BIP-39 mnemonic: " + val.detail);
        }

        auto words = split_words(phrase);
        const size_t wc = words.size();
        const size_t cs_bits = wc / 3;
        const size_t ent_bits = wc * 11 - cs_bits;
        std::vector<uint8_t> entropy(ent_bits / 8, 0);

        for (size_t w = 0; w < wc; ++w) {
            auto it = std::lower_bound(BIP39_ENGLISH_WORDS.begin(), BIP39_ENGLISH_WORDS.end(), std::string_view(words[w]));
            uint16_t idx = static_cast<uint16_t>(std::distance(BIP39_ENGLISH_WORDS.begin(), it));
            for (size_t b = 0; b < 11; ++b) {
                size_t bit_pos = w * 11 + b;
                if (bit_pos < ent_bits) {
                    uint8_t bit = static_cast<uint8_t>((idx >> (10 - b)) & 1U);
                    size_t byte_idx = bit_pos / 8;
                    size_t bit_in_byte = 7 - (bit_pos % 8);
                    entropy[byte_idx] |= static_cast<uint8_t>(bit << bit_in_byte);
                }
            }
        }
        return entropy;
    }

    /// Derive canonical 64-byte (512-bit) BIP-39 master seed via PBKDF2-HMAC-SHA512
    [[nodiscard]] static std::array<uint8_t, 64> mnemonic_to_seed(
        std::string_view phrase,
        std::string_view passphrase = "") {

        auto val = validate_mnemonic(phrase);
        if (!val.is_valid) {
            throw std::invalid_argument("Invalid BIP-39 mnemonic: " + val.detail);
        }

        auto words = split_words(phrase);
        std::string normalized;
        for (size_t i = 0; i < words.size(); ++i) {
            if (i > 0) normalized.push_back(' ');
            normalized.append(words[i]);
        }

        std::string salt = "mnemonic";
        salt.append(passphrase);

        std::array<uint8_t, 64> seed{};
        pbkdf2_hmac_sha512(
            std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(normalized.data()), normalized.size()),
            std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(salt.data()), salt.size()),
            PBKDF2_ITERATIONS,
            seed);

        secure_wipe(normalized.data(), normalized.size());
        secure_wipe(salt.data(), salt.size());
        for (auto& w : words) {
            secure_wipe(w.data(), w.size());
        }

        return seed;
    }
};

} // namespace blockbum::crypto
