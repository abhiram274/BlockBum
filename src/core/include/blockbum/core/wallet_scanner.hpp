#pragma once

#include "blockbum/core/types.hpp"
#include "blockbum/core/block.hpp"
#include "blockbum/core/blockchain.hpp"
#include "blockbum/core/transaction.hpp"
#include "blockbum/core/serializer.hpp"
#include "blockbum/core/account_ledger.hpp"
#include "blockbum/crypto/hd_wallet.hpp"
#include "blockbum/crypto/wallet_vault.hpp"
#include "blockbum/storage/istorage.hpp"
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <unordered_set>
#include <vector>

namespace blockbum::core {

enum class WalletTxDirection : uint8_t {
    Incoming = 0,
    Outgoing = 1,
    BlockReward = 2
};

struct WalletTxRecord {
    std::string tx_id_hex;
    BlockHeight block_height{0};
    Hash256 block_hash{};
    WalletTxDirection direction{WalletTxDirection::Incoming};
    std::string wallet_address;
    std::string derivation_path;
    std::string counterparty;
    Balance amount{0};
    Balance fee{0};
    Nonce nonce{0};
    TimestampMs timestamp{0};
};

struct AccountRecoverySummary {
    std::string address;
    std::string derivation_path;
    uint32_t account{0};
    uint32_t change{0};
    uint32_t index{0};
    Balance balance{0};
    Nonce nonce{0};
    size_t incoming_count{0};
    size_t outgoing_count{0};
    size_t reward_count{0};
    bool is_used{false};
};

/// Persistent, reorg-aware rescan checkpoint state suitable for resume & recovery
struct RescanCheckpoint {
    BlockHeight start_anchor_height{0};
    BlockHeight last_scanned_height{0};
    Hash256 last_scanned_hash{};
    bool initialized{false};
    bool has_snapshot_anchor{false};
    std::optional<ledger::StateSnapshot> anchor_snapshot;
    std::map<BlockHeight, Hash256> scanned_hashes;
    std::vector<WalletTxRecord> history;
    std::map<std::string, AccountRecoverySummary> address_states;
    std::unordered_set<std::string> seen_tx_keys;

    [[nodiscard]] std::vector<uint8_t> serialize() const {
        BinarySerializer s;
        s.write_u32(1); // Version
        s.write_u64(start_anchor_height);
        s.write_u64(last_scanned_height);
        s.write_hash(last_scanned_hash);
        s.write_u8(initialized ? 1 : 0);
        s.write_u8(has_snapshot_anchor && anchor_snapshot.has_value() ? 1 : 0);
        if (has_snapshot_anchor && anchor_snapshot.has_value()) {
            s.write_bytes(anchor_snapshot->serialize());
        }

        s.write_u32(static_cast<uint32_t>(scanned_hashes.size()));
        for (const auto& [h, bh] : scanned_hashes) {
            s.write_u64(h);
            s.write_hash(bh);
        }

        s.write_u32(static_cast<uint32_t>(history.size()));
        for (const auto& rec : history) {
            s.write_string(rec.tx_id_hex);
            s.write_u64(rec.block_height);
            s.write_hash(rec.block_hash);
            s.write_u8(static_cast<uint8_t>(rec.direction));
            s.write_string(rec.wallet_address);
            s.write_string(rec.derivation_path);
            s.write_string(rec.counterparty);
            s.write_u64(rec.amount);
            s.write_u64(rec.fee);
            s.write_u64(rec.nonce);
            s.write_u64(rec.timestamp);
        }
        return s.take_data();
    }

    static RescanCheckpoint deserialize(BinaryDeserializer& d) {
        RescanCheckpoint cp;
        uint32_t ver = d.read_u32();
        if (ver != 1) {
            throw std::runtime_error("Unsupported RescanCheckpoint version");
        }
        cp.start_anchor_height = d.read_u64();
        cp.last_scanned_height = d.read_u64();
        cp.last_scanned_hash = d.read_hash();
        cp.initialized = (d.read_u8() != 0);
        cp.has_snapshot_anchor = (d.read_u8() != 0);
        if (cp.has_snapshot_anchor) {
            auto snap_bytes = d.read_bytes();
            BinaryDeserializer sd(snap_bytes);
            cp.anchor_snapshot = ledger::StateSnapshot::deserialize(sd);
        }

        uint32_t hash_cnt = d.read_u32();
        for (uint32_t i = 0; i < hash_cnt; ++i) {
            BlockHeight h = d.read_u64();
            Hash256 bh = d.read_hash();
            cp.scanned_hashes[h] = bh;
        }

        uint32_t hist_cnt = d.read_u32();
        cp.history.reserve(hist_cnt);
        for (uint32_t i = 0; i < hist_cnt; ++i) {
            WalletTxRecord rec;
            rec.tx_id_hex = d.read_string();
            rec.block_height = d.read_u64();
            rec.block_hash = d.read_hash();
            rec.direction = static_cast<WalletTxDirection>(d.read_u8());
            rec.wallet_address = d.read_string();
            rec.derivation_path = d.read_string();
            rec.counterparty = d.read_string();
            rec.amount = d.read_u64();
            rec.fee = d.read_u64();
            rec.nonce = d.read_u64();
            rec.timestamp = d.read_u64();

            std::string key = make_seen_key(rec.block_height, rec.tx_id_hex, rec.wallet_address, rec.direction);
            cp.seen_tx_keys.insert(std::move(key));
            cp.history.push_back(std::move(rec));
        }

        return cp;
    }

    [[nodiscard]] static std::string make_seen_key(
        BlockHeight h,
        const std::string& tx_id_hex,
        const std::string& wallet_addr,
        WalletTxDirection dir) {
        return std::to_string(h) + ":" + tx_id_hex + ":" + wallet_addr + ":" +
               std::to_string(static_cast<uint8_t>(dir));
    }
};

struct RescanOptions {
    BlockHeight start_height{0};
    std::optional<BlockHeight> end_height{std::nullopt};
    size_t max_blocks_this_batch{0}; // 0 = full scan to target end
    uint32_t gap_limit{20};
    uint32_t max_accounts_to_discover{5};
    bool discover_multiple_accounts{true};
    bool scan_internal_change_chain{true};
    std::optional<ledger::StateSnapshot> verified_checkpoint_snapshot{std::nullopt};
    const std::atomic<bool>* cancel_flag{nullptr};
    std::string checkpoint_storage_key{"wallet_rescan_checkpoint_v1"};
    std::vector<std::string> extra_watch_addresses{};
};

struct RescanResult {
    bool completed{false};
    bool interrupted{false};
    bool reorg_detected{false};
    bool snapshot_verified{false};
    BlockHeight resumed_from_height{0};
    BlockHeight last_scanned_height{0};
    size_t blocks_scanned{0};
    size_t discovered_used_addresses{0};
    size_t transactions_found{0};
    Balance total_wallet_balance{0};
    std::string error;
};

/// Account-based Blockchain Scanner for HD Wallet Restoration, Address Discovery,
/// Interrupted Scan Resumption, and Chain Reorganization Recovery.
class WalletBlockchainScanner {
public:
    explicit WalletBlockchainScanner(std::shared_ptr<storage::IStorageEngine> storage = nullptr)
        : storage_(std::move(storage)) {}

    bool load_checkpoint(const std::string& storage_key = "wallet_rescan_checkpoint_v1") {
        if (!storage_) return false;
        auto data = storage_->get(as_span(storage_key));
        if (!data.has_value()) return false;
        try {
            BinaryDeserializer d(*data);
            checkpoint_ = RescanCheckpoint::deserialize(d);
            return true;
        } catch (...) {
            return false;
        }
    }

    bool save_checkpoint(const std::string& storage_key = "wallet_rescan_checkpoint_v1") const {
        if (!storage_) return false;
        auto bytes = checkpoint_.serialize();
        return storage_->put(as_span(storage_key), bytes);
    }

    void reset_checkpoint() {
        checkpoint_ = RescanCheckpoint{};
    }

    /// Scan historical blocks to recover balances, sequential account nonces,
    /// discovered derived addresses, and full incoming/outgoing/reward history.
    [[nodiscard]] RescanResult rescan(
        const Blockchain& chain,
        crypto::HDWallet& wallet,
        const RescanOptions& options = {}) {

        RescanResult res;
        if (!wallet.is_unlocked()) {
            res.error = "Wallet is locked";
            return res;
        }

        // Verify optional authenticated checkpoint snapshot if starting from scratch
        if (!checkpoint_.initialized && options.verified_checkpoint_snapshot.has_value()) {
            const auto& snap = *options.verified_checkpoint_snapshot;
            if (ledger::AccountLedger::compute_state_root(snap.accounts) != snap.state_root) {
                res.error = "Checkpoint snapshot state root verification failed";
                return res;
            }
            auto blk_at_snap = chain.get_block_by_height(snap.height);
            if (!blk_at_snap.has_value() || blk_at_snap->block_hash != snap.block_hash) {
                res.error = "Checkpoint snapshot hash does not match validated chain";
                return res;
            }

            checkpoint_.anchor_snapshot = snap;
            checkpoint_.has_snapshot_anchor = true;
            checkpoint_.start_anchor_height = snap.height;
            checkpoint_.last_scanned_height = snap.height;
            checkpoint_.last_scanned_hash = snap.block_hash;
            checkpoint_.scanned_hashes[snap.height] = snap.block_hash;
            checkpoint_.initialized = true;
            res.snapshot_verified = true;
        }

        // Pre-derive initial lookahead window across configured accounts
        uint32_t discovered_max_account = 0;
        uint32_t initial_accounts = options.discover_multiple_accounts ? (std::max<uint32_t>)(1U, options.max_accounts_to_discover) : 1U;
        for (uint32_t acc = 0; acc < initial_accounts; ++acc) {
            ensure_wallet_lookahead(wallet, acc, options);
            discovered_max_account = acc;
        }

        // Expand lookahead beyond previously recorded high indices before reorg check / summary build
        expand_lookahead_from_usage(wallet, options, discovered_max_account);

        // Detect chain reorganization against previously scanned heights
        BlockHeight scan_from = options.start_height;
        if (checkpoint_.initialized) {
            auto reorg_point = detect_and_rewind_reorg(chain);
            if (reorg_point.has_value()) {
                res.reorg_detected = true;
                scan_from = checkpoint_.initialized ? ((*reorg_point) + 1) : options.start_height;
            } else if (checkpoint_.last_scanned_height >= options.start_height) {
                scan_from = checkpoint_.last_scanned_height + 1;
            }
        }

        // Reconstruct current address states from any surviving checkpoint anchor + history
        rebuild_address_summaries(wallet, options);

        BlockHeight target_end = options.end_height.has_value()
            ? (std::min)(*options.end_height, chain.height())
            : chain.height();

        res.resumed_from_height = scan_from;

        size_t batch_count = 0;
        for (BlockHeight h = scan_from; h <= target_end; ++h) {
            if (options.cancel_flag != nullptr && options.cancel_flag->load(std::memory_order_relaxed)) {
                res.interrupted = true;
                break;
            }
            if (options.max_blocks_this_batch > 0 && batch_count >= options.max_blocks_this_batch) {
                res.interrupted = true;
                break;
            }

            auto blk_opt = chain.get_block_by_height(h);
            if (!blk_opt.has_value()) {
                res.error = "Missing block at height " + std::to_string(h) + " (possibly pruned)";
                break;
            }

            const Block& blk = *blk_opt;
            checkpoint_.scanned_hashes[h] = blk.block_hash;

            for (size_t i = 0; i < blk.transactions.size(); ++i) {
                const auto& tx = blk.transactions[i];
                bool is_cb = (h > 0 && i == 0 && ledger::AccountLedger::is_coinbase_or_proposer_tx(tx, h, tx.sender));

                // Check incoming / reward recipient against derived wallet addresses or extra watch addresses
                if (auto rec_info = wallet.find_address_info(tx.recipient); rec_info.has_value() && tx.amount > 0) {
                    WalletTxDirection dir = is_cb ? WalletTxDirection::BlockReward : WalletTxDirection::Incoming;
                    record_discovered_tx(blk, tx, *rec_info, dir, tx.sender, wallet, options, discovered_max_account);
                } else if (tx.amount > 0 && is_extra_watched(tx.recipient, options)) {
                    crypto::DerivedAddressInfo watch_info{0U, 0U, 0U, "legacy", tx.recipient, {}};
                    WalletTxDirection dir = is_cb ? WalletTxDirection::BlockReward : WalletTxDirection::Incoming;
                    record_discovered_tx(blk, tx, watch_info, dir, tx.sender, wallet, options, discovered_max_account);
                }

                // Check outgoing sender (exclude system/coinbase pseudo-senders unless normal spend)
                if (!is_cb) {
                    if (auto send_info = wallet.find_address_info(tx.sender); send_info.has_value()) {
                        record_discovered_tx(blk, tx, *send_info, WalletTxDirection::Outgoing, tx.recipient, wallet, options, discovered_max_account);
                    } else if (is_extra_watched(tx.sender, options)) {
                        crypto::DerivedAddressInfo watch_info{0U, 0U, 0U, "legacy", tx.sender, {}};
                        record_discovered_tx(blk, tx, watch_info, WalletTxDirection::Outgoing, tx.recipient, wallet, options, discovered_max_account);
                    }
                }
            }

            checkpoint_.last_scanned_height = h;
            checkpoint_.last_scanned_hash = blk.block_hash;
            checkpoint_.initialized = true;
            ++res.blocks_scanned;
            ++batch_count;
        }

        // Persist checkpoint if storage engine attached
        save_checkpoint(options.checkpoint_storage_key);

        res.completed = (!res.interrupted && res.error.empty());
        res.last_scanned_height = checkpoint_.last_scanned_height;
        res.transactions_found = checkpoint_.history.size();

        Balance sum_bal = 0;
        size_t used_cnt = 0;
        for (const auto& [_, st] : checkpoint_.address_states) {
            sum_bal += st.balance;
            if (st.is_used) ++used_cnt;
        }
        res.total_wallet_balance = sum_bal;
        res.discovered_used_addresses = used_cnt;
        return res;
    }

    /// Scan chain into an unlocked WalletVault (covers both HD addresses and migrated legacy keys)
    [[nodiscard]] RescanResult rescan_vault(
        const Blockchain& chain,
        crypto::WalletVault& vault,
        const RescanOptions& options = {}) {

        RescanResult res;
        if (!vault.is_unlocked() || vault.hd_wallet() == nullptr) {
            res.error = "WalletVault is locked or has no HD seed";
            return res;
        }

        RescanOptions effective = options;
        for (const auto& leg : vault.legacy_keys()) {
            effective.extra_watch_addresses.push_back(leg.address);
        }

        res = rescan(chain, *vault.hd_wallet(), effective);
        if (res.error.empty()) {
            std::map<std::string, bool> used_map;
            for (const auto& [addr, st] : checkpoint_.address_states) {
                if (st.is_used) {
                    used_map[addr] = true;
                }
            }
            vault.update_after_rescan(res.last_scanned_height, checkpoint_.last_scanned_hash, used_map);
        }
        return res;
    }

    [[nodiscard]] Balance get_balance(const std::string& address) const {
        auto it = checkpoint_.address_states.find(address);
        return (it != checkpoint_.address_states.end()) ? it->second.balance : 0;
    }

    [[nodiscard]] Nonce get_nonce(const std::string& address) const {
        auto it = checkpoint_.address_states.find(address);
        return (it != checkpoint_.address_states.end()) ? it->second.nonce : 0;
    }

    [[nodiscard]] Balance total_balance() const {
        Balance total = 0;
        for (const auto& [_, st] : checkpoint_.address_states) {
            total += st.balance;
        }
        return total;
    }

    [[nodiscard]] std::vector<AccountRecoverySummary> get_discovered_accounts(bool only_used = false) const {
        std::vector<AccountRecoverySummary> out;
        for (const auto& [_, st] : checkpoint_.address_states) {
            if (!only_used || st.is_used) {
                out.push_back(st);
            }
        }
        std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) {
            if (a.account != b.account) return a.account < b.account;
            if (a.change != b.change) return a.change < b.change;
            return a.index < b.index;
        });
        return out;
    }

    [[nodiscard]] const std::vector<WalletTxRecord>& transaction_history() const noexcept {
        return checkpoint_.history;
    }

    [[nodiscard]] const RescanCheckpoint& checkpoint() const noexcept {
        return checkpoint_;
    }

    /// Independently verify reconstructed wallet balances and nonces against an AccountLedger
    [[nodiscard]] bool verify_against_ledger(const ledger::AccountLedger& validated_ledger) const {
        for (const auto& [addr, summary] : checkpoint_.address_states) {
            if (summary.balance != validated_ledger.get_balance(addr)) {
                return false;
            }
            if (summary.nonce != validated_ledger.get_nonce(addr)) {
                return false;
            }
        }
        return true;
    }

private:
    static std::span<const uint8_t> as_span(std::string_view sv) {
        return std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(sv.data()), sv.size());
    }

    static void ensure_wallet_lookahead(crypto::HDWallet& wallet, uint32_t account, const RescanOptions& opts) {
        wallet.ensure_lookahead(account, 0, 0, opts.gap_limit);
        if (opts.scan_internal_change_chain) {
            wallet.ensure_lookahead(account, 1, 0, opts.gap_limit);
        }
    }

    /// Check previously scanned block hashes against canonical chain; rewind if reorg found
    std::optional<BlockHeight> detect_and_rewind_reorg(const Blockchain& chain) {
        if (checkpoint_.scanned_hashes.empty()) return std::nullopt;

        std::optional<BlockHeight> first_mismatch;
        for (const auto& [h, recorded_hash] : checkpoint_.scanned_hashes) {
            auto blk = chain.get_block_by_height(h);
            if (!blk.has_value() || blk->block_hash != recorded_hash) {
                first_mismatch = h;
                break;
            }
        }

        if (!first_mismatch.has_value()) {
            return std::nullopt; // No reorg detected
        }

        if (*first_mismatch == 0) {
            checkpoint_ = RescanCheckpoint{};
            return BlockHeight{0};
        }

        BlockHeight common_height = *first_mismatch - 1;

        // If snapshot anchor was strictly above common ancestor, invalidate snapshot anchor
        if (checkpoint_.has_snapshot_anchor && common_height < checkpoint_.start_anchor_height) {
            checkpoint_.has_snapshot_anchor = false;
            checkpoint_.anchor_snapshot.reset();
            checkpoint_.start_anchor_height = 0;
        }

        // Remove scanned hashes above common_height
        for (auto it = checkpoint_.scanned_hashes.begin(); it != checkpoint_.scanned_hashes.end(); ) {
            if (it->first > common_height) {
                it = checkpoint_.scanned_hashes.erase(it);
            } else {
                ++it;
            }
        }

        // Prune transaction history from reverted blocks
        checkpoint_.history.erase(
            std::remove_if(checkpoint_.history.begin(), checkpoint_.history.end(),
                           [common_height](const WalletTxRecord& r) { return r.block_height > common_height; }),
            checkpoint_.history.end());

        // Rebuild seen_tx_keys from surviving history
        checkpoint_.seen_tx_keys.clear();
        for (const auto& rec : checkpoint_.history) {
            checkpoint_.seen_tx_keys.insert(
                RescanCheckpoint::make_seen_key(rec.block_height, rec.tx_id_hex, rec.wallet_address, rec.direction));
        }

        checkpoint_.last_scanned_height = common_height;
        auto common_blk = chain.get_block_by_height(common_height);
        checkpoint_.last_scanned_hash = common_blk ? common_blk->block_hash : Hash256{};
        return common_height;
    }

    void rebuild_address_summaries(const crypto::HDWallet& wallet, const RescanOptions& opts) {
        (void)opts;
        checkpoint_.address_states.clear();
        for (const auto& info : wallet.list_addresses()) {
            AccountRecoverySummary sum;
            sum.address = info.address;
            sum.derivation_path = info.derivation_path;
            sum.account = info.account;
            sum.change = info.change;
            sum.index = info.index;
            checkpoint_.address_states[info.address] = std::move(sum);
        }
        for (const auto& extra_addr : opts.extra_watch_addresses) {
            if (checkpoint_.address_states.find(extra_addr) == checkpoint_.address_states.end()) {
                AccountRecoverySummary sum;
                sum.address = extra_addr;
                sum.derivation_path = "legacy";
                checkpoint_.address_states[extra_addr] = std::move(sum);
            }
        }

        if (checkpoint_.has_snapshot_anchor && checkpoint_.anchor_snapshot.has_value()) {
            for (const auto& [addr, state] : checkpoint_.anchor_snapshot->accounts) {
                auto it = checkpoint_.address_states.find(addr);
                if (it != checkpoint_.address_states.end()) {
                    it->second.balance = state.balance;
                    it->second.nonce = state.nonce;
                    if (state.balance > 0 || state.nonce > 0) {
                        it->second.is_used = true;
                    }
                }
            }
        }

        for (const auto& rec : checkpoint_.history) {
            auto& sum = checkpoint_.address_states[rec.wallet_address];
            if (sum.address.empty()) {
                sum.address = rec.wallet_address;
                sum.derivation_path = rec.derivation_path;
            }
            sum.is_used = true;
            if (rec.direction == WalletTxDirection::Incoming) {
                sum.balance += rec.amount;
                sum.incoming_count++;
            } else if (rec.direction == WalletTxDirection::BlockReward) {
                sum.balance += rec.amount;
                sum.reward_count++;
            } else {
                Balance debit = rec.amount + rec.fee;
                sum.balance = (sum.balance >= debit) ? (sum.balance - debit) : 0ULL;
                sum.nonce = (std::max)(sum.nonce, rec.nonce);
                sum.outgoing_count++;
            }
        }
    }

    void expand_lookahead_from_usage(crypto::HDWallet& wallet,
                                     const RescanOptions& opts,
                                     uint32_t& discovered_max_account) const {
        for (const auto& rec : checkpoint_.history) {
            if (rec.derivation_path.empty()) continue;
            try {
                auto segments = crypto::Slip0010Ed25519::parse_path(rec.derivation_path);
                if (segments.size() >= 5) {
                    uint32_t acc = segments[2] & ~crypto::HARDENED_BIT;
                    uint32_t chg = segments[3] & ~crypto::HARDENED_BIT;
                    uint32_t idx = segments[4] & ~crypto::HARDENED_BIT;
                    wallet.ensure_lookahead(acc, chg, idx + 1, opts.gap_limit);
                    if (acc > discovered_max_account) {
                        discovered_max_account = acc;
                    }
                }
            } catch (...) {
                // Ignore non-standard derivation path strings
            }
        }
    }

    void record_discovered_tx(
        const Block& blk,
        const Transaction& tx,
        const crypto::DerivedAddressInfo& info,
        WalletTxDirection dir,
        const std::string& counterparty,
        crypto::HDWallet& wallet,
        const RescanOptions& opts,
        uint32_t& discovered_max_account) {

        std::string tx_id_hex = to_hex(tx.tx_id);
        std::string seen_key = RescanCheckpoint::make_seen_key(blk.header.height, tx_id_hex, info.address, dir);
        if (!checkpoint_.seen_tx_keys.insert(seen_key).second) {
            return; // Already recorded
        }

        WalletTxRecord rec;
        rec.tx_id_hex = std::move(tx_id_hex);
        rec.block_height = blk.header.height;
        rec.block_hash = blk.block_hash;
        rec.direction = dir;
        rec.wallet_address = info.address;
        rec.derivation_path = info.derivation_path;
        rec.counterparty = counterparty;
        rec.amount = tx.amount;
        rec.fee = tx.fee;
        rec.nonce = tx.nonce;
        rec.timestamp = tx.timestamp;
        checkpoint_.history.push_back(std::move(rec));

        auto& sum = checkpoint_.address_states[info.address];
        sum.address = info.address;
        sum.derivation_path = info.derivation_path;
        sum.account = info.account;
        sum.change = info.change;
        sum.index = info.index;
        sum.is_used = true;

        if (dir == WalletTxDirection::Incoming) {
            sum.balance += tx.amount;
            sum.incoming_count++;
        } else if (dir == WalletTxDirection::BlockReward) {
            sum.balance += tx.amount;
            sum.reward_count++;
        } else {
            Balance debit = tx.amount + tx.fee;
            sum.balance = (sum.balance >= debit) ? (sum.balance - debit) : 0ULL;
            sum.nonce = (std::max)(sum.nonce, tx.nonce);
            sum.outgoing_count++;
        }

        // Extend address discovery gap-limit window dynamically
        size_t before_count = wallet.list_addresses().size();
        wallet.ensure_lookahead(info.account, info.change, info.index + 1, opts.gap_limit);
        if (opts.discover_multiple_accounts && info.account + 1 < opts.max_accounts_to_discover &&
            info.account + 1 > discovered_max_account) {
            discovered_max_account = info.account + 1;
            ensure_wallet_lookahead(wallet, discovered_max_account, opts);
        }

        if (wallet.list_addresses().size() > before_count) {
            for (const auto& derived : wallet.list_addresses()) {
                if (checkpoint_.address_states.find(derived.address) == checkpoint_.address_states.end()) {
                    AccountRecoverySummary empty_sum;
                    empty_sum.address = derived.address;
                    empty_sum.derivation_path = derived.derivation_path;
                    empty_sum.account = derived.account;
                    empty_sum.change = derived.change;
                    empty_sum.index = derived.index;
                    checkpoint_.address_states[derived.address] = std::move(empty_sum);
                }
            }
        }
    }

    [[nodiscard]] static bool is_extra_watched(const std::string& addr, const RescanOptions& opts) {
        for (const auto& w : opts.extra_watch_addresses) {
            if (w == addr) return true;
        }
        return false;
    }

    std::shared_ptr<storage::IStorageEngine> storage_;
    RescanCheckpoint checkpoint_;
};

} // namespace blockbum::core
