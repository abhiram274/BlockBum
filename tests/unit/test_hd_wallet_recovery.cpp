#include <gtest/gtest.h>

#include "blockbum/core/blockchain.hpp"
#include "blockbum/core/account_ledger.hpp"
#include "blockbum/core/consensus.hpp"
#include "blockbum/core/mempool.hpp"
#include "blockbum/core/node_coordinator.hpp"
#include "blockbum/core/wallet_scanner.hpp"
#include "blockbum/core/economic_model.hpp"
#include "blockbum/crypto/bip39.hpp"
#include "blockbum/crypto/hd_wallet.hpp"
#include "blockbum/crypto/standard_crypto.hpp"
#include "blockbum/crypto/crypto_utils.hpp"
#include "blockbum/storage/file_storage.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

using namespace blockbum;
using namespace blockbum::core;
using namespace blockbum::consensus;
using namespace blockbum::crypto;
using namespace blockbum::ledger;
using namespace blockbum::economics;
using namespace blockbum::storage;

// ============================================================================
// 1. Official BIP-39 12-Word & 24-Word Test Vectors & Validation Rules
// ============================================================================
TEST(HDWalletRecoveryTest, Bip39VectorsValidationAndGeneration) {
    // Canonical 2048-word list check
    EXPECT_EQ(BIP39_ENGLISH_WORDLIST.size(), 2048U);
    EXPECT_STREQ(BIP39_ENGLISH_WORDLIST[0], "abandon");
    EXPECT_STREQ(BIP39_ENGLISH_WORDLIST[2047], "zoo");

    // 1. 128-bit all-zeros entropy -> 12-word canonical phrase
    std::vector<uint8_t> z16(16, 0x00);
    std::string m12 = Bip39::entropy_to_mnemonic(z16);
    EXPECT_EQ(m12, "abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon about");
    EXPECT_TRUE(Bip39::validate_mnemonic(m12).valid);
    EXPECT_EQ(Bip39::mnemonic_to_entropy(m12), z16);

    // 2. BIP-39 Seed with empty passphrase & "TREZOR" passphrase
    auto seed12_empty = Bip39::mnemonic_to_seed(m12, "");
    EXPECT_EQ(to_hex(seed12_empty),
              "5eb00bbddcf069084889a8ab9155568165f5c453ccb85e70811aaed6f6da5fc"
              "19a5ac40b389cd370d086206dec8aa6c43daea6690f20ad3d8d48b2d2ce9e38e4");

    auto seed12_trezor = Bip39::mnemonic_to_seed(m12, "TREZOR");
    EXPECT_EQ(to_hex(seed12_trezor),
              "c55257c360c07c72029aebc1b53c05ed0362ada38ead3e3e9efa3708e5349553"
              "1f09a6987599d18264c1e1c92f2cf141630c7a3c4ab7c81b2f001698e7463b04");

    // 3. 256-bit all-zeros entropy -> 24-word canonical phrase & round-trip
    std::vector<uint8_t> z32(32, 0x00);
    std::string m24_zero = Bip39::entropy_to_mnemonic(z32);
    EXPECT_EQ(Bip39::validate_mnemonic(m24_zero).word_count, 24U);
    EXPECT_TRUE(Bip39::validate_mnemonic(m24_zero).valid);
    EXPECT_EQ(Bip39::mnemonic_to_entropy(m24_zero), z32);

    // 4. Canonical BIP-39 24-word vector + "TREZOR" passphrase
    const std::string m24_vec =
        "all hour make first leader extend hole alien behind guard gospel lava "
        "path output census museum junior mass reopen famous sing advance salt reform";
    EXPECT_TRUE(Bip39::validate_mnemonic(m24_vec).valid);
    auto seed24_trezor = Bip39::mnemonic_to_seed(m24_vec, "TREZOR");
    EXPECT_EQ(to_hex(seed24_trezor),
              "26e975ec644423f4a4c4f4215ef09b4bd7ef924e85d1d17c4cf3f136c2863cf6"
              "df0a475045652c57eb5fb41513ca2a2d67722b77e954b4b3fc11f7590449191d");

    // 5. CSPRNG random 12-word & 24-word generation uniqueness
    std::string rand12_a = Bip39::generate_mnemonic(12);
    std::string rand12_b = Bip39::generate_mnemonic(12);
    EXPECT_NE(rand12_a, rand12_b);
    EXPECT_TRUE(Bip39::validate_mnemonic(rand12_a).valid);
    EXPECT_EQ(Bip39::validate_mnemonic(rand12_a).word_count, 12U);

    std::string rand24 = Bip39::generate_mnemonic(24);
    EXPECT_TRUE(Bip39::validate_mnemonic(rand24).valid);
    EXPECT_EQ(Bip39::validate_mnemonic(rand24).word_count, 24U);

    // 6. Normalization of extra spaces and uppercase characters
    EXPECT_TRUE(Bip39::validate_mnemonic(
        "  ABANDON  abandon\tAbandon abandon abandon abandon abandon abandon abandon abandon abandon   ABOUT  ").valid);

    // 7. Reject corrupted checksum, unknown words, and invalid word counts
    auto bad_cs = Bip39::validate_mnemonic(
        "abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon");
    EXPECT_FALSE(bad_cs.valid);

    auto bad_word = Bip39::validate_mnemonic(
        "abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon notaword");
    EXPECT_FALSE(bad_word.valid);

    auto bad_len = Bip39::validate_mnemonic("abandon abandon abandon abandon abandon about");
    EXPECT_FALSE(bad_len.valid);
}

// ============================================================================
// 2. Official SLIP-0010 Ed25519 Test Vectors & Multi-Account Path Rules
// ============================================================================
TEST(HDWalletRecoveryTest, Slip0010Ed25519VectorsAndNonHardenedRejection) {
    // Official SLIP-0010 Ed25519 Test Vector 1: Seed = 000102030405060708090a0b0c0d0e0f
    auto seed1 = from_hex("000102030405060708090a0b0c0d0e0f");

    auto node_m = Slip0010Ed25519::derive_path(seed1, "m");
    EXPECT_EQ(to_hex(node_m.key), "2b4be7f19ee27bbf30c667b642d5f4aa69fd169872f8fc3059c08ebae2eb19e7");
    EXPECT_EQ(to_hex(node_m.chain_code), "90046a93de5380a72b5e45010748567d5ea02bbf6522f979e05c0d8d8ca9fffb");
    EXPECT_EQ(to_hex(Slip0010Ed25519::to_slip10_pubkey(node_m)),
              "00a4b2856bfec510abab89753fac1ac0e1112364e7d250545963f135f2a33188ed");

    auto node_m0 = Slip0010Ed25519::derive_path(seed1, "m/0'");
    EXPECT_EQ(to_hex(node_m0.key), "68e0fe46dfb67e368c75379acec591dad19df3cde26e63b93a8e704f1dade7a3");
    EXPECT_EQ(to_hex(node_m0.chain_code), "8b59aa11380b624e81507a27fedda59fea6d0b779a778918a2fd3590e16e9c69");
    EXPECT_EQ(to_hex(Slip0010Ed25519::to_slip10_pubkey(node_m0)),
              "008c8a13df77a28f3445213a0f432fde644acaa215fc72dcdf300d5efaa85d350c");

    auto node_m01 = Slip0010Ed25519::derive_path(seed1, "m/0'/1'");
    EXPECT_EQ(to_hex(node_m01.key), "b1d0bad404bf35da785a64ca1ac54b2617211d2777696fbffaf208f746ae84f2");
    EXPECT_EQ(to_hex(node_m01.chain_code), "a320425f77d1b5c2505a6b1b27382b37368ee640e3557c315416801243552f14");
    EXPECT_EQ(to_hex(Slip0010Ed25519::to_slip10_pubkey(node_m01)),
              "001932a5270f335bed617d5b935c80aedb1a35bd9fc1e31acafd5372c30f5c1187");

    auto node_m012 = Slip0010Ed25519::derive_path(seed1, "m/0'/1'/2'");
    EXPECT_EQ(to_hex(node_m012.key), "92a5b23c0b8a99e37d07df3fb9966917f5d06e02ddbd909c7e184371463e9fc9");
    EXPECT_EQ(to_hex(node_m012.chain_code), "2e69929e00b5ab250f49c3fb1c12f252de4fed2c1db88387094a0f8c4c9ccd6c");
    EXPECT_EQ(to_hex(Slip0010Ed25519::to_slip10_pubkey(node_m012)),
              "00ae98736566d30ed0e9d2f4486a64bc95740d89c7db33f52121f8ea8f76ff0fc1");

    // Non-hardened paths MUST be rejected strictly per SLIP-0010 Ed25519 rules
    EXPECT_THROW((void)Slip0010Ed25519::parse_path("m/44'/8888'/0'/0/0"), std::invalid_argument);
    EXPECT_THROW((void)Slip0010Ed25519::derive_child(node_m, 0U), std::invalid_argument);

    // BlockBum canonical vector from "abandon...about" ("")
    const std::string m12 =
        "abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon about";
    HDWallet w = HDWallet::restore_from_mnemonic(m12, "");
    auto a0 = w.derive_address(0, 0, 0);
    EXPECT_EQ(a0.derivation_path, "m/44'/8888'/0'/0'/0'");
    EXPECT_EQ(a0.address, "bb16e2c4832dec33da729a9660062624d73513ffd7b");
    EXPECT_EQ(to_hex(a0.public_key), "6e2c4832dec33da729a9660062624d73513ffd7b8d3d3536d92f099a8b370319");

    // Account, change, and address index separation produce unique independent keys
    auto a0_ext1 = w.derive_address(0, 0, 1);
    auto a0_int0 = w.derive_address(0, 1, 0);
    auto a1_ext0 = w.derive_address(1, 0, 0);
    EXPECT_NE(a0.address, a0_ext1.address);
    EXPECT_NE(a0.address, a0_int0.address);
    EXPECT_NE(a0.address, a1_ext0.address);
    EXPECT_NE(a0_ext1.address, a1_ext0.address);

    // Fingerprint does not expose mnemonic words; lock() clears unlocked state
    std::string fp = w.non_sensitive_fingerprint();
    EXPECT_EQ(fp.size(), 16U);
    EXPECT_EQ(fp.find("abandon"), std::string::npos);

    w.lock();
    EXPECT_FALSE(w.is_unlocked());
    EXPECT_THROW((void)w.derive_address(0, 0, 2), std::runtime_error);
}

// ============================================================================
// 3. Full E2E Recovery Scenario: Create -> Receive/Send -> Wipe -> Fresh Restore
// ============================================================================
TEST(HDWalletRecoveryTest, EndToEndFreshInstallWalletRecoveryAndSigning) {
    auto crypto = std::make_shared<StandardCryptoEngine>();
    auto chain = std::make_shared<Blockchain>(nullptr);
    chain->initialize();
    auto ledger = std::make_shared<AccountLedger>();
    auto mempool = std::make_shared<Mempool>();
    auto pow = std::make_shared<PoWConsensusEngine>(4, 10, 100);
    NodeCoordinator coord(chain, ledger, mempool, pow, crypto, true);

    // External sender (Alice) and external recipient (ExternalBob) + miner
    auto alice_keys = crypto->generate_keypair();
    std::string alice_addr = "bb1" + to_hex(alice_keys.public_key).substr(0, 40);
    auto bob_keys = crypto->generate_keypair();
    std::string bob_addr = "bb1" + to_hex(bob_keys.public_key).substr(0, 40);
    auto miner_keys = crypto->generate_keypair();
    std::string miner_addr = "bb1" + to_hex(miner_keys.public_key).substr(0, 40);

    coord.seed_genesis_balance(alice_addr, 2'000'000);

    std::string backed_up_mnemonic;
    const std::string passphrase = "blockbum-strong-passphrase";
    std::string orig_acc0_idx0, orig_acc0_idx4, orig_acc0_change0, orig_acc1_idx0;

    // Step 1-4: Create wallet, receive & send BUM across derived addresses & accounts, back up mnemonic
    {
        HDWallet orig_wallet = HDWallet::create_new(24, passphrase, &backed_up_mnemonic);
        ASSERT_EQ(Bip39::validate_mnemonic(backed_up_mnemonic).word_count, 24U);

        orig_acc0_idx0 = orig_wallet.derive_address(0, 0, 0).address;
        orig_acc0_idx4 = orig_wallet.derive_address(0, 0, 4).address; // Gap index 4 (tests lookahead discovery!)
        orig_acc0_change0 = orig_wallet.derive_address(0, 1, 0).address;
        orig_acc1_idx0 = orig_wallet.derive_address(1, 0, 0).address;

        // Alice funds orig_acc0_idx0 (500k) and orig_acc1_idx0 (300k) in Block 1
        auto fund1 = Transaction{};
        fund1.version = 1;
        fund1.timestamp = 1700000100;
        fund1.sender = alice_addr;
        fund1.sender_pubkey = alice_keys.public_key;
        fund1.recipient = orig_acc0_idx0;
        fund1.amount = 500'000;
        fund1.fee = 2'000;
        fund1.nonce = 1;
        auto pre1 = fund1.serialize_for_id();
        fund1.signature = crypto->sign(pre1, alice_keys.secret_key);
        fund1.tx_id = crypto->hash256(pre1);

        auto fund2 = Transaction{};
        fund2.version = 1;
        fund2.timestamp = 1700000101;
        fund2.sender = alice_addr;
        fund2.sender_pubkey = alice_keys.public_key;
        fund2.recipient = orig_acc1_idx0;
        fund2.amount = 300'000;
        fund2.fee = 2'000;
        fund2.nonce = 2;
        auto pre2 = fund2.serialize_for_id();
        fund2.signature = crypto->sign(pre2, alice_keys.secret_key);
        fund2.tx_id = crypto->hash256(pre2);

        ASSERT_TRUE(coord.submit_transaction(fund1, 100).accepted);
        ASSERT_TRUE(coord.submit_transaction(fund2, 101).accepted);

        BlockAssemblyOptions b1_opts;
        b1_opts.producer_id = miner_addr;
        b1_opts.reward_recipient = miner_addr;
        b1_opts.timestamp = 1700000200;
        ASSERT_TRUE(coord.assemble_produce_and_submit(b1_opts).accepted);

        // User spends twice from acc0_idx0 (nonce 1 to ExternalBob, nonce 2 to internal change)
        // AND mines Block 2 reward directly to orig_acc0_idx4!
        Transaction spend1;
        spend1.version = 1;
        spend1.timestamp = 1700000250;
        spend1.recipient = bob_addr;
        spend1.amount = 100'000;
        spend1.fee = 5'000;
        spend1.nonce = 1;
        ASSERT_TRUE(orig_wallet.sign_transaction(spend1, orig_acc0_idx0, *crypto));

        Transaction spend2;
        spend2.version = 1;
        spend2.timestamp = 1700000251;
        spend2.recipient = orig_acc0_change0;
        spend2.amount = 80'000;
        spend2.fee = 4'000;
        spend2.nonce = 2;
        ASSERT_TRUE(orig_wallet.sign_transaction(spend2, orig_acc0_idx0, *crypto));

        Transaction spend_acc1;
        spend_acc1.version = 1;
        spend_acc1.timestamp = 1700000252;
        spend_acc1.recipient = bob_addr;
        spend_acc1.amount = 50'000;
        spend_acc1.fee = 3'000;
        spend_acc1.nonce = 1;
        ASSERT_TRUE(orig_wallet.sign_transaction(spend_acc1, orig_acc1_idx0, *crypto));

        ASSERT_TRUE(coord.submit_transaction(spend1, 250).accepted);
        ASSERT_TRUE(coord.submit_transaction(spend2, 251).accepted);
        ASSERT_TRUE(coord.submit_transaction(spend_acc1, 252).accepted);

        BlockAssemblyOptions b2_opts;
        b2_opts.producer_id = orig_acc0_idx4;
        b2_opts.reward_recipient = orig_acc0_idx4;
        b2_opts.timestamp = 1700000300;
        ASSERT_TRUE(coord.assemble_produce_and_submit(b2_opts).accepted);

        orig_wallet.lock();
    } // Original wallet instance completely destroyed here!

    // Step 5-10: Fresh installation restores from backed-up mnemonic and scans blockchain
    HDWallet restored_wallet = HDWallet::restore_from_mnemonic(backed_up_mnemonic, passphrase);
    WalletBlockchainScanner scanner;

    RescanOptions ropts;
    ropts.gap_limit = 10;
    ropts.discover_multiple_accounts = true;
    ropts.max_accounts_to_discover = 4;
    ropts.scan_internal_change_chain = true;

    RescanResult rres = scanner.rescan(*chain, restored_wallet, ropts);
    ASSERT_TRUE(rres.completed) << rres.error;
    EXPECT_EQ(rres.last_scanned_height, 2ULL);

    // Exact same derived addresses reconstructed automatically by discovery
    EXPECT_TRUE(restored_wallet.find_address_info(orig_acc0_idx0).has_value());
    EXPECT_TRUE(restored_wallet.find_address_info(orig_acc0_idx4).has_value());
    EXPECT_TRUE(restored_wallet.find_address_info(orig_acc0_change0).has_value());
    EXPECT_TRUE(restored_wallet.find_address_info(orig_acc1_idx0).has_value());

    // Exact per-address balances & nonces verified against authoritative ledger
    // acc0_idx0: +500,000 - (100,000 + 5,000) - (80,000 + 4,000) = 311,000, nonce = 2
    EXPECT_EQ(scanner.get_balance(orig_acc0_idx0), 311'000ULL);
    EXPECT_EQ(scanner.get_nonce(orig_acc0_idx0), 2ULL);
    // acc0_change0: +80,000, nonce = 0
    EXPECT_EQ(scanner.get_balance(orig_acc0_change0), 80'000ULL);
    EXPECT_EQ(scanner.get_nonce(orig_acc0_change0), 0ULL);
    // acc1_idx0: +300,000 - (50,000 + 3,000) = 247,000, nonce = 1
    EXPECT_EQ(scanner.get_balance(orig_acc1_idx0), 247'000ULL);
    EXPECT_EQ(scanner.get_nonce(orig_acc1_idx0), 1ULL);
    // acc0_idx4: Block 2 coinbase = 50 BUM + 80% * (5,000 + 4,000 + 3,000) = 50,000,000 + 9,600 = 50,009,600
    EXPECT_EQ(scanner.get_balance(orig_acc0_idx4), INITIAL_BLOCK_REWARD + 9'600ULL);

    EXPECT_TRUE(scanner.verify_against_ledger(*ledger));
    EXPECT_EQ(scanner.total_balance(),
              311'000ULL + 80'000ULL + 247'000ULL + INITIAL_BLOCK_REWARD + 9'600ULL);

    // Restored wallet immediately spends using recovered next nonce (nonce = 3)
    Transaction post_restore_spend;
    post_restore_spend.version = 1;
    post_restore_spend.timestamp = 1700000350;
    post_restore_spend.recipient = bob_addr;
    post_restore_spend.amount = 20'000;
    post_restore_spend.fee = 2'000;
    post_restore_spend.nonce = scanner.get_nonce(orig_acc0_idx0) + 1;
    ASSERT_TRUE(restored_wallet.sign_transaction(post_restore_spend, orig_acc0_idx0, *crypto));
    ASSERT_TRUE(coord.submit_transaction(post_restore_spend, 350).accepted);

    BlockAssemblyOptions b3_opts;
    b3_opts.producer_id = miner_addr;
    b3_opts.reward_recipient = miner_addr;
    b3_opts.timestamp = 1700000400;
    ASSERT_TRUE(coord.assemble_produce_and_submit(b3_opts).accepted);
    EXPECT_EQ(ledger->get_balance(orig_acc0_idx0), 311'000ULL - 22'000ULL);
    EXPECT_EQ(ledger->get_nonce(orig_acc0_idx0), 3ULL);
}

// ============================================================================
// 4. Negative Restoration Cases: Invalid Mnemonic & Wrong Passphrase
// ============================================================================
TEST(HDWalletRecoveryTest, InvalidMnemonicAndWrongPassphraseSafety) {
    // 1. Corrupt mnemonic checksum rejected
    EXPECT_THROW(
        (void)HDWallet::restore_from_mnemonic(
            "abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon"),
        std::invalid_argument);

    // 2. Wrong passphrase produces disjoint unrelated identity and 0 recovered balance
    auto crypto = std::make_shared<StandardCryptoEngine>();
    auto chain = std::make_shared<Blockchain>(nullptr);
    chain->initialize();
    auto ledger = std::make_shared<AccountLedger>();
    auto mempool = std::make_shared<Mempool>();
    auto pow = std::make_shared<PoWConsensusEngine>(4, 10, 100);
    NodeCoordinator coord(chain, ledger, mempool, pow, crypto, true);

    const std::string mnemonic =
        "abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon about";
    HDWallet real_wallet = HDWallet::restore_from_mnemonic(mnemonic, "correct-passphrase");
    std::string real_addr0 = real_wallet.derive_address(0, 0, 0).address;

    BlockAssemblyOptions b1;
    b1.producer_id = real_addr0;
    b1.reward_recipient = real_addr0;
    b1.timestamp = 1700000100;
    ASSERT_TRUE(coord.assemble_produce_and_submit(b1).accepted);
    EXPECT_EQ(ledger->get_balance(real_addr0), INITIAL_BLOCK_REWARD);

    HDWallet wrong_pass_wallet = HDWallet::restore_from_mnemonic(mnemonic, "wrong-passphrase");
    WalletBlockchainScanner scanner;
    RescanResult res = scanner.rescan(*chain, wrong_pass_wallet);
    EXPECT_TRUE(res.completed);
    EXPECT_EQ(res.total_wallet_balance, 0ULL);
    EXPECT_EQ(res.transactions_found, 0U);
    EXPECT_NE(wrong_pass_wallet.derive_address(0, 0, 0).address, real_addr0);
}

// ============================================================================
// 5. Checkpoint Snapshot, Interrupted Persisted Rescan & Reorg Recovery
// ============================================================================
TEST(HDWalletRecoveryTest, CheckpointSnapshotInterruptResumeAndReorgRecovery) {
    const std::filesystem::path temp_dir =
        std::filesystem::temp_directory_path() / "blockbum_hd_scanner_tests";
    std::filesystem::remove_all(temp_dir);

    auto crypto = std::make_shared<StandardCryptoEngine>();
    auto chain = std::make_shared<Blockchain>(nullptr);
    chain->initialize();
    auto ledger = std::make_shared<AccountLedger>();
    auto mempool = std::make_shared<Mempool>();
    auto pow = std::make_shared<PoWConsensusEngine>(4, 10, 100);
    NodeCoordinator coord(chain, ledger, mempool, pow, crypto, true);

    const std::string mnemonic =
        "abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon about";
    HDWallet wallet = HDWallet::restore_from_mnemonic(mnemonic, "");
    std::string addr0 = wallet.derive_address(0, 0, 0).address;
    std::string addr1 = wallet.derive_address(0, 0, 1).address;

    auto ext_keys = crypto->generate_keypair();
    std::string ext_addr = "bb1" + to_hex(ext_keys.public_key).substr(0, 40);

    // Block 1 & 2 mine rewards to addr0; height 2 captures verified checkpoint snapshot
    for (int i = 1; i <= 2; ++i) {
        BlockAssemblyOptions opts;
        opts.producer_id = addr0;
        opts.reward_recipient = addr0;
        opts.timestamp = 1700000100ULL + static_cast<uint64_t>(i * 10);
        ASSERT_TRUE(coord.assemble_produce_and_submit(opts).accepted);
    }

    auto snap_block2 = ledger->create_snapshot(chain->height(), chain->tip_hash());

    // Block 3 sends 25,000 BUM from addr0 to addr1, then Block 4 rewards addr1
    Transaction internal_tx;
    internal_tx.version = 1;
    internal_tx.timestamp = 1700000250;
    internal_tx.recipient = addr1;
    internal_tx.amount = 25'000;
    internal_tx.fee = 2'000;
    internal_tx.nonce = 1;
    ASSERT_TRUE(wallet.sign_transaction(internal_tx, addr0, *crypto));
    ASSERT_TRUE(coord.submit_transaction(internal_tx, 250).accepted);

    BlockAssemblyOptions opts3;
    opts3.producer_id = ext_addr;
    opts3.reward_recipient = ext_addr;
    opts3.timestamp = 1700000300;
    ASSERT_TRUE(coord.assemble_produce_and_submit(opts3).accepted);

    BlockAssemblyOptions opts4;
    opts4.producer_id = addr1;
    opts4.reward_recipient = addr1;
    opts4.timestamp = 1700000320;
    ASSERT_TRUE(coord.assemble_produce_and_submit(opts4).accepted);

    // A. Tampered StateSnapshot rejected
    {
        StateSnapshot tampered = snap_block2;
        tampered.state_root[0] ^= 0xFF;
        WalletBlockchainScanner bad_snap_scanner;
        RescanOptions opts;
        opts.verified_checkpoint_snapshot = tampered;
        auto res = bad_snap_scanner.rescan(*chain, wallet, opts);
        EXPECT_FALSE(res.completed);
        EXPECT_FALSE(res.error.empty());
    }

    // B. Verified StateSnapshot checkpoint anchor skips prior history cleanly & matches ledger
    {
        WalletBlockchainScanner snap_scanner;
        RescanOptions opts;
        opts.verified_checkpoint_snapshot = snap_block2;
        auto res = snap_scanner.rescan(*chain, wallet, opts);
        ASSERT_TRUE(res.completed) << res.error;
        EXPECT_TRUE(res.snapshot_verified);
        EXPECT_EQ(res.resumed_from_height, 3ULL);
        EXPECT_TRUE(snap_scanner.verify_against_ledger(*ledger));
    }

    // C. Interrupted rescan persisted in FileStorageEngine & resumed incrementally without duplicates
    {
        {
            auto st = std::make_shared<FileStorageEngine>();
            ASSERT_TRUE(st->open(temp_dir.string()));
            WalletBlockchainScanner s1(st);

            RescanOptions batch_opts;
            batch_opts.max_blocks_this_batch = 2; // Stops after heights 0 and 1
            auto r1 = s1.rescan(*chain, wallet, batch_opts);
            EXPECT_FALSE(r1.completed);
            EXPECT_TRUE(r1.interrupted);
            EXPECT_EQ(r1.last_scanned_height, 1ULL);
            st->close();
        }

        // Reload persisted checkpoint into fresh scanner instance & resume remaining blocks
        {
            auto st2 = std::make_shared<FileStorageEngine>();
            ASSERT_TRUE(st2->open(temp_dir.string()));
            WalletBlockchainScanner s2(st2);
            ASSERT_TRUE(s2.load_checkpoint());

            auto r2 = s2.rescan(*chain, wallet);
            ASSERT_TRUE(r2.completed) << r2.error;
            EXPECT_EQ(r2.resumed_from_height, 2ULL);
            EXPECT_EQ(r2.last_scanned_height, 4ULL);
            EXPECT_TRUE(s2.verify_against_ledger(*ledger));
            st2->close();
        }
    }

    // D. Reorg detection and clean state/history rewind!
    // Scan branch at height 4, then build a competing heavier fork from height 2 replacing blocks 3 & 4
    {
        WalletBlockchainScanner reorg_scanner;
        ASSERT_TRUE(reorg_scanner.rescan(*chain, wallet).completed);
        EXPECT_EQ(reorg_scanner.get_balance(addr1), 25'000ULL + INITIAL_BLOCK_REWARD);

        // Build competing heavier 3-block branch from block 2 paying rewards only to ext_addr
        Block b2 = *chain->get_block_by_height(2);
        Hash256 prev_h = b2.block_hash;
        for (BlockHeight h = 3; h <= 5; ++h) {
            Block fork_b;
            fork_b.header.version = 1;
            fork_b.header.height = h;
            fork_b.header.previous_hash = prev_h;
            fork_b.header.timestamp = 1700000400ULL + h * 10;

            Transaction cb;
            cb.version = 1;
            cb.sender = "COINBASE";
            cb.recipient = ext_addr;
            cb.amount = AccountLedger::calculate_block_reward(h);
            cb.fee = 0;
            cb.nonce = h;
            cb.timestamp = fork_b.header.timestamp;
            cb.payload = {'F', 'O', 'R', 'K', static_cast<uint8_t>(h)};
            cb.tx_id = CryptoUtils::sha256(cb.serialize_for_id());

            fork_b.transactions.push_back(cb);
            fork_b.header.merkle_root = MerkleTree::compute_root({cb.tx_id});
            ASSERT_TRUE(pow->mine_block(fork_b, 4, 1'000'000));

            auto sub = coord.submit_block(fork_b);
            ASSERT_TRUE(sub.accepted) << sub.message;
            prev_h = fork_b.block_hash;
        }
        EXPECT_EQ(chain->height(), 5ULL);

        auto post_reorg = reorg_scanner.rescan(*chain, wallet);
        ASSERT_TRUE(post_reorg.completed) << post_reorg.error;
        EXPECT_TRUE(post_reorg.reorg_detected);
        EXPECT_EQ(post_reorg.last_scanned_height, 5ULL);

        // Reorg wiped orphaned addr0->addr1 tx and orphaned height-4 addr1 reward!
        EXPECT_EQ(reorg_scanner.get_balance(addr1), 0ULL);
        EXPECT_EQ(reorg_scanner.get_nonce(addr0), 0ULL);
        EXPECT_TRUE(reorg_scanner.verify_against_ledger(*ledger));
    }

    std::filesystem::remove_all(temp_dir);
}
