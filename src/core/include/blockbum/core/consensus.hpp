#pragma once

#include "blockbum/core/types.hpp"
#include "blockbum/core/block.hpp"
#include "blockbum/crypto/icrypto.hpp"
#include "blockbum/crypto/crypto_utils.hpp"
#include <string>
#include <vector>
#include <optional>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iostream>
#include <unordered_map>

namespace blockbum::consensus {

// Abstract interface for consensus engines (PoW, PoA, BFT)
class IConsensusEngine {
public:
    virtual ~IConsensusEngine() = default;

    // Validate block validity according to specific consensus rules
    [[nodiscard]] virtual bool validate_block_consensus(
        const core::Block& block,
        const std::optional<core::Block>& parent) const = 0;

    // Chain-aware consensus validation (allows engines like PoW to inspect historical windows)
    [[nodiscard]] virtual bool validate_block_consensus_in_chain(
        const core::Block& block,
        const std::optional<core::Block>& parent,
        const std::function<std::optional<core::Block>(core::BlockHeight)>& ancestor_lookup) const {
        (void)ancestor_lookup;
        return validate_block_consensus(block, parent);
    }

    // Calculate work/weight contributed by a block
    [[nodiscard]] virtual uint64_t calculate_block_work(const core::BlockHeader& header) const = 0;

    // Chain-aware block work calculation
    [[nodiscard]] virtual uint64_t calculate_block_work_in_chain(
        const core::Block& block,
        const std::function<std::optional<core::Block>(core::BlockHeight)>& ancestor_lookup) const {
        (void)ancestor_lookup;
        return calculate_block_work(block.header);
    }

    // Return human-readable consensus engine name
    [[nodiscard]] virtual const char* name() const noexcept = 0;
};

// =========================================================================
// 1. Proof-of-Authority (PoA) Consensus Engine (DevNet & Local Testing)
// =========================================================================

class PoAConsensusEngine : public IConsensusEngine {
public:
    explicit PoAConsensusEngine(std::vector<std::string> authorized_validators = {})
        : validators_(std::move(authorized_validators)) {
        std::sort(validators_.begin(), validators_.end());
    }

    [[nodiscard]] std::string get_scheduled_proposer(core::BlockHeight height) const {
        if (validators_.empty()) {
            return "DevNode";
        }
        size_t idx = static_cast<size_t>(height % validators_.size());
        return validators_[idx];
    }

    [[nodiscard]] bool is_authorized(const std::string& validator_id) const {
        if (validators_.empty()) return true;
        return std::binary_search(validators_.begin(), validators_.end(), validator_id);
    }

    [[nodiscard]] const std::vector<std::string>& validators() const noexcept {
        return validators_;
    }

    void register_validator_key(const std::string& validator_id, const crypto::PublicKey& pubkey) {
        validator_keys_[validator_id] = pubkey;
    }

    void set_crypto_engine(const crypto::ICryptoEngine* engine) noexcept {
        crypto_engine_ = engine;
    }

    [[nodiscard]] bool has_registered_keys() const noexcept {
        return !validator_keys_.empty();
    }

    static bool sign_proposer_transaction(core::Transaction& tx,
                                            const std::string& validator_id,
                                            const crypto::PublicKey& pubkey,
                                            const crypto::SecretKey& secret_key,
                                            const crypto::ICryptoEngine& crypto) {
        tx.sender = validator_id;
        tx.sender_pubkey = pubkey;
        auto preimage = tx.serialize_for_id();
        tx.signature = crypto.sign(preimage, secret_key);
        tx.tx_id = crypto.hash256(preimage);
        return true;
    }

    [[nodiscard]] bool validate_block_consensus(
        const core::Block& block,
        const std::optional<core::Block>& parent) const override {
        if (parent.has_value()) {
            if (block.header.previous_hash != parent->block_hash) {
                return false;
            }
            if (block.header.height != parent->header.height + 1) {
                return false;
            }
        }

        if (validators_.empty()) return true;

        std::string expected_proposer = get_scheduled_proposer(block.header.height);
        if (block.transactions.empty()) {
            return false;
        }

        const auto& coinbase_or_proposer_tx = block.transactions[0];
        if (coinbase_or_proposer_tx.sender != expected_proposer) {
            return false;
        }

        // Fail closed when validator keys are registered but crypto engine is missing
        if (!validator_keys_.empty()) {
            if (crypto_engine_ == nullptr) {
                return false;
            }
            auto key_it = validator_keys_.find(expected_proposer);
            if (key_it == validator_keys_.end()) {
                return false;
            }
            if (coinbase_or_proposer_tx.sender_pubkey != key_it->second) {
                return false;
            }
            auto preimage = coinbase_or_proposer_tx.serialize_for_id();
            if (!crypto_engine_->verify(preimage, coinbase_or_proposer_tx.signature, key_it->second)) {
                return false;
            }
            // Enforce previous_hash header binding inside signed proposer payload
            std::string expected_bind = "BBUM_POA:" + core::to_hex(block.header.previous_hash);
            std::string actual_payload(coinbase_or_proposer_tx.payload.begin(), coinbase_or_proposer_tx.payload.end());
            if (actual_payload != expected_bind) {
                return false;
            }
        }

        return true;
    }

    [[nodiscard]] uint64_t calculate_block_work(const core::BlockHeader& header) const override {
        (void)header;
        return 1; // PoA uniform weight per block
    }

    [[nodiscard]] const char* name() const noexcept override {
        return "PoA-DevNet";
    }

private:
    std::vector<std::string> validators_;
    std::unordered_map<std::string, crypto::PublicKey> validator_keys_;
    const crypto::ICryptoEngine* crypto_engine_{nullptr};
};

// Backward-compatibility alias
using DevNetConsensus = PoAConsensusEngine;

// =========================================================================
// 2. Permissionless Proof-of-Work (PoW) Nakamoto Consensus Engine
// =========================================================================

class PoWConsensusEngine : public IConsensusEngine {
public:
    // Parameters:
    // - initial_difficulty_bits: target leading zero bits (e.g. 8 bits for dev, 16-24 for testnet)
    // - target_block_time_s: target seconds per block (e.g. 10s)
    // - retarget_interval: blocks between dynamic difficulty retargeting
    explicit PoWConsensusEngine(uint32_t initial_difficulty_bits = 8,
                                uint64_t target_block_time_s = 10,
                                uint64_t retarget_interval = 10)
        : default_difficulty_bits_(initial_difficulty_bits),
          target_block_time_s_(target_block_time_s),
          retarget_interval_(retarget_interval) {}

    // Count leading zero bits in a 256-bit hash
    [[nodiscard]] static uint32_t count_leading_zero_bits(const core::Hash256& hash) noexcept {
        uint32_t zeros = 0;
        for (uint8_t byte : hash) {
            if (byte == 0) {
                zeros += 8;
            } else {
                for (int bit = 7; bit >= 0; --bit) {
                    if ((byte & (static_cast<uint8_t>(1U << bit))) == 0) {
                        zeros++;
                    } else {
                        return zeros;
                    }
                }
            }
        }
        return zeros;
    }

    // Mine a block header by incrementing nonce until difficulty target is satisfied
    bool mine_block(core::Block& block, uint32_t target_bits, uint64_t max_iterations = 2'000'000) const {
        for (uint64_t nonce = 0; nonce < max_iterations; ++nonce) {
            block.header.nonce = nonce;
            auto header_bytes = block.header.serialize();
            auto hash = crypto::CryptoUtils::sha256(header_bytes);

            if (count_leading_zero_bits(hash) >= target_bits) {
                block.block_hash = hash;
                return true; // Successfully solved PoW puzzle!
            }
        }
        return false; // Iteration ceiling reached
    }

    // Mine with cancellation support and extra-entropy mutation callback when nonce space cycles
    bool mine_block_cancellable(
        core::Block& block,
        uint32_t target_bits,
        const std::atomic<bool>* cancel_flag = nullptr,
        uint64_t max_iterations_per_round = 2'000'000,
        uint64_t max_extra_entropy_rounds = 16,
        const std::function<bool(uint64_t round, core::Block&)>& on_extra_entropy = nullptr,
        uint64_t* out_hashes_tried = nullptr) const {

        uint64_t total_hashes = 0;
        for (uint64_t round = 0; round < max_extra_entropy_rounds; ++round) {
            if (round > 0) {
                if (!on_extra_entropy || !on_extra_entropy(round, block)) {
                    break;
                }
            }

            for (uint64_t nonce = 0; nonce < max_iterations_per_round; ++nonce) {
                if (cancel_flag != nullptr && (nonce & 0x3FFULL) == 0ULL) {
                    if (cancel_flag->load(std::memory_order_relaxed)) {
                        if (out_hashes_tried) *out_hashes_tried = total_hashes;
                        return false;
                    }
                }

                block.header.nonce = nonce;
                auto header_bytes = block.header.serialize();
                auto hash = crypto::CryptoUtils::sha256(header_bytes);
                ++total_hashes;

                if (count_leading_zero_bits(hash) >= target_bits) {
                    block.block_hash = hash;
                    if (out_hashes_tried) *out_hashes_tried = total_hashes;
                    return true;
                }
            }

            if (cancel_flag != nullptr && cancel_flag->load(std::memory_order_relaxed)) {
                if (out_hashes_tried) *out_hashes_tried = total_hashes;
                return false;
            }
        }

        if (out_hashes_tried) *out_hashes_tried = total_hashes;
        return false;
    }

    // Calculate dynamic difficulty target based on block history
    [[nodiscard]] uint32_t calculate_difficulty(
        const std::optional<core::Block>& parent,
        const std::optional<core::Block>& window_start) const {

        if (!parent.has_value() || !window_start.has_value()) {
            return default_difficulty_bits_;
        }

        // Only retarget on interval boundaries
        if (parent->header.height % retarget_interval_ != 0 || parent->header.height == 0) {
            return default_difficulty_bits_;
        }

        return adjust_difficulty_step(default_difficulty_bits_, *parent, *window_start);
    }

    // Chain-aware difficulty retargeting from genesis through height boundaries
    [[nodiscard]] uint32_t calculate_difficulty_at_height(
        core::BlockHeight height,
        const std::function<std::optional<core::Block>(core::BlockHeight)>& get_block_by_height) const {

        uint32_t current_diff = default_difficulty_bits_;
        if (height <= retarget_interval_ || retarget_interval_ == 0 || !get_block_by_height) {
            return current_diff;
        }

        uint64_t now_s = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count());
        for (core::BlockHeight boundary = retarget_interval_; boundary < height; boundary += retarget_interval_) {
            core::BlockHeight start_h = (boundary > retarget_interval_) ? (boundary - retarget_interval_ + 1) : 1;
            auto parent_blk = get_block_by_height(boundary);
            auto start_blk = get_block_by_height(start_h);
            if (!parent_blk.has_value() || !start_blk.has_value()) {
                break;
            }
            // Ignore future-dated timestamps beyond MAX_FUTURE_BLOCK_TIME_S during retarget calculation
            if (parent_blk->header.timestamp > now_s + 7200ULL) {
                break;
            }
            current_diff = adjust_difficulty_step(current_diff, *parent_blk, *start_blk);
        }
        return current_diff;
    }

    [[nodiscard]] bool validate_block_consensus_with_difficulty(
        const core::Block& block,
        const std::optional<core::Block>& parent,
        uint32_t required_bits) const {

        uint32_t actual_zeros = count_leading_zero_bits(block.block_hash);
        if (actual_zeros < required_bits) {
            return false;
        }

        static constexpr uint64_t MAX_FUTURE_BLOCK_TIME_S = 7200ULL; // 2 hours (Bitcoin Core standard)
        uint64_t now_s = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count());
        if (block.header.timestamp > now_s + MAX_FUTURE_BLOCK_TIME_S) {
            return false; // Reject blocks arbitrarily far in the future (timewarp defense)
        }

        if (parent.has_value()) {
            if (block.header.timestamp < parent->header.timestamp) {
                return false;
            }
        }

        return true;
    }

    [[nodiscard]] bool validate_block_consensus(
        const core::Block& block,
        const std::optional<core::Block>& parent) const override {
        return validate_block_consensus_with_difficulty(block, parent, default_difficulty_bits_);
    }

    [[nodiscard]] bool validate_block_consensus_in_chain(
        const core::Block& block,
        const std::optional<core::Block>& parent,
        const std::function<std::optional<core::Block>(core::BlockHeight)>& ancestor_lookup) const override {
        uint32_t required_bits = ancestor_lookup
            ? calculate_difficulty_at_height(block.header.height, ancestor_lookup)
            : default_difficulty_bits_;
        return validate_block_consensus_with_difficulty(block, parent, required_bits);
    }

    // Work contributed by a block is 2^(difficulty_bits)
    [[nodiscard]] uint64_t calculate_block_work(const core::BlockHeader& header) const override {
        (void)header;
        return 1ULL << (std::min)(default_difficulty_bits_, 31U);
    }

    [[nodiscard]] uint64_t calculate_block_work_in_chain(
        const core::Block& block,
        const std::function<std::optional<core::Block>(core::BlockHeight)>& ancestor_lookup) const override {
        uint32_t required_bits = ancestor_lookup
            ? calculate_difficulty_at_height(block.header.height, ancestor_lookup)
            : default_difficulty_bits_;
        return calculate_block_work_for_bits(required_bits);
    }

    [[nodiscard]] uint64_t calculate_block_work_for_bits(uint32_t bits) const noexcept {
        return 1ULL << (std::min)(bits, 31U);
    }

    [[nodiscard]] const char* name() const noexcept override {
        return "PoW-Nakamoto";
    }

    [[nodiscard]] uint32_t difficulty_bits() const noexcept {
        return default_difficulty_bits_;
    }

    [[nodiscard]] uint64_t target_block_time_s() const noexcept {
        return target_block_time_s_;
    }

    [[nodiscard]] uint64_t retarget_interval() const noexcept {
        return retarget_interval_;
    }

    void set_difficulty_bits(uint32_t bits) noexcept {
        default_difficulty_bits_ = bits;
    }

private:
    [[nodiscard]] uint32_t adjust_difficulty_step(
        uint32_t current_diff,
        const core::Block& window_end,
        const core::Block& window_start) const noexcept {

        uint64_t actual_duration = (window_end.header.timestamp >= window_start.header.timestamp)
            ? (window_end.header.timestamp - window_start.header.timestamp)
            : 0ULL;
        uint64_t expected_duration = retarget_interval_ * target_block_time_s_;

        if (actual_duration < expected_duration / 2 && current_diff < 32U) {
            return current_diff + 1U;
        }
        if (actual_duration > expected_duration * 2 && current_diff > 1U) {
            return current_diff - 1U;
        }
        return current_diff;
    }

    uint32_t default_difficulty_bits_{8};
    uint64_t target_block_time_s_{10};
    uint64_t retarget_interval_{10};
};

} // namespace blockbum::consensus
