#pragma once

#include "blockbum/core/types.hpp"
#include "blockbum/core/block.hpp"
#include "blockbum/core/transaction.hpp"
#include "blockbum/core/account_ledger.hpp"
#include "blockbum/core/economic_model.hpp"
#include "blockbum/crypto/icrypto.hpp"
#include "blockbum/crypto/crypto_utils.hpp"
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace blockbum::core {

enum class MempoolRejectReason : uint8_t {
    Accepted = 0,
    InvalidStructure = 1,
    InvalidSignature = 2,
    FeeTooLow = 3,
    DuplicateTransaction = 4,
    NonceTooLow = 5,
    NonceGapTooLarge = 6,
    ConflictingNonce = 7,
    InsufficientBalance = 8,
    MempoolFull = 9,
    Expired = 10
};

inline const char* mempool_reject_reason_to_string(MempoolRejectReason reason) noexcept {
    switch (reason) {
        case MempoolRejectReason::Accepted: return "Accepted";
        case MempoolRejectReason::InvalidStructure: return "InvalidStructure";
        case MempoolRejectReason::InvalidSignature: return "InvalidSignature";
        case MempoolRejectReason::FeeTooLow: return "FeeTooLow";
        case MempoolRejectReason::DuplicateTransaction: return "DuplicateTransaction";
        case MempoolRejectReason::NonceTooLow: return "NonceTooLow";
        case MempoolRejectReason::NonceGapTooLarge: return "NonceGapTooLarge";
        case MempoolRejectReason::ConflictingNonce: return "ConflictingNonce";
        case MempoolRejectReason::InsufficientBalance: return "InsufficientBalance";
        case MempoolRejectReason::MempoolFull: return "MempoolFull";
        case MempoolRejectReason::Expired: return "Expired";
    }
    return "Unknown";
}

struct MempoolConfig {
    size_t max_transactions{5'000};
    size_t max_bytes{16ULL * 1024ULL * 1024ULL};       // 16 MB total mempool budget
    size_t max_tx_size_bytes{256ULL * 1024ULL};        // 256 KB max single tx
    uint64_t ttl_seconds{3'600};                       // 1 hour mempool residence TTL
    uint64_t max_tx_age_seconds{0};                    // Optional timestamp age limit at admission (0 = disabled)
    uint64_t min_byte_fee_rate{economics::DEFAULT_BYTE_FEE_RATE};
    size_t max_pending_per_sender{64};
    size_t max_nonce_gap{64};
    bool allow_rbf{false};                             // Replace-By-Fee opt-in
};

struct MempoolEntry {
    Transaction tx;
    size_t serialized_size{0};
    uint64_t fee_rate_per_kb{0};
    uint64_t added_timestamp{0};
    uint64_t insertion_seq{0};
};

struct MempoolSubmitResult {
    bool accepted{false};
    MempoolRejectReason reason{MempoolRejectReason::InvalidStructure};
    std::string detail;
    std::string tx_id_hex;
};

/// Thread-safe Mempool managing unconfirmed transactions with full validation,
/// account nonce ordering, balance tracking, conflict detection, TTL expiration,
/// and fee-rate eviction.
class Mempool {
public:
    explicit Mempool(MempoolConfig config = {})
        : config_(config) {}

    [[nodiscard]] static bool is_valid_bb1_address(const std::string& address) {
        if (address.rfind("bb1", 0) != 0) return false;
        if (address.length() < 10 || address.length() > 64) return false;
        for (size_t i = 3; i < address.length(); ++i) {
            char c = address[i];
            bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z');
            if (!ok) return false;
        }
        return true;
    }

    [[nodiscard]] static uint64_t compute_fee_rate_per_kb(Balance fee, size_t serialized_bytes) noexcept {
        if (serialized_bytes == 0) return fee * 1000ULL;
        return (fee * 1000ULL) / static_cast<uint64_t>(serialized_bytes);
    }

    MempoolSubmitResult submit_transaction(
        const Transaction& tx,
        const ledger::AccountLedger& ledger,
        const crypto::ICryptoEngine& crypto,
        uint64_t current_timestamp = 0) {

        if (current_timestamp == 0) {
            current_timestamp = current_epoch_seconds();
        }

        // 1. Structural & cryptographic ID checks
        if (tx.version != 1 || tx.sender.empty() || tx.recipient.empty()) {
            return {false, MempoolRejectReason::InvalidStructure, "Invalid version, sender, or recipient", ""};
        }
        if (tx.sender == "SYSTEM" || tx.sender == "COINBASE") {
            return {false, MempoolRejectReason::InvalidStructure, "System/coinbase senders cannot enter mempool", ""};
        }
        if (!is_valid_bb1_address(tx.sender) || !is_valid_bb1_address(tx.recipient)) {
            return {false, MempoolRejectReason::InvalidStructure, "Sender or recipient address is not valid bb1 format", ""};
        }
        if (tx.sender != "bb1" + to_hex(tx.sender_pubkey).substr(0, 40)) {
            return {false, MempoolRejectReason::InvalidSignature, "Sender address does not match sender_pubkey", ""};
        }

        Balance total_required = tx.amount + tx.fee;
        if (total_required < tx.amount) {
            return {false, MempoolRejectReason::InvalidStructure, "Arithmetic overflow in amount + fee", ""};
        }

        auto preimage = tx.serialize_for_id();
        Hash256 expected_id = crypto::CryptoUtils::sha256(preimage);
        if (tx.tx_id != expected_id) {
            return {false, MempoolRejectReason::InvalidStructure, "Transaction tx_id does not match canonical hash", ""};
        }
        std::string tx_id_hex = to_hex(tx.tx_id);

        size_t tx_size = tx.serialize().size();
        if (tx_size > config_.max_tx_size_bytes) {
            return {false, MempoolRejectReason::InvalidStructure, "Transaction exceeds maximum relay size", tx_id_hex};
        }

        // 2. Fee policy check
        Balance required_min_fee = economics::calculate_minimum_fee(tx_size, config_.min_byte_fee_rate);
        if (tx.fee < required_min_fee) {
            return {false, MempoolRejectReason::FeeTooLow, "Transaction fee below size-based minimum relay fee", tx_id_hex};
        }

        // 3. Signature verification
        if (!crypto.verify(preimage, tx.signature, tx.sender_pubkey)) {
            return {false, MempoolRejectReason::InvalidSignature, "Invalid Ed25519 signature", tx_id_hex};
        }

        // 4. Ledger state checks
        Nonce confirmed_nonce = ledger.get_nonce(tx.sender);
        Balance confirmed_balance = ledger.get_balance(tx.sender);

        std::lock_guard<std::mutex> lock(mutex_);

        // Reject duplicate tx_id
        if (entries_.find(tx_id_hex) != entries_.end()) {
            return {false, MempoolRejectReason::DuplicateTransaction, "Transaction already in mempool", tx_id_hex};
        }

        // Check optional timestamp age limit if configured
        if (tx.timestamp != 0 && config_.max_tx_age_seconds > 0 &&
            tx.timestamp + config_.max_tx_age_seconds < current_timestamp) {
            return {false, MempoolRejectReason::Expired, "Transaction timestamp is already expired", tx_id_hex};
        }

        if (tx.nonce <= confirmed_nonce) {
            return {false, MempoolRejectReason::NonceTooLow, "Transaction nonce is already confirmed or stale", tx_id_hex};
        }

        if (tx.nonce > confirmed_nonce + static_cast<Nonce>(config_.max_nonce_gap)) {
            return {false, MempoolRejectReason::NonceGapTooLarge, "Transaction nonce exceeds maximum nonce gap", tx_id_hex};
        }

        // Per-sender conflict & cumulative spend check
        auto& sender_nonces = by_sender_[tx.sender];
        std::optional<std::string> rbf_replace_id;

        auto conflict_it = sender_nonces.find(tx.nonce);
        if (conflict_it != sender_nonces.end()) {
            const auto& existing_entry = entries_.at(conflict_it->second);
            if (!config_.allow_rbf) {
                return {false, MempoolRejectReason::ConflictingNonce, "Conflicting transaction for same sender and nonce", tx_id_hex};
            }
            uint64_t new_rate = compute_fee_rate_per_kb(tx.fee, tx_size);
            Balance rbf_min_fee = existing_entry.tx.fee + (std::max<Balance>)(1ULL, existing_entry.tx.fee / 10ULL);
            if (tx.fee < rbf_min_fee || new_rate <= existing_entry.fee_rate_per_kb) {
                return {false, MempoolRejectReason::ConflictingNonce, "RBF replacement requires higher fee rate and >= 10% higher fee", tx_id_hex};
            }
            rbf_replace_id = conflict_it->second;
        } else if (sender_nonces.size() >= config_.max_pending_per_sender) {
            return {false, MempoolRejectReason::MempoolFull, "Per-sender pending transaction limit reached", tx_id_hex};
        }

        // Calculate total cumulative spend committed by this sender across pending mempool txs
        Balance cumulative_pending_spend = total_required;
        for (const auto& [n, id] : sender_nonces) {
            if (rbf_replace_id.has_value() && id == *rbf_replace_id) {
                continue;
            }
            const auto& e = entries_.at(id);
            Balance next_sum = cumulative_pending_spend + e.tx.amount + e.tx.fee;
            if (next_sum < cumulative_pending_spend) {
                return {false, MempoolRejectReason::InsufficientBalance, "Overflow summing pending spends", tx_id_hex};
            }
            cumulative_pending_spend = next_sum;
        }

        if (cumulative_pending_spend > confirmed_balance) {
            return {false, MempoolRejectReason::InsufficientBalance, "Insufficient confirmed balance for pending nonce chain", tx_id_hex};
        }

        uint64_t new_fee_rate = compute_fee_rate_per_kb(tx.fee, tx_size);

        // Remove replaced entry if RBF
        if (rbf_replace_id.has_value()) {
            remove_entry_locked(*rbf_replace_id);
        }

        // 5. Capacity & fee-based eviction check
        while (entries_.size() >= config_.max_transactions ||
               (total_bytes_ + tx_size > config_.max_bytes && !entries_.empty())) {
            auto victim_id = find_lowest_priority_evictable_locked(tx.sender);
            if (!victim_id.has_value()) {
                return {false, MempoolRejectReason::MempoolFull, "Mempool full with no evictable transactions", tx_id_hex};
            }
            const auto& victim = entries_.at(*victim_id);
            if (new_fee_rate <= victim.fee_rate_per_kb) {
                return {false, MempoolRejectReason::MempoolFull, "Fee rate insufficient to evict existing mempool entry", tx_id_hex};
            }
            remove_entry_locked(*victim_id);
        }

        if (total_bytes_ + tx_size > config_.max_bytes) {
            return {false, MempoolRejectReason::MempoolFull, "Transaction size exceeds mempool byte budget", tx_id_hex};
        }

        MempoolEntry entry;
        entry.tx = tx;
        entry.serialized_size = tx_size;
        entry.fee_rate_per_kb = new_fee_rate;
        entry.added_timestamp = current_timestamp;
        entry.insertion_seq = next_seq_++;

        by_sender_[tx.sender][tx.nonce] = tx_id_hex;
        entries_.emplace(tx_id_hex, std::move(entry));
        total_bytes_ += tx_size;

        return {true, MempoolRejectReason::Accepted, "Accepted into mempool", tx_id_hex};
    }

    [[nodiscard]] bool contains(const Hash256& tx_id) const {
        std::lock_guard<std::mutex> lock(mutex_);
        return entries_.find(to_hex(tx_id)) != entries_.end();
    }

    [[nodiscard]] std::optional<Transaction> get(const Hash256& tx_id) const {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = entries_.find(to_hex(tx_id));
        if (it != entries_.end()) return it->second.tx;
        return std::nullopt;
    }

    bool remove_transaction(const Hash256& tx_id) {
        std::lock_guard<std::mutex> lock(mutex_);
        return remove_entry_locked(to_hex(tx_id));
    }

    /// Remove transactions confirmed in an accepted block
    size_t remove_confirmed(const std::vector<Transaction>& confirmed_txs) {
        std::lock_guard<std::mutex> lock(mutex_);
        size_t removed = 0;
        for (const auto& tx : confirmed_txs) {
            if (remove_entry_locked(to_hex(tx.tx_id))) {
                removed++;
            }
            // Also evict any conflicting mempool tx for same (sender, nonce)
            auto sit = by_sender_.find(tx.sender);
            if (sit != by_sender_.end()) {
                auto nit = sit->second.find(tx.nonce);
                if (nit != sit->second.end()) {
                    if (remove_entry_locked(nit->second)) {
                        removed++;
                    }
                }
            }
        }
        return removed;
    }

    /// Sweep transactions that have become invalid due to ledger advances, reorgs, or balance drops
    size_t revalidate_against_ledger(const ledger::AccountLedger& ledger, const crypto::ICryptoEngine& crypto) {
        std::lock_guard<std::mutex> lock(mutex_);
        size_t purged = 0;

        std::vector<std::string> senders;
        senders.reserve(by_sender_.size());
        for (const auto& [s, _] : by_sender_) {
            senders.push_back(s);
        }

        for (const auto& sender : senders) {
            Nonce confirmed_nonce = ledger.get_nonce(sender);
            Balance confirmed_balance = ledger.get_balance(sender);
            Balance running_cost = 0;

            auto sit = by_sender_.find(sender);
            if (sit == by_sender_.end()) continue;

            std::vector<std::string> to_remove;
            for (const auto& [nonce, id] : sit->second) {
                const auto& entry = entries_.at(id);
                bool invalid = false;

                if (nonce <= confirmed_nonce) {
                    invalid = true;
                } else if (!crypto.verify(entry.tx.serialize_for_id(), entry.tx.signature, entry.tx.sender_pubkey)) {
                    invalid = true;
                } else {
                    Balance next_cost = running_cost + entry.tx.amount + entry.tx.fee;
                    if (next_cost < running_cost || next_cost > confirmed_balance) {
                        invalid = true;
                    } else {
                        running_cost = next_cost;
                    }
                }

                if (invalid) {
                    to_remove.push_back(id);
                }
            }

            for (const auto& id : to_remove) {
                if (remove_entry_locked(id)) {
                    purged++;
                }
            }
        }
        return purged;
    }

    /// Purge expired transactions older than TTL relative to current_timestamp
    size_t purge_expired(uint64_t current_timestamp) {
        if (config_.ttl_seconds == 0) return 0;
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<std::string> expired_ids;
        for (const auto& [id, entry] : entries_) {
            if (entry.added_timestamp + config_.ttl_seconds < current_timestamp) {
                expired_ids.push_back(id);
            }
        }
        size_t count = 0;
        for (const auto& id : expired_ids) {
            if (remove_entry_locked(id)) count++;
        }
        return count;
    }

    /// Re-insert user transactions from reverted fork blocks back into the mempool during reorg
    size_t resubmit_reorg_transactions(
        const std::vector<Block>& reverted_blocks,
        const ledger::AccountLedger& ledger,
        const crypto::ICryptoEngine& crypto,
        uint64_t current_timestamp = 0) {

        size_t readded = 0;
        for (const auto& blk : reverted_blocks) {
            for (size_t i = 0; i < blk.transactions.size(); ++i) {
                const auto& tx = blk.transactions[i];
                if (tx.sender == "COINBASE" || tx.sender == "SYSTEM") continue;
                if (i == 0 && ledger::AccountLedger::is_coinbase_or_proposer_tx(tx, blk.header.height, tx.sender)) {
                    // Only skip proposer anchor if zero fee or missing valid bb1 address
                    if (tx.fee == 0 || !is_valid_bb1_address(tx.sender)) continue;
                }
                auto res = submit_transaction(tx, ledger, crypto, current_timestamp);
                if (res.accepted) readded++;
            }
        }
        return readded;
    }

    /// Snapshot all pending entries ordered deterministically by (fee_rate DESC, insertion_seq ASC)
    [[nodiscard]] std::vector<MempoolEntry> get_pending_entries() const {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<MempoolEntry> result;
        result.reserve(entries_.size());
        for (const auto& [_, entry] : entries_) {
            result.push_back(entry);
        }
        std::sort(result.begin(), result.end(), [](const MempoolEntry& a, const MempoolEntry& b) {
            if (a.fee_rate_per_kb != b.fee_rate_per_kb) return a.fee_rate_per_kb > b.fee_rate_per_kb;
            if (a.tx.fee != b.tx.fee) return a.tx.fee > b.tx.fee;
            return a.insertion_seq < b.insertion_seq;
        });
        return result;
    }

    [[nodiscard]] size_t size() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return entries_.size();
    }

    [[nodiscard]] size_t total_bytes() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return total_bytes_;
    }

    [[nodiscard]] const MempoolConfig& config() const noexcept {
        return config_;
    }

    void clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        entries_.clear();
        by_sender_.clear();
        total_bytes_ = 0;
    }

private:
    static uint64_t current_epoch_seconds() {
        return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count());
    }

    bool remove_entry_locked(const std::string& tx_id_hex) {
        auto it = entries_.find(tx_id_hex);
        if (it == entries_.end()) return false;

        const auto& tx = it->second.tx;
        auto sit = by_sender_.find(tx.sender);
        if (sit != by_sender_.end()) {
            sit->second.erase(tx.nonce);
            if (sit->second.empty()) {
                by_sender_.erase(sit);
            }
        }
        total_bytes_ -= it->second.serialized_size;
        entries_.erase(it);
        return true;
    }

    /// Pick highest-nonce transaction of lowest fee-rate sender so nonce gaps aren't introduced
    [[nodiscard]] std::optional<std::string> find_lowest_priority_evictable_locked(const std::string& exclude_sender) const {
        std::optional<std::string> worst_id;
        uint64_t worst_rate = UINT64_MAX;
        uint64_t worst_seq = 0;

        for (const auto& [sender, nonce_map] : by_sender_) {
            if (nonce_map.empty()) continue;
            if (sender == exclude_sender && by_sender_.size() > 1) continue;

            // Highest nonce tail for this sender
            const auto& tail_id = nonce_map.rbegin()->second;
            const auto& entry = entries_.at(tail_id);
            if (!worst_id.has_value() ||
                entry.fee_rate_per_kb < worst_rate ||
                (entry.fee_rate_per_kb == worst_rate && entry.insertion_seq > worst_seq)) {
                worst_id = tail_id;
                worst_rate = entry.fee_rate_per_kb;
                worst_seq = entry.insertion_seq;
            }
        }
        return worst_id;
    }

    MempoolConfig config_;
    mutable std::mutex mutex_;
    std::unordered_map<std::string, MempoolEntry> entries_;
    std::unordered_map<std::string, std::map<Nonce, std::string>> by_sender_;
    size_t total_bytes_{0};
    uint64_t next_seq_{1};
};

} // namespace blockbum::core
