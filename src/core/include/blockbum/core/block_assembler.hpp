#pragma once

#include "blockbum/core/types.hpp"
#include "blockbum/core/block.hpp"
#include "blockbum/core/blockchain.hpp"
#include "blockbum/core/transaction.hpp"
#include "blockbum/core/merkle_tree.hpp"
#include "blockbum/core/mempool.hpp"
#include "blockbum/core/account_ledger.hpp"
#include "blockbum/core/economic_model.hpp"
#include "blockbum/crypto/icrypto.hpp"
#include "blockbum/crypto/crypto_utils.hpp"
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace blockbum::core {

/// Recommended mainnet baseline limits from BB-SPEC / SCALABILITY_AND_BENCHMARKS.md
inline constexpr size_t MAX_BLOCK_SIZE_BYTES = 1'000'000;
inline constexpr size_t MAX_BLOCK_TRANSACTIONS = 2'000;

enum class ConsensusKind : uint8_t {
    PoW = 0,
    PoA = 1
};

struct BlockAssemblyOptions {
    std::string producer_id;                          // Miner ID (PoW) or Scheduled Validator ID (PoA)
    std::string reward_recipient;                     // Address bb1... credited block subsidy + fees (defaults to producer_id)
    ConsensusKind consensus_kind{ConsensusKind::PoW}; // Target consensus metadata
    uint32_t target_difficulty_bits{8};               // Target difficulty bits for PoW templates
    size_t max_block_size_bytes{MAX_BLOCK_SIZE_BYTES};
    size_t max_transactions{MAX_BLOCK_TRANSACTIONS};
    TimestampMs timestamp{0};                         // Override timestamp (0 = monotonic current wall time)
    bool include_coinbase{true};                      // Include coinbase/proposer reward tx at index 0
    bool use_fee_split{true};                         // 80/20 proposer/treasury fee split
    uint64_t extra_nonce{0};                          // Initial extra entropy nonce in coinbase payload
};

struct BlockTemplate {
    Block block;
    BlockHeight height{0};
    Hash256 previous_block_hash{};
    Hash256 merkle_root{};
    TimestampMs timestamp{0};
    ConsensusKind consensus_kind{ConsensusKind::PoW};
    uint32_t target_difficulty_bits{8};
    std::string producer_id;
    std::string reward_recipient;
    Balance block_subsidy{0};
    Balance total_fees{0};
    Balance proposer_fee_share{0};
    Balance treasury_fee_share{0};
    size_t total_block_bytes{0};
    uint64_t extra_nonce{0};
    bool has_coinbase{false};

    [[nodiscard]] static std::vector<uint8_t> make_coinbase_payload(BlockHeight h, uint64_t en) {
        std::string s = "BBUM_COINBASE:H=" + std::to_string(h) + ":EN=" + std::to_string(en);
        return std::vector<uint8_t>(s.begin(), s.end());
    }

    /// Update extra entropy nonce inside coinbase transaction payload without changing 92-byte header format
    void set_extra_nonce(uint64_t new_extra_nonce) {
        extra_nonce = new_extra_nonce;
        if (has_coinbase && !block.transactions.empty()) {
            block.transactions[0].payload = make_coinbase_payload(height, extra_nonce);
            block.transactions[0].tx_id = crypto::CryptoUtils::sha256(block.transactions[0].serialize_for_id());
            recompute_commitments();
        }
    }

    void recompute_commitments() {
        std::vector<Hash256> tx_hashes;
        tx_hashes.reserve(block.transactions.size());
        for (auto& tx : block.transactions) {
            tx.tx_id = crypto::CryptoUtils::sha256(tx.serialize_for_id());
            tx_hashes.push_back(tx.tx_id);
        }
        merkle_root = MerkleTree::compute_root(tx_hashes);
        block.header.merkle_root = merkle_root;
        block.block_hash = crypto::CryptoUtils::sha256(block.header.serialize());
        total_block_bytes = block.serialize().size();
    }

    /// Verify internal template integrity prior to block production
    [[nodiscard]] bool verify_internal_consistency(size_t max_bytes_limit = MAX_BLOCK_SIZE_BYTES) const {
        if (block.header.height != height) return false;
        if (block.header.previous_hash != previous_block_hash) return false;
        if (block.header.timestamp != timestamp) return false;
        if (block.header.merkle_root != merkle_root) return false;

        std::vector<Hash256> tx_hashes;
        tx_hashes.reserve(block.transactions.size());
        std::unordered_set<std::string> seen_ids;
        std::set<std::pair<std::string, Nonce>> seen_sender_nonces;

        size_t user_start = has_coinbase ? 1U : 0U;
        if (has_coinbase && block.transactions.empty()) return false;

        Balance sum_user_fees = 0;
        for (size_t i = 0; i < block.transactions.size(); ++i) {
            const auto& tx = block.transactions[i];
            Hash256 expected_id = crypto::CryptoUtils::sha256(tx.serialize_for_id());
            if (tx.tx_id != expected_id) return false;

            std::string id_hex = to_hex(tx.tx_id);
            if (!seen_ids.insert(id_hex).second) return false;

            tx_hashes.push_back(tx.tx_id);

            if (i >= user_start) {
                if (!seen_sender_nonces.insert({tx.sender, tx.nonce}).second) {
                    return false; // Conflicting sender+nonce inside template
                }
                sum_user_fees += tx.fee;
            }
        }

        if (sum_user_fees != total_fees) return false;

        if (has_coinbase) {
            const auto& cb = block.transactions[0];
            if (cb.nonce != height || cb.fee != 0) return false;
            if (cb.amount != block_subsidy + proposer_fee_share) return false;
        } else if (total_fees > 0) {
            return false;
        }

        if (MerkleTree::compute_root(tx_hashes) != block.header.merkle_root) {
            return false;
        }

        if (crypto::CryptoUtils::sha256(block.header.serialize()) != block.block_hash) {
            return false;
        }

        size_t actual_bytes = block.serialize().size();
        if (actual_bytes != total_block_bytes || actual_bytes > max_bytes_limit) {
            return false;
        }

        return true;
    }
};

struct BlockAssemblyResult {
    bool success{false};
    std::string error;
    BlockTemplate block_template;
};

/// Consensus-independent BlockAssembler:
/// Automatically selects valid, non-conflicting transactions from Mempool honoring
/// sequential account nonces, intra-block balance dependencies, fee priorities,
/// and strict block size/count limits.
class BlockAssembler {
public:
    BlockAssembler() = default;

    [[nodiscard]] BlockAssemblyResult create_block_template(
        const Blockchain& chain,
        const ledger::AccountLedger& ledger,
        const Mempool& mempool,
        const crypto::ICryptoEngine& crypto,
        const BlockAssemblyOptions& options) const {

        auto tip_opt = chain.get_tip_block();
        if (!tip_opt.has_value()) {
            return {false, "Blockchain is not initialized (missing tip block)", {}};
        }

        if (options.max_transactions == 0 || options.max_block_size_bytes < 256) {
            return {false, "Invalid block limits specified", {}};
        }

        std::string effective_recipient = options.reward_recipient.empty() ? options.producer_id : options.reward_recipient;
        if (options.include_coinbase && effective_recipient.empty()) {
            return {false, "Block producer / reward recipient address is required", {}};
        }

        const Block& parent = *tip_opt;
        BlockHeight next_height = parent.header.height + 1;

        TimestampMs now_sec = static_cast<TimestampMs>(
            std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count());
        TimestampMs ts = (options.timestamp != 0)
            ? (std::max)(options.timestamp, parent.header.timestamp)
            : (std::max)(now_sec, parent.header.timestamp + 1);

        // Compute deterministic coinbase subsidy honoring MAX_BUM_SUPPLY
        Balance raw_subsidy = ledger::AccountLedger::calculate_block_reward(next_height);
        Balance capped_subsidy = (ledger.total_supply() + raw_subsidy <= ledger::MAX_BUM_SUPPLY) ? raw_subsidy : 0ULL;

        // Prepare candidate block scaffold
        BlockTemplate tmpl;
        tmpl.height = next_height;
        tmpl.previous_block_hash = parent.block_hash;
        tmpl.timestamp = ts;
        tmpl.consensus_kind = options.consensus_kind;
        tmpl.target_difficulty_bits = options.target_difficulty_bits;
        tmpl.producer_id = options.producer_id;
        tmpl.reward_recipient = effective_recipient;
        tmpl.block_subsidy = capped_subsidy;
        tmpl.extra_nonce = options.extra_nonce;
        tmpl.has_coinbase = options.include_coinbase;

        tmpl.block.header.version = 1;
        tmpl.block.header.height = next_height;
        tmpl.block.header.previous_hash = parent.block_hash;
        tmpl.block.header.timestamp = ts;
        tmpl.block.header.nonce = 0;

        // Measure base block serialization overhead + reserved coinbase tx bytes
        size_t base_block_bytes = tmpl.block.serialize().size();
        Transaction coinbase_tx;
        size_t coinbase_overhead = 0;
        // Reserve space for PoA Ed25519 signature bytes if PoA proposer signs tx[0]
        constexpr size_t POA_SIG_SLACK_BYTES = 16;

        if (options.include_coinbase) {
            coinbase_tx.version = 1;
            coinbase_tx.sender = (options.consensus_kind == ConsensusKind::PoA) ? options.producer_id : "COINBASE";
            coinbase_tx.recipient = effective_recipient;
            coinbase_tx.amount = capped_subsidy;
            coinbase_tx.fee = 0;
            coinbase_tx.nonce = next_height;
            coinbase_tx.timestamp = ts;
            coinbase_tx.payload = BlockTemplate::make_coinbase_payload(next_height, options.extra_nonce);
            coinbase_tx.tx_id = crypto::CryptoUtils::sha256(coinbase_tx.serialize_for_id());
            coinbase_overhead = 4 + coinbase_tx.serialize().size() + POA_SIG_SLACK_BYTES;
        }

        size_t max_user_tx_slots = options.include_coinbase
            ? (options.max_transactions > 1 ? options.max_transactions - 1 : 0)
            : options.max_transactions;

        size_t used_bytes = base_block_bytes + coinbase_overhead;

        // Gather pending mempool entries grouped by sender and ordered by sequential nonce
        auto pending = mempool.get_pending_entries();
        std::map<std::string, std::map<Nonce, MempoolEntry>> by_sender;
        for (const auto& e : pending) {
            by_sender[e.tx.sender][e.tx.nonce] = e;
        }

        // Ephemeral working account state (never mutates authoritative ledger)
        std::unordered_map<std::string, Balance> working_balance;
        std::unordered_map<std::string, Nonce> working_nonce;

        auto get_w_balance = [&](const std::string& addr) -> Balance {
            auto it = working_balance.find(addr);
            if (it != working_balance.end()) return it->second;
            Balance b = ledger.get_balance(addr);
            working_balance[addr] = b;
            return b;
        };

        auto get_w_nonce = [&](const std::string& addr) -> Nonce {
            auto it = working_nonce.find(addr);
            if (it != working_nonce.end()) return it->second;
            Nonce n = ledger.get_nonce(addr);
            working_nonce[addr] = n;
            return n;
        };

        std::vector<Transaction> selected_user_txs;
        std::unordered_set<std::string> selected_tx_ids;
        std::set<std::pair<std::string, Nonce>> selected_sender_nonces;
        Balance total_fees = 0;

        // Deterministic dependency-aware greedy selection loop
        while (selected_user_txs.size() < max_user_tx_slots && used_bytes < options.max_block_size_bytes) {
            const MempoolEntry* best_entry = nullptr;
            uint64_t best_effective_rate = 0;
            Balance best_abs_fee = 0;
            uint64_t best_seq = UINT64_MAX;
            std::string best_id_hex;

            for (const auto& [sender, nonce_map] : by_sender) {
                Nonce expected_nonce = get_w_nonce(sender) + 1;
                auto it = nonce_map.find(expected_nonce);
                if (it == nonce_map.end()) {
                    continue; // Missing predecessor nonce or all pending txs already picked
                }

                const MempoolEntry& cand = it->second;
                std::string cand_id_hex = to_hex(cand.tx.tx_id);

                if (selected_tx_ids.find(cand_id_hex) != selected_tx_ids.end()) continue;
                if (selected_sender_nonces.find({sender, cand.tx.nonce}) != selected_sender_nonces.end()) continue;

                // Block size budget check (4B length prefix + serialized tx)
                size_t entry_wire_cost = 4 + cand.serialized_size;
                if (used_bytes + entry_wire_cost > options.max_block_size_bytes) {
                    continue;
                }

                // Enforce solvency & minimum fee
                Balance cur_bal = get_w_balance(sender);
                Balance total_req = cand.tx.amount + cand.tx.fee;
                if (total_req < cand.tx.amount || cur_bal < total_req) {
                    continue;
                }

                if (cand.tx.fee < economics::calculate_minimum_fee(cand.serialized_size)) {
                    continue;
                }

                // Defense-in-depth signature & hash validation
                auto preimage = cand.tx.serialize_for_id();
                if (crypto::CryptoUtils::sha256(preimage) != cand.tx.tx_id) {
                    continue;
                }
                if (!crypto.verify(preimage, cand.tx.signature, cand.tx.sender_pubkey)) {
                    continue;
                }

                // Compute package (CPFP) ancestor fee rate across contiguous fit-in-block prefix
                uint64_t pkg_fees = cand.tx.fee;
                uint64_t pkg_bytes = static_cast<uint64_t>(cand.serialized_size);
                uint64_t effective_rate = cand.fee_rate_per_kb;
                Balance sim_bal = cur_bal - total_req;
                size_t sim_used = used_bytes + entry_wire_cost;
                Nonce next_n = expected_nonce + 1;
                size_t sim_slots = selected_user_txs.size() + 1;

                while (sim_slots < max_user_tx_slots) {
                    auto next_it = nonce_map.find(next_n);
                    if (next_it == nonce_map.end()) break;
                    const auto& child = next_it->second;
                    Balance child_req = child.tx.amount + child.tx.fee;
                    size_t child_wire = 4 + child.serialized_size;
                    if (child_req < child.tx.amount || sim_bal < child_req) break;
                    if (sim_used + child_wire > options.max_block_size_bytes) break;

                    sim_bal -= child_req;
                    sim_used += child_wire;
                    pkg_fees += child.tx.fee;
                    pkg_bytes += static_cast<uint64_t>(child.serialized_size);
                    uint64_t avg_rate = (pkg_fees * 1000ULL) / (pkg_bytes > 0 ? pkg_bytes : 1ULL);
                    if (avg_rate > effective_rate) {
                        effective_rate = avg_rate;
                    }
                    ++next_n;
                    ++sim_slots;
                }

                bool is_better = false;
                if (best_entry == nullptr) {
                    is_better = true;
                } else if (effective_rate != best_effective_rate) {
                    is_better = effective_rate > best_effective_rate;
                } else if (cand.tx.fee != best_abs_fee) {
                    is_better = cand.tx.fee > best_abs_fee;
                } else if (cand.insertion_seq != best_seq) {
                    is_better = cand.insertion_seq < best_seq;
                } else {
                    is_better = cand_id_hex < best_id_hex;
                }

                if (is_better) {
                    best_entry = &cand;
                    best_effective_rate = effective_rate;
                    best_abs_fee = cand.tx.fee;
                    best_seq = cand.insertion_seq;
                    best_id_hex = cand_id_hex;
                }
            }

            if (best_entry == nullptr) {
                break; // No more eligible transactions fit
            }

            const Transaction& chosen = best_entry->tx;
            selected_user_txs.push_back(chosen);
            selected_tx_ids.insert(best_id_hex);
            selected_sender_nonces.insert({chosen.sender, chosen.nonce});

            used_bytes += 4 + best_entry->serialized_size;
            total_fees += chosen.fee;

            // Update working state (unlocks dependent recipient spends & next nonce for sender!)
            working_balance[chosen.sender] = get_w_balance(chosen.sender) - (chosen.amount + chosen.fee);
            working_nonce[chosen.sender] = chosen.nonce;
            working_balance[chosen.recipient] = get_w_balance(chosen.recipient) + chosen.amount;
        }

        tmpl.total_fees = total_fees;
        if (options.include_coinbase) {
            if (options.use_fee_split) {
                auto split = economics::split_fees(total_fees);
                tmpl.proposer_fee_share = split.proposer_share;
                tmpl.treasury_fee_share = split.treasury_share;
            } else {
                tmpl.proposer_fee_share = total_fees;
                tmpl.treasury_fee_share = 0;
            }
            coinbase_tx.amount = tmpl.block_subsidy + tmpl.proposer_fee_share;
            coinbase_tx.tx_id = crypto::CryptoUtils::sha256(coinbase_tx.serialize_for_id());
            tmpl.block.transactions.push_back(std::move(coinbase_tx));
        }

        for (auto& utx : selected_user_txs) {
            tmpl.block.transactions.push_back(std::move(utx));
        }

        tmpl.recompute_commitments();

        if (!tmpl.verify_internal_consistency(options.max_block_size_bytes)) {
            return {false, "Assembled block template failed internal consistency check", {}};
        }

        return {true, "", std::move(tmpl)};
    }
};

} // namespace blockbum::core
