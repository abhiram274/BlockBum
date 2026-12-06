# Phase 21 — Block Production, Mining Pipeline & HD Wallet Recovery

## 1. Executive Summary & Audit Findings

Prior to Phase 21, BlockBum had core primitive data structures (`Block`, `Transaction`, `Blockchain`, `AccountLedger`, `PoWConsensusEngine`, `PoAConsensusEngine`, `NodeSyncManager`, `RpcServer`) and a legacy single-key `Wallet` (`64`-hex deterministic recovery with no BIP-39 wordlist or HD tree). Several critical production paths were missing or incomplete:

| Area | Pre-Phase 21 Gap | Phase 21 Resolution |
| --- | --- | --- |
| Mempool | No dedicated mempool enforcing structure, signatures, nonces, cumulative balances, fees, eviction, or TTL expiration | Implemented [mempool.hpp](../src/core/include/blockbum/core/mempool.hpp) (`Mempool`) |
| Block Assembly | No automated transaction selector, CPFP package scoring, intra-block dependencies, or `BlockTemplate` | Implemented [block_assembler.hpp](../src/core/include/blockbum/core/block_assembler.hpp) (`BlockAssembler`, `BlockTemplate`) |
| Mining / Block Production | `PoWConsensusEngine::mine_block` lacked cooperative cancellation and extra-nonce mutation; PoA lacked cryptographic proposer signatures | Upgraded [consensus.hpp](../src/core/include/blockbum/core/consensus.hpp); implemented [block_producer.hpp](../src/core/include/blockbum/core/block_producer.hpp) |
| Node State & Reorgs | `Blockchain::add_block_with_fork_choice` tracked blocks without synchronized `AccountLedger` or `Mempool` reorg replay; RPC `sendTransaction` returned simulated hashes | Implemented [node_coordinator.hpp](../src/core/include/blockbum/core/node_coordinator.hpp), upgraded [account_ledger.hpp](../src/core/include/blockbum/core/account_ledger.hpp), [sync_manager.hpp](../src/network/include/blockbum/network/sync_manager.hpp), [rpc_server.hpp](../src/core/include/blockbum/rpc/rpc_server.hpp) |
| HD Wallet & Mnemonics | Legacy single-key `Wallet` had no BIP-39 wordlist, CSPRNG, checksums, or multi-account HD derivation | Implemented [bip39_wordlist.hpp](../src/crypto/include/blockbum/crypto/bip39_wordlist.hpp), [bip39.hpp](../src/crypto/include/blockbum/crypto/bip39.hpp), [hd_wallet.hpp](../src/crypto/include/blockbum/crypto/hd_wallet.hpp) |
| Blockchain Recovery | No account-based historical scanner, gap-limit address discovery, snapshot checkpointing, resumable scan, or reorg rewind | Implemented [wallet_scanner.hpp](../src/core/include/blockbum/core/wallet_scanner.hpp) (`WalletBlockchainScanner`) |

---

## 2. Part A — End-to-End Block Production Pipeline

```
Transaction ─▶ Mempool::submit_transaction (structure, tx_id, Ed25519, fee floor, nonce gap, cumulative balance, RBF/conflict, eviction)
                    │
                    ▼
          BlockAssembler::create_block_template (consensus-agnostic, deterministic greedy fee-rate + CPFP package selection, intra-block balance propagation)
                    │
                    ▼
          ConsensusBlockProducer::produce
             ├── PoWBlockProducer (Mainnet: cancellable SHA-256 leading-zero loop + coinbase extra_nonce rounds + dynamic difficulty retargeting)
             └── PoABlockProducer (DevNet: V[H % k] scheduled proposer verification + Ed25519 proposer signature)
                    │
                    ▼
          NodeCoordinator::submit_block (parent lookup, structural check, branch consensus check, sandboxed AccountLedger::apply_block, fork-choice, reorg replay + mempool sync)
                    │
                    ▼
          NodeSyncManager (P2P NewTransaction / NewBlock broadcast + orphan pool) & RpcServer (JSON-RPC 2.0)
```

### Consensus Alignment
- **Mainnet (`PoWConsensusEngine`)**: In accordance with [CONSENSUS_DECISION.md](CONSENSUS_DECISION.md) and [03_CONSENSUS_RULES.md](protocol/v1/03_CONSENSUS_RULES.md), BlockBum Mainnet uses Nakamoto-style SHA-256 Proof-of-Work with leading-zero-bit difficulty targets, chain-aware damped difficulty retargeting, and heaviest cumulative work fork selection (`2^difficulty_bits` per block, `MAX_REORG_DEPTH = 100`).
- **DevNet (`PoAConsensusEngine`)**: Supports deterministic `V[H % k]` round-robin block proposal with optional registered Ed25519 validator keys and cryptographic verification of the proposer anchor transaction `block.transactions[0]`.
- `BlockAssembler` remains strictly decoupled from both `PoWBlockProducer` and `PoABlockProducer`.

### New & Updated RPC & CLI Endpoints
- **JSON-RPC 2.0** ([rpc_server.hpp](../src/core/include/blockbum/rpc/rpc_server.hpp)):
  - `blockbum_sendRawTransaction` / `bb_sendRawTransaction` — validates & inserts serialized signed tx into `Mempool`.
  - `blockbum_getMempoolInfo` — returns mempool size, byte footprint, and pending `tx_id` list.
  - `blockbum_getBlockTemplate` / `bb_getMiningWork` — builds a candidate `BlockTemplate` from `Mempool`.
  - `blockbum_submitBlock` / `bb_submitWork` — independently validates and submits solved blocks to `NodeCoordinator`.
  - `bb_blockNumber`, `bb_getBalance`, `bb_getTransactionCount` — queries live height, confirmed balance, and sequential nonce.
- **Node CLI** ([main.cpp](../src/node/main.cpp)):
  - `assemble-block`, `mine`, `hd-create`, `hd-recover`, `rescan`.

---

## 3. Part B — HD Wallet, Mnemonic Standards & Account Recovery

### Cryptographic Standards Compatibility Matrix

| Standard | Status | Exact Details & Caveats |
| --- | --- | --- |
| **BIP-39** | **Compatible** | Exact canonical 2048-word English wordlist (`SHA-256 = 2f5eed53a4727b4bf8880d8f3f199efc90e58503646d9ff8eff3a2ed3b24dbda`), OS CSPRNG (`BCryptGenRandom` on Windows, `/dev/urandom` on POSIX), 12/15/18/21/24-word entropy encoding with SHA-256 checksum bits, optional passphrase, PBKDF2-HMAC-SHA512 (2048 rounds, salt `"mnemonic" + passphrase`). Verified against official 12-word & 24-word test vectors. |
| **SLIP-0010 (Ed25519)** | **Compatible** | Exact SLIP-0010 Ed25519 master key HMAC `"ed25519 seed"` and hardened-only child derivation `0x00 \|\| k_par \|\| ser32_BE(i \| 0x80000000)`. Verified bit-for-bit against official SLIP-0010 Ed25519 Test Vector 1 (`m`, `m/0'`, `m/0'/1'`, `m/0'/1'/2'`). Non-hardened paths (`i < 0x80000000`) are explicitly rejected. |
| **BIP-32 / BIP-44** | **Path layout only (NOT secp256k1 BIP-32 compatible)** | **BlockBum does NOT claim secp256k1 BIP-32 compatibility.** Classical BIP-32 point addition and non-hardened xpub derivation do not exist safely on Ed25519 clamped keys. BlockBum adopts only the 5-level **BIP-44 path structure** `m/44'/8888'/account'/change'/index'` where every segment is hardened per SLIP-0010. |
| **Address Format** | **BlockBum Native (`bb1...`)** | `"bb1" + hex(pubkey).substr(0, 40)` preserving 100% compatibility with existing `AccountLedger` and protocol test vectors. |

### Account-Based Rescanning (`WalletBlockchainScanner`)
Because BlockBum uses an **account-based state machine** (balances + strictly sequential per-account nonces starting at `nonce = 1` for the first spend) rather than UTXOs:
1. Pre-derives lookahead windows across configurable accounts (`account' = 0..N-1`) and chains (`change' = 0` external, `change' = 1` internal) using configurable `gap_limit`.
2. Scans blocks sequentially from genesis (`height 0`) or from an independently verified `StateSnapshot` anchor.
3. Reconstructs incoming transfers, outgoing spends (debiting `amount + fee` and advancing `nonce`), and block subsidies/fee rewards, dynamically expanding lookahead indices when addresses are used.
4. Supports incremental batch scanning (`max_blocks_this_batch`, cooperative `cancel_flag`) with binary `RescanCheckpoint` serialization into `FileStorageEngine`.
5. Detects chain reorganizations on resume via recorded block hashes per height, rewinds reverted history and snapshot anchors past the common ancestor, and verifies recovered balances and nonces against `AccountLedger::verify_state_invariants()` / `verify_against_ledger()`.

---

## 4. Trust Assumptions & Known Operational Boundaries

- **Full-Node Rescan**: Trustless against the node's independently validated local chain (`Block`, `Transaction`, `MerkleTree`, `PoWConsensusEngine`, `AccountLedger`).
- **Checkpoint Snapshot Mode**: When resuming from a `StateSnapshot` instead of genesis, `WalletBlockchainScanner` verifies `AccountLedger::compute_state_root(snap.accounts) == snap.state_root` and `chain.get_block_by_height(snap.height)->block_hash == snap.block_hash`. The caller must obtain that snapshot header/state commitment from a trusted peer quorum or local state; a malicious remote snapshot server could otherwise omit historical context prior to `snap.height`.
- **CLI Key Hygiene**: Recovery CLI flags accept passphrase/mnemonic only locally via terminal execution (`lock()` wipes derived keys and master seed in memory via `crypto_wipe`); remote RPC interfaces intentionally expose **no** endpoint returning seeds, private keys, or mnemonics.
- **Mempool Intra-Block Spending Policy**: By policy, `Mempool::submit_transaction` requires sufficient confirmed `AccountLedger` balance at admission time (`InsufficientBalance` otherwise), whereas `BlockAssembler` handles intra-block nonce chaining (`nonce 1`, `nonce 2`, ...) and propagates intra-block balance credits deterministically during block template assembly.

---

## 5. Verification Suites

- [tests/unit/test_block_production.cpp](../tests/unit/test_block_production.cpp): Mempool validation/eviction/TTL/RBF, automatic dependency & CPFP selection, size/count block limits, PoW extra-nonce & cooperative cancellation, chain-aware difficulty retargeting, PoA Ed25519 proposer validation, invalid block rejection, multi-node P2P propagation & fork reorg with mempool recovery, and end-to-end JSON-RPC pipeline.
- [tests/unit/test_hd_wallet_recovery.cpp](../tests/unit/test_hd_wallet_recovery.cpp): Official BIP-39 12/24-word test vectors & wordlist validation, official SLIP-0010 Ed25519 vectors & non-hardened path rejection, full end-to-end create -> transact -> wipe -> fresh restore -> gap-limit discovery -> balance/nonce/history reconstruction -> post-restore spend, invalid mnemonic/wrong passphrase safety, verified snapshot anchor recovery, interrupted `FileStorageEngine` checkpoint resume, and reorg history rewind.
