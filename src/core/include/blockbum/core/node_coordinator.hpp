#pragma once

#include "blockbum/core/types.hpp"
#include "blockbum/core/block.hpp"
#include "blockbum/core/blockchain.hpp"
#include "blockbum/core/transaction.hpp"
#include "blockbum/core/consensus.hpp"
#include "blockbum/core/account_ledger.hpp"
#include "blockbum/core/mempool.hpp"
#include "blockbum/core/block_assembler.hpp"
#include "blockbum/core/block_producer.hpp"
#include "blockbum/crypto/icrypto.hpp"
#include "blockbum/crypto/standard_crypto.hpp"
#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace blockbum::core {

struct BlockSubmissionResult {
    bool accepted{false};
    bool already_known{false};
    bool reorganized{false};
    bool is_orphan{false};
    BlockHeight active_height{0};
    Hash256 active_tip_hash{};
    size_t blocks_reverted{0};
    size_t blocks_applied{0};
    std::string message;
};

/// Authoritative full-node pipeline coordinator integrating:
/// Blockchain + ConsensusEngine + AccountLedger + Mempool + BlockAssembler + BlockProducer.
/// Ensures zero divergence between consensus validation, ledger execution, reorgs, and mempool state.
class NodeCoordinator {
public:
    using BlockCallback = std::function<void(const Block&)>;
    using TxCallback = std::function<void(const Transaction&)>;

    NodeCoordinator(std::shared_ptr<Blockchain> chain,
                    std::shared_ptr<ledger::AccountLedger> ledger,
                    std::shared_ptr<Mempool> mempool,
                    std::shared_ptr<consensus::IConsensusEngine> consensus,
                    std::shared_ptr<crypto::ICryptoEngine> crypto = std::make_shared<crypto::StandardCryptoEngine>(),
                    bool use_fee_split = true)
        : chain_(std::move(chain)),
          ledger_(std::move(ledger)),
          mempool_(std::move(mempool)),
          consensus_(std::move(consensus)),
          crypto_(std::move(crypto)),
          use_fee_split_(use_fee_split) {}

    /// Register initial pre-block-1 genesis/faucet balances so deterministic reorg replay
    /// accurately preserves initial state from height 0.
    void seed_genesis_balance(const std::string& address, Balance amount) {
        std::lock_guard<std::mutex> lock(mutex_);
        genesis_allocations_.emplace_back(address, amount);
        if (ledger_) {
            ledger_->seed_balance(address, amount);
        }
    }

    void set_on_block_accepted(BlockCallback cb) {
        std::lock_guard<std::mutex> lock(mutex_);
        on_block_accepted_ = std::move(cb);
    }

    void set_on_tx_accepted(TxCallback cb) {
        std::lock_guard<std::mutex> lock(mutex_);
        on_tx_accepted_ = std::move(cb);
    }

    /// Validate and accept a transaction into the local Mempool
    MempoolSubmitResult submit_transaction(const Transaction& tx, uint64_t current_timestamp = 0) {
        MempoolSubmitResult res;
        TxCallback cb;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!mempool_ || !ledger_ || !crypto_) {
                return {false, MempoolRejectReason::InvalidStructure, "Coordinator not fully initialized", ""};
            }
            res = mempool_->submit_transaction(tx, *ledger_, *crypto_, current_timestamp);
            cb = on_tx_accepted_;
        }
        if (res.accepted && cb) {
            cb(tx);
        }
        return res;
    }

    /// Assemble a complete candidate block template automatically from Mempool
    [[nodiscard]] BlockAssemblyResult create_block_template(const BlockAssemblyOptions& requested_options) const {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!chain_ || !ledger_ || !mempool_ || !crypto_) {
            return {false, "Coordinator not fully initialized", {}};
        }

        BlockAssemblyOptions opts = requested_options;
        if (const auto* pow = dynamic_cast<const consensus::PoWConsensusEngine*>(consensus_.get())) {
            opts.consensus_kind = ConsensusKind::PoW;
            BlockHeight next_h = chain_->height() + 1;
            opts.target_difficulty_bits = pow->calculate_difficulty_at_height(
                next_h,
                [this](BlockHeight h) { return chain_->get_block_by_height(h); });
        } else if (dynamic_cast<const consensus::PoAConsensusEngine*>(consensus_.get()) != nullptr) {
            opts.consensus_kind = ConsensusKind::PoA;
        }
        opts.use_fee_split = use_fee_split_;

        return assembler_.create_block_template(*chain_, *ledger_, *mempool_, *crypto_, opts);
    }

    /// Produce (mine or sign/propose) a candidate block using configured consensus without submitting
    [[nodiscard]] BlockProductionResult produce_candidate_block(
        BlockTemplate tmpl,
        const ProposerCredentials& poa_credentials = {},
        const std::atomic<bool>* cancel_flag = nullptr,
        uint64_t max_pow_nonces_per_round = 2'000'000) const {

        if (!consensus_ || !crypto_ || !chain_) {
            return {false, false, "Coordinator missing consensus or crypto engine", {}, 0, 0, tmpl.extra_nonce};
        }
        return producer_.produce(
            std::move(tmpl),
            *consensus_,
            *crypto_,
            chain_.get(),
            poa_credentials,
            cancel_flag,
            max_pow_nonces_per_round);
    }

    /// End-to-end automated pipeline: assemble -> produce -> validate & submit -> propagate
    BlockSubmissionResult assemble_produce_and_submit(
        const BlockAssemblyOptions& options,
        const ProposerCredentials& poa_credentials = {},
        const std::atomic<bool>* cancel_flag = nullptr,
        uint64_t max_pow_nonces_per_round = 2'000'000) {

        auto tmpl_res = create_block_template(options);
        if (!tmpl_res.success) {
            return {false, false, false, false, chain_ ? chain_->height() : 0, chain_ ? chain_->tip_hash() : Hash256{}, 0, 0, tmpl_res.error};
        }

        auto prod_res = produce_candidate_block(
            std::move(tmpl_res.block_template),
            poa_credentials,
            cancel_flag,
            max_pow_nonces_per_round);

        if (!prod_res.success) {
            return {false, false, false, false, chain_ ? chain_->height() : 0, chain_ ? chain_->tip_hash() : Hash256{}, 0, 0, prod_res.error};
        }

        return submit_block(prod_res.produced_block);
    }

    /// Independently validate, execute state transitions, handle forks/reorgs, and update active chain
    BlockSubmissionResult submit_block(const Block& block) {
        BlockCallback cb;
        BlockSubmissionResult out;

        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!chain_ || !ledger_ || !crypto_) {
                return {false, false, false, false, 0, Hash256{}, 0, 0, "Coordinator not initialized"};
            }

            // 1. Handle Genesis
            if (block.header.height == 0) {
                auto tip = chain_->get_tip_block();
                if (tip.has_value() && block.block_hash == chain_->create_genesis_block().block_hash) {
                    return {false, true, false, false, chain_->height(), chain_->tip_hash(), 0, 0, "Duplicate genesis block"};
                }
                return {false, false, false, false, chain_->height(), chain_->tip_hash(), 0, 0, "Invalid genesis block"};
            }

            // 2. Reject duplicate block
            if (chain_->get_block_by_hash(block.block_hash).has_value()) {
                return {false, true, false, false, chain_->height(), chain_->tip_hash(), 0, 0, "Duplicate block already stored"};
            }

            // 3. Enforce maximum serialized block size
            if (block.serialize().size() > MAX_BLOCK_SIZE_BYTES || block.transactions.size() > MAX_BLOCK_TRANSACTIONS) {
                return {false, false, false, false, chain_->height(), chain_->tip_hash(), 0, 0, "Block exceeds size or transaction count limits"};
            }

            // 4. Linkage check against stored parent
            auto parent_opt = chain_->get_block_by_hash(block.header.previous_hash);
            if (!parent_opt.has_value()) {
                return {false, false, false, true, chain_->height(), chain_->tip_hash(), 0, 0, "Orphan block: missing parent"};
            }

            // 5. Structural validation (tx_ids, merkle root, block hash, height, prev_hash)
            auto struct_res = chain_->validate_block(block, parent_opt);
            if (struct_res != ValidationResult::Valid) {
                return {
                    false, false, false, false,
                    chain_->height(), chain_->tip_hash(), 0, 0,
                    std::string("Structural validation failed: ") + validation_result_to_string(struct_res)
                };
            }

            // 6. Consensus validation along candidate branch ancestors
            if (consensus_ != nullptr) {
                auto branch_lookup = make_branch_ancestor_lookup(*parent_opt);
                if (!consensus_->validate_block_consensus_in_chain(block, parent_opt, branch_lookup)) {
                    return {false, false, false, false, chain_->height(), chain_->tip_hash(), 0, 0, "Consensus validation failed"};
                }
            }

            // 7. Determine whether block extends active tip or forms a competing fork branch
            bool extends_active_tip = (block.header.previous_hash == chain_->tip_hash());
            std::string expected_proposer = scheduled_proposer_for(block.header.height);

            if (extends_active_tip) {
                // Validate & apply against cloned ledger sandbox inside apply_block
                if (!ledger_->apply_block(block, *crypto_, expected_proposer, use_fee_split_)) {
                    return {false, false, false, false, chain_->height(), chain_->tip_hash(), 0, 0, "Ledger transaction or coinbase validation failed"};
                }

                auto chain_res = chain_->add_block_with_fork_choice(block, consensus_.get());
                if (!chain_res.accepted) {
                    // Roll back ledger deterministically to canonical tip if chain rejected
                    rebuild_ledger_from_canonical_chain_locked();
                    return {false, false, false, false, chain_->height(), chain_->tip_hash(), 0, 0, "Blockchain rejected block"};
                }

                if (mempool_) {
                    mempool_->remove_confirmed(block.transactions);
                    mempool_->revalidate_against_ledger(*ledger_, *crypto_);
                }

                out = {true, false, false, false, chain_->height(), chain_->tip_hash(), 0, 1, "Block accepted onto active chain"};
                cb = on_block_accepted_;
            } else {
                // Fork branch handling: find common ancestor & pre-validate entire candidate branch
                auto ancestor_opt = find_common_ancestor_locked(*parent_opt);
                if (!ancestor_opt.has_value()) {
                    return {false, false, false, false, chain_->height(), chain_->tip_hash(), 0, 0, "Fork has no common ancestor on active chain"};
                }

                BlockHeight lca_height = ancestor_opt->header.height;
                if (chain_->height() > lca_height &&
                    static_cast<size_t>(chain_->height() - lca_height) > MAX_REORG_DEPTH) {
                    return {false, false, false, false, chain_->height(), chain_->tip_hash(), 0, 0, "Reorg depth exceeds MAX_REORG_DEPTH"};
                }

                // Collect branch blocks from (LCA + 1) up to `block`
                std::vector<Block> fork_chain = collect_branch_since_lca_locked(block, lca_height);

                // Reconstruct sandbox ledger up to LCA height, then replay entire fork branch!
                ledger::AccountLedger sandbox_ledger = build_ledger_up_to_height_locked(lca_height);
                for (const auto& fb : fork_chain) {
                    std::string prop = scheduled_proposer_for(fb.header.height);
                    if (!sandbox_ledger.apply_block(fb, *crypto_, prop, use_fee_split_)) {
                        return {false, false, false, false, chain_->height(), chain_->tip_hash(), 0, 0, "Fork branch failed ledger validation"};
                    }
                }

                // Capture current canonical blocks that might be reverted if reorg triggers
                std::vector<Block> old_branch_blocks;
                for (BlockHeight h = lca_height + 1; h <= chain_->height(); ++h) {
                    auto ob = chain_->get_block_by_height(h);
                    if (ob.has_value()) old_branch_blocks.push_back(*ob);
                }

                auto chain_res = chain_->add_block_with_fork_choice(block, consensus_.get());
                if (!chain_res.accepted) {
                    return {false, false, false, false, chain_->height(), chain_->tip_hash(), 0, 0, "Fork branch rejected by fork-choice"};
                }

                if (chain_res.reorganized) {
                    // Atomically commit new branch ledger state
                    ledger_->replace_from(sandbox_ledger);

                    if (mempool_) {
                        // Return orphaned branch user transactions to mempool, remove newly confirmed ones, and revalidate
                        mempool_->resubmit_reorg_transactions(old_branch_blocks, *ledger_, *crypto_);
                        for (const auto& fb : fork_chain) {
                            mempool_->remove_confirmed(fb.transactions);
                        }
                        mempool_->revalidate_against_ledger(*ledger_, *crypto_);
                    }

                    out = {
                        true, false, true, false,
                        chain_->height(), chain_->tip_hash(),
                        chain_res.blocks_reverted, chain_res.blocks_applied,
                        "Reorganized active chain onto heavier valid fork"
                    };
                } else {
                    out = {
                        true, false, false, false,
                        chain_->height(), chain_->tip_hash(),
                        0, 0,
                        "Valid side-branch block stored; active chain retained"
                    };
                }
                cb = on_block_accepted_;
            }
        }

        if (out.accepted && cb) {
            cb(block);
        }
        return out;
    }

    /// Reconstruct active ledger state cleanly from genesis + allocations + canonical blocks
    bool rebuild_ledger_from_canonical_chain() {
        std::lock_guard<std::mutex> lock(mutex_);
        return rebuild_ledger_from_canonical_chain_locked();
    }

    [[nodiscard]] std::shared_ptr<Blockchain> chain() const noexcept { return chain_; }
    [[nodiscard]] std::shared_ptr<ledger::AccountLedger> ledger() const noexcept { return ledger_; }
    [[nodiscard]] std::shared_ptr<Mempool> mempool() const noexcept { return mempool_; }
    [[nodiscard]] std::shared_ptr<consensus::IConsensusEngine> consensus() const noexcept { return consensus_; }
    [[nodiscard]] std::shared_ptr<crypto::ICryptoEngine> crypto() const noexcept { return crypto_; }

private:
    [[nodiscard]] std::string scheduled_proposer_for(BlockHeight height) const {
        if (const auto* poa = dynamic_cast<const consensus::PoAConsensusEngine*>(consensus_.get())) {
            if (!poa->validators().empty()) {
                return poa->get_scheduled_proposer(height);
            }
        }
        return "";
    }

    [[nodiscard]] std::function<std::optional<Block>(BlockHeight)> make_branch_ancestor_lookup(const Block& cand_parent) const {
        return [this, cand_parent](BlockHeight target_h) -> std::optional<Block> {
            if (target_h == cand_parent.header.height) return cand_parent;
            if (target_h > cand_parent.header.height) return std::nullopt;
            std::optional<Block> cur = cand_parent;
            while (cur.has_value() && cur->header.height > target_h) {
                if (cur->header.height == 0) return std::nullopt;
                cur = chain_->get_block_by_hash(cur->header.previous_hash);
            }
            return cur;
        };
    }

    [[nodiscard]] std::optional<Block> find_common_ancestor_locked(const Block& branch_parent) const {
        std::optional<Block> cur = branch_parent;
        while (cur.has_value()) {
            auto canonical_at_h = chain_->get_block_by_height(cur->header.height);
            if (canonical_at_h.has_value() && canonical_at_h->block_hash == cur->block_hash) {
                return canonical_at_h;
            }
            if (cur->header.height == 0) break;
            cur = chain_->get_block_by_hash(cur->header.previous_hash);
        }
        return std::nullopt;
    }

    [[nodiscard]] std::vector<Block> collect_branch_since_lca_locked(const Block& tip, BlockHeight lca_height) const {
        std::vector<Block> branch;
        Block cur = tip;
        while (cur.header.height > lca_height) {
            branch.push_back(cur);
            if (cur.header.height == 0) break;
            auto p = chain_->get_block_by_hash(cur.header.previous_hash);
            if (!p.has_value()) break;
            cur = *p;
        }
        std::reverse(branch.begin(), branch.end());
        return branch;
    }

    [[nodiscard]] ledger::AccountLedger build_ledger_up_to_height_locked(BlockHeight target_height) const {
        ledger::AccountLedger rebuilt;
        for (const auto& [addr, amt] : genesis_allocations_) {
            rebuilt.seed_balance(addr, amt);
        }
        for (BlockHeight h = 1; h <= target_height; ++h) {
            auto b = chain_->get_block_by_height(h);
            if (!b.has_value()) break;
            std::string prop = scheduled_proposer_for(h);
            rebuilt.apply_block(*b, *crypto_, prop, use_fee_split_);
        }
        return rebuilt;
    }

    bool rebuild_ledger_from_canonical_chain_locked() {
        if (!chain_ || !ledger_ || !crypto_) return false;
        ledger::AccountLedger rebuilt = build_ledger_up_to_height_locked(chain_->height());
        ledger_->replace_from(rebuilt);
        return true;
    }

    mutable std::mutex mutex_;
    std::shared_ptr<Blockchain> chain_;
    std::shared_ptr<ledger::AccountLedger> ledger_;
    std::shared_ptr<Mempool> mempool_;
    std::shared_ptr<consensus::IConsensusEngine> consensus_;
    std::shared_ptr<crypto::ICryptoEngine> crypto_;
    bool use_fee_split_{true};
    std::vector<std::pair<std::string, Balance>> genesis_allocations_;
    BlockAssembler assembler_;
    ConsensusBlockProducer producer_;
    BlockCallback on_block_accepted_;
    TxCallback on_tx_accepted_;
};

} // namespace blockbum::core
