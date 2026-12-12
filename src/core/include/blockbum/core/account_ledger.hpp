#pragma once

#include "blockbum/core/types.hpp"
#include "blockbum/core/block.hpp"
#include "blockbum/core/transaction.hpp"
#include "blockbum/core/merkle_tree.hpp"
#include "blockbum/core/serializer.hpp"
#include "blockbum/core/economic_model.hpp"
#include "blockbum/crypto/icrypto.hpp"
#include "blockbum/crypto/crypto_utils.hpp"
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <mutex>
#include <optional>
#include <algorithm>
#include <stdexcept>

namespace blockbum::ledger {

// Token Economics & Issuance Parameters for BUM:
// 1 BUM = 1,000,000 Atomic Units (MicroBUM / 6 decimal precision)
inline constexpr uint64_t BUM_DECIMALS = 1'000'000;
// Maximum Supply Cap: 21,000,000 BUM (21 Million BUM, mathematically consistent with 50 BUM initial reward and 210,000-block halving schedule)
inline constexpr uint64_t MAX_BUM_SUPPLY = 21'000'000ULL * BUM_DECIMALS;
// Block subsidy reward paid to the node proposer
inline constexpr uint64_t INITIAL_BLOCK_REWARD = 50ULL * BUM_DECIMALS;
// Halving interval in blocks
inline constexpr uint64_t HALVING_INTERVAL = 210'000;
// Minimum network priority fee (0.001 BUM) to protect against DoS/spam
inline constexpr uint64_t MIN_TRANSACTION_FEE = 1'000;

struct AccountState {
    core::Balance balance{0};
    core::Nonce nonce{0};
};

struct StateSnapshot {
    core::BlockHeight height{0};
    core::Hash256 block_hash{};
    core::Hash256 state_root{};
    uint64_t total_supply{0};
    std::vector<std::pair<std::string, AccountState>> accounts;

    [[nodiscard]] std::vector<uint8_t> serialize() const {
        core::BinarySerializer s;
        s.write_u64(height);
        s.write_hash(block_hash);
        s.write_hash(state_root);
        s.write_u64(total_supply);
        s.write_u32(static_cast<uint32_t>(accounts.size()));
        for (const auto& [addr, state] : accounts) {
            s.write_string(addr);
            s.write_u64(state.balance);
            s.write_u64(state.nonce);
        }
        return s.take_data();
    }

    [[nodiscard]] static StateSnapshot deserialize(core::BinaryDeserializer& d) {
        StateSnapshot snap;
        snap.height = d.read_u64();
        snap.block_hash = d.read_hash();
        snap.state_root = d.read_hash();
        snap.total_supply = d.read_u64();
        uint32_t count = d.read_u32();
        constexpr uint32_t MAX_DESER_SNAPSHOT_ACCOUNTS = 1'000'000U;
        if (count > MAX_DESER_SNAPSHOT_ACCOUNTS || static_cast<size_t>(count) > d.remaining() / 20U) {
            throw std::runtime_error("StateSnapshot account count exceeds safe payload bounds");
        }
        snap.accounts.reserve(count);
        for (uint32_t i = 0; i < count; ++i) {
            std::string addr = d.read_string();
            core::Balance bal = d.read_u64();
            core::Nonce nonce = d.read_u64();
            snap.accounts.emplace_back(std::move(addr), AccountState{bal, nonce});
        }
        return snap;
    }
};

struct TransferRecord {
    std::string tx_id;
    std::string sender;
    std::string recipient;
    core::Balance amount{0};
    core::Balance fee{0};
    core::Nonce nonce{0};
    uint64_t timestamp{0};
};

// Account-based ledger state machine managing balances, nonces, and execution
class AccountLedger {
public:
    AccountLedger() = default;

    AccountLedger(const AccountLedger& other) {
        std::lock_guard<std::mutex> lock(other.mutex_);
        accounts_ = other.accounts_;
        history_ = other.history_;
        rewarded_heights_ = other.rewarded_heights_;
        total_supply_ = other.total_supply_;
    }

    AccountLedger& operator=(const AccountLedger& other) {
        replace_from(other);
        return *this;
    }

    // Calculate dynamic block reward with halving schedule
    [[nodiscard]] static uint64_t calculate_block_reward(core::BlockHeight height) {
        uint64_t halvings = height / HALVING_INTERVAL;
        if (halvings >= 64) return 0;
        return INITIAL_BLOCK_REWARD >> halvings;
    }

    // Set initial balance (e.g. Genesis block community fund)
    void seed_balance(const std::string& address, core::Balance amount) {
        std::lock_guard<std::mutex> lock(mutex_);
        accounts_[address].balance += amount;
        total_supply_ += amount;
    }

    [[nodiscard]] core::Balance get_balance(const std::string& address) const {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = accounts_.find(address);
        if (it != accounts_.end()) return it->second.balance;
        return 0;
    }

    [[nodiscard]] core::Nonce get_nonce(const std::string& address) const {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = accounts_.find(address);
        if (it != accounts_.end()) return it->second.nonce;
        return 0;
    }

    [[nodiscard]] uint64_t total_supply() const noexcept {
        return total_supply_;
    }

    // Validate if transaction can be safely applied without modifying state
    [[nodiscard]] bool can_apply_transaction(const core::Transaction& tx, const crypto::ICryptoEngine& crypto) const {
        std::lock_guard<std::mutex> lock(mutex_);

        // 0. Address authenticity: ensure sender address matches derived public key
        std::string expected_sender = "bb1" + core::to_hex(tx.sender_pubkey).substr(0, 40);
        if (tx.sender != expected_sender) {
            return false; // Mismatched or forged sender address
        }

        // 1. Transaction fee check
        if (tx.fee < MIN_TRANSACTION_FEE) {
            return false;
        }

        // 2. Sender account check
        auto it = accounts_.find(tx.sender);
        if (it == accounts_.end()) {
            return false; // Sender does not exist or has zero balance
        }

        const auto& sender_acc = it->second;

        // 3. Prevent Double Spending: Strictly enforce sequential nonce ordering
        if (tx.nonce != sender_acc.nonce + 1) {
            return false; // Stale nonce, out-of-order, or replayed transaction
        }

        // 4. Balance solvency check: amount + fee <= current balance
        uint64_t total_required = tx.amount + tx.fee;
        if (total_required < tx.amount) {
            return false; // Arithmetic overflow guard
        }
        if (sender_acc.balance < total_required) {
            return false; // Insufficient funds
        }

        // 5. Cryptographic signature check
        auto data_to_verify = tx.serialize_for_id();
        if (!crypto.verify(data_to_verify, tx.signature, tx.sender_pubkey)) {
            return false; // Invalid or forged signature
        }

        return true;
    }

    // Atomically apply transaction and update sender/recipient state
    bool apply_transaction(const core::Transaction& tx, const crypto::ICryptoEngine& crypto) {
        std::lock_guard<std::mutex> lock(mutex_);

        std::string expected_sender = "bb1" + core::to_hex(tx.sender_pubkey).substr(0, 40);
        if (tx.sender != expected_sender) return false;

        if (tx.fee < MIN_TRANSACTION_FEE) return false;

        auto it = accounts_.find(tx.sender);
        if (it == accounts_.end()) return false;

        auto& sender_acc = it->second;
        if (tx.nonce != sender_acc.nonce + 1) return false;

        uint64_t total_required = tx.amount + tx.fee;
        if (total_required < tx.amount || sender_acc.balance < total_required) {
            return false;
        }

        auto data_to_verify = tx.serialize_for_id();
        if (!crypto.verify(data_to_verify, tx.signature, tx.sender_pubkey)) {
            return false;
        }

        // Debit sender
        sender_acc.balance -= total_required;
        sender_acc.nonce++;

        // Credit recipient with explicit overflow guard
        auto& rec_balance = accounts_[tx.recipient].balance;
        if (rec_balance + tx.amount < rec_balance) {
            return false;
        }
        rec_balance += tx.amount;

        // Record transfer history
        history_[tx.sender].push_back({core::to_hex(tx.tx_id), tx.sender, tx.recipient, tx.amount, tx.fee, tx.nonce, tx.timestamp});
        history_[tx.recipient].push_back({core::to_hex(tx.tx_id), tx.sender, tx.recipient, tx.amount, tx.fee, tx.nonce, tx.timestamp});

        return true;
    }

    // Award block subsidy reward and transaction fees to the block producer
    void credit_block_reward(const std::string& miner_address, core::BlockHeight height, core::Balance fees_collected) {
        std::lock_guard<std::mutex> lock(mutex_);
        uint64_t reward = calculate_block_reward(height);
        if (total_supply_ + reward <= MAX_BUM_SUPPLY) {
            accounts_[miner_address].balance += (reward + fees_collected);
            total_supply_ += reward;
        } else {
            // Cap reached: only credit fees
            accounts_[miner_address].balance += fees_collected;
        }
        rewarded_heights_.insert(height);
    }

    /// Award block subsidy and distribute fees with deterministic 80/20 proposer/treasury split
    /// Prevents duplicate reward claims for the same block height
    bool credit_block_reward_with_split(const std::string& miner_address,
                                        core::BlockHeight height,
                                        core::Balance fees_collected) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (rewarded_heights_.find(height) != rewarded_heights_.end()) {
            return false; // Duplicate reward for this height rejected
        }

        uint64_t reward = calculate_block_reward(height);
        auto split = economics::split_fees(fees_collected);

        if (total_supply_ + reward <= MAX_BUM_SUPPLY) {
            accounts_[miner_address].balance += (reward + split.proposer_share);
            accounts_[economics::COMMUNITY_TREASURY_ADDRESS].balance += split.treasury_share;
            total_supply_ += reward;
        } else {
            // Cap reached: only credit fees
            accounts_[miner_address].balance += split.proposer_share;
            accounts_[economics::COMMUNITY_TREASURY_ADDRESS].balance += split.treasury_share;
        }

        rewarded_heights_.insert(height);
        return true;
    }

    [[nodiscard]] bool is_height_rewarded(core::BlockHeight height) const {
        std::lock_guard<std::mutex> lock(mutex_);
        return rewarded_heights_.find(height) != rewarded_heights_.end();
    }

    /// Revert a rewarded block height during chain reorganizations
    bool revert_block_reward(const std::string& miner_address,
                             core::BlockHeight height,
                             core::Balance fees_collected) {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = rewarded_heights_.find(height);
        if (it == rewarded_heights_.end()) return false;

        uint64_t reward = calculate_block_reward(height);
        auto split = economics::split_fees(fees_collected);

        // Deduct proposer share
        auto miner_it = accounts_.find(miner_address);
        if (miner_it != accounts_.end()) {
            core::Balance total_miner_credit = reward + split.proposer_share;
            if (miner_it->second.balance >= total_miner_credit) {
                miner_it->second.balance -= total_miner_credit;
            } else {
                miner_it->second.balance = 0;
            }
        }

        // Deduct treasury share
        auto treasury_it = accounts_.find(economics::COMMUNITY_TREASURY_ADDRESS);
        if (treasury_it != accounts_.end()) {
            if (treasury_it->second.balance >= split.treasury_share) {
                treasury_it->second.balance -= split.treasury_share;
            } else {
                treasury_it->second.balance = 0;
            }
        }

        if (total_supply_ >= reward) {
            total_supply_ -= reward;
        }

        rewarded_heights_.erase(it);
        return true;
    }

    [[nodiscard]] std::vector<TransferRecord> get_account_history(const std::string& address) const {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = history_.find(address);
        if (it != history_.end()) return it->second;
        return {};
    }

    [[nodiscard]] size_t account_count() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return accounts_.size();
    }

    // Deterministic state root calculation over sorted account trie/leaves
    [[nodiscard]] static core::Hash256 compute_state_root(const std::vector<std::pair<std::string, AccountState>>& accounts) {
        if (accounts.empty()) {
            return core::Hash256{};
        }
        auto sorted = accounts;
        std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) {
            return a.first < b.first;
        });

        std::vector<core::Hash256> leaves;
        leaves.reserve(sorted.size());
        for (const auto& [addr, state] : sorted) {
            core::BinarySerializer ls;
            ls.write_string(addr);
            ls.write_u64(state.balance);
            ls.write_u64(state.nonce);
            leaves.push_back(crypto::CryptoUtils::sha256(ls.data()));
        }
        return core::MerkleTree::compute_root(leaves);
    }

    [[nodiscard]] core::Hash256 calculate_state_root() const {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<std::pair<std::string, AccountState>> account_list;
        account_list.reserve(accounts_.size());
        for (const auto& [addr, state] : accounts_) {
            account_list.emplace_back(addr, state);
        }
        return compute_state_root(account_list);
    }

    [[nodiscard]] StateSnapshot export_snapshot(core::BlockHeight height, const core::Hash256& block_hash) const {
        std::lock_guard<std::mutex> lock(mutex_);
        StateSnapshot snap;
        snap.height = height;
        snap.block_hash = block_hash;
        snap.total_supply = total_supply_;
        snap.accounts.reserve(accounts_.size());
        for (const auto& [addr, state] : accounts_) {
            snap.accounts.emplace_back(addr, state);
        }
        std::sort(snap.accounts.begin(), snap.accounts.end(), [](const auto& a, const auto& b) {
            return a.first < b.first;
        });
        snap.state_root = compute_state_root(snap.accounts);
        return snap;
    }

    [[nodiscard]] bool import_snapshot(const StateSnapshot& snap) {
        std::lock_guard<std::mutex> lock(mutex_);
        // 1. Verify authenticated state root against independent computation
        auto computed_root = compute_state_root(snap.accounts);
        if (computed_root != snap.state_root) {
            return false;
        }

        // 2. Verify state consistency invariants
        uint64_t calculated_supply = 0;
        for (const auto& [addr, state] : snap.accounts) {
            calculated_supply += state.balance;
        }
        if (calculated_supply != snap.total_supply || calculated_supply > MAX_BUM_SUPPLY) {
            return false;
        }

        // 3. Atomically overwrite state
        accounts_.clear();
        for (const auto& [addr, state] : snap.accounts) {
            accounts_[addr] = state;
        }
        total_supply_ = snap.total_supply;
        history_.clear();
        return true;
    }

    [[nodiscard]] bool verify_state_invariants() const {
        std::lock_guard<std::mutex> lock(mutex_);
        uint64_t sum_balances = 0;
        for (const auto& [addr, state] : accounts_) {
            if (sum_balances + state.balance < sum_balances) {
                return false; // Overflow violation
            }
            sum_balances += state.balance;
        }
        if (sum_balances != total_supply_) {
            return false; // Balance conservation violation
        }
        if (total_supply_ > MAX_BUM_SUPPLY) {
            return false; // Supply cap violation
        }
        return true;
    }

    /// Thread-safe snapshot copy of complete ledger state for atomic sandboxed validation
    [[nodiscard]] AccountLedger clone() const {
        std::lock_guard<std::mutex> lock(mutex_);
        AccountLedger copy;
        copy.accounts_ = accounts_;
        copy.history_ = history_;
        copy.rewarded_heights_ = rewarded_heights_;
        copy.total_supply_ = total_supply_;
        return copy;
    }

    /// Atomically replace current ledger state from a validated working copy
    void replace_from(const AccountLedger& other) {
        if (this == &other) return;
        std::scoped_lock lock(mutex_, other.mutex_);
        accounts_ = other.accounts_;
        history_ = other.history_;
        rewarded_heights_ = other.rewarded_heights_;
        total_supply_ = other.total_supply_;
    }

    /// Reset ledger to empty genesis state
    void clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        accounts_.clear();
        history_.clear();
        rewarded_heights_.clear();
        total_supply_ = 0;
    }

    /// Identify whether tx at index 0 is a Coinbase or scheduled PoA proposer reward tx
    [[nodiscard]] static bool is_coinbase_or_proposer_tx(const core::Transaction& tx,
                                                         core::BlockHeight height,
                                                         const std::string& expected_proposer = "") {
        if (tx.sender == "COINBASE" && tx.fee == 0 && tx.nonce == height) {
            return true;
        }
        if (!expected_proposer.empty() && tx.sender == expected_proposer && tx.fee == 0 && tx.nonce == height) {
            return true;
        }
        return false;
    }

    /// Validate and atomically apply an entire non-genesis block's transactions and coinbase payout.
    /// Does not modify *this unless all checks and state transitions succeed.
    bool apply_block(const core::Block& block,
                     const crypto::ICryptoEngine& crypto,
                     const std::string& expected_proposer = "",
                     bool use_fee_split = true) {
        if (block.header.height == 0) {
            return true;
        }

        AccountLedger sandbox = clone();
        size_t user_start_idx = 0;
        std::optional<core::Transaction> coinbase_tx;

        if (!block.transactions.empty() &&
            is_coinbase_or_proposer_tx(block.transactions[0], block.header.height, expected_proposer)) {
            coinbase_tx = block.transactions[0];
            user_start_idx = 1;
        }

        // Reject duplicate tx_ids or conflicting (sender, nonce) within the block
        std::unordered_set<std::string> block_tx_ids;
        core::Balance total_fees = 0;

        for (size_t i = user_start_idx; i < block.transactions.size(); ++i) {
            const auto& tx = block.transactions[i];
            if (tx.sender == "COINBASE" || tx.sender == "SYSTEM") {
                return false; // Unauthorized coinbase outside index 0
            }

            std::string id_hex = core::to_hex(tx.tx_id);
            if (!block_tx_ids.insert(id_hex).second) {
                return false; // Duplicate tx in same block
            }

            // Verify tx_id integrity
            auto computed_id = crypto::CryptoUtils::sha256(tx.serialize_for_id());
            if (computed_id != tx.tx_id) {
                return false;
            }

            // Enforce size-based minimum fee floor
            size_t tx_bytes = tx.serialize().size();
            if (tx.fee < economics::calculate_minimum_fee(tx_bytes)) {
                return false;
            }

            core::Balance next_fees = total_fees + tx.fee;
            if (next_fees < total_fees) {
                return false;
            }
            total_fees = next_fees;

            if (!sandbox.apply_transaction(tx, crypto)) {
                return false;
            }
        }

        if (coinbase_tx.has_value()) {
            if (coinbase_tx->recipient.empty()) {
                return false;
            }
            uint64_t subsidy = calculate_block_reward(block.header.height);
            uint64_t capped_subsidy = (sandbox.total_supply() + subsidy <= MAX_BUM_SUPPLY) ? subsidy : 0ULL;

            auto split = use_fee_split ? economics::split_fees(total_fees)
                                       : economics::FeeSplit{total_fees, 0};
            uint64_t max_coinbase_payout = capped_subsidy + split.proposer_share;
            if (coinbase_tx->amount > max_coinbase_payout) {
                return false; // Unauthorized subsidy inflation
            }
            if (coinbase_tx->amount != max_coinbase_payout) {
                return false; // Strict coinbase deterministic equality enforcement
            }

            if (use_fee_split) {
                if (!sandbox.credit_block_reward_with_split(coinbase_tx->recipient, block.header.height, total_fees)) {
                    return false;
                }
            } else {
                if (sandbox.is_height_rewarded(block.header.height)) {
                    return false;
                }
                sandbox.credit_block_reward(coinbase_tx->recipient, block.header.height, total_fees);
            }
        } else if (total_fees > 0) {
            return false; // Block collected fees without a valid coinbase recipient
        }

        if (!sandbox.verify_state_invariants()) {
            return false;
        }

        replace_from(sandbox);
        return true;
    }

private:
    mutable std::mutex mutex_;
    std::unordered_map<std::string, AccountState> accounts_;
    std::unordered_map<std::string, std::vector<TransferRecord>> history_;
    std::unordered_set<core::BlockHeight> rewarded_heights_;
    uint64_t total_supply_{0};
};

} // namespace blockbum::ledger
