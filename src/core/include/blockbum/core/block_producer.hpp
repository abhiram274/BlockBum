#pragma once

#include "blockbum/core/types.hpp"
#include "blockbum/core/block.hpp"
#include "blockbum/core/blockchain.hpp"
#include "blockbum/core/consensus.hpp"
#include "blockbum/core/block_assembler.hpp"
#include "blockbum/crypto/icrypto.hpp"
#include <atomic>
#include <cstdint>
#include <optional>
#include <string>

namespace blockbum::core {

struct BlockProductionResult {
    bool success{false};
    bool cancelled{false};
    std::string error;
    Block produced_block;
    uint32_t difficulty_used{0};
    uint64_t hashes_computed{0};
    uint64_t extra_nonce_used{0};
};

/// Optional Ed25519 signing identity for Proof-of-Authority proposers
struct ProposerCredentials {
    std::string validator_id;
    crypto::PublicKey public_key{};
    crypto::SecretKey secret_key{};
    bool has_signing_key{false};
};

/// Proof-of-Work block producer aligned with approved BlockBum Mainnet consensus
class PoWBlockProducer {
public:
    explicit PoWBlockProducer(const consensus::PoWConsensusEngine& pow_engine)
        : pow_engine_(pow_engine) {}

    [[nodiscard]] BlockProductionResult produce_block(
        BlockTemplate tmpl,
        const Blockchain* chain = nullptr,
        const std::atomic<bool>* cancel_flag = nullptr,
        uint64_t max_nonces_per_round = 2'000'000,
        uint64_t max_extra_entropy_rounds = 16) const {

        if (tmpl.consensus_kind != ConsensusKind::PoW) {
            return {false, false, "Template consensus kind is not PoW", {}, 0, 0, tmpl.extra_nonce};
        }
        if (!tmpl.verify_internal_consistency()) {
            return {false, false, "Block template failed internal consistency check before mining", {}, 0, 0, tmpl.extra_nonce};
        }

        uint32_t target_bits = tmpl.target_difficulty_bits;
        if (chain != nullptr) {
            target_bits = pow_engine_.calculate_difficulty_at_height(
                tmpl.height,
                [chain](BlockHeight h) { return chain->get_block_by_height(h); });
        }

        uint64_t hashes_tried = 0;
        const uint64_t base_extra_nonce = tmpl.extra_nonce;
        auto on_extra_entropy = [&tmpl, base_extra_nonce](uint64_t round, Block& b) -> bool {
            if (tmpl.has_coinbase) {
                tmpl.set_extra_nonce(base_extra_nonce + round);
            } else {
                tmpl.block.header.timestamp += 1;
                tmpl.timestamp = tmpl.block.header.timestamp;
                tmpl.recompute_commitments();
            }
            b = tmpl.block;
            return true;
        };

        Block candidate = tmpl.block;
        bool solved = pow_engine_.mine_block_cancellable(
            candidate,
            target_bits,
            cancel_flag,
            max_nonces_per_round,
            max_extra_entropy_rounds,
            on_extra_entropy,
            &hashes_tried);

        bool was_cancelled = (cancel_flag != nullptr && cancel_flag->load(std::memory_order_relaxed));
        if (!solved) {
            std::string msg = was_cancelled ? "Mining job cancelled" : "PoW target difficulty not met within iteration budget";
            return {false, was_cancelled, msg, {}, target_bits, hashes_tried, tmpl.extra_nonce};
        }

        std::optional<Block> parent = chain ? chain->get_block_by_hash(candidate.header.previous_hash) : std::nullopt;
        if (!pow_engine_.validate_block_consensus_with_difficulty(candidate, parent, target_bits)) {
            return {false, false, "Mined block failed post-mining consensus verification", {}, target_bits, hashes_tried, tmpl.extra_nonce};
        }

        return {true, false, "", std::move(candidate), target_bits, hashes_tried, tmpl.extra_nonce};
    }

private:
    const consensus::PoWConsensusEngine& pow_engine_;
};

/// Proof-of-Authority block producer for DevNet / permissioned testing
class PoABlockProducer {
public:
    explicit PoABlockProducer(const consensus::PoAConsensusEngine& poa_engine)
        : poa_engine_(poa_engine) {}

    [[nodiscard]] BlockProductionResult produce_block(
        BlockTemplate tmpl,
        const ProposerCredentials& credentials,
        const crypto::ICryptoEngine& crypto,
        const Blockchain* chain = nullptr) const {

        if (tmpl.consensus_kind != ConsensusKind::PoA) {
            return {false, false, "Template consensus kind is not PoA", {}, 0, 0, tmpl.extra_nonce};
        }
        if (!tmpl.verify_internal_consistency()) {
            return {false, false, "Block template failed internal consistency check", {}, 0, 0, tmpl.extra_nonce};
        }

        std::string expected = poa_engine_.get_scheduled_proposer(tmpl.height);
        if (!poa_engine_.validators().empty() && credentials.validator_id != expected) {
            return {false, false, "Validator is not the scheduled PoA proposer for height " + std::to_string(tmpl.height), {}, 0, 0, tmpl.extra_nonce};
        }
        if (!poa_engine_.is_authorized(credentials.validator_id)) {
            return {false, false, "Validator is not authorized", {}, 0, 0, tmpl.extra_nonce};
        }

        if (tmpl.block.transactions.empty()) {
            return {false, false, "PoA block requires proposer anchor/coinbase transaction at index 0", {}, 0, 0, tmpl.extra_nonce};
        }

        tmpl.block.transactions[0].sender = credentials.validator_id;
        std::string poa_bind = "BBUM_POA:" + to_hex(tmpl.block.header.previous_hash);
        tmpl.block.transactions[0].payload.assign(poa_bind.begin(), poa_bind.end());
        if (credentials.has_signing_key) {
            consensus::PoAConsensusEngine::sign_proposer_transaction(
                tmpl.block.transactions[0],
                credentials.validator_id,
                credentials.public_key,
                credentials.secret_key,
                crypto);
        }
        tmpl.recompute_commitments();

        std::optional<Block> parent = chain ? chain->get_block_by_hash(tmpl.block.header.previous_hash) : std::nullopt;
        if (!poa_engine_.validate_block_consensus(tmpl.block, parent)) {
            return {false, false, "PoA consensus validation rejected produced block", {}, 0, 1, tmpl.extra_nonce};
        }

        return {true, false, "", std::move(tmpl.block), 0, 1, tmpl.extra_nonce};
    }

private:
    const consensus::PoAConsensusEngine& poa_engine_;
};

/// Unified consensus dispatcher keeping BlockAssembler completely consensus-agnostic
class ConsensusBlockProducer {
public:
    ConsensusBlockProducer() = default;

    [[nodiscard]] BlockProductionResult produce(
        BlockTemplate tmpl,
        const consensus::IConsensusEngine& consensus,
        const crypto::ICryptoEngine& crypto,
        const Blockchain* chain = nullptr,
        const ProposerCredentials& poa_credentials = {},
        const std::atomic<bool>* cancel_flag = nullptr,
        uint64_t max_pow_nonces_per_round = 2'000'000) const {

        if (const auto* pow = dynamic_cast<const consensus::PoWConsensusEngine*>(&consensus)) {
            PoWBlockProducer producer(*pow);
            return producer.produce_block(std::move(tmpl), chain, cancel_flag, max_pow_nonces_per_round);
        }
        if (const auto* poa = dynamic_cast<const consensus::PoAConsensusEngine*>(&consensus)) {
            PoABlockProducer producer(*poa);
            return producer.produce_block(std::move(tmpl), poa_credentials, crypto, chain);
        }
        return {false, false, std::string("Unsupported consensus engine: ") + consensus.name(), {}, 0, 0, tmpl.extra_nonce};
    }
};

} // namespace blockbum::core
