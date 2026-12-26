#pragma once

#include "blockbum/crypto/icrypto.hpp"
#include "blockbum/crypto/standard_crypto.hpp"
#include "blockbum/crypto/e2e_encryption.hpp"
#include "blockbum/core/types.hpp"
#include "blockbum/core/serializer.hpp"
#include "blockbum/core/transaction.hpp"
#include <string>
#include <vector>
#include <cstring>
#include <memory>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <iomanip>
#include <sstream>

namespace blockbum::crypto {

struct IdentityMetadata {
    std::string alias;
    std::string address;
    PublicKey public_key;
    uint64_t created_at{0};
};

// Wallet Identity holding keys in local memory
class Identity {
public:
    Identity(std::string alias, KeyPair keypair, uint64_t created_at = 0)
        : alias_(std::move(alias)), keypair_(keypair), created_at_(created_at) {
        address_ = "bb1" + core::to_hex(keypair_.public_key).substr(0, 40);
    }

    [[nodiscard]] const std::string& alias() const noexcept { return alias_; }
    [[nodiscard]] const std::string& address() const noexcept { return address_; }
    [[nodiscard]] const PublicKey& public_key() const noexcept { return keypair_.public_key; }
    [[nodiscard]] const SecretKey& secret_key() const noexcept { return keypair_.secret_key; }
    [[nodiscard]] uint64_t created_at() const noexcept { return created_at_; }

    [[nodiscard]] Signature sign(std::span<const uint8_t> message, const ICryptoEngine& engine) const {
        return engine.sign(message, keypair_.secret_key);
    }

    // Export identity seed/secret for backup
    [[nodiscard]] std::string export_recovery_phrase() const {
        return core::to_hex(std::span<const uint8_t>(keypair_.secret_key.data(), 32));
    }

private:
    std::string alias_;
    KeyPair keypair_;
    std::string address_;
    uint64_t created_at_{0};
};

// Local Keystore and Wallet abstraction
class Wallet {
public:
    explicit Wallet(std::filesystem::path keystore_dir,
                    std::shared_ptr<ICryptoEngine> engine = std::make_shared<StandardCryptoEngine>())
        : keystore_dir_(std::move(keystore_dir)), engine_(std::move(engine)) {
        if (!std::filesystem::exists(keystore_dir_)) {
            std::filesystem::create_directories(keystore_dir_);
        }
    }

    Identity create_identity(const std::string& alias) {
        validate_alias(alias);
        if (has_identity(alias)) {
            throw std::runtime_error("Identity alias already exists: " + alias);
        }

        auto kp = engine_->generate_keypair();
        Identity id(alias, kp);
        save_identity(id);
        identities_.push_back(id);
        return id;
    }

    Identity recover_identity(const std::string& alias, const std::string& recovery_hex) {
        validate_alias(alias);
        if (has_identity(alias)) {
            throw std::runtime_error("Identity alias already exists: " + alias);
        }

        auto seed_bytes = core::from_hex(recovery_hex);
        auto* std_engine = dynamic_cast<StandardCryptoEngine*>(engine_.get());
        if (!std_engine) {
            throw std::runtime_error("Recovery requires StandardCryptoEngine");
        }
        KeyPair kp = std_engine->derive_keypair_from_seed(seed_bytes);

        Identity id(alias, kp);
        save_identity(id);
        identities_.push_back(id);
        return id;
    }

    [[nodiscard]] bool has_identity(const std::string& alias) const {
        validate_alias(alias);
        for (const auto& id : identities_) {
            if (id.alias() == alias) return true;
        }
        return std::filesystem::exists(keystore_dir_ / (alias + ".wallet"));
    }

    [[nodiscard]] std::vector<IdentityMetadata> list_identities() {
        load_all();
        std::vector<IdentityMetadata> meta;
        meta.reserve(identities_.size());
        for (const auto& id : identities_) {
            meta.push_back({id.alias(), id.address(), id.public_key(), id.created_at()});
        }
        return meta;
    }

    [[nodiscard]] std::optional<Identity> get_identity(const std::string& alias) {
        load_all();
        for (const auto& id : identities_) {
            if (id.alias() == alias) return id;
        }
        return std::nullopt;
    }

    // Sign transaction with specific identity
    bool sign_transaction(core::Transaction& tx, const std::string& sender_alias) {
        auto id = get_identity(sender_alias);
        if (!id.has_value()) return false;

        tx.sender = id->address();
        tx.sender_pubkey = id->public_key();
        auto data_to_sign = tx.serialize_for_id();
        tx.signature = id->sign(data_to_sign, *engine_);
        tx.tx_id = engine_->hash256(data_to_sign);
        return true;
    }

    // Verify transaction signature
    [[nodiscard]] bool verify_transaction(const core::Transaction& tx) const {
        auto data_to_sign = tx.serialize_for_id();
        return engine_->verify(data_to_sign, tx.signature, tx.sender_pubkey);
    }

private:
    static void validate_alias(const std::string& alias) {
        if (alias.empty() || alias.size() > 64) {
            throw std::invalid_argument("Wallet alias must be 1..64 characters");
        }
        for (char c : alias) {
            bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                      (c >= '0' && c <= '9') || c == '-' || c == '_';
            if (!ok) {
                throw std::invalid_argument("Invalid character in wallet alias (prevents path traversal)");
            }
        }
    }

    void save_identity(const Identity& id) {
        validate_alias(id.alias());
        auto wallet_file = keystore_dir_ / (id.alias() + ".wallet");

        core::BinarySerializer s;
        s.write_string(id.alias());
        s.write_bytes(id.public_key());
        s.write_bytes(id.secret_key());
        s.write_u64(id.created_at());

        auto plaintext = s.take_data();
        core::Hash256 key = derive_keystore_key();
        uint8_t nonce_bytes[8]{};
        detail::fill_os_csprng(nonce_bytes);
        uint64_t nonce = 0;
        std::memcpy(&nonce, nonce_bytes, sizeof(nonce));
        auto ciphertext = E2EEncryptionEngine::encrypt(plaintext, key, nonce);
        crypto_wipe(plaintext.data(), plaintext.size());
        crypto_wipe(key.data(), key.size());

        std::ofstream out(wallet_file, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            throw std::runtime_error("Failed to write keystore file: " + wallet_file.string());
        }
        const uint8_t magic[4] = {'B', 'B', 'W', 'L'};
        out.write(reinterpret_cast<const char*>(magic), 4);
        out.write(reinterpret_cast<const char*>(nonce_bytes), 8);
        out.write(reinterpret_cast<const char*>(ciphertext.data()), static_cast<std::streamsize>(ciphertext.size()));
    }

    core::Hash256 derive_keystore_key() const {
        auto key_file = keystore_dir_ / ".keystore.key";
        std::array<uint8_t, 32> raw{};
        if (std::filesystem::exists(key_file)) {
            std::ifstream kf(key_file, std::ios::binary);
            if (kf.is_open()) {
                kf.read(reinterpret_cast<char*>(raw.data()), 32);
                if (kf.gcount() == 32) {
                    auto derived = CryptoUtils::sha256(raw);
                    crypto_wipe(raw.data(), raw.size());
                    return derived;
                }
            }
        }
        detail::fill_os_csprng(raw);
        std::ofstream kf(key_file, std::ios::binary | std::ios::trunc);
        if (kf.is_open()) {
            kf.write(reinterpret_cast<const char*>(raw.data()), 32);
        }
        auto derived = CryptoUtils::sha256(raw);
        crypto_wipe(raw.data(), raw.size());
        return derived;
    }

    void load_all() {
        if (!identities_.empty()) return;

        for (const auto& entry : std::filesystem::directory_iterator(keystore_dir_)) {
            if (entry.path().extension() == ".wallet") {
                std::ifstream in(entry.path(), std::ios::binary);
                if (!in.is_open()) continue;

                std::vector<uint8_t> raw((std::istreambuf_iterator<char>(in)),
                                          std::istreambuf_iterator<char>());
                if (raw.empty()) continue;

                try {
                    std::vector<uint8_t> buffer;
                    if (raw.size() >= 12 && raw[0] == 'B' && raw[1] == 'B' && raw[2] == 'W' && raw[3] == 'L') {
                        uint64_t nonce = 0;
                        std::memcpy(&nonce, raw.data() + 4, 8);
                        core::Hash256 key = derive_keystore_key();
                        std::span<const uint8_t> ct(raw.data() + 12, raw.size() - 12);
                        buffer = E2EEncryptionEngine::decrypt(ct, key, nonce);
                        crypto_wipe(key.data(), key.size());
                        if (buffer.empty()) continue;
                    } else {
                        buffer = std::move(raw);
                    }
                    core::BinaryDeserializer d(buffer);
                    std::string alias = d.read_string();
                    auto pub_bytes = d.read_bytes();
                    auto sec_bytes = d.read_bytes();
                    uint64_t created = d.read_u64();

                    KeyPair kp;
                    if (pub_bytes.size() == 32 && sec_bytes.size() == 64) {
                        std::copy(pub_bytes.begin(), pub_bytes.end(), kp.public_key.begin());
                        std::copy(sec_bytes.begin(), sec_bytes.end(), kp.secret_key.begin());
                        identities_.emplace_back(alias, kp, created);
                    }
                } catch (...) {
                    // Ignore corrupted wallet files
                }
            }
        }
    }

    std::filesystem::path keystore_dir_;
    std::shared_ptr<ICryptoEngine> engine_;
    std::vector<Identity> identities_;
};

} // namespace blockbum::crypto
