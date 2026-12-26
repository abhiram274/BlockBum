#include <gtest/gtest.h>

#include "blockbum/core/account_ledger.hpp"
#include "blockbum/core/blockchain.hpp"
#include "blockbum/core/consensus.hpp"
#include "blockbum/core/economic_model.hpp"
#include "blockbum/core/mempool.hpp"
#include "blockbum/core/node_coordinator.hpp"
#include "blockbum/core/wallet_scanner.hpp"
#include "blockbum/crypto/bip39.hpp"
#include "blockbum/crypto/hd_wallet.hpp"
#include "blockbum/crypto/standard_crypto.hpp"
#include "blockbum/crypto/wallet.hpp"
#include "blockbum/crypto/wallet_vault.hpp"
#include "blockbum/rpc/rpc_http_server.hpp"
#include "blockbum/rpc/rpc_server.hpp"
#include "blockbum/storage/file_storage.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

using namespace blockbum;
using namespace blockbum::core;
using namespace blockbum::consensus;
using namespace blockbum::crypto;
using namespace blockbum::ledger;
using namespace blockbum::rpc;
using namespace blockbum::storage;

namespace {

std::filesystem::path make_temp_dir(const std::string& name) {
    auto dir = std::filesystem::temp_directory_path() / ("blockbum_vault_test_" + name);
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    return dir;
}

Transaction make_signed_tx(const std::string& sender,
                           const KeyPair& keys,
                           const std::string& recipient,
                           Balance amount,
                           Balance fee,
                           Nonce nonce,
                           uint64_t ts,
                           const ICryptoEngine& crypto) {
    Transaction tx;
    tx.version = 1;
    tx.timestamp = ts;
    tx.sender = sender;
    tx.sender_pubkey = keys.public_key;
    tx.recipient = recipient;
    tx.amount = amount;
    tx.fee = fee;
    tx.nonce = nonce;
    auto pre = tx.serialize_for_id();
    tx.signature = crypto.sign(pre, keys.secret_key);
    tx.tx_id = crypto.hash256(pre);
    return tx;
}

} // namespace

// ============================================================================
// 1. Official RFC 9106 Section 5.3 Argon2id Test Vector
// ============================================================================
TEST(WalletVaultRecoveryTest, Rfc9106Argon2idVectorVerification) {
    std::vector<uint8_t> pass(32, 0x01);
    std::vector<uint8_t> salt(16, 0x02);
    std::vector<uint8_t> secret_key(8, 0x03);
    std::vector<uint8_t> ad(12, 0x04);

    WalletVault::KdfParams rfc_params{};
    rfc_params.algorithm = CRYPTO_ARGON2_ID;
    rfc_params.nb_blocks = 32U;
    rfc_params.nb_passes = 3U;
    rfc_params.nb_lanes = 4U;

    auto tag = WalletVault::derive_argon2id_raw(pass, salt, rfc_params, 32, secret_key, ad);
    EXPECT_EQ(to_hex(tag), "0d640df58d78766c08c037a34a8b53c9d01ef0452d75b65eb52520e96b01e659");
}

// ============================================================================
// 2. Password Strength, AEAD Header/Ciphertext Tamper, & OOM Bounds
// ============================================================================
TEST(WalletVaultRecoveryTest, EncryptionSecurityTamperDetectionAndPasswordRotation) {
    auto dir = make_temp_dir("security");
    auto vault_path = dir / "main.bbwallet";
    auto kdf = WalletVault::KdfParams::fast_for_testing();

    // Weak / short password rejected in default mode
    std::string m_discard;
    EXPECT_THROW(
        (void)WalletVault::create_new(vault_path, "short", 12, "", m_discard, kdf, false),
        std::invalid_argument);
    EXPECT_THROW(
        (void)WalletVault::create_new(vault_path, "", 12, "", m_discard, kdf, true),
        std::invalid_argument);

    std::string mnemonic;
    WalletVault vault = WalletVault::create_new(vault_path, "StrongVaultPass#1", 12, "", mnemonic, kdf);
    EXPECT_TRUE(vault.is_unlocked());
    EXPECT_TRUE(Bip39::validate_mnemonic(mnemonic).is_valid);
    std::string orig_fp = vault.fingerprint();
    ASSERT_FALSE(vault.addresses().empty());
    std::string primary_addr = vault.addresses().front().address;

    vault.lock();
    EXPECT_FALSE(vault.is_unlocked());
    EXPECT_EQ(vault.fingerprint(), "LOCKED");

    // Wrong password rejected cleanly
    EXPECT_THROW((void)WalletVault::unlock(vault_path, "WrongPass#999"), std::runtime_error);

    // Correct password unlocks exact same fingerprint and address
    WalletVault unlocked = WalletVault::unlock(vault_path, "StrongVaultPass#1");
    EXPECT_EQ(unlocked.fingerprint(), orig_fp);
    EXPECT_EQ(unlocked.addresses().front().address, primary_addr);

    // Password change rotates key/salt and rejects old password afterwards
    unlocked.change_password("StrongVaultPass#1", "RotatedVaultPass#2");
    unlocked.lock();
    EXPECT_THROW((void)WalletVault::unlock(vault_path, "StrongVaultPass#1"), std::runtime_error);
    WalletVault reunlocked = WalletVault::unlock(vault_path, "RotatedVaultPass#2");
    EXPECT_EQ(reunlocked.fingerprint(), orig_fp);

    // Tampering with header AD (format_version byte at offset 4) MUST fail Poly1305 AEAD check
    std::ifstream in(vault_path, std::ios::binary);
    std::vector<uint8_t> tampered_hdr((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    ASSERT_GT(tampered_hdr.size(), 64U);
    tampered_hdr[8] ^= 0x01; // Flip bit in min_reader_version or KDF params in AD
    auto hdr_bad_path = dir / "tampered_hdr.bbwallet";
    std::ofstream out1(hdr_bad_path, std::ios::binary);
    out1.write(reinterpret_cast<const char*>(tampered_hdr.data()), static_cast<std::streamsize>(tampered_hdr.size()));
    out1.close();
    EXPECT_THROW((void)WalletVault::unlock(hdr_bad_path, "RotatedVaultPass#2"), std::runtime_error);

    // Tampering with last byte of ciphertext MUST fail Poly1305 AEAD check
    std::vector<uint8_t> tampered_ct = tampered_hdr;
    tampered_ct[8] ^= 0x01; // Restore header
    tampered_ct.back() ^= 0xFF; // Corrupt ciphertext
    auto ct_bad_path = dir / "tampered_ct.bbwallet";
    std::ofstream out2(ct_bad_path, std::ios::binary);
    out2.write(reinterpret_cast<const char*>(tampered_ct.data()), static_cast<std::streamsize>(tampered_ct.size()));
    out2.close();
    EXPECT_THROW((void)WalletVault::unlock(ct_bad_path, "RotatedVaultPass#2"), std::runtime_error);

    // Reject OOM KDF nb_blocks bomb in header before allocation
    std::vector<uint8_t> oom_hdr = tampered_hdr;
    oom_hdr[8] ^= 0x01; // Restore min_reader_version
    // Offset 16 is kdf.nb_blocks in LE: set to 0x00FFFFFF (16 GiB)
    oom_hdr[16] = 0xFF;
    oom_hdr[17] = 0xFF;
    oom_hdr[18] = 0xFF;
    oom_hdr[19] = 0x00;
    auto oom_path = dir / "oom.bbwallet";
    std::ofstream out3(oom_path, std::ios::binary);
    out3.write(reinterpret_cast<const char*>(oom_hdr.data()), static_cast<std::streamsize>(oom_hdr.size()));
    out3.close();
    EXPECT_THROW((void)WalletVault::unlock(oom_path, "RotatedVaultPass#2"), std::invalid_argument);

    std::filesystem::remove_all(dir);
}

// ============================================================================
// 3. Cross-Machine Encrypted Backup Portability & Multi-Account Rescan E2E
// ============================================================================
TEST(WalletVaultRecoveryTest, PortableBackupExportVerifyRestoreAndSpendAcrossNodes) {
    auto dir = make_temp_dir("portability");
    auto node_a_dir = dir / "machine_a";
    auto node_b_dir = dir / "machine_b";
    auto backup_file = dir / "portable_backup.bbwallet";
    auto kdf = WalletVault::KdfParams::fast_for_testing();
    auto crypto = std::make_shared<StandardCryptoEngine>();

    // --- Machine A: Shared blockchain + initial wallet creation & activity ---
    auto chain_a = std::make_shared<Blockchain>(nullptr);
    chain_a->initialize();
    auto ledger_a = std::make_shared<AccountLedger>();
    auto mempool_a = std::make_shared<Mempool>();
    auto pow = std::make_shared<PoWConsensusEngine>(4, 10, 100);
    NodeCoordinator coord_a(chain_a, ledger_a, mempool_a, pow, crypto, true);

    auto alice_keys = crypto->generate_keypair();
    std::string alice_addr = "bb1" + to_hex(alice_keys.public_key).substr(0, 40);
    auto miner_keys = crypto->generate_keypair();
    std::string miner_addr = "bb1" + to_hex(miner_keys.public_key).substr(0, 40);
    auto ext_keys = crypto->generate_keypair();
    std::string ext_addr = "bb1" + to_hex(ext_keys.public_key).substr(0, 40);

    coord_a.seed_genesis_balance(alice_addr, 3'000'000ULL);

    std::string fp_a;
    std::string addr0, addr0_1, addr1_0;
    {
        std::string mnemonic_a;
        WalletVault vault_a = WalletVault::create_new(
            node_a_dir / "wallet.bbwallet", "MachineAPass#123", 24, "secret25", mnemonic_a, kdf);
        fp_a = vault_a.fingerprint();
        addr0 = vault_a.addresses().front().address;
        addr0_1 = vault_a.derive_next_address(0U, 0U, "Savings").address;
        auto acc1 = vault_a.create_account("Trading");
        ASSERT_EQ(acc1.account_index, 1U);
        addr1_0 = vault_a.addresses().back().address;

        // Fund addr0 (600k) and addr1_0 (400k) in Block 1
        ASSERT_TRUE(coord_a.submit_transaction(
            make_signed_tx(alice_addr, alice_keys, addr0, 600'000ULL, 3'000ULL, 1ULL, 1700000100ULL, *crypto), 100).accepted);
        ASSERT_TRUE(coord_a.submit_transaction(
            make_signed_tx(alice_addr, alice_keys, addr1_0, 400'000ULL, 3'000ULL, 2ULL, 1700000101ULL, *crypto), 101).accepted);
        BlockAssemblyOptions b1;
        b1.producer_id = miner_addr;
        b1.reward_recipient = miner_addr;
        b1.timestamp = 1700000200ULL;
        ASSERT_TRUE(coord_a.assemble_produce_and_submit(b1).accepted);

        // Spend from addr0 -> addr0_1 (internal wallet transfer, nonce 1) and -> ext_addr (nonce 2)
        Transaction tx_to_self{};
        tx_to_self.version = 1;
        tx_to_self.timestamp = 1700000250ULL;
        tx_to_self.recipient = addr0_1;
        tx_to_self.amount = 150'000ULL;
        tx_to_self.fee = 3'000ULL;
        tx_to_self.nonce = 1ULL;
        ASSERT_TRUE(vault_a.sign_transaction(tx_to_self, addr0, *crypto));

        Transaction tx_to_ext{};
        tx_to_ext.version = 1;
        tx_to_ext.timestamp = 1700000251ULL;
        tx_to_ext.recipient = ext_addr;
        tx_to_ext.amount = 50'000ULL;
        tx_to_ext.fee = 3'000ULL;
        tx_to_ext.nonce = 2ULL;
        ASSERT_TRUE(vault_a.sign_transaction(tx_to_ext, addr0, *crypto));

        ASSERT_TRUE(coord_a.submit_transaction(tx_to_self, 250).accepted);
        ASSERT_TRUE(coord_a.submit_transaction(tx_to_ext, 251).accepted);
        BlockAssemblyOptions b2;
        b2.producer_id = miner_addr;
        b2.reward_recipient = miner_addr;
        b2.timestamp = 1700000300ULL;
        ASSERT_TRUE(coord_a.assemble_produce_and_submit(b2).accepted);

        // Export portable encrypted backup using an independent export password
        (void)vault_a.export_backup(backup_file, "PortableExport#999", kdf);
        vault_a.lock();
    }

    // Machine A's entire local wallet directory is completely destroyed
    std::filesystem::remove_all(node_a_dir);

    // Verify backup integrity before restoring
    auto bad_ver = WalletVault::verify_backup(backup_file, "WrongExportPassword");
    EXPECT_FALSE(bad_ver.valid);
    auto ok_ver = WalletVault::verify_backup(backup_file, "PortableExport#999");
    ASSERT_TRUE(ok_ver.valid) << ok_ver.error;
    EXPECT_EQ(ok_ver.fingerprint, fp_a);
    EXPECT_EQ(ok_ver.account_count, 2U);

    // --- Machine B: Independent node synced to same chain restores backup ---
    auto chain_b = std::make_shared<Blockchain>(nullptr);
    chain_b->initialize();
    auto ledger_b = std::make_shared<AccountLedger>();
    auto mempool_b = std::make_shared<Mempool>();
    NodeCoordinator coord_b(chain_b, ledger_b, mempool_b, pow, crypto, true);
    coord_b.seed_genesis_balance(alice_addr, 3'000'000ULL);
    for (BlockHeight h = 1; h <= chain_a->height(); ++h) {
        auto blk = chain_a->get_block_by_height(h);
        ASSERT_TRUE(blk.has_value());
        ASSERT_TRUE(coord_b.submit_block(*blk).accepted);
    }

    auto storage_b = std::make_shared<FileStorageEngine>();
    ASSERT_TRUE(storage_b->open((node_b_dir / "storage").string()));

    WalletVault vault_b = WalletVault::restore_from_backup(
        backup_file, "PortableExport#999",
        node_b_dir / "wallet.bbwallet", "MachineBLocal#456", kdf);

    EXPECT_EQ(vault_b.fingerprint(), fp_a);
    WalletBlockchainScanner scanner_b(storage_b);
    auto res_b = scanner_b.rescan_vault(*chain_b, vault_b);
    ASSERT_TRUE(res_b.completed) << res_b.error;

    // Exact recovered per-address balances & nonces:
    // addr0: 600,000 - 153,000 - 53,000 = 394,000, nonce = 2
    // addr0_1: 150,000, nonce = 0
    // addr1_0: 400,000, nonce = 0
    EXPECT_EQ(scanner_b.get_balance(addr0), 394'000ULL);
    EXPECT_EQ(scanner_b.get_nonce(addr0), 2ULL);
    EXPECT_EQ(scanner_b.get_balance(addr0_1), 150'000ULL);
    EXPECT_EQ(scanner_b.get_balance(addr1_0), 400'000ULL);
    EXPECT_TRUE(scanner_b.verify_against_ledger(*ledger_b));
    EXPECT_EQ(vault_b.last_scanned_height(), 2ULL);

    // Confirm sequential next_index didn't jump ahead by gap_limit (acc 0 ext next = 2)
    auto next_ext = vault_b.derive_next_address(0U, 0U, "PostRestore");
    EXPECT_EQ(next_ext.derivation_path, "m/44'/8888'/0'/0'/2'");

    // Sign and broadcast a spend on Machine B using recovered account 1
    Transaction spend_b{};
    spend_b.version = 1;
    spend_b.timestamp = 1700000400ULL;
    spend_b.recipient = ext_addr;
    spend_b.amount = 100'000ULL;
    spend_b.fee = 3'000ULL;
    spend_b.nonce = scanner_b.get_nonce(addr1_0) + 1ULL;
    ASSERT_TRUE(vault_b.sign_transaction(spend_b, addr1_0, *crypto));
    ASSERT_TRUE(coord_b.submit_transaction(spend_b, 400).accepted);

    BlockAssemblyOptions b3;
    b3.producer_id = miner_addr;
    b3.reward_recipient = miner_addr;
    b3.timestamp = 1700000450ULL;
    ASSERT_TRUE(coord_b.assemble_produce_and_submit(b3).accepted);
    EXPECT_EQ(ledger_b->get_balance(addr1_0), 297'000ULL);
    EXPECT_EQ(ledger_b->get_nonce(addr1_0), 1ULL);

    storage_b->close();
    std::filesystem::remove_all(dir);
}

// ============================================================================
// 4. Legacy BBWL (.wallet + .keystore.key) Migration into BBW2 Vault
// ============================================================================
TEST(WalletVaultRecoveryTest, LegacyKeystoreMigrationPreservesAddressesBalancesAndSigning) {
    auto dir = make_temp_dir("legacy_migrate");
    auto legacy_dir = dir / "legacy_wallet";
    auto vault_path = dir / "upgraded.bbwallet";
    auto kdf = WalletVault::KdfParams::fast_for_testing();
    auto crypto = std::make_shared<StandardCryptoEngine>();

    // Create legacy BBWL identity
    std::string legacy_addr;
    {
        Wallet legacy_wallet(legacy_dir, crypto);
        auto id = legacy_wallet.create_identity("founder_legacy");
        legacy_addr = id.address();
    }
    ASSERT_TRUE(std::filesystem::exists(legacy_dir / "founder_legacy.wallet"));

    // Setup chain with funds on legacy address
    auto chain = std::make_shared<Blockchain>(nullptr);
    chain->initialize();
    auto ledger = std::make_shared<AccountLedger>();
    auto mempool = std::make_shared<Mempool>();
    auto pow = std::make_shared<PoWConsensusEngine>(4, 10, 100);
    NodeCoordinator coord(chain, ledger, mempool, pow, crypto, true);
    coord.seed_genesis_balance(legacy_addr, 500'000ULL);

    // Create BBW2 vault and migrate legacy BBWL keystore into it
    std::string mnemonic;
    WalletVault vault = WalletVault::create_new(vault_path, "UpgradePass#123", 12, "", mnemonic, kdf);
    size_t migrated = vault.migrate_legacy_keystore(legacy_dir);
    EXPECT_EQ(migrated, 1U);
    // Original legacy .wallet file must remain untouched
    EXPECT_TRUE(std::filesystem::exists(legacy_dir / "founder_legacy.wallet"));

    // Idempotent second migration adds 0 duplicates
    EXPECT_EQ(vault.migrate_legacy_keystore(legacy_dir), 0U);
    vault.lock();

    // Reopen BBW2 without any .keystore.key dependency and spend from migrated legacy key
    std::filesystem::remove_all(legacy_dir);
    WalletVault reopened = WalletVault::unlock(vault_path, "UpgradePass#123");
    ASSERT_EQ(reopened.legacy_keys().size(), 1U);
    EXPECT_EQ(reopened.legacy_keys().front().address, legacy_addr);

    WalletBlockchainScanner scanner;
    RescanOptions ropts;
    auto res = scanner.rescan_vault(*chain, reopened, ropts);
    ASSERT_TRUE(res.completed);

    auto dest_keys = crypto->generate_keypair();
    std::string dest_addr = "bb1" + to_hex(dest_keys.public_key).substr(0, 40);
    Transaction legacy_spend{};
    legacy_spend.version = 1;
    legacy_spend.timestamp = 1700000100ULL;
    legacy_spend.recipient = dest_addr;
    legacy_spend.amount = 100'000ULL;
    legacy_spend.fee = 3'000ULL;
    legacy_spend.nonce = 1ULL;
    ASSERT_TRUE(reopened.sign_transaction(legacy_spend, legacy_addr, *crypto));
    ASSERT_TRUE(coord.submit_transaction(legacy_spend, 100).accepted);

    auto miner_keys = crypto->generate_keypair();
    std::string miner_addr = "bb1" + to_hex(miner_keys.public_key).substr(0, 40);
    BlockAssemblyOptions b1;
    b1.producer_id = miner_addr;
    b1.reward_recipient = miner_addr;
    b1.timestamp = 1700000200ULL;
    ASSERT_TRUE(coord.assemble_produce_and_submit(b1).accepted);
    EXPECT_EQ(ledger->get_balance(legacy_addr), 397'000ULL);
    EXPECT_EQ(ledger->get_balance(dest_addr), 100'000ULL);

    std::filesystem::remove_all(dir);
}

// ============================================================================
// 5. RpcServer blockbum_getBlocksRange & RpcHttpServer Auth Guard
// ============================================================================
TEST(WalletVaultRecoveryTest, RpcBlocksRangeAndBearerAuth) {
    auto chain = std::make_shared<Blockchain>(nullptr);
    chain->initialize();
    auto ledger = std::make_shared<AccountLedger>();
    auto mempool = std::make_shared<Mempool>();
    auto pow = std::make_shared<PoWConsensusEngine>(4, 10, 100);
    auto crypto = std::make_shared<StandardCryptoEngine>();
    NodeCoordinator coord(chain, ledger, mempool, pow, crypto, true);

    auto miner_keys = crypto->generate_keypair();
    std::string miner_addr = "bb1" + to_hex(miner_keys.public_key).substr(0, 40);
    BlockAssemblyOptions b1;
    b1.producer_id = miner_addr;
    b1.reward_recipient = miner_addr;
    b1.timestamp = 1700000100ULL;
    ASSERT_TRUE(coord.assemble_produce_and_submit(b1).accepted);

    RpcServer srv(chain, ledger, nullptr, nullptr);
    srv.set_auth_token("secret-rpc-token");

    EXPECT_FALSE(srv.is_authorized(""));
    EXPECT_FALSE(srv.is_authorized("wrong-token"));
    EXPECT_TRUE(srv.is_authorized("secret-rpc-token"));

    std::string rpc_resp = srv.handle_json_rpc(
        "blockbum_getBlocksRange",
        "{\"start_height\":0,\"count\":10}",
        "42");
    EXPECT_NE(rpc_resp.find("\"tip_height\":1"), std::string::npos);
    EXPECT_NE(rpc_resp.find("\"height\":0"), std::string::npos);
    EXPECT_NE(rpc_resp.find("\"height\":1"), std::string::npos);

    auto http_resp = srv.handle_http_request("GET", "/api/v1/blocks/range?start=1&count=1");
    EXPECT_EQ(http_resp.status_code, 200);
    EXPECT_NE(http_resp.body.find("\"height\":1"), std::string::npos);
    EXPECT_EQ(http_resp.body.find("\"height\":0"), std::string::npos);
}

// ============================================================================
// 6. Complete Backup Export/Verify, Failure Modes, Version Guard, & Leak Audit
// ============================================================================
TEST(WalletVaultRecoveryTest, BackupExportFailureModesVersionGuardAndNoSecretLeakage) {
    auto dir = make_temp_dir("backup_audit");
    auto vault_path = dir / "active.bbwallet";
    auto backup_path = dir / "exported.bbwallet";
    auto restored_path = dir / "restored.bbwallet";
    auto kdf = WalletVault::KdfParams::fast_for_testing();

    std::string mnemonic;
    const std::string wallet_pw = "ActiveVault#2026";
    const std::string export_pw = "ExportVault#9999";
    WalletVault vault = WalletVault::create_new(vault_path, wallet_pw, 24, "bip39secret", mnemonic, kdf);
    auto acc1 = vault.create_account("ColdSavings");
    (void)vault.derive_next_address(0U, 0U, "Invoice#1");

    // Grab raw master seed solely to assert it NEVER appears plaintext in exported bytes
    auto seed_opt = vault.hd_wallet()->export_master_seed_for_vault();
    ASSERT_TRUE(seed_opt.has_value());
    std::vector<uint8_t> raw_seed(seed_opt->begin(), seed_opt->end());
    secure_wipe(seed_opt->data(), seed_opt->size());

    // 1. Wrong current password must fail backup export authorization
    EXPECT_THROW(
        (void)vault.export_backup_with_password_confirm("WrongCurrentPass", backup_path, export_pw, kdf),
        std::runtime_error);
    EXPECT_FALSE(std::filesystem::exists(backup_path));

    // 2. Authorized export writes, verifies, and embeds authenticated chain/backup metadata
    auto ver = vault.export_backup_with_password_confirm(wallet_pw, backup_path, export_pw, kdf);
    ASSERT_TRUE(ver.valid) << ver.error;
    EXPECT_EQ(ver.format_version, WalletVault::CURRENT_FORMAT_VERSION);
    EXPECT_EQ(ver.min_reader_version, WalletVault::CURRENT_FORMAT_VERSION);
    EXPECT_EQ(ver.network_id, "blockbum-mainnet");
    EXPECT_EQ(ver.chain_id, BLOCKBUM_COIN_TYPE);
    EXPECT_EQ(ver.derivation_scheme, "SLIP-0010 Ed25519");
    EXPECT_EQ(ver.derivation_path, "m/44'/8888'/account'/change'/index'");
    EXPECT_GT(ver.backup_created_at, 0ULL);
    EXPECT_EQ(ver.account_count, 2U);
    EXPECT_EQ(ver.address_count, 3U);

    // 3. No plaintext seed, mnemonic words, or passwords in raw exported backup bytes
    std::ifstream in(backup_path, std::ios::binary);
    std::vector<uint8_t> raw_backup((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    EXPECT_EQ(std::search(raw_backup.begin(), raw_backup.end(), raw_seed.begin(), raw_seed.end()), raw_backup.end());
    secure_wipe(raw_seed.data(), raw_seed.size());

    std::string raw_str(raw_backup.begin(), raw_backup.end());
    EXPECT_EQ(raw_str.find(wallet_pw), std::string::npos);
    EXPECT_EQ(raw_str.find(export_pw), std::string::npos);
    EXPECT_EQ(raw_str.find(mnemonic), std::string::npos);
    EXPECT_EQ(raw_str.find("ColdSavings"), std::string::npos); // Account labels stay inside AEAD ciphertext
    secure_wipe(mnemonic.data(), mnemonic.size());

    // 4. Wrong backup password rejected
    auto wrong_pw_ver = WalletVault::verify_backup(backup_path, "WrongBackupPass!");
    EXPECT_FALSE(wrong_pw_ver.valid);

    // 5. Modified metadata / modified ciphertext rejected
    std::vector<uint8_t> mod_net = raw_backup;
    auto net_pos = raw_str.find("blockbum-mainnet");
    ASSERT_NE(net_pos, std::string::npos);
    mod_net[net_pos + 9] = 't'; // Mutate authenticated AD header ("mainnet" -> "tainnet")
    auto mod_net_path = dir / "mod_net.bbwallet";
    {
        std::ofstream o(mod_net_path, std::ios::binary);
        o.write(reinterpret_cast<const char*>(mod_net.data()), static_cast<std::streamsize>(mod_net.size()));
    }
    EXPECT_FALSE(WalletVault::verify_backup(mod_net_path, export_pw).valid);

    // 6. Corrupted / truncated file rejected cleanly
    auto trunc_path = dir / "corrupted.bbwallet";
    {
        std::ofstream o(trunc_path, std::ios::binary);
        o.write(reinterpret_cast<const char*>(raw_backup.data()), 30);
    }
    EXPECT_FALSE(WalletVault::verify_backup(trunc_path, export_pw).valid);
    EXPECT_THROW(
        (void)WalletVault::restore_from_backup(trunc_path, export_pw, restored_path, "LocalPass#1", kdf),
        std::runtime_error);

    // 7. Incompatible future backup version rejected explicitly
    std::vector<uint8_t> future_ver = raw_backup;
    future_ver[8] = 99; // min_reader_version = 99 at offset 8
    future_ver[9] = 0;
    future_ver[10] = 0;
    future_ver[11] = 0;
    auto future_path = dir / "future_v99.bbwallet";
    {
        std::ofstream o(future_path, std::ios::binary);
        o.write(reinterpret_cast<const char*>(future_ver.data()), static_cast<std::streamsize>(future_ver.size()));
    }
    auto future_res = WalletVault::verify_backup(future_path, export_pw);
    EXPECT_FALSE(future_res.valid);
    EXPECT_NE(future_res.error.find("newer BlockBum reader version"), std::string::npos);

    // 8. Clean export & import round trip reproduces exact account metadata & addresses
    WalletVault imported = WalletVault::restore_from_backup(
        backup_path, export_pw, restored_path, "NewDevicePass#2026", kdf);
    EXPECT_EQ(imported.fingerprint(), vault.fingerprint());
    EXPECT_EQ(imported.accounts().size(), 2U);
    EXPECT_EQ(imported.accounts()[1].label, acc1.label);
    EXPECT_EQ(imported.addresses().size(), 3U);

    vault.lock();
    imported.lock();
    std::filesystem::remove_all(dir);
}

// ============================================================================
// 7. 12-Word & 24-Word Restoration Parity + Existing Wallet Overwrite Guard
// ============================================================================
TEST(WalletVaultRecoveryTest, RestoreTwelveAndTwentyFourWordParityAndOverwriteGuard) {
    auto dir = make_temp_dir("restore_guard");
    auto v12_path = dir / "restored12.bbwallet";
    auto v24_path = dir / "restored24.bbwallet";
    auto backup_path = dir / "portable.bbwallet";
    auto kdf = WalletVault::KdfParams::fast_for_testing();
    auto crypto = std::make_shared<StandardCryptoEngine>();

    // Original 12-word wallet -> derive multi-account addresses
    std::string m12;
    std::string fp12, addr12_a0, addr12_a1;
    {
        WalletVault orig12 = WalletVault::create_new(dir / "orig12.bbwallet", "OrigPass12!", 12, "opt12", m12, kdf);
        fp12 = orig12.fingerprint();
        addr12_a0 = orig12.addresses().front().address;
        addr12_a1 = orig12.create_account("Savings").label;
        auto a1_addr = orig12.addresses().back().address;
        addr12_a1 = a1_addr;
        (void)orig12.export_backup(backup_path, "Backup12Pass!", kdf);
        orig12.lock();
    }

    // Restore 12-word wallet on fresh path -> identical fingerprint and addresses
    WalletVault rest12 = WalletVault::restore_from_mnemonic(v12_path, "NewLocal12!", m12, "opt12", kdf, false);
    EXPECT_EQ(rest12.fingerprint(), fp12);
    EXPECT_EQ(rest12.addresses().front().address, addr12_a0);
    EXPECT_EQ(rest12.derive_address(1U, 0U, 0U).address, addr12_a1);

    // Overwrite guard MUST reject overwriting existing wallet when overwrite == false
    EXPECT_THROW(
        (void)WalletVault::restore_from_mnemonic(v12_path, "NewLocal12!", m12, "opt12", kdf, false),
        std::runtime_error);
    EXPECT_THROW(
        (void)WalletVault::restore_from_backup(backup_path, "Backup12Pass!", v12_path, "NewLocal12!", kdf, false),
        std::runtime_error);

    // Explicit overwrite == true succeeds when confirmed
    WalletVault overwritten = WalletVault::restore_from_backup(
        backup_path, "Backup12Pass!", v12_path, "ConfirmedOverwrite#1", kdf, true);
    EXPECT_EQ(overwritten.fingerprint(), fp12);
    EXPECT_EQ(overwritten.accounts().size(), 2U);

    // 24-word deterministic restoration + exact multi-account equality across separate vaults
    std::string m24;
    std::string fp24, addr24;
    {
        WalletVault orig24 = WalletVault::create_new(dir / "orig24.bbwallet", "OrigPass24!", 24, "", m24, kdf);
        fp24 = orig24.fingerprint();
        addr24 = orig24.addresses().front().address;
        orig24.lock();
    }
    WalletVault rest24 = WalletVault::restore_from_mnemonic(v24_path, "FreshLocal24!", m24, "", kdf, false);
    EXPECT_EQ(rest24.fingerprint(), fp24);
    EXPECT_EQ(rest24.addresses().front().address, addr24);

    // Verify restored wallet can sign & verify a valid Ed25519 transaction
    Transaction tx{};
    tx.version = 1;
    tx.timestamp = 1700000100ULL;
    tx.recipient = addr12_a0;
    tx.amount = 1000ULL;
    tx.fee = 1000ULL;
    tx.nonce = 1ULL;
    ASSERT_TRUE(rest24.sign_transaction(tx, addr24, *crypto));
    EXPECT_TRUE(crypto->verify(tx.serialize_for_id(), tx.signature, tx.sender_pubkey));

    rest12.lock();
    overwritten.lock();
    rest24.lock();
    std::filesystem::remove_all(dir);
}
