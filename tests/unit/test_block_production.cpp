#include <gtest/gtest.h>

#include "blockbum/core/blockchain.hpp"
#include "blockbum/core/account_ledger.hpp"
#include "blockbum/core/consensus.hpp"
#include "blockbum/core/mempool.hpp"
#include "blockbum/core/block_assembler.hpp"
#include "blockbum/core/block_producer.hpp"
#include "blockbum/core/node_coordinator.hpp"
#include "blockbum/core/economic_model.hpp"
#include "blockbum/crypto/standard_crypto.hpp"
#include "blockbum/crypto/crypto_utils.hpp"
#include "blockbum/network/inetwork.hpp"
#include "blockbum/network/sync_manager.hpp"
#include "blockbum/rpc/rpc_server.hpp"
#include "blockbum/storage/file_storage.hpp"

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

using namespace blockbum;
using namespace blockbum::core;
using namespace blockbum::consensus;
using namespace blockbum::crypto;
using namespace blockbum::ledger;
using namespace blockbum::network;
using namespace blockbum::rpc;

namespace {

struct TestAccount {
    KeyPair keys;
    std::string address;
};

TestAccount make_test_account(const StandardCryptoEngine& crypto, uint8_t tag = 0) {
    (void)tag;
    TestAccount acc;
    acc.keys = crypto.generate_keypair();
    acc.address = "bb1" + to_hex(acc.keys.public_key).substr(0, 40);
    return acc;
}

Transaction make_signed_tx(const TestAccount& sender,
                           const std::string& recipient,
                           Balance amount,
                           Balance fee,
                           Nonce nonce,
                           const StandardCryptoEngine& crypto,
                           TimestampMs timestamp = 1700000100,
                           std::vector<uint8_t> payload = {}) {
    Transaction tx;
    tx.version = 1;
    tx.timestamp = timestamp;
    tx.sender = sender.address;
    tx.sender_pubkey = sender.keys.public_key;
    tx.recipient = recipient;
    tx.amount = amount;
    tx.fee = fee;
    tx.nonce = nonce;
    tx.payload = std::move(payload);

    auto preimage = tx.serialize_for_id();
    tx.signature = crypto.sign(preimage, sender.keys.secret_key);
    tx.tx_id = crypto.hash256(preimage);
    return tx;
}

/// Deterministic in-memory P2P transport mesh supporting partitioning and multi-hop propagation
class InMemoryP2PTransport : public INetworkTransport {
public:
    class Hub {
    public:
        void register_node(const std::string& id, InMemoryP2PTransport* t) {
            std::lock_guard<std::mutex> lock(mu_);
            nodes_[id] = t;
        }

        void link(const std::string& a, const std::string& b) {
            std::lock_guard<std::mutex> lock(mu_);
            links_[a][b] = true;
            links_[b][a] = true;
        }

        void unlink(const std::string& a, const std::string& b) {
            std::lock_guard<std::mutex> lock(mu_);
            links_[a].erase(b);
            links_[b].erase(a);
        }

        std::vector<PeerId> neighbors(const std::string& id) {
            std::lock_guard<std::mutex> lock(mu_);
            std::vector<PeerId> out;
            auto it = links_.find(id);
            if (it != links_.end()) {
                for (const auto& [peer, connected] : it->second) {
                    if (connected) out.push_back(peer);
                }
            }
            return out;
        }

        void deliver(const std::string& from, const std::string& to, std::span<const uint8_t> data) {
            InMemoryP2PTransport* target = nullptr;
            {
                std::lock_guard<std::mutex> lock(mu_);
                auto lit = links_.find(from);
                if (lit == links_.end() || !lit->second.count(to)) {
                    return;
                }
                auto nit = nodes_.find(to);
                if (nit != nodes_.end()) {
                    target = nit->second;
                }
            }
            if (target != nullptr) {
                std::vector<uint8_t> copy(data.begin(), data.end());
                target->receive(from, copy);
            }
        }

    private:
        std::mutex mu_;
        std::unordered_map<std::string, InMemoryP2PTransport*> nodes_;
        std::unordered_map<std::string, std::map<std::string, bool>> links_;
    };

    InMemoryP2PTransport(std::string id, std::shared_ptr<Hub> hub)
        : id_(std::move(id)), hub_(std::move(hub)) {
        hub_->register_node(id_, this);
    }

    bool start(uint16_t port) override {
        (void)port;
        running_ = true;
        return true;
    }

    void stop() override {
        running_ = false;
    }

    bool connect(const std::string& address) override {
        hub_->link(id_, address);
        return true;
    }

    void broadcast(std::span<const uint8_t> data) override {
        if (!running_) return;
        for (const auto& peer : hub_->neighbors(id_)) {
            hub_->deliver(id_, peer, data);
        }
    }

    bool send_to(const PeerId& peer_id, std::span<const uint8_t> data) override {
        if (!running_) return false;
        hub_->deliver(id_, peer_id, data);
        return true;
    }

    void set_message_handler(MessageHandler handler) override {
        std::lock_guard<std::mutex> lock(handler_mu_);
        handler_ = std::move(handler);
    }

    size_t peer_count() const override {
        return hub_->neighbors(id_).size();
    }

    std::vector<PeerId> get_peers() const override {
        return hub_->neighbors(id_);
    }

    bool disconnect_peer(const PeerId& peer_id) override {
        hub_->unlink(id_, peer_id);
        return true;
    }

    void receive(const PeerId& from, std::span<const uint8_t> data) {
        if (!running_) return;
        MessageHandler cb;
        {
            std::lock_guard<std::mutex> lock(handler_mu_);
            cb = handler_;
        }
        if (cb) {
            cb(from, data);
        }
    }

private:
    std::string id_;
    std::shared_ptr<Hub> hub_;
    std::atomic<bool> running_{true};
    std::mutex handler_mu_;
    MessageHandler handler_;
};

struct CoordinatedNode {
    std::string id;
    std::shared_ptr<Blockchain> chain;
    std::shared_ptr<AccountLedger> ledger;
    std::shared_ptr<Mempool> mempool;
    std::shared_ptr<PoWConsensusEngine> consensus;
    std::shared_ptr<StandardCryptoEngine> crypto;
    std::shared_ptr<NodeCoordinator> coordinator;
    std::shared_ptr<InMemoryP2PTransport> transport;
    std::shared_ptr<NodeSyncManager> sync;
};

CoordinatedNode make_coordinated_node(const std::string& id,
                                      std::shared_ptr<InMemoryP2PTransport::Hub> hub,
                                      uint32_t diff_bits = 4,
                                      uint64_t target_time_s = 10,
                                      uint64_t retarget_interval = 20) {
    CoordinatedNode n;
    n.id = id;
    n.chain = std::make_shared<Blockchain>(nullptr);
    n.chain->initialize();
    n.ledger = std::make_shared<AccountLedger>();
    n.mempool = std::make_shared<Mempool>();
    n.consensus = std::make_shared<PoWConsensusEngine>(diff_bits, target_time_s, retarget_interval);
    n.crypto = std::make_shared<StandardCryptoEngine>();
    n.coordinator = std::make_shared<NodeCoordinator>(n.chain, n.ledger, n.mempool, n.consensus, n.crypto, true);
    n.transport = std::make_shared<InMemoryP2PTransport>(id, std::move(hub));
    n.sync = std::make_shared<NodeSyncManager>(id, n.chain, n.transport);

    n.sync->set_consensus_engine(n.consensus);

    std::weak_ptr<NodeCoordinator> weak_coord = n.coordinator;
    std::weak_ptr<NodeSyncManager> weak_sync = n.sync;

    n.sync->set_block_acceptor([weak_coord](const Block& blk) -> int {
        auto c = weak_coord.lock();
        if (!c) return 0;
        auto res = c->submit_block(blk);
        if (res.accepted) return 1;
        if (res.already_known) return 2;
        if (res.is_orphan) return -1;
        return 0;
    });

    n.sync->set_tx_acceptor([weak_coord](const Transaction& tx) -> bool {
        auto c = weak_coord.lock();
        if (!c) return false;
        auto res = c->submit_transaction(tx);
        return res.accepted;
    });

    n.coordinator->set_on_block_accepted([weak_sync](const Block& blk) {
        if (auto s = weak_sync.lock()) {
            s->broadcast_block(blk);
        }
    });

    n.coordinator->set_on_tx_accepted([weak_sync](const Transaction& tx) {
        if (auto s = weak_sync.lock()) {
            s->broadcast_transaction(tx);
        }
    });

    return n;
}

} // namespace

// ============================================================================
// 1. Mempool Validation, Nonce Ordering, Balances, Eviction & Expiration
// ============================================================================
TEST(BlockProductionTest, MempoolValidationPoliciesAndEviction) {
    StandardCryptoEngine crypto;
    AccountLedger ledger;

    auto alice = make_test_account(crypto);
    auto bob = make_test_account(crypto);
    auto charlie = make_test_account(crypto);

    ledger.seed_balance(alice.address, 200'000);
    ledger.seed_balance(bob.address, 50'000);

    MempoolConfig cfg;
    cfg.max_transactions = 3;
    cfg.ttl_seconds = 60;
    cfg.max_tx_age_seconds = 120;
    cfg.max_nonce_gap = 2;
    cfg.allow_rbf = false;
    Mempool mempool(cfg);

    // 1. Invalid signature / tampered tx
    auto bad_sig_tx = make_signed_tx(alice, bob.address, 10'000, 3'000, 1, crypto);
    bad_sig_tx.signature[0] ^= 0xFF;
    auto r1 = mempool.submit_transaction(bad_sig_tx, ledger, crypto, 1700000100);
    EXPECT_FALSE(r1.accepted);
    EXPECT_EQ(r1.reason, MempoolRejectReason::InvalidSignature);

    // 2. Tampered tx_id
    auto bad_id_tx = make_signed_tx(alice, bob.address, 10'000, 3'000, 1, crypto);
    bad_id_tx.tx_id[31] ^= 0x01;
    auto r2 = mempool.submit_transaction(bad_id_tx, ledger, crypto, 1700000100);
    EXPECT_FALSE(r2.accepted);
    EXPECT_EQ(r2.reason, MempoolRejectReason::InvalidStructure);

    // 3. Fee below minimum size-based threshold
    auto low_fee_tx = make_signed_tx(alice, bob.address, 10'000, 1'500, 1, crypto);
    auto r3 = mempool.submit_transaction(low_fee_tx, ledger, crypto, 1700000100);
    EXPECT_FALSE(r3.accepted);
    EXPECT_EQ(r3.reason, MempoolRejectReason::FeeTooLow);

    // 3b. Stale / zero nonce rejected as NonceTooLow (first spend must be confirmed_nonce + 1 = 1)
    auto stale_nonce_tx = make_signed_tx(alice, bob.address, 10'000, 3'000, 0, crypto);
    auto r3b = mempool.submit_transaction(stale_nonce_tx, ledger, crypto, 1700000100);
    EXPECT_FALSE(r3b.accepted);
    EXPECT_EQ(r3b.reason, MempoolRejectReason::NonceTooLow);

    // 3c. Old timestamp exceeding max_tx_age_seconds rejected cleanly
    auto old_tx = make_signed_tx(alice, bob.address, 10'000, 3'000, 1, crypto, 1700000000);
    auto r3c = mempool.submit_transaction(old_tx, ledger, crypto, 1700000200);
    EXPECT_FALSE(r3c.accepted);
    EXPECT_EQ(r3c.reason, MempoolRejectReason::Expired);

    // 4. Nonce gap too large (confirmed 0, max_nonce_gap = 2 -> nonce 3 rejected)
    auto gap_tx = make_signed_tx(alice, bob.address, 10'000, 3'000, 3, crypto);
    auto r4 = mempool.submit_transaction(gap_tx, ledger, crypto, 1700000100);
    EXPECT_FALSE(r4.accepted);
    EXPECT_EQ(r4.reason, MempoolRejectReason::NonceGapTooLarge);

    // 5. Valid tx1 accepted
    auto tx0 = make_signed_tx(alice, bob.address, 90'000, 5'000, 1, crypto);
    EXPECT_TRUE(mempool.submit_transaction(tx0, ledger, crypto, 1700000100).accepted);

    // 6. Duplicate tx rejected
    auto dup = mempool.submit_transaction(tx0, ledger, crypto, 1700000100);
    EXPECT_FALSE(dup.accepted);
    EXPECT_EQ(dup.reason, MempoolRejectReason::DuplicateTransaction);

    // 7. Conflicting same-nonce tx rejected when RBF is off
    auto tx0_conflict = make_signed_tx(alice, charlie.address, 10'000, 15'000, 1, crypto);
    auto conf = mempool.submit_transaction(tx0_conflict, ledger, crypto, 1700000100);
    EXPECT_FALSE(conf.accepted);
    EXPECT_EQ(conf.reason, MempoolRejectReason::ConflictingNonce);

    // 8. Cumulative balance check: Alice has 200,000 - (90,000 + 5,000) = 105,000 left
    auto tx1_too_rich = make_signed_tx(alice, bob.address, 105'000, 5'000, 2, crypto);
    auto ins = mempool.submit_transaction(tx1_too_rich, ledger, crypto, 1700000100);
    EXPECT_FALSE(ins.accepted);
    EXPECT_EQ(ins.reason, MempoolRejectReason::InsufficientBalance);

    // 9. Valid tx2 accepted
    auto tx1 = make_signed_tx(alice, charlie.address, 10'000, 4'000, 2, crypto);
    EXPECT_TRUE(mempool.submit_transaction(tx1, ledger, crypto, 1700000105).accepted);

    // 10. Bob tx accepted (low fee rate) -> mempool reaches capacity (3)
    auto bob_tx_low = make_signed_tx(bob, charlie.address, 5'000, 3'000, 1, crypto);
    EXPECT_TRUE(mempool.submit_transaction(bob_tx_low, ledger, crypto, 1700000110).accepted);
    EXPECT_EQ(mempool.size(), 3U);

    // 11. Incoming higher fee-rate tx evicts lowest fee-rate tx cleanly!
    auto david = make_test_account(crypto);
    ledger.seed_balance(david.address, 100'000);
    auto david_tx_high = make_signed_tx(david, charlie.address, 5'000, 50'000, 1, crypto);
    EXPECT_TRUE(mempool.submit_transaction(david_tx_high, ledger, crypto, 1700000120).accepted);
    EXPECT_EQ(mempool.size(), 3U);
    EXPECT_TRUE(mempool.contains(david_tx_high.tx_id));

    // 12. Very cheap tx cannot evict higher fee-rate entries -> MempoolFull
    auto eve = make_test_account(crypto);
    ledger.seed_balance(eve.address, 100'000);
    auto eve_tx_min = make_signed_tx(eve, charlie.address, 1'000, 3'000, 1, crypto);
    auto full_res = mempool.submit_transaction(eve_tx_min, ledger, crypto, 1700000125);
    EXPECT_FALSE(full_res.accepted);
    EXPECT_EQ(full_res.reason, MempoolRejectReason::MempoolFull);

    // 13. Expiration clears entries older than ttl_seconds (tx0@100, tx1@105, david@120 -> at 166 tx0 & tx1 expire)
    size_t expired = mempool.purge_expired(1700000166);
    EXPECT_EQ(expired, 2U);
    EXPECT_FALSE(mempool.contains(tx0.tx_id));
    EXPECT_TRUE(mempool.contains(david_tx_high.tx_id));

    // 14. RBF opt-in replacement test
    MempoolConfig rbf_cfg;
    rbf_cfg.allow_rbf = true;
    Mempool rbf_pool(rbf_cfg);
    auto a_orig = make_signed_tx(alice, bob.address, 10'000, 3'000, 1, crypto);
    EXPECT_TRUE(rbf_pool.submit_transaction(a_orig, ledger, crypto, 1700000100).accepted);
    auto a_bump = make_signed_tx(alice, charlie.address, 10'000, 10'000, 1, crypto);
    EXPECT_TRUE(rbf_pool.submit_transaction(a_bump, ledger, crypto, 1700000101).accepted);
    EXPECT_FALSE(rbf_pool.contains(a_orig.tx_id));
    EXPECT_TRUE(rbf_pool.contains(a_bump.tx_id));
}

// ============================================================================
// 2. Automatic Transaction Selection, Dependencies & BlockTemplate Limits
// ============================================================================
TEST(BlockProductionTest, AutomaticSelectionDependenciesAndBlockLimits) {
    StandardCryptoEngine crypto;
    Blockchain chain(nullptr);
    chain.initialize();
    AccountLedger ledger;
    Mempool mempool;

    auto alice = make_test_account(crypto);
    auto bob = make_test_account(crypto);     // Starts with ZERO on-chain balance!
    auto charlie = make_test_account(crypto);
    auto miner = make_test_account(crypto);

    ledger.seed_balance(alice.address, 500'000);

    // Dependency 1: Same-sender nonce ordering & CPFP priority
    // Alice nonce 1 (fee 3,000) funds Bob 100,000
    auto tx_a0 = make_signed_tx(alice, bob.address, 100'000, 3'000, 1, crypto, 1700000100);
    // Alice nonce 2 (high fee 30,000) sends Charlie 50,000 (depends on tx_a0!)
    auto tx_a1 = make_signed_tx(alice, charlie.address, 50'000, 30'000, 2, crypto, 1700000101);

    EXPECT_TRUE(mempool.submit_transaction(tx_a0, ledger, crypto, 100).accepted);
    EXPECT_TRUE(mempool.submit_transaction(tx_a1, ledger, crypto, 100).accepted);

    auto dave = make_test_account(crypto);
    ledger.seed_balance(dave.address, 500'000);
    auto tx_d0 = make_signed_tx(dave, charlie.address, 20'000, 15'000, 1, crypto, 1700000102);
    EXPECT_TRUE(mempool.submit_transaction(tx_d0, ledger, crypto, 100).accepted);

    BlockAssembler assembler;
    BlockAssemblyOptions opts;
    opts.producer_id = miner.address;
    opts.reward_recipient = miner.address;
    opts.consensus_kind = ConsensusKind::PoW;
    opts.target_difficulty_bits = 4;
    opts.timestamp = 1700000200;
    opts.extra_nonce = 42;

    auto asm_res = assembler.create_block_template(chain, ledger, mempool, crypto, opts);
    ASSERT_TRUE(asm_res.success) << asm_res.error;
    const auto& tmpl = asm_res.block_template;

    EXPECT_TRUE(tmpl.verify_internal_consistency());
    EXPECT_EQ(tmpl.height, 1ULL);
    EXPECT_EQ(tmpl.previous_block_hash, chain.tip_hash());
    EXPECT_EQ(tmpl.timestamp, 1700000200ULL);
    EXPECT_EQ(tmpl.block_subsidy, INITIAL_BLOCK_REWARD);
    EXPECT_EQ(tmpl.total_fees, 3'000ULL + 30'000ULL + 15'000ULL);
    ASSERT_EQ(tmpl.block.transactions.size(), 4U); // 1 coinbase + 3 user txs
    EXPECT_EQ(tmpl.block.transactions[0].recipient, miner.address);

    // Ensure tx_a0 (nonce 1) strictly precedes tx_a1 (nonce 2)
    size_t idx_a0 = 999, idx_a1 = 999;
    for (size_t i = 1; i < tmpl.block.transactions.size(); ++i) {
        if (tmpl.block.transactions[i].tx_id == tx_a0.tx_id) idx_a0 = i;
        if (tmpl.block.transactions[i].tx_id == tx_a1.tx_id) idx_a1 = i;
    }
    EXPECT_LT(idx_a0, idx_a1);

    // Apply assembled block onto ledger sandbox to verify 100% validity
    EXPECT_TRUE(ledger.apply_block(tmpl.block, crypto, "", true));
    EXPECT_EQ(ledger.get_balance(bob.address), 100'000ULL);
    EXPECT_EQ(ledger.get_balance(charlie.address), 70'000ULL);
    EXPECT_TRUE(ledger.verify_state_invariants());

    // Enforce max_transactions limit (coinbase + at most 1 user tx when max_transactions == 2)
    auto tx_d1 = make_signed_tx(dave, charlie.address, 5'000, 8'000, 2, crypto, 1700000205);
    auto tx_c0 = make_signed_tx(bob, charlie.address, 10'000, 25'000, 1, crypto, 1700000206);
    Mempool m2;
    EXPECT_TRUE(m2.submit_transaction(tx_d1, ledger, crypto, 200).accepted);
    EXPECT_TRUE(m2.submit_transaction(tx_c0, ledger, crypto, 200).accepted);

    BlockAssemblyOptions tiny_opts = opts;
    tiny_opts.max_transactions = 2; // 1 coinbase + 1 highest fee tx
    tiny_opts.timestamp = 1700000300;
    auto tiny_res = assembler.create_block_template(chain, ledger, m2, crypto, tiny_opts);
    ASSERT_TRUE(tiny_res.success);
    ASSERT_EQ(tiny_res.block_template.block.transactions.size(), 2U);
    EXPECT_EQ(tiny_res.block_template.block.transactions[1].tx_id, tx_c0.tx_id);

    // Enforce max_block_size_bytes limit (room for coinbase + 1 tx, rejects 2nd tx)
    BlockAssemblyOptions byte_limited = opts;
    byte_limited.max_block_size_bytes = tiny_res.block_template.total_block_bytes + 32;
    byte_limited.timestamp = 1700000300;
    auto bl_res = assembler.create_block_template(chain, ledger, m2, crypto, byte_limited);
    ASSERT_TRUE(bl_res.success);
    EXPECT_EQ(bl_res.block_template.block.transactions.size(), 2U);
    EXPECT_LE(bl_res.block_template.total_block_bytes, byte_limited.max_block_size_bytes);
    EXPECT_TRUE(bl_res.block_template.verify_internal_consistency(byte_limited.max_block_size_bytes));
}

// ============================================================================
// 3. PoW Production, Extra-Nonce Entropy, Cooperative Cancellation & Retarget
// ============================================================================
TEST(BlockProductionTest, PoWMiningCancellationAndDifficultyRetargeting) {
    StandardCryptoEngine crypto;
    auto miner = make_test_account(crypto);

    // Part A: Extra-nonce entropy + PoW mining
    {
        PoWConsensusEngine pow(6, 10, 4);
        PoWBlockProducer producer(pow);
        Blockchain chain(nullptr);
        chain.initialize();
        AccountLedger ledger;
        Mempool mempool;
        BlockAssembler assembler;

        BlockAssemblyOptions opts;
        opts.producer_id = miner.address;
        opts.reward_recipient = miner.address;
        opts.consensus_kind = ConsensusKind::PoW;
        opts.target_difficulty_bits = 6;
        opts.timestamp = 1700000010;
        opts.extra_nonce = 1;

        auto tmpl_res = assembler.create_block_template(chain, ledger, mempool, crypto, opts);
        ASSERT_TRUE(tmpl_res.success);

        // Tiny nonces-per-round forces extra-nonce mutation cleanly if first 8 nonces miss 6 zero bits
        auto prod = producer.produce_block(tmpl_res.block_template, &chain, nullptr, 8, 64);
        ASSERT_TRUE(prod.success) << prod.error;
        EXPECT_GE(PoWConsensusEngine::count_leading_zero_bits(prod.produced_block.block_hash), 6U);
        EXPECT_TRUE(pow.validate_block_consensus(prod.produced_block, chain.get_tip_block()));
    }

    // Part B: Cooperative cancellation
    {
        PoWConsensusEngine hard_pow(32, 10, 10);
        PoWBlockProducer producer(hard_pow);
        Blockchain chain(nullptr);
        chain.initialize();
        AccountLedger ledger;
        Mempool mempool;
        BlockAssembler assembler;

        BlockAssemblyOptions opts;
        opts.producer_id = miner.address;
        opts.consensus_kind = ConsensusKind::PoW;
        opts.target_difficulty_bits = 32;
        opts.timestamp = 1700000010;

        auto tmpl_res = assembler.create_block_template(chain, ledger, mempool, crypto, opts);
        ASSERT_TRUE(tmpl_res.success);

        std::atomic<bool> cancel{true};
        auto prod = producer.produce_block(tmpl_res.block_template, &chain, &cancel, 1'000'000, 4);
        EXPECT_FALSE(prod.success);
        EXPECT_TRUE(prod.cancelled);
    }

    // Part C: Dynamic difficulty retargeting upward on fast blocks (retarget_interval = 4)
    {
        auto chain = std::make_shared<Blockchain>(nullptr);
        chain->initialize();
        auto ledger = std::make_shared<AccountLedger>();
        auto mempool = std::make_shared<Mempool>();
        auto pow = std::make_shared<PoWConsensusEngine>(4, 10, 4);
        auto eng = std::make_shared<StandardCryptoEngine>();

        NodeCoordinator coord(chain, ledger, mempool, pow, eng);

        // Mine 4 fast blocks: timestamps 1700000001, 2, 3, 4 (elapsed = 3s vs expected 30s)
        for (uint64_t h = 1; h <= 4; ++h) {
            BlockAssemblyOptions opts;
            opts.producer_id = miner.address;
            opts.reward_recipient = miner.address;
            opts.timestamp = 1700000000ULL + h;
            auto sub = coord.assemble_produce_and_submit(opts);
            ASSERT_TRUE(sub.accepted) << "Height " << h << " failed: " << sub.message;
        }

        // At height 5, retarget boundary at height 4 should raise difficulty from 4 -> 5 bits!
        BlockAssemblyOptions opts5;
        opts5.producer_id = miner.address;
        opts5.reward_recipient = miner.address;
        opts5.timestamp = 1700000010ULL;
        auto tmpl5 = coord.create_block_template(opts5);
        ASSERT_TRUE(tmpl5.success);
        EXPECT_EQ(tmpl5.block_template.target_difficulty_bits, 5U);

        auto sub5 = coord.assemble_produce_and_submit(opts5);
        ASSERT_TRUE(sub5.accepted) << sub5.message;
        EXPECT_EQ(chain->height(), 5ULL);
    }
}

// ============================================================================
// 4. Proof-of-Authority Production & Validator Signature Enforcement
// ============================================================================
TEST(BlockProductionTest, PoAProductionAndUnauthorizedProposerRejection) {
    auto crypto = std::make_shared<StandardCryptoEngine>();
    auto v0 = make_test_account(*crypto);
    auto v1 = make_test_account(*crypto);

    // Validators sorted in PoAConsensusEngine -> let's use deterministic IDs matching bb1 addresses
    auto poa = std::make_shared<PoAConsensusEngine>(std::vector<std::string>{v0.address, v1.address});
    poa->set_crypto_engine(crypto.get());
    poa->register_validator_key(v0.address, v0.keys.public_key);
    poa->register_validator_key(v1.address, v1.keys.public_key);

    auto chain = std::make_shared<Blockchain>(nullptr);
    chain->initialize();
    auto ledger = std::make_shared<AccountLedger>();
    auto mempool = std::make_shared<Mempool>();
    NodeCoordinator coord(chain, ledger, mempool, poa, crypto);

    std::string h1_proposer = poa->get_scheduled_proposer(1);
    const TestAccount& sched1 = (h1_proposer == v0.address) ? v0 : v1;
    const TestAccount& wrong1 = (h1_proposer == v0.address) ? v1 : v0;

    // Wrong validator cannot produce scheduled height 1 block
    BlockAssemblyOptions opts_wrong;
    opts_wrong.producer_id = wrong1.address;
    opts_wrong.reward_recipient = wrong1.address;
    opts_wrong.consensus_kind = ConsensusKind::PoA;
    opts_wrong.timestamp = 1700000100;
    ProposerCredentials bad_creds{wrong1.address, wrong1.keys.public_key, wrong1.keys.secret_key, true};
    auto fail_res = coord.assemble_produce_and_submit(opts_wrong, bad_creds);
    EXPECT_FALSE(fail_res.accepted);
    EXPECT_EQ(chain->height(), 0ULL);

    // Scheduled validator succeeds cleanly with Ed25519 signature
    BlockAssemblyOptions opts_ok;
    opts_ok.producer_id = sched1.address;
    opts_ok.reward_recipient = sched1.address;
    opts_ok.consensus_kind = ConsensusKind::PoA;
    opts_ok.timestamp = 1700000100;
    ProposerCredentials ok_creds{sched1.address, sched1.keys.public_key, sched1.keys.secret_key, true};
    auto ok_res = coord.assemble_produce_and_submit(opts_ok, ok_creds);
    ASSERT_TRUE(ok_res.accepted) << ok_res.message;
    EXPECT_EQ(chain->height(), 1ULL);
    EXPECT_EQ(ledger->get_balance(sched1.address), INITIAL_BLOCK_REWARD);

    // Unsigned / forged PoA block with wrong signature rejected on direct submission
    Block forged = *chain->get_tip_block();
    forged.header.height = 2;
    forged.header.previous_hash = forged.block_hash;
    std::string h2_proposer = poa->get_scheduled_proposer(2);
    forged.transactions[0].sender = h2_proposer;
    forged.transactions[0].nonce = 2;
    forged.transactions[0].signature[0] ^= 0xFF; // Invalid signature!
    forged.transactions[0].tx_id = CryptoUtils::sha256(forged.transactions[0].serialize_for_id());
    forged.header.merkle_root = MerkleTree::compute_root({forged.transactions[0].tx_id});
    forged.block_hash = CryptoUtils::sha256(forged.header.serialize());

    auto forged_sub = coord.submit_block(forged);
    EXPECT_FALSE(forged_sub.accepted);
    EXPECT_EQ(chain->height(), 1ULL);
}

// ============================================================================
// 5. Block Validation, Rejection of Tampered Blocks & Fee Split Verification
// ============================================================================
TEST(BlockProductionTest, IndependentValidationAndInvalidBlockRejection) {
    auto crypto = std::make_shared<StandardCryptoEngine>();
    auto chain = std::make_shared<Blockchain>(nullptr);
    chain->initialize();
    auto ledger = std::make_shared<AccountLedger>();
    auto mempool = std::make_shared<Mempool>();
    auto pow = std::make_shared<PoWConsensusEngine>(4, 10, 100);

    NodeCoordinator coord(chain, ledger, mempool, pow, crypto, true);

    auto alice = make_test_account(*crypto);
    auto bob = make_test_account(*crypto);
    auto miner = make_test_account(*crypto);

    coord.seed_genesis_balance(alice.address, 500'000);

    auto tx1 = make_signed_tx(alice, bob.address, 100'000, 10'000, 1, *crypto, 1700000100);
    ASSERT_TRUE(coord.submit_transaction(tx1, 100).accepted);

    BlockAssemblyOptions opts;
    opts.producer_id = miner.address;
    opts.reward_recipient = miner.address;
    opts.timestamp = 1700000200;

    auto tmpl_res = coord.create_block_template(opts);
    ASSERT_TRUE(tmpl_res.success);

    // Helper to clone and mine any modified template
    auto mine_block_copy = [&](Block b) {
        b.block_hash = CryptoUtils::sha256(b.header.serialize());
        pow->mine_block(b, 4, 1'000'000);
        return b;
    };

    // Case A: Inflated subsidy (miner pays itself double reward) -> rejected
    {
        Block bad_sub = tmpl_res.block_template.block;
        bad_sub.transactions[0].amount += 50ULL * BUM_DECIMALS;
        bad_sub.transactions[0].tx_id = CryptoUtils::sha256(bad_sub.transactions[0].serialize_for_id());
        std::vector<Hash256> hashes;
        for (const auto& t : bad_sub.transactions) hashes.push_back(t.tx_id);
        bad_sub.header.merkle_root = MerkleTree::compute_root(hashes);
        bad_sub = mine_block_copy(bad_sub);

        auto res = coord.submit_block(bad_sub);
        EXPECT_FALSE(res.accepted);
        EXPECT_EQ(chain->height(), 0ULL);
    }

    // Case B: Insufficient PoW work -> rejected
    {
        Block weak_pow = tmpl_res.block_template.block;
        // Force a hash with high leading zero failure
        for (uint64_t n = 0; n < 1000; ++n) {
            weak_pow.header.nonce = n;
            auto h = CryptoUtils::sha256(weak_pow.header.serialize());
            if (PoWConsensusEngine::count_leading_zero_bits(h) < 4) {
                weak_pow.block_hash = h;
                break;
            }
        }
        auto res = coord.submit_block(weak_pow);
        EXPECT_FALSE(res.accepted);
    }

    // Case C: Corrupted Merkle root -> rejected
    {
        Block bad_merkle = tmpl_res.block_template.block;
        bad_merkle.header.merkle_root[0] ^= 0xFF;
        bad_merkle = mine_block_copy(bad_merkle);
        auto res = coord.submit_block(bad_merkle);
        EXPECT_FALSE(res.accepted);
    }

    // Case D: Valid submission succeeds, splits fees 80/20, clears mempool, rejects duplicate
    auto prod = coord.produce_candidate_block(tmpl_res.block_template);
    ASSERT_TRUE(prod.success);
    auto ok = coord.submit_block(prod.produced_block);
    ASSERT_TRUE(ok.accepted) << ok.message;

    EXPECT_EQ(chain->height(), 1ULL);
    EXPECT_EQ(mempool->size(), 0U);
    EXPECT_EQ(ledger->get_balance(alice.address), 500'000ULL - 110'000ULL);
    EXPECT_EQ(ledger->get_nonce(alice.address), 1ULL);
    EXPECT_EQ(ledger->get_balance(bob.address), 100'000ULL);
    EXPECT_EQ(ledger->get_balance(miner.address), INITIAL_BLOCK_REWARD + 8'000ULL);
    EXPECT_EQ(ledger->get_balance(economics::COMMUNITY_TREASURY_ADDRESS), 2'000ULL);
    EXPECT_TRUE(ledger->verify_state_invariants());

    // Duplicate block rejected idempotently without altering balances
    auto dup = coord.submit_block(prod.produced_block);
    EXPECT_FALSE(dup.accepted);
    EXPECT_TRUE(dup.already_known);
    EXPECT_EQ(ledger->get_balance(miner.address), INITIAL_BLOCK_REWARD + 8'000ULL);
}

// ============================================================================
// 6. Multi-Node P2P Propagation, Competing Forks & Chain Reorganization
// ============================================================================
TEST(BlockProductionTest, MultiNodePropagationForkHandlingAndReorg) {
    auto hub = std::make_shared<InMemoryP2PTransport::Hub>();
    auto nodeA = make_coordinated_node("NodeA", hub, 4, 10, 100);
    auto nodeB = make_coordinated_node("NodeB", hub, 4, 10, 100);
    auto nodeC = make_coordinated_node("NodeC", hub, 4, 10, 100);

    // Linear topology: NodeA <-> NodeB <-> NodeC
    nodeA.transport->connect("NodeB");
    nodeB.transport->connect("NodeC");

    StandardCryptoEngine crypto;
    auto alice = make_test_account(crypto);
    auto bob = make_test_account(crypto);
    auto charlie = make_test_account(crypto);
    auto minerA = make_test_account(crypto);
    auto minerC = make_test_account(crypto);

    for (auto* n : {&nodeA, &nodeB, &nodeC}) {
        n->coordinator->seed_genesis_balance(alice.address, 1'000'000);
    }

    // 1. Alice submits tx0 (nonce 1) to NodeA -> P2P gossip propagates to NodeB and NodeC
    auto tx0 = make_signed_tx(alice, bob.address, 100'000, 5'000, 1, crypto, 1700000100);
    auto sub_tx0 = nodeA.coordinator->submit_transaction(tx0, 100);
    ASSERT_TRUE(sub_tx0.accepted);
    EXPECT_EQ(nodeB.mempool->size(), 1U);
    EXPECT_EQ(nodeC.mempool->size(), 1U);

    // 2. NodeA mines Block 1 -> P2P propagates across NodeB -> NodeC
    BlockAssemblyOptions a_opts1;
    a_opts1.producer_id = minerA.address;
    a_opts1.reward_recipient = minerA.address;
    a_opts1.timestamp = 1700000200;
    auto sub1 = nodeA.coordinator->assemble_produce_and_submit(a_opts1);
    ASSERT_TRUE(sub1.accepted) << sub1.message;

    EXPECT_EQ(nodeA.chain->height(), 1ULL);
    EXPECT_EQ(nodeB.chain->height(), 1ULL);
    EXPECT_EQ(nodeC.chain->height(), 1ULL);
    EXPECT_EQ(nodeC.chain->tip_hash(), nodeA.chain->tip_hash());
    EXPECT_EQ(nodeC.ledger->get_balance(bob.address), 100'000ULL);
    EXPECT_EQ(nodeC.mempool->size(), 0U);

    // 3. Partition NodeC away from NodeB before creating competing forks
    nodeB.transport->disconnect_peer("NodeC");
    EXPECT_EQ(nodeC.transport->peer_count(), 0U);

    // NodeA accepts tx1a (Alice -> Bob 200,000, nonce 2) AND non-conflicting tx_bob_extra (Bob -> Charlie 10,000, nonce 1)
    auto tx1a = make_signed_tx(alice, bob.address, 200'000, 5'000, 2, crypto, 1700000250);
    auto tx_bob_extra = make_signed_tx(bob, charlie.address, 10'000, 3'000, 1, crypto, 1700000255);
    ASSERT_TRUE(nodeA.coordinator->submit_transaction(tx1a, 250).accepted);
    ASSERT_TRUE(nodeA.coordinator->submit_transaction(tx_bob_extra, 255).accepted);
    BlockAssemblyOptions a_opts2;
    a_opts2.producer_id = minerA.address;
    a_opts2.reward_recipient = minerA.address;
    a_opts2.timestamp = 1700000300;
    ASSERT_TRUE(nodeA.coordinator->assemble_produce_and_submit(a_opts2).accepted);
    EXPECT_EQ(nodeA.chain->height(), 2ULL);
    EXPECT_EQ(nodeB.chain->height(), 2ULL);
    EXPECT_EQ(nodeB.ledger->get_balance(bob.address), 287'000ULL); // 100k + 200k - 13k

    // Meanwhile partitioned NodeC accepts competing tx1c (Alice -> Charlie 250,000, nonce 2)
    // and mines TWO blocks (heights 2 & 3) -> heavier chain work!
    auto tx1c = make_signed_tx(alice, charlie.address, 250'000, 10'000, 2, crypto, 1700000260);
    ASSERT_TRUE(nodeC.coordinator->submit_transaction(tx1c, 260).accepted);

    BlockAssemblyOptions c_opts2;
    c_opts2.producer_id = minerC.address;
    c_opts2.reward_recipient = minerC.address;
    c_opts2.timestamp = 1700000310;
    auto c2 = nodeC.coordinator->assemble_produce_and_submit(c_opts2);
    ASSERT_TRUE(c2.accepted) << c2.message;

    BlockAssemblyOptions c_opts3;
    c_opts3.producer_id = minerC.address;
    c_opts3.reward_recipient = minerC.address;
    c_opts3.timestamp = 1700000320;
    auto c3 = nodeC.coordinator->assemble_produce_and_submit(c_opts3);
    ASSERT_TRUE(c3.accepted) << c3.message;
    EXPECT_EQ(nodeC.chain->height(), 3ULL);

    // 4. Heal partition: NodeB connects back to NodeC and NodeC shares its competing branch blocks
    nodeB.transport->connect("NodeC");
    auto c_blk2 = *nodeC.chain->get_block_by_height(2);
    auto c_blk3 = *nodeC.chain->get_block_by_height(3);

    // Submitting c_blk2 either stores as equal-work side-branch OR triggers tie-breaker reorg (if c_blk2.hash < a_blk2.hash)
    auto side_res = nodeB.coordinator->submit_block(c_blk2);
    ASSERT_TRUE(side_res.accepted) << side_res.message;

    // Submitting c_blk3 guarantees NodeB & NodeA converge onto NodeC's strictly heavier height-3 branch!
    auto reorg_res = nodeB.coordinator->submit_block(c_blk3);
    ASSERT_TRUE(reorg_res.accepted) << reorg_res.message;
    EXPECT_TRUE(side_res.reorganized || reorg_res.reorganized);
    if (side_res.reorganized) {
        EXPECT_EQ(side_res.blocks_reverted, 1U);
        EXPECT_EQ(side_res.blocks_applied, 1U);
        EXPECT_FALSE(reorg_res.reorganized);
    } else {
        EXPECT_EQ(reorg_res.blocks_reverted, 1U);
        EXPECT_EQ(reorg_res.blocks_applied, 2U);
    }

    // Both NodeA and NodeB now match NodeC's tip, ledger state, and invariants!
    EXPECT_EQ(nodeA.chain->height(), 3ULL);
    EXPECT_EQ(nodeA.chain->tip_hash(), nodeC.chain->tip_hash());
    EXPECT_EQ(nodeB.chain->tip_hash(), nodeC.chain->tip_hash());

    EXPECT_EQ(nodeA.ledger->get_balance(bob.address), 100'000ULL);     // tx1a & tx_bob_extra rolled back!
    EXPECT_EQ(nodeA.ledger->get_balance(charlie.address), 250'000ULL); // tx1c active!
    EXPECT_EQ(nodeA.ledger->get_nonce(alice.address), 2ULL);
    EXPECT_EQ(nodeA.ledger->get_nonce(bob.address), 0ULL);
    EXPECT_TRUE(nodeA.ledger->verify_state_invariants());
    EXPECT_TRUE(nodeB.ledger->verify_state_invariants());
    EXPECT_TRUE(nodeC.ledger->verify_state_invariants());

    // tx1a (nonce 2 conflict) was cleaned from mempool; non-conflicting tx_bob_extra was restored!
    EXPECT_FALSE(nodeA.mempool->contains(tx1a.tx_id));
    EXPECT_TRUE(nodeA.mempool->contains(tx_bob_extra.tx_id));
    EXPECT_TRUE(nodeB.mempool->contains(tx_bob_extra.tx_id));
}

// ============================================================================
// 7. JSON-RPC 2.0 Pipeline Integration Test (sendRawTx -> getTemplate -> submitBlock)
// ============================================================================
TEST(BlockProductionTest, RpcServerBlockProductionEndToEnd) {
    auto crypto = std::make_shared<StandardCryptoEngine>();
    auto chain = std::make_shared<Blockchain>(nullptr);
    chain->initialize();
    auto ledger = std::make_shared<AccountLedger>();
    auto mempool = std::make_shared<Mempool>();
    auto pow = std::make_shared<PoWConsensusEngine>(4, 10, 100);
    auto coord = std::make_shared<NodeCoordinator>(chain, ledger, mempool, pow, crypto);

    auto alice = make_test_account(*crypto);
    auto bob = make_test_account(*crypto);
    auto miner = make_test_account(*crypto);
    coord->seed_genesis_balance(alice.address, 250'000);

    RpcServer rpc(chain, ledger, nullptr, coord);

    auto tx0 = make_signed_tx(alice, bob.address, 75'000, 4'000, 1, *crypto, 1700000100);
    std::string raw_hex = "0x" + to_hex(tx0.serialize());

    std::string send_resp = rpc.handle_json_rpc("blockbum_sendRawTransaction", "{\"raw_tx\":\"" + raw_hex + "\"}", "1");
    EXPECT_NE(send_resp.find("\"result\""), std::string::npos) << send_resp;

    std::string mp_resp = rpc.handle_json_rpc("blockbum_getMempoolInfo", "{}", "2");
    EXPECT_NE(mp_resp.find("\"size\":1"), std::string::npos) << mp_resp;

    std::string tmpl_resp = rpc.handle_json_rpc("blockbum_getBlockTemplate", "{\"producer\":\"" + miner.address + "\"}", "3");
    auto pos = tmpl_resp.find("\"block_hex\":\"");
    ASSERT_NE(pos, std::string::npos) << tmpl_resp;
    pos += 13;
    auto end_pos = tmpl_resp.find('\"', pos);
    std::string block_hex = tmpl_resp.substr(pos, end_pos - pos);
    if (block_hex.rfind("0x", 0) == 0) block_hex = block_hex.substr(2);

    auto blk_bytes = from_hex(block_hex);
    BinaryDeserializer d(blk_bytes);
    Block candidate = Block::deserialize(d);
    ASSERT_TRUE(pow->mine_block(candidate, 4, 1'000'000));

    std::string mined_hex = "0x" + to_hex(candidate.serialize());
    std::string sub_resp = rpc.handle_json_rpc("blockbum_submitBlock", "{\"block_hex\":\"" + mined_hex + "\"}", "4");
    EXPECT_NE(sub_resp.find("\"accepted\":true"), std::string::npos) << sub_resp;

    std::string height_resp = rpc.handle_json_rpc("bb_blockNumber", "{}", "5");
    EXPECT_NE(height_resp.find("\"0x1\""), std::string::npos) << height_resp;

    std::string bal_resp = rpc.handle_json_rpc("bb_getBalance", "{\"address\":\"" + bob.address + "\"}", "6");
    EXPECT_NE(bal_resp.find("\"75000\""), std::string::npos) << bal_resp;

    std::string nonce_resp = rpc.handle_json_rpc("bb_getTransactionCount", "{\"address\":\"" + alice.address + "\"}", "7");
    EXPECT_NE(nonce_resp.find(":1"), std::string::npos) << nonce_resp;
}
