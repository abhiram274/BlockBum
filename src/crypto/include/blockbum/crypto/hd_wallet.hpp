#pragma once

#include "blockbum/crypto/bip39.hpp"
#include "blockbum/crypto/icrypto.hpp"
#include "blockbum/crypto/standard_crypto.hpp"
#include "blockbum/core/types.hpp"
#include "blockbum/core/transaction.hpp"
#include "monocypher-ed25519.h"
#include <array>
#include <cstdint>
#include <cstring>
#include <map>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace blockbum::crypto {

/// Canonical SLIP-0010 / BIP-44-layout derivation constants for BlockBum (Ed25519)
/// Path schema: m / 44' / 8888' / account' / change' / address_index'
/// NOTE: Per SLIP-0010, Ed25519 ONLY permits hardened derivation (index >= 0x80000000).
inline constexpr uint32_t HARDENED_BIT = 0x80000000U;
inline constexpr uint32_t BLOCKBUM_BIP44_PURPOSE = 44U;
inline constexpr uint32_t BLOCKBUM_COIN_TYPE = 8888U;

struct Slip10ExtendedKey {
    std::array<uint8_t, 32> key{};
    std::array<uint8_t, 32> chain_code{};

    void wipe() noexcept {
        secure_wipe(key.data(), key.size());
        secure_wipe(chain_code.data(), chain_code.size());
    }
};

struct DerivedAddressInfo {
    uint32_t account{0};
    uint32_t change{0};
    uint32_t index{0};
    std::string derivation_path;
    std::string address;
    PublicKey public_key{};
};

/// Verified SLIP-0010 Hierarchical Deterministic Derivation Engine for Ed25519
class Slip0010Ed25519 {
public:
    static constexpr const char* ED25519_MASTER_HMAC_KEY = "ed25519 seed";

    /// Master Key Generation: I = HMAC-SHA512(Key = "ed25519 seed", Data = S)
    [[nodiscard]] static Slip10ExtendedKey master_from_seed(std::span<const uint8_t> seed) {
        if (seed.size() < 16) {
            throw std::invalid_argument("SLIP-0010 master seed must be at least 16 bytes");
        }
        std::span<const uint8_t> hmac_key(
            reinterpret_cast<const uint8_t*>(ED25519_MASTER_HMAC_KEY),
            std::strlen(ED25519_MASTER_HMAC_KEY));

        auto digest = hmac_sha512(hmac_key, seed);
        Slip10ExtendedKey master;
        std::memcpy(master.key.data(), digest.data(), 32);
        std::memcpy(master.chain_code.data(), digest.data() + 32, 32);
        secure_wipe(digest.data(), digest.size());
        return master;
    }

    /// Hardened Child Private Key Derivation: CKDpriv((k_par, c_par), i) where i >= 0x80000000
    [[nodiscard]] static Slip10ExtendedKey derive_child(const Slip10ExtendedKey& parent, uint32_t index) {
        if ((index & HARDENED_BIT) == 0U) {
            throw std::invalid_argument(
                "SLIP-0010 Ed25519 strictly prohibits non-hardened child derivation (index must have hardened bit 0x80000000)");
        }

        // Data = 0x00 || k_par (32 bytes) || ser32_BE(index) (4 bytes)
        std::array<uint8_t, 37> data{};
        data[0] = 0x00;
        std::memcpy(data.data() + 1, parent.key.data(), 32);
        data[33] = static_cast<uint8_t>((index >> 24) & 0xFFU);
        data[34] = static_cast<uint8_t>((index >> 16) & 0xFFU);
        data[35] = static_cast<uint8_t>((index >> 8) & 0xFFU);
        data[36] = static_cast<uint8_t>(index & 0xFFU);

        auto digest = hmac_sha512(parent.chain_code, data);
        Slip10ExtendedKey child;
        std::memcpy(child.key.data(), digest.data(), 32);
        std::memcpy(child.chain_code.data(), digest.data() + 32, 32);

        secure_wipe(data.data(), data.size());
        secure_wipe(digest.data(), digest.size());
        return child;
    }

    /// Parse derivation path string like "m/44'/8888'/0'/0'/0'" (also accepts trailing 'h')
    [[nodiscard]] static std::vector<uint32_t> parse_path(std::string_view path_str) {
        if (path_str.empty() || path_str[0] != 'm') {
            throw std::invalid_argument("Derivation path must start with 'm'");
        }
        std::vector<uint32_t> indices;
        if (path_str == "m") {
            return indices;
        }
        if (path_str.size() < 2 || path_str[1] != '/') {
            throw std::invalid_argument("Malformed derivation path: " + std::string(path_str));
        }

        size_t pos = 2;
        while (pos < path_str.size()) {
            size_t slash = path_str.find('/', pos);
            std::string_view segment = (slash == std::string_view::npos)
                ? path_str.substr(pos)
                : path_str.substr(pos, slash - pos);

            if (segment.empty()) {
                throw std::invalid_argument("Empty segment in derivation path");
            }

            bool hardened = false;
            if (segment.back() == '\'' || segment.back() == 'h' || segment.back() == 'H') {
                hardened = true;
                segment.remove_suffix(1);
            }
            if (!hardened) {
                throw std::invalid_argument(
                    "Non-hardened path segment '" + std::string(segment) + "' unsupported in SLIP-0010 Ed25519");
            }
            if (segment.empty()) {
                throw std::invalid_argument("Missing index number before hardened marker");
            }

            uint64_t val = 0;
            for (char ch : segment) {
                if (ch < '0' || ch > '9') {
                    throw std::invalid_argument("Non-numeric character in path index");
                }
                val = val * 10 + static_cast<uint64_t>(ch - '0');
                if (val >= HARDENED_BIT) {
                    throw std::invalid_argument("Path component overflows 31-bit index range");
                }
            }

            indices.push_back(static_cast<uint32_t>(val) | HARDENED_BIT);

            if (slash == std::string_view::npos) break;
            pos = slash + 1;
            if (pos == path_str.size()) {
                throw std::invalid_argument("Trailing slash in derivation path");
            }
        }
        return indices;
    }

    [[nodiscard]] static std::string format_blockbum_path(uint32_t account, uint32_t change, uint32_t index) {
        return "m/" + std::to_string(BLOCKBUM_BIP44_PURPOSE) + "'/" +
               std::to_string(BLOCKBUM_COIN_TYPE) + "'/" +
               std::to_string(account) + "'/" +
               std::to_string(change) + "'/" +
               std::to_string(index) + "'";
    }

    [[nodiscard]] static Slip10ExtendedKey derive_path(std::span<const uint8_t> seed, std::string_view path_str) {
        auto indices = parse_path(path_str);
        Slip10ExtendedKey current = master_from_seed(seed);
        for (uint32_t idx : indices) {
            Slip10ExtendedKey next = derive_child(current, idx);
            current.wipe();
            current = next;
        }
        return current;
    }

    /// Derive standard RFC 8032 Ed25519 keypair from SLIP-0010 extended private seed (32B)
    [[nodiscard]] static KeyPair to_ed25519_keypair(const Slip10ExtendedKey& node) {
        std::array<uint8_t, 32> mutable_seed = node.key;
        KeyPair kp{};
        crypto_ed25519_key_pair(kp.secret_key.data(), kp.public_key.data(), mutable_seed.data());
        secure_wipe(mutable_seed.data(), mutable_seed.size());
        return kp;
    }

    /// SLIP-0010 extended public key representation: 0x00 || pubkey(32B) = 33 bytes
    [[nodiscard]] static std::array<uint8_t, 33> to_slip10_pubkey(const Slip10ExtendedKey& node) {
        auto kp = to_ed25519_keypair(node);
        std::array<uint8_t, 33> out{};
        out[0] = 0x00;
        std::memcpy(out.data() + 1, kp.public_key.data(), 32);
        secure_wipe(kp.secret_key.data(), kp.secret_key.size());
        return out;
    }

    [[nodiscard]] static std::string derive_address(const PublicKey& pubkey) {
        return "bb1" + core::to_hex(pubkey).substr(0, 40);
    }
};

/// Hierarchical Deterministic Wallet using BIP-39 Mnemonic + SLIP-0010 Ed25519
/// Supports multiple accounts, multiple receiving addresses, path tracking, signing,
/// and deterministic restoration without leaking sensitive seed or key materials.
class HDWallet {
public:
    ~HDWallet() {
        lock();
    }

    HDWallet(const HDWallet&) = delete;
    HDWallet& operator=(const HDWallet&) = delete;

    HDWallet(HDWallet&& other) noexcept
        : master_seed_(other.master_seed_),
          is_unlocked_(other.is_unlocked_),
          derived_keys_(std::move(other.derived_keys_)),
          address_meta_(std::move(other.address_meta_)),
          next_index_by_account_change_(std::move(other.next_index_by_account_change_)) {
        other.lock();
    }

    HDWallet& operator=(HDWallet&& other) noexcept {
        if (this != &other) {
            lock();
            master_seed_ = other.master_seed_;
            is_unlocked_ = other.is_unlocked_;
            derived_keys_ = std::move(other.derived_keys_);
            address_meta_ = std::move(other.address_meta_);
            next_index_by_account_change_ = std::move(other.next_index_by_account_change_);
            other.lock();
        }
        return *this;
    }

    /// Create a brand-new HD wallet. Returns mnemonic strictly via out_mnemonic for backup.
    static HDWallet create_new(size_t word_count,
                               std::string_view passphrase,
                               std::string& out_mnemonic) {
        out_mnemonic = Bip39::generate_mnemonic(word_count);
        HDWallet w = restore_from_mnemonic(out_mnemonic, passphrase);
        // Derive initial primary account receiving address m/44'/8888'/0'/0'/0'
        (void)w.derive_address(0, 0, 0);
        return w;
    }

    /// Deterministically restore an HD wallet from a 12/24-word BIP-39 mnemonic + optional passphrase
    static HDWallet restore_from_mnemonic(std::string_view mnemonic,
                                          std::string_view passphrase = "") {
        auto seed = Bip39::mnemonic_to_seed(mnemonic, passphrase);
        HDWallet w(seed);
        secure_wipe(seed.data(), seed.size());
        return w;
    }

    /// Restore directly from a 64-byte master seed
    static HDWallet from_master_seed(std::span<const uint8_t> seed64) {
        if (seed64.size() != 64) {
            throw std::invalid_argument("Master seed must be exactly 64 bytes");
        }
        std::array<uint8_t, 64> arr{};
        std::memcpy(arr.data(), seed64.data(), 64);
        HDWallet w(arr);
        secure_wipe(arr.data(), arr.size());
        return w;
    }

    /// Derive deterministic address at m/44'/8888'/account'/change'/index'
    DerivedAddressInfo derive_address(uint32_t account = 0, uint32_t change = 0, uint32_t index = 0) {
        if (!is_unlocked_) {
            throw std::runtime_error("HDWallet is locked; cannot derive keys");
        }

        std::string path = Slip0010Ed25519::format_blockbum_path(account, change, index);
        auto node = Slip0010Ed25519::derive_path(master_seed_, path);
        KeyPair kp = Slip0010Ed25519::to_ed25519_keypair(node);
        node.wipe();

        std::string addr = Slip0010Ed25519::derive_address(kp.public_key);
        DerivedAddressInfo info{account, change, index, path, addr, kp.public_key};

        derived_keys_[addr] = kp;
        address_meta_[addr] = info;

        auto key_pair_ac = std::make_pair(account, change);
        if (index + 1 > next_index_by_account_change_[key_pair_ac]) {
            next_index_by_account_change_[key_pair_ac] = index + 1;
        }

        secure_wipe(kp.secret_key.data(), kp.secret_key.size());
        return info;
    }

    /// Derive next unused index sequentially for (account, change)
    DerivedAddressInfo derive_next_address(uint32_t account = 0, uint32_t change = 0) {
        uint32_t next_idx = next_index_by_account_change_[std::make_pair(account, change)];
        return derive_address(account, change, next_idx);
    }

    [[nodiscard]] uint32_t next_index(uint32_t account = 0, uint32_t change = 0) const {
        auto it = next_index_by_account_change_.find(std::make_pair(account, change));
        return (it != next_index_by_account_change_.end()) ? it->second : 0U;
    }

    void set_next_index(uint32_t account, uint32_t change, uint32_t next_idx) {
        next_index_by_account_change_[std::make_pair(account, change)] = next_idx;
    }

    /// Export raw 64-byte master seed strictly for authenticated encrypted vault persistence.
    /// Caller MUST wipe the returned array immediately after encrypting.
    [[nodiscard]] std::optional<std::array<uint8_t, 64>> export_master_seed_for_vault() const {
        if (!is_unlocked_) return std::nullopt;
        return master_seed_;
    }

    /// Pre-derive lookahead window [start_index .. start_index + gap_limit - 1]
    void ensure_lookahead(uint32_t account, uint32_t change, uint32_t start_index, uint32_t gap_limit) {
        for (uint32_t i = 0; i < gap_limit; ++i) {
            uint32_t idx = start_index + i;
            std::string path = Slip0010Ed25519::format_blockbum_path(account, change, idx);
            bool already = false;
            for (const auto& [_, meta] : address_meta_) {
                if (meta.derivation_path == path) {
                    already = true;
                    break;
                }
            }
            if (!already) {
                (void)derive_address(account, change, idx);
            }
        }
    }

    [[nodiscard]] std::optional<DerivedAddressInfo> find_address_info(const std::string& address) const {
        auto it = address_meta_.find(address);
        if (it != address_meta_.end()) return it->second;
        return std::nullopt;
    }

    [[nodiscard]] std::vector<DerivedAddressInfo> list_addresses() const {
        std::vector<DerivedAddressInfo> list;
        list.reserve(address_meta_.size());
        for (const auto& [_, info] : address_meta_) {
            list.push_back(info);
        }
        return list;
    }

    [[nodiscard]] std::optional<KeyPair> get_keypair(const std::string& address) const {
        if (!is_unlocked_) return std::nullopt;
        auto it = derived_keys_.find(address);
        if (it != derived_keys_.end()) return it->second;
        return std::nullopt;
    }

    /// Sign transaction using the derived key corresponding to sender_address
    bool sign_transaction(core::Transaction& tx,
                          const std::string& sender_address,
                          const ICryptoEngine& engine) const {
        if (!is_unlocked_) return false;
        auto it = derived_keys_.find(sender_address);
        if (it == derived_keys_.end()) return false;

        tx.sender = sender_address;
        tx.sender_pubkey = it->second.public_key;
        auto preimage = tx.serialize_for_id();
        tx.signature = engine.sign(preimage, it->second.secret_key);
        tx.tx_id = engine.hash256(preimage);
        return true;
    }

    [[nodiscard]] bool is_unlocked() const noexcept {
        return is_unlocked_;
    }

    /// Return non-sensitive diagnostic fingerprint (SHA-256 of master public metadata, never exposes seed)
    [[nodiscard]] std::string non_sensitive_fingerprint() const {
        if (!is_unlocked_) return "LOCKED";
        auto m0 = Slip0010Ed25519::derive_path(master_seed_, Slip0010Ed25519::format_blockbum_path(0, 0, 0));
        auto kp = Slip0010Ed25519::to_ed25519_keypair(m0);
        m0.wipe();
        secure_wipe(kp.secret_key.data(), kp.secret_key.size());
        auto fp = CryptoUtils::sha256(kp.public_key);
        return core::to_hex(fp).substr(0, 16);
    }

    /// Securely erase all seed and private key material from memory
    void lock() noexcept {
        secure_wipe(master_seed_.data(), master_seed_.size());
        for (auto& [_, kp] : derived_keys_) {
            secure_wipe(kp.secret_key.data(), kp.secret_key.size());
        }
        derived_keys_.clear();
        is_unlocked_ = false;
    }

private:
    explicit HDWallet(std::array<uint8_t, 64> seed)
        : master_seed_(seed), is_unlocked_(true) {}

    std::array<uint8_t, 64> master_seed_{};
    bool is_unlocked_{false};
    std::map<std::string, KeyPair> derived_keys_;
    std::map<std::string, DerivedAddressInfo> address_meta_;
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> next_index_by_account_change_;
};

} // namespace blockbum::crypto
