#pragma once

#include "blockbum/core/serializer.hpp"
#include "blockbum/core/types.hpp"
#include "blockbum/crypto/bip39.hpp"
#include "blockbum/crypto/hd_wallet.hpp"
#include "blockbum/crypto/wallet.hpp"
#include "monocypher.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace blockbum::crypto {

/// Versioned encrypted HD & legacy wallet vault (Format BBW2)
///
/// Cryptographic specification:
/// - KDF: Argon2id (RFC 9106 via Monocypher crypto_argon2, CRYPTO_ARGON2_ID = 2)
///   - Production default: 64 MiB (65,536 KiB blocks), 3 passes, 1 lane, 16-byte OS CSPRNG salt
/// - AEAD: XChaCha20-Poly1305 (Monocypher crypto_aead_lock/unlock, 192-bit random nonce, 128-bit MAC)
///   - Plaintext header bytes (magic, versions, KDF params, salt, nonce24) are bound as Associated Data (AD)
/// - HD derivation: SLIP-0010 Ed25519 along m/44'/8888'/account'/change'/index'
///   - Strictly NOT BIP-32/secp256k1 compatible
class WalletVault {
public:
    static constexpr std::array<uint8_t, 4> MAGIC = {'B', 'B', 'W', '2'};
    static constexpr uint32_t CURRENT_FORMAT_VERSION = 2;
    static constexpr uint32_t ARGON2_ALGO_ID = CRYPTO_ARGON2_ID;
    static constexpr uint32_t MIN_ARGON2_BLOCKS = 8;
    static constexpr uint32_t MAX_ARGON2_BLOCKS = 262144; // 256 MiB OOM safety cap
    static constexpr uint32_t MAX_ARGON2_PASSES = 32;
    static constexpr size_t MIN_PASSWORD_LENGTH = 8;

    enum class WalletType : uint8_t {
        HdSlip0010Ed25519 = 1,
        LegacyImportedOnly = 2
    };

    struct KdfParams {
        uint32_t algorithm{ARGON2_ALGO_ID};
        uint32_t nb_blocks{65536}; // 64 MiB
        uint32_t nb_passes{3};
        uint32_t nb_lanes{1};

        [[nodiscard]] static KdfParams standard() noexcept {
            return KdfParams{ARGON2_ALGO_ID, 65536U, 3U, 1U};
        }

        /// Reduced parameters strictly for fast automated unit tests
        [[nodiscard]] static KdfParams fast_for_testing() noexcept {
            return KdfParams{ARGON2_ALGO_ID, 64U, 1U, 1U};
        }
    };

    struct AccountEntry {
        uint32_t account_index{0};
        std::string label;
        uint32_t next_external_index{0};
        uint32_t next_internal_index{0};
    };

    struct AddressEntry {
        uint32_t account{0};
        uint32_t change{0};
        uint32_t index{0};
        std::string address;
        std::string label;
        bool used{false};
    };

    struct LegacyKeyEntry {
        std::string alias;
        std::string address;
        PublicKey public_key{};
        SecretKey secret_key{};
        uint64_t created_at{0};

        void wipe() noexcept {
            secure_wipe(secret_key.data(), secret_key.size());
        }
    };

    struct BackupVerification {
        bool valid{false};
        uint32_t format_version{0};
        uint32_t min_reader_version{0};
        std::string network_id;
        uint32_t chain_id{0};
        std::string derivation_scheme{"SLIP-0010 Ed25519"};
        std::string derivation_path{"m/44'/8888'/account'/change'/index'"};
        uint64_t backup_created_at{0};
        WalletType wallet_type{WalletType::HdSlip0010Ed25519};
        std::string fingerprint;
        size_t account_count{0};
        size_t address_count{0};
        size_t legacy_key_count{0};
        core::BlockHeight last_scanned_height{0};
        std::string error;
    };

    ~WalletVault() {
        lock();
    }

    WalletVault(const WalletVault&) = delete;
    WalletVault& operator=(const WalletVault&) = delete;

    WalletVault(WalletVault&& other) noexcept
        : vault_path_(std::move(other.vault_path_)),
          kdf_params_(other.kdf_params_),
          salt_(other.salt_),
          vault_key_(other.vault_key_),
          is_unlocked_(other.is_unlocked_),
          wallet_type_(other.wallet_type_),
          created_at_(other.created_at_),
          hd_wallet_(std::move(other.hd_wallet_)),
          accounts_(std::move(other.accounts_)),
          addresses_(std::move(other.addresses_)),
          legacy_keys_(std::move(other.legacy_keys_)),
          last_scanned_height_(other.last_scanned_height_),
          last_scanned_hash_(other.last_scanned_hash_) {
        other.lock();
    }

    WalletVault& operator=(WalletVault&& other) noexcept {
        if (this != &other) {
            lock();
            vault_path_ = std::move(other.vault_path_);
            kdf_params_ = other.kdf_params_;
            salt_ = other.salt_;
            vault_key_ = other.vault_key_;
            is_unlocked_ = other.is_unlocked_;
            wallet_type_ = other.wallet_type_;
            created_at_ = other.created_at_;
            hd_wallet_ = std::move(other.hd_wallet_);
            accounts_ = std::move(other.accounts_);
            addresses_ = std::move(other.addresses_);
            legacy_keys_ = std::move(other.legacy_keys_);
            last_scanned_height_ = other.last_scanned_height_;
            last_scanned_hash_ = other.last_scanned_hash_;
            other.lock();
        }
        return *this;
    }

    /// Raw Argon2id derivation (exposed for RFC 9106 test vector verification)
    [[nodiscard]] static std::vector<uint8_t> derive_argon2id_raw(
        std::span<const uint8_t> password,
        std::span<const uint8_t> salt,
        const KdfParams& params,
        size_t out_len = 32,
        std::span<const uint8_t> key = {},
        std::span<const uint8_t> ad = {}) {
        validate_kdf_params(params);
        if (out_len == 0 || out_len > 1024) {
            throw std::invalid_argument("Invalid Argon2id output length");
        }
        if (salt.size() < 8) {
            throw std::invalid_argument("Argon2id salt must be at least 8 bytes");
        }

        const size_t work_bytes = static_cast<size_t>(params.nb_blocks) * 1024ULL;
        std::vector<uint8_t> work_area(work_bytes);
        std::vector<uint8_t> out(out_len);

        static constexpr uint8_t kEmptyByte = 0;
        crypto_argon2_config cfg{};
        cfg.algorithm = params.algorithm;
        cfg.nb_blocks = params.nb_blocks;
        cfg.nb_passes = params.nb_passes;
        cfg.nb_lanes = params.nb_lanes;

        crypto_argon2_inputs inputs{};
        inputs.pass = password.empty() ? &kEmptyByte : password.data();
        inputs.salt = salt.data();
        inputs.pass_size = static_cast<uint32_t>(password.size());
        inputs.salt_size = static_cast<uint32_t>(salt.size());

        crypto_argon2_extras extras{};
        extras.key = key.empty() ? nullptr : key.data();
        extras.ad = ad.empty() ? nullptr : ad.data();
        extras.key_size = static_cast<uint32_t>(key.size());
        extras.ad_size = static_cast<uint32_t>(ad.size());

        crypto_argon2(out.data(), static_cast<uint32_t>(out.size()),
                      work_area.data(), cfg, inputs, extras);

        secure_wipe(work_area.data(), work_area.size());
        return out;
    }

    /// Create a brand-new password-protected HD wallet vault.
    /// Returns the BIP-39 mnemonic strictly via out_mnemonic once for offline backup.
    [[nodiscard]] static WalletVault create_new(
        const std::filesystem::path& vault_path,
        std::string_view password,
        size_t word_count,
        std::string_view bip39_passphrase,
        std::string& out_mnemonic,
        const KdfParams& kdf = KdfParams::standard(),
        bool allow_weak_password_for_test = false) {

        validate_password(password, allow_weak_password_for_test);
        if (std::filesystem::exists(vault_path)) {
            throw std::runtime_error("Wallet vault already exists at: " + vault_path.string());
        }

        HDWallet hd = HDWallet::create_new(word_count, bip39_passphrase, out_mnemonic);
        WalletVault vault(vault_path, std::move(hd), kdf, WalletType::HdSlip0010Ed25519);
        vault.accounts_.push_back({0U, "Primary", 1U, 0U});
        if (auto primary = vault.hd_wallet_->find_address_info(
                vault.hd_wallet_->list_addresses().front().address)) {
            vault.addresses_.push_back({
                primary->account, primary->change, primary->index,
                primary->address, "Primary #0", false
            });
        }
        vault.derive_new_salt_and_key(password);
        vault.save();
        return vault;
    }

    /// Restore an HD wallet vault directly from a BIP-39 recovery phrase + optional passphrase
    [[nodiscard]] static WalletVault restore_from_mnemonic(
        const std::filesystem::path& vault_path,
        std::string_view local_password,
        std::string_view mnemonic,
        std::string_view bip39_passphrase = "",
        const KdfParams& kdf = KdfParams::standard(),
        bool overwrite = false,
        bool allow_weak_password_for_test = false) {

        validate_password(local_password, allow_weak_password_for_test);
        if (!overwrite && std::filesystem::exists(vault_path)) {
            throw std::runtime_error("Wallet vault already exists at: " + vault_path.string());
        }

        HDWallet hd = HDWallet::restore_from_mnemonic(mnemonic, bip39_passphrase);
        auto primary = hd.derive_address(0U, 0U, 0U);

        WalletVault vault(vault_path, std::move(hd), kdf, WalletType::HdSlip0010Ed25519);
        vault.accounts_.push_back({0U, "Primary", 1U, 0U});
        vault.addresses_.push_back({0U, 0U, 0U, primary.address, "Primary #0", false});
        vault.derive_new_salt_and_key(local_password);
        vault.save();
        return vault;
    }

    /// Unlock an existing BBW2 vault or backup file with its password
    [[nodiscard]] static WalletVault unlock(
        const std::filesystem::path& vault_path,
        std::string_view password) {

        auto raw = read_file_bytes(vault_path);
        return decrypt_container(raw, password, vault_path);
    }

    /// Confirm a candidate password matches the active unlocked vault without modifying disk state
    [[nodiscard]] bool verify_password(std::string_view candidate_password) const {
        ensure_unlocked();
        auto check_vec = derive_argon2id_raw(as_bytes(candidate_password), salt_, kdf_params_, 32);
        bool match = (crypto_verify32(check_vec.data(), vault_key_.data()) == 0);
        secure_wipe(check_vec.data(), check_vec.size());
        return match;
    }

    /// Export a self-contained portable BBW2 backup encrypted with export_password.
    /// Automatically verifies the written backup file before returning.
    [[nodiscard]] BackupVerification export_backup(
        const std::filesystem::path& backup_path,
        std::string_view export_password,
        const KdfParams& kdf = KdfParams::standard(),
        bool allow_weak_password_for_test = false) const {

        ensure_unlocked();
        validate_password(export_password, allow_weak_password_for_test);

        std::array<uint8_t, 16> backup_salt{};
        csprng_bytes(backup_salt);
        auto key_vec = derive_argon2id_raw(as_bytes(export_password), backup_salt, kdf, 32);
        std::array<uint8_t, 32> backup_key{};
        std::memcpy(backup_key.data(), key_vec.data(), 32);
        secure_wipe(key_vec.data(), key_vec.size());

        const uint64_t exported_at = current_unix_seconds();
        auto container = serialize_encrypted_container(backup_key, backup_salt, kdf, true, exported_at);
        secure_wipe(backup_key.data(), backup_key.size());
        write_file_atomic(backup_path, container);

        BackupVerification check = verify_backup(backup_path, export_password);
        if (!check.valid) {
            std::error_code rm_ec;
            std::filesystem::remove(backup_path, rm_ec);
            throw std::runtime_error("Post-write backup verification failed: " + check.error);
        }
        return check;
    }

    /// Confirm current wallet password, then export and verify portable BBW2 backup
    [[nodiscard]] BackupVerification export_backup_with_password_confirm(
        std::string_view current_wallet_password,
        const std::filesystem::path& backup_path,
        std::string_view export_password,
        const KdfParams& kdf = KdfParams::standard(),
        bool allow_weak_password_for_test = false) const {

        if (!verify_password(current_wallet_password)) {
            throw std::runtime_error("Current wallet password confirmation failed");
        }
        return export_backup(backup_path, export_password, kdf, allow_weak_password_for_test);
    }

    /// Verify a BBW2 backup file & password without modifying any local wallet state
    [[nodiscard]] static BackupVerification verify_backup(
        const std::filesystem::path& backup_path,
        std::string_view backup_password) {

        BackupVerification res;
        try {
            auto raw = read_file_bytes(backup_path);
            WalletVault probe = decrypt_container(raw, backup_password, backup_path, &res);
            res.valid = true;
            res.wallet_type = probe.wallet_type_;
            res.fingerprint = probe.fingerprint();
            res.account_count = probe.accounts_.size();
            res.address_count = probe.addresses_.size();
            res.legacy_key_count = probe.legacy_keys_.size();
            res.last_scanned_height = probe.last_scanned_height_;
            probe.lock();
        } catch (const std::exception& e) {
            res.valid = false;
            res.error = e.what();
        }
        return res;
    }

    /// Restore a portable BBW2 backup file into dest_vault_path under a fresh local password
    [[nodiscard]] static WalletVault restore_from_backup(
        const std::filesystem::path& backup_path,
        std::string_view backup_password,
        const std::filesystem::path& dest_vault_path,
        std::string_view new_local_password,
        const KdfParams& kdf = KdfParams::standard(),
        bool overwrite = false,
        bool allow_weak_password_for_test = false) {

        validate_password(new_local_password, allow_weak_password_for_test);
        if (!overwrite && std::filesystem::exists(dest_vault_path)) {
            throw std::runtime_error("Destination wallet vault already exists at: " + dest_vault_path.string());
        }

        WalletVault vault = unlock(backup_path, backup_password);
        vault.vault_path_ = dest_vault_path;
        vault.kdf_params_ = kdf;
        vault.derive_new_salt_and_key(new_local_password);
        vault.save();
        return vault;
    }

    /// Change encryption password on disk (rotates salt & Argon2id derived key cleanly)
    void change_password(
        std::string_view current_password,
        std::string_view new_password,
        bool allow_weak_password_for_test = false) {

        ensure_unlocked();
        validate_password(new_password, allow_weak_password_for_test);

        // Verify current password independently by deriving with current salt & comparing
        auto check_vec = derive_argon2id_raw(as_bytes(current_password), salt_, kdf_params_, 32);
        bool match = (crypto_verify32(check_vec.data(), vault_key_.data()) == 0);
        secure_wipe(check_vec.data(), check_vec.size());
        if (!match) {
            throw std::runtime_error("Current wallet password is incorrect");
        }

        derive_new_salt_and_key(new_password);
        save();
    }

    /// Save current unlocked vault state atomically using a fresh 24-byte nonce
    void save() const {
        ensure_unlocked();
        auto container = serialize_encrypted_container(vault_key_, salt_, kdf_params_);
        write_file_atomic(vault_path_, container);
    }

    /// Import legacy BBWL (.wallet + .keystore.key) identities into this BBW2 vault.
    /// Legacy files are NOT deleted automatically; returns number of newly imported identities.
    size_t migrate_legacy_keystore(const std::filesystem::path& legacy_dir) {
        ensure_unlocked();
        if (!std::filesystem::exists(legacy_dir)) {
            return 0;
        }
        Wallet legacy_wallet(legacy_dir);
        auto metas = legacy_wallet.list_identities();
        size_t imported = 0;
        for (const auto& meta : metas) {
            bool already = false;
            for (const auto& existing : legacy_keys_) {
                if (existing.address == meta.address) {
                    already = true;
                    break;
                }
            }
            if (already) continue;

            auto id_opt = legacy_wallet.get_identity(meta.alias);
            if (!id_opt.has_value()) continue;

            LegacyKeyEntry entry;
            entry.alias = id_opt->alias();
            entry.address = id_opt->address();
            entry.public_key = id_opt->public_key();
            entry.secret_key = id_opt->secret_key();
            entry.created_at = id_opt->created_at();
            legacy_keys_.push_back(std::move(entry));
            ++imported;
        }
        if (imported > 0) {
            save();
        }
        return imported;
    }

    /// Create a new named HD account index (m/44'/8888'/account'/...)
    AccountEntry create_account(std::string label) {
        ensure_unlocked();
        if (!hd_wallet_.has_value()) {
            throw std::runtime_error("Vault has no HD seed (legacy-only vault)");
        }
        uint32_t next_acct = 0;
        for (const auto& a : accounts_) {
            next_acct = (std::max)(next_acct, a.account_index + 1U);
        }
        if (label.empty()) {
            label = "Account " + std::to_string(next_acct);
        }
        AccountEntry acc{next_acct, std::move(label), 0U, 0U};
        accounts_.push_back(acc);

        // Pre-derive initial receiving address index 0 for convenience
        (void)derive_address(next_acct, 0U, 0U, acc.label + " #0");
        save();
        return accounts_.back();
    }

    /// Derive a specific address and persist metadata if newly created
    DerivedAddressInfo derive_address(
        uint32_t account,
        uint32_t change,
        uint32_t index,
        std::string label = "") {

        ensure_unlocked();
        if (!hd_wallet_.has_value()) {
            throw std::runtime_error("Vault has no HD seed");
        }

        DerivedAddressInfo info = hd_wallet_->derive_address(account, change, index);
        record_address_entry(info, std::move(label), false);
        ensure_account_exists(account);

        for (auto& a : accounts_) {
            if (a.account_index == account) {
                if (change == 0U && index + 1U > a.next_external_index) {
                    a.next_external_index = index + 1U;
                } else if (change == 1U && index + 1U > a.next_internal_index) {
                    a.next_internal_index = index + 1U;
                }
                break;
            }
        }
        save();
        return info;
    }

    /// Derive next sequential receiving (change=0) or change (change=1) address
    DerivedAddressInfo derive_next_address(
        uint32_t account = 0U,
        uint32_t change = 0U,
        std::string label = "") {

        ensure_unlocked();
        ensure_account_exists(account);
        uint32_t idx = 0U;
        for (const auto& a : accounts_) {
            if (a.account_index == account) {
                idx = (change == 0U) ? a.next_external_index : a.next_internal_index;
                break;
            }
        }
        return derive_address(account, change, idx, std::move(label));
    }

    /// Persist discovered addresses, used flags, and sync tip after a blockchain rescan
    void update_after_rescan(
        core::BlockHeight last_height,
        const core::Hash256& last_hash,
        const std::map<std::string, bool>& used_by_address) {

        ensure_unlocked();
        last_scanned_height_ = last_height;
        last_scanned_hash_ = last_hash;

        if (hd_wallet_.has_value()) {
            // Recompute exact next unused index per (account, change) from used flags
            std::map<std::pair<uint32_t, uint32_t>, uint32_t> max_used_plus_one;
            for (const auto& info : hd_wallet_->list_addresses()) {
                auto it = used_by_address.find(info.address);
                bool is_used = (it != used_by_address.end()) && it->second;
                if (is_used) {
                    ensure_account_exists(info.account);
                    record_address_entry(info, "", true);
                    auto key = std::make_pair(info.account, info.change);
                    max_used_plus_one[key] = (std::max)(max_used_plus_one[key], info.index + 1U);
                }
            }

            // Also ensure primary address (0,0,0) stays tracked
            if (auto first = hd_wallet_->derive_address(0U, 0U, 0U); true) {
                bool first_used = used_by_address.contains(first.address) && used_by_address.at(first.address);
                record_address_entry(first, "Primary #0", first_used);
            }

            for (auto& a : accounts_) {
                uint32_t ext = max_used_plus_one[{a.account_index, 0U}];
                uint32_t chg = max_used_plus_one[{a.account_index, 1U}];
                if (a.account_index == 0U && ext == 0U) ext = 1U;
                a.next_external_index = ext;
                a.next_internal_index = chg;
                hd_wallet_->set_next_index(a.account_index, 0U, a.next_external_index);
                hd_wallet_->set_next_index(a.account_index, 1U, a.next_internal_index);
            }
        }
        save();
    }

    /// Sign a transaction using any HD-derived or migrated legacy key owned by this vault
    bool sign_transaction(
        core::Transaction& tx,
        const std::string& sender_address,
        const ICryptoEngine& engine) const {

        if (!is_unlocked_) return false;
        if (hd_wallet_.has_value()) {
            if (hd_wallet_->sign_transaction(tx, sender_address, engine)) {
                return true;
            }
        }
        for (const auto& leg : legacy_keys_) {
            if (leg.address == sender_address) {
                tx.sender = leg.address;
                tx.sender_pubkey = leg.public_key;
                auto preimage = tx.serialize_for_id();
                tx.signature = engine.sign(preimage, leg.secret_key);
                tx.tx_id = engine.hash256(preimage);
                return true;
            }
        }
        return false;
    }

    /// Wipe all unlocked secrets in memory
    void lock() noexcept {
        secure_wipe(vault_key_.data(), vault_key_.size());
        if (hd_wallet_.has_value()) {
            hd_wallet_->lock();
        }
        for (auto& leg : legacy_keys_) {
            leg.wipe();
        }
        legacy_keys_.clear();
        is_unlocked_ = false;
    }

    [[nodiscard]] bool is_unlocked() const noexcept { return is_unlocked_; }
    [[nodiscard]] const std::filesystem::path& vault_path() const noexcept { return vault_path_; }
    [[nodiscard]] WalletType wallet_type() const noexcept { return wallet_type_; }
    [[nodiscard]] uint64_t created_at() const noexcept { return created_at_; }
    [[nodiscard]] const KdfParams& kdf_params() const noexcept { return kdf_params_; }
    [[nodiscard]] core::BlockHeight last_scanned_height() const noexcept { return last_scanned_height_; }
    [[nodiscard]] const core::Hash256& last_scanned_hash() const noexcept { return last_scanned_hash_; }

    [[nodiscard]] const std::string& network_id() const noexcept { return network_id_; }
    [[nodiscard]] uint32_t chain_id() const noexcept { return chain_id_; }
    void set_network_identity(std::string net_id, uint32_t cid) {
        ensure_unlocked();
        network_id_ = std::move(net_id);
        chain_id_ = cid;
        save();
    }

    [[nodiscard]] const std::vector<AccountEntry>& accounts() const noexcept { return accounts_; }
    [[nodiscard]] const std::vector<AddressEntry>& addresses() const noexcept { return addresses_; }
    [[nodiscard]] const std::vector<LegacyKeyEntry>& legacy_keys() const noexcept { return legacy_keys_; }

    [[nodiscard]] HDWallet* hd_wallet() noexcept {
        return (is_unlocked_ && hd_wallet_.has_value()) ? &(*hd_wallet_) : nullptr;
    }
    [[nodiscard]] const HDWallet* hd_wallet() const noexcept {
        return (is_unlocked_ && hd_wallet_.has_value()) ? &(*hd_wallet_) : nullptr;
    }

    [[nodiscard]] std::string fingerprint() const {
        if (!is_unlocked_) return "LOCKED";
        if (hd_wallet_.has_value()) {
            return hd_wallet_->non_sensitive_fingerprint();
        }
        if (!legacy_keys_.empty()) {
            auto fp = CryptoUtils::sha256(legacy_keys_.front().public_key);
            return core::to_hex(fp).substr(0, 16);
        }
        return "EMPTY";
    }

    [[nodiscard]] std::vector<std::string> all_owned_addresses() const {
        std::vector<std::string> out;
        out.reserve(addresses_.size() + legacy_keys_.size());
        for (const auto& a : addresses_) out.push_back(a.address);
        for (const auto& l : legacy_keys_) out.push_back(l.address);
        return out;
    }

private:
    WalletVault(
        std::filesystem::path vault_path,
        std::optional<HDWallet> hd_wallet,
        KdfParams kdf,
        WalletType type)
        : vault_path_(std::move(vault_path)),
          kdf_params_(kdf),
          is_unlocked_(true),
          wallet_type_(type),
          created_at_(current_unix_seconds()),
          hd_wallet_(std::move(hd_wallet)) {
        validate_kdf_params(kdf_params_);
    }

    static uint64_t current_unix_seconds() noexcept {
        return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count());
    }

    static std::span<const uint8_t> as_bytes(std::string_view sv) noexcept {
        return std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(sv.data()), sv.size());
    }

    static void validate_password(std::string_view password, bool allow_weak_for_test) {
        if (password.empty()) {
            throw std::invalid_argument("Wallet password must not be empty");
        }
        if (!allow_weak_for_test && password.size() < MIN_PASSWORD_LENGTH) {
            throw std::invalid_argument("Wallet password must be at least 8 characters");
        }
    }

    static void validate_kdf_params(const KdfParams& p) {
        if (p.algorithm != ARGON2_ALGO_ID) {
            throw std::invalid_argument("Unsupported KDF algorithm (only Argon2id is supported)");
        }
        if (p.nb_lanes != 1U) {
            if (p.nb_lanes == 0U || p.nb_lanes > 16U) {
                throw std::invalid_argument("Invalid Argon2id lane count");
            }
        }
        if (p.nb_blocks < 8U * p.nb_lanes || p.nb_blocks > MAX_ARGON2_BLOCKS) {
            throw std::invalid_argument("Argon2id nb_blocks out of safe bounds [8*lanes .. 262144]");
        }
        if (p.nb_passes == 0U || p.nb_passes > MAX_ARGON2_PASSES) {
            throw std::invalid_argument("Argon2id nb_passes out of safe bounds [1 .. 32]");
        }
    }

    void ensure_unlocked() const {
        if (!is_unlocked_) {
            throw std::runtime_error("WalletVault is locked");
        }
    }

    void ensure_account_exists(uint32_t account) {
        for (const auto& a : accounts_) {
            if (a.account_index == account) return;
        }
        std::string label = (account == 0U) ? "Primary" : ("Account " + std::to_string(account));
        accounts_.push_back({account, std::move(label), 0U, 0U});
        std::sort(accounts_.begin(), accounts_.end(), [](const AccountEntry& x, const AccountEntry& y) {
            return x.account_index < y.account_index;
        });
    }

    void record_address_entry(const DerivedAddressInfo& info, std::string label, bool used) {
        for (auto& existing : addresses_) {
            if (existing.address == info.address) {
                if (!label.empty() && existing.label.empty()) {
                    existing.label = std::move(label);
                }
                if (used) existing.used = true;
                return;
            }
        }
        addresses_.push_back({info.account, info.change, info.index, info.address, std::move(label), used});
    }

    void derive_new_salt_and_key(std::string_view password) {
        csprng_bytes(salt_);
        auto derived = derive_argon2id_raw(as_bytes(password), salt_, kdf_params_, 32);
        std::memcpy(vault_key_.data(), derived.data(), 32);
        secure_wipe(derived.data(), derived.size());
    }

    [[nodiscard]] std::vector<uint8_t> serialize_plaintext_payload() const {
        core::BinarySerializer s;
        s.write_u32(CURRENT_FORMAT_VERSION);
        s.write_u8(static_cast<uint8_t>(wallet_type_));
        s.write_u64(created_at_);
        s.write_u32(BLOCKBUM_COIN_TYPE);
        s.write_string("m/44'/8888'/account'/change'/index'");

        std::optional<std::array<uint8_t, 64>> seed_opt =
            hd_wallet_.has_value() ? hd_wallet_->export_master_seed_for_vault() : std::nullopt;
        s.write_u8(seed_opt.has_value() ? 1U : 0U);
        if (seed_opt.has_value()) {
            s.write_bytes(*seed_opt);
            secure_wipe(seed_opt->data(), seed_opt->size());
        }

        s.write_u32(static_cast<uint32_t>(accounts_.size()));
        for (const auto& a : accounts_) {
            s.write_u32(a.account_index);
            s.write_string(a.label);
            s.write_u32(a.next_external_index);
            s.write_u32(a.next_internal_index);
        }

        s.write_u32(static_cast<uint32_t>(addresses_.size()));
        for (const auto& addr : addresses_) {
            s.write_u32(addr.account);
            s.write_u32(addr.change);
            s.write_u32(addr.index);
            s.write_string(addr.address);
            s.write_string(addr.label);
            s.write_u8(addr.used ? 1U : 0U);
        }

        s.write_u32(static_cast<uint32_t>(legacy_keys_.size()));
        for (const auto& leg : legacy_keys_) {
            s.write_string(leg.alias);
            s.write_string(leg.address);
            s.write_bytes(leg.public_key);
            s.write_bytes(leg.secret_key);
            s.write_u64(leg.created_at);
        }

        s.write_u64(last_scanned_height_);
        s.write_hash(last_scanned_hash_);
        s.write_string(fingerprint());

        return s.take_data();
    }

    [[nodiscard]] std::vector<uint8_t> serialize_encrypted_container(
        const std::array<uint8_t, 32>& key,
        const std::array<uint8_t, 16>& salt,
        const KdfParams& kdf,
        bool is_backup = false,
        uint64_t backup_timestamp = 0) const {

        std::array<uint8_t, 24> nonce24{};
        csprng_bytes(nonce24);

        core::BinarySerializer hdr;
        hdr.write_u8(MAGIC[0]);
        hdr.write_u8(MAGIC[1]);
        hdr.write_u8(MAGIC[2]);
        hdr.write_u8(MAGIC[3]);
        hdr.write_u32(CURRENT_FORMAT_VERSION); // format_version
        hdr.write_u32(CURRENT_FORMAT_VERSION); // min_reader_version
        hdr.write_u32(kdf.algorithm);
        hdr.write_u32(kdf.nb_blocks);
        hdr.write_u32(kdf.nb_passes);
        hdr.write_u32(kdf.nb_lanes);
        hdr.write_bytes(salt);
        hdr.write_bytes(nonce24);
        // Authenticated backup & chain metadata (protected by AEAD AD)
        hdr.write_string(network_id_);
        hdr.write_u32(chain_id_);
        hdr.write_string("SLIP-0010 Ed25519");
        hdr.write_string("m/44'/8888'/account'/change'/index'");
        hdr.write_u8(is_backup ? 1U : 0U);
        hdr.write_u64(backup_timestamp);
        auto ad = hdr.take_data();

        auto plaintext = serialize_plaintext_payload();
        std::vector<uint8_t> ciphertext(plaintext.size());
        std::array<uint8_t, 16> mac{};

        crypto_aead_lock(
            ciphertext.data(),
            mac.data(),
            key.data(),
            nonce24.data(),
            ad.data(),
            ad.size(),
            plaintext.data(),
            plaintext.size());

        secure_wipe(plaintext.data(), plaintext.size());

        std::vector<uint8_t> out;
        out.reserve(ad.size() + mac.size() + ciphertext.size());
        out.insert(out.end(), ad.begin(), ad.end());
        out.insert(out.end(), mac.begin(), mac.end());
        out.insert(out.end(), ciphertext.begin(), ciphertext.end());
        return out;
    }

    [[nodiscard]] static WalletVault decrypt_container(
        std::span<const uint8_t> raw,
        std::string_view password,
        const std::filesystem::path& source_path,
        BackupVerification* out_meta = nullptr) {

        if (raw.size() < 48) {
            throw std::runtime_error("Corrupted or truncated wallet file");
        }
        if (raw[0] != MAGIC[0] || raw[1] != MAGIC[1] || raw[2] != MAGIC[2] || raw[3] != MAGIC[3]) {
            throw std::runtime_error("Unrecognized wallet file header (expected BBW2 encrypted vault)");
        }

        core::BinaryDeserializer d(raw.subspan(4));
        uint32_t format_ver = d.read_u32();
        uint32_t min_reader_ver = d.read_u32();
        if (min_reader_ver > CURRENT_FORMAT_VERSION) {
            throw std::runtime_error(
                "Wallet vault requires newer BlockBum reader version " + std::to_string(min_reader_ver));
        }

        KdfParams kdf;
        kdf.algorithm = d.read_u32();
        kdf.nb_blocks = d.read_u32();
        kdf.nb_passes = d.read_u32();
        kdf.nb_lanes = d.read_u32();
        validate_kdf_params(kdf);

        auto salt_vec = d.read_bytes();
        auto nonce_vec = d.read_bytes();
        if (salt_vec.size() != 16 || nonce_vec.size() != 24) {
            throw std::runtime_error("Invalid salt or nonce length in wallet header");
        }

        std::string net_id = d.read_string();
        uint32_t chain_id = d.read_u32();
        std::string scheme = d.read_string();
        std::string deriv_path = d.read_string();
        (void)d.read_u8(); // is_backup flag
        uint64_t backup_ts = d.read_u64();

        if (out_meta) {
            out_meta->format_version = format_ver;
            out_meta->min_reader_version = min_reader_ver;
            out_meta->network_id = net_id;
            out_meta->chain_id = chain_id;
            out_meta->derivation_scheme = scheme;
            out_meta->derivation_path = deriv_path;
            out_meta->backup_created_at = backup_ts;
        }

        std::array<uint8_t, 16> salt{};
        std::memcpy(salt.data(), salt_vec.data(), 16);
        std::array<uint8_t, 24> nonce24{};
        std::memcpy(nonce24.data(), nonce_vec.data(), 24);

        const size_t ad_size = raw.size() - d.remaining();
        std::span<const uint8_t> ad = raw.subspan(0, ad_size);

        if (d.remaining() < 16) {
            throw std::runtime_error("Missing authentication tag in wallet file");
        }
        const size_t ct_size = d.remaining() - 16;
        const uint8_t* mac_ptr = raw.data() + ad_size;
        const uint8_t* ct_ptr = mac_ptr + 16;

        auto derived = derive_argon2id_raw(as_bytes(password), salt, kdf, 32);
        std::array<uint8_t, 32> key{};
        std::memcpy(key.data(), derived.data(), 32);
        secure_wipe(derived.data(), derived.size());

        std::vector<uint8_t> plaintext(ct_size);
        int auth_rc = crypto_aead_unlock(
            plaintext.data(),
            mac_ptr,
            key.data(),
            nonce24.data(),
            ad.data(),
            ad_size,
            ct_ptr,
            ct_size);

        if (auth_rc != 0) {
            secure_wipe(key.data(), key.size());
            secure_wipe(plaintext.data(), plaintext.size());
            throw std::runtime_error("Wallet decryption failed: incorrect password or tampered backup");
        }

        try {
            core::BinaryDeserializer pd(plaintext);
            uint32_t payload_ver = pd.read_u32();
            if (payload_ver != format_ver && payload_ver > CURRENT_FORMAT_VERSION) {
                throw std::runtime_error("Unsupported inner vault payload version");
            }
            auto wtype = static_cast<WalletType>(pd.read_u8());
            uint64_t created_at = pd.read_u64();
            uint32_t coin_type = pd.read_u32();
            std::string schema = pd.read_string();
            if (coin_type != BLOCKBUM_COIN_TYPE || schema.empty()) {
                throw std::runtime_error("Invalid coin type or derivation schema in vault");
            }

            std::optional<HDWallet> hd_opt;
            uint8_t has_seed = pd.read_u8();
            if (has_seed != 0U) {
                auto seed_bytes = pd.read_bytes();
                if (seed_bytes.size() != 64) {
                    throw std::runtime_error("Invalid master seed size in vault");
                }
                hd_opt = HDWallet::from_master_seed(seed_bytes);
                secure_wipe(seed_bytes.data(), seed_bytes.size());
            }

            WalletVault vault(source_path, std::move(hd_opt), kdf, wtype);
            vault.created_at_ = created_at;
            vault.network_id_ = std::move(net_id);
            vault.chain_id_ = chain_id;
            vault.salt_ = salt;
            vault.vault_key_ = key;
            secure_wipe(key.data(), key.size());

            uint32_t acc_cnt = pd.read_u32();
            for (uint32_t i = 0; i < acc_cnt; ++i) {
                AccountEntry a;
                a.account_index = pd.read_u32();
                a.label = pd.read_string();
                a.next_external_index = pd.read_u32();
                a.next_internal_index = pd.read_u32();
                if (vault.hd_wallet_.has_value()) {
                    vault.hd_wallet_->set_next_index(a.account_index, 0U, a.next_external_index);
                    vault.hd_wallet_->set_next_index(a.account_index, 1U, a.next_internal_index);
                }
                vault.accounts_.push_back(std::move(a));
            }

            uint32_t addr_cnt = pd.read_u32();
            for (uint32_t i = 0; i < addr_cnt; ++i) {
                AddressEntry entry;
                entry.account = pd.read_u32();
                entry.change = pd.read_u32();
                entry.index = pd.read_u32();
                entry.address = pd.read_string();
                entry.label = pd.read_string();
                entry.used = (pd.read_u8() != 0U);
                if (vault.hd_wallet_.has_value()) {
                    auto rederived = vault.hd_wallet_->derive_address(entry.account, entry.change, entry.index);
                    if (rederived.address != entry.address) {
                        throw std::runtime_error("Vault address integrity check failed during deterministic re-derivation");
                    }
                }
                vault.addresses_.push_back(std::move(entry));
            }

            uint32_t leg_cnt = pd.read_u32();
            for (uint32_t i = 0; i < leg_cnt; ++i) {
                LegacyKeyEntry leg;
                leg.alias = pd.read_string();
                leg.address = pd.read_string();
                auto pk = pd.read_bytes();
                auto sk = pd.read_bytes();
                leg.created_at = pd.read_u64();
                if (pk.size() != 32 || sk.size() != 64) {
                    secure_wipe(sk.data(), sk.size());
                    throw std::runtime_error("Invalid legacy key length in vault");
                }
                std::memcpy(leg.public_key.data(), pk.data(), 32);
                std::memcpy(leg.secret_key.data(), sk.data(), 64);
                secure_wipe(sk.data(), sk.size());
                vault.legacy_keys_.push_back(std::move(leg));
            }

            vault.last_scanned_height_ = pd.read_u64();
            vault.last_scanned_hash_ = pd.read_hash();
            std::string expected_fp = pd.read_string();
            if (vault.fingerprint() != expected_fp) {
                throw std::runtime_error("Vault fingerprint mismatch after decryption");
            }

            secure_wipe(plaintext.data(), plaintext.size());
            return vault;
        } catch (...) {
            secure_wipe(key.data(), key.size());
            secure_wipe(plaintext.data(), plaintext.size());
            throw;
        }
    }

    [[nodiscard]] static std::vector<uint8_t> read_file_bytes(const std::filesystem::path& p) {
        std::ifstream in(p, std::ios::binary | std::ios::ate);
        if (!in.is_open()) {
            throw std::runtime_error("Failed to open wallet file: " + p.string());
        }
        auto sz = in.tellg();
        if (sz < 0 || static_cast<size_t>(sz) > 64ULL * 1024ULL * 1024ULL) {
            throw std::runtime_error("Invalid wallet file size: " + p.string());
        }
        in.seekg(0, std::ios::beg);
        std::vector<uint8_t> buf(static_cast<size_t>(sz));
        if (!buf.empty()) {
            in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
        }
        return buf;
    }

    static void write_file_atomic(const std::filesystem::path& target, std::span<const uint8_t> data) {
        if (target.has_parent_path()) {
            std::filesystem::create_directories(target.parent_path());
        }
        std::filesystem::path tmp = target;
        tmp += ".tmp";

        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            if (!out.is_open()) {
                throw std::runtime_error("Failed to write temporary wallet file: " + tmp.string());
            }
            out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
            out.flush();
            if (!out.good()) {
                throw std::runtime_error("I/O error flushing wallet file: " + tmp.string());
            }
        }

        if (std::filesystem::exists(target)) {
            std::filesystem::path bak = target;
            bak += ".bak";
            std::error_code ec;
            std::filesystem::copy_file(target, bak, std::filesystem::copy_options::overwrite_existing, ec);
        }

        std::error_code rename_ec;
        std::filesystem::rename(tmp, target, rename_ec);
        if (rename_ec) {
            // Fallback on Windows when destination exists across filesystems/locks
            std::filesystem::copy_file(tmp, target, std::filesystem::copy_options::overwrite_existing);
            std::error_code rm_ec;
            std::filesystem::remove(tmp, rm_ec);
        }
    }

    std::filesystem::path vault_path_;
    KdfParams kdf_params_{};
    std::array<uint8_t, 16> salt_{};
    std::array<uint8_t, 32> vault_key_{};
    bool is_unlocked_{false};
    WalletType wallet_type_{WalletType::HdSlip0010Ed25519};
    uint64_t created_at_{0};
    std::string network_id_{"blockbum-mainnet"};
    uint32_t chain_id_{BLOCKBUM_COIN_TYPE};
    std::optional<HDWallet> hd_wallet_;
    std::vector<AccountEntry> accounts_;
    std::vector<AddressEntry> addresses_;
    std::vector<LegacyKeyEntry> legacy_keys_;
    core::BlockHeight last_scanned_height_{0};
    core::Hash256 last_scanned_hash_{};
};

} // namespace blockbum::crypto
