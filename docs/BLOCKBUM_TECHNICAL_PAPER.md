# BlockBum: A Peer-to-Peer Digital Currency and End-to-End Encrypted Communication Protocol

**Author:** Abhiram (Founder, BlockBum Network)  
**Document Type:** Protocol Research & Architecture Whitepaper (Pre-Launch Edition)  
**Codebase Baseline:** `BlockBum Core v0.2.0` (`c1df1ce`)  
**Date:** December 21, 2026

---

## Abstract

We present **BlockBum**, a decentralized cryptocurrency (`BUM`) and peer-to-peer encrypted communication protocol designed for autonomous financial settlement and censorship-resistant digital communities. Unlike conventional blockchains that treat value transfer and private communication as separate infrastructure layers, BlockBum unifies an account-based Proof-of-Work ledger, deterministic `BIP-39` / `SLIP-0010` Ed25519 wallets, a forward-secret Double Ratchet messaging engine, and Content-Addressed Storage (`CAS`) under a single cryptographic identity model. Every participant derives native `bb1...` addresses from hardened Ed25519 keys, enabling trustless transaction validation, deterministic block assembly, and authenticated off-chain messaging without central servers. We formalize BlockBum's system architecture, transaction lifecycle, UML domain model, Nakamoto Proof-of-Work consensus, monetary emission schedule, cryptographic recovery protocol, and empirical benchmarks measured on commodity hardware.

---

## 1. Introduction & Motivation

### 1.1 The Problem
Modern decentralized applications suffer from a structural split:
1. **Isolated Settlement Layers:** First-generation cryptocurrencies solve double-spending via distributed consensus, yet offer no native, end-to-end encrypted (`E2EE`) communication or decentralized media layer for communities.
2. **Centralized Coordination Dependencies:** Users who transact on-chain still rely on centralized messaging platforms, cloud storage providers, and custodial servers that introduce single points of censorship, metadata surveillance, and account lockouts.
3. **Fragmented Key Management:** Maintaining separate keys for payments, chat, and file sharing increases operational friction and recovery risk.

### 1.2 Real-World Use Cases of BlockBum
BlockBum is engineered as a unified protocol for:
* **Peer-to-Peer Digital Cash (`BUM`):** Deterministic account-based transfers with low size-proportional fees (`1 BUM = 1,000,000` atomic units), sequential nonce replay protection, and 21,000,000 BUM hard-capped supply.
* **Private Encrypted Communities & Direct Messaging:** Forward-secret `X25519` Double Ratchet messaging (`DoubleRatchetSession`) and encrypted local message history (`HistoryStore`) tied directly to cryptographic identities.
* **Decentralized Content Distribution (`CAS`):** Chunked, per-upload encrypted media storage (`ContentManager` / `ContentStore`) addressed by SHA-256 content identifiers (`cid_sha256_<hash>`), eliminating trust in storage hosts.
* **Self-Sovereign Recovery:** Single-mnemonic (`BIP-39` 12/24-word) deterministic restoration of all accounts, receiving/change addresses, historical transactions, and balances via account-based blockchain rescanning (`WalletBlockchainScanner`).

---

## 2. System Architecture

BlockBum follows a strict layered architecture in C++20 where consensus, ledger execution, cryptography, networking, and off-chain communication remain cleanly decoupled.

```mermaid
flowchart TB
    subgraph Clients["Client & Interface Layer"]
        CLI["blockbum_node CLI"]
        RPC["RpcServer (JSON-RPC 2.0)"]
        SDK["TypeScript SDK & Desktop/Web/Mobile Shells"]
    end

    subgraph NodeCore["Authoritative Node Pipeline (NodeCoordinator)"]
        MP["Mempool (Fee, Nonce & Balance Validation)"]
        BA["BlockAssembler (CPFP Greedy Selector)"]
        BP["ConsensusBlockProducer (PoW / PoA)"]
        AL["AccountLedger (Balances, Nonces, 80/20 Split)"]
        BC["Blockchain (Fork-Choice & Reorg Engine)"]
    end

    subgraph NetworkStorage["P2P Network & Persistence"]
        SYNC["NodeSyncManager (Gossip & Orphan Pool)"]
        TCP["TcpNetworkTransport (IPv4/IPv6 Dual-Stack)"]
        PB["PeerAddressBook (Peer Scoring & Banning)"]
        FS["FileStorageEngine (BBDB Atomic Storage)"]
    end

    subgraph CryptoComm["Cryptography, Wallets & E2EE"]
        ED["StandardCryptoEngine (RFC 8032 Ed25519)"]
        HD["HDWallet (BIP-39 + SLIP-0010)"]
        SCAN["WalletBlockchainScanner"]
        DR["DoubleRatchetSession & E2EE"]
        CAS["ContentManager & ContentStore (CAS)"]
    end

    CLI --> NodeCore
    RPC --> NodeCore
    SDK --> RPC
    CLI --> HD
    CLI --> SCAN

    MP --> BA
    BA --> BP
    BP --> NodeCore
    NodeCore --> AL
    NodeCore --> BC
    BC --> FS

    SYNC --> NodeCore
    SYNC --> TCP
    SYNC --> PB
    SCAN --> BC
    SCAN --> HD
    HD --> ED
    MP --> ED
    AL --> ED
    DR --> ED
    CAS --> ED
```

### Architectural Invariants
1. **Consensus-Agnostic Assembly:** `BlockAssembler` constructs candidate blocks purely from `Mempool`, `AccountLedger`, and `Blockchain` state without knowing whether `PoWBlockProducer` or `PoABlockProducer` will seal the block.
2. **Sandboxed State Execution:** `AccountLedger::apply_block` clones active state into a working sandbox before executing transactions; any invalid signature, nonce mismatch, or coinbase overpay aborts atomically with zero partial state mutation.
3. **Zero Frontend Consensus Authority:** Client applications never define independent consensus rules; all canonical validation resides in the C++20 node layer.

---

## 3. Transaction Model & End-to-End Lifecycle

### 3.1 Transaction Structure
BlockBum uses an **account-based state model** (rather than UTXOs). Each transaction (`core::Transaction`) commits to:
* `version` (`uint32_t`, currently `1`)
* `sender` (`bb1` + first 40 hex characters of `sender_pubkey`)
* `recipient` (valid `bb1[0-9a-z]` destination address)
* `amount` (`uint64_t` atomic units)
* `fee` (`uint64_t` atomic units, must satisfy `fee >= max(1000, tx_bytes * 10)`)
* `nonce` (`uint64_t`, strictly `confirmed_nonce + 1` at execution time)
* `payload` (optional arbitrary byte vector)
* `timestamp` (`uint64_t` epoch seconds)
* `sender_pubkey` (32-byte Ed25519 public key)
* `signature` (64-byte RFC 8032 Ed25519 signature over `serialize_for_id()`)
* `tx_id` (32-byte SHA-256 hash of `serialize_for_id()`)

### 3.2 How a Transaction Works Step by Step

```mermaid
sequenceDiagram
    participant User as Sender (HDWallet)
    participant MP as Mempool
    participant P2P as NodeSyncManager (P2P)
    participant BA as BlockAssembler
    participant PoW as PoWBlockProducer
    participant NC as NodeCoordinator
    participant AL as AccountLedger

    User->>User: Derive key at m/44'/8888'/0'/0'/0'
    User->>User: Set nonce = confirmed_nonce + 1
    User->>User: Sign serialize_for_id() with Ed25519
    User->>MP: submit_transaction(tx)
    MP->>MP: Verify bb1 binding, tx_id, fee floor, Ed25519 sig, nonce gap, balance
    MP-->>User: Accepted (tx_id)
    NC->>P2P: broadcast_transaction(tx)

    BA->>MP: get_pending_entries()
    BA->>BA: Greedy CPFP + sequential nonce selection (<= 1 MB / 2,000 txs)
    BA-->>PoW: BlockTemplate (coinbase + user txs + merkle_root)
    PoW->>PoW: Iterate header nonce & coinbase extra_nonce until leading_zeros >= target_bits
    PoW->>NC: submit_block(mined_block)

    NC->>NC: Verify parent, Merkle root, duplicate tx_id, PoW difficulty
    NC->>AL: apply_block(mined_block)
    AL->>AL: Debit sender (amount + fee), increment nonce, credit recipient
    AL->>AL: Credit 80% fees + subsidy to miner, 20% fees to Treasury
    AL-->>NC: Committed cleanly
    NC->>MP: remove_confirmed() & revalidate_against_ledger()
    NC->>P2P: broadcast_block(mined_block)
```

---

## 4. UML Class Models

### 4.1 Core Blockchain, Consensus & Ledger Model

```mermaid
classDiagram
    class Transaction {
        +uint32 version
        +string sender
        +string recipient
        +uint64 amount
        +uint64 fee
        +uint64 nonce
        +PublicKey sender_pubkey
        +Signature signature
        +Hash256 tx_id
        +serialize_for_id() bytes
        +serialize() bytes
        +deserialize(BinaryDeserializer) Transaction
    }

    class BlockHeader {
        +uint32 version
        +uint64 height
        +Hash256 previous_hash
        +Hash256 merkle_root
        +uint64 timestamp
        +uint64 nonce
        +serialize() bytes
    }

    class Block {
        +BlockHeader header
        +vector~Transaction~ transactions
        +Hash256 block_hash
        +serialize() bytes
        +deserialize(BinaryDeserializer) Block
    }

    class Mempool {
        +submit_transaction(tx, ledger, crypto) MempoolSubmitResult
        +remove_confirmed(txs) size_t
        +revalidate_against_ledger(ledger, crypto) size_t
        +purge_expired(now) size_t
        +get_pending_entries() vector~MempoolEntry~
    }

    class BlockAssembler {
        +create_block_template(chain, ledger, mempool, crypto, opts) BlockAssemblyResult
    }

    class BlockTemplate {
        +Block block
        +uint64 height
        +Hash256 merkle_root
        +uint32 target_difficulty_bits
        +uint64 block_subsidy
        +uint64 total_fees
        +set_extra_nonce(uint64)
        +verify_internal_consistency() bool
    }

    class IConsensusEngine {
        <<interface>>
        +validate_block_consensus(block, parent) bool
        +validate_block_consensus_in_chain(block, parent, lookup) bool
        +calculate_block_work(header) uint64
    }

    class PoWConsensusEngine {
        +mine_block_cancellable(...) bool
        +calculate_difficulty_at_height(height, lookup) uint32
        +count_leading_zero_bits(hash) uint32
    }

    class PoAConsensusEngine {
        +get_scheduled_proposer(height) string
        +register_validator_key(id, pubkey)
        +sign_proposer_transaction(...) bool
    }

    class AccountLedger {
        +get_balance(address) uint64
        +get_nonce(address) uint64
        +apply_block(block, crypto, proposer, fee_split) bool
        +verify_state_invariants() bool
        +export_snapshot(height, hash) StateSnapshot
    }

    class Blockchain {
        +initialize() bool
        +validate_block(block, prev) ValidationResult
        +add_block_with_fork_choice(block, consensus) ReorgResult
        +validate_entire_chain() ValidationResult
    }

    class NodeCoordinator {
        +submit_transaction(tx) MempoolSubmitResult
        +create_block_template(opts) BlockAssemblyResult
        +assemble_produce_and_submit(opts) BlockSubmissionResult
        +submit_block(block) BlockSubmissionResult
        +rebuild_ledger_from_canonical_chain() bool
    }

    Block *-- BlockHeader
    Block *-- Transaction
    IConsensusEngine <|-- PoWConsensusEngine
    IConsensusEngine <|-- PoAConsensusEngine
    BlockAssembler ..> BlockTemplate : builds
    NodeCoordinator --> Blockchain
    NodeCoordinator --> AccountLedger
    NodeCoordinator --> Mempool
    NodeCoordinator --> BlockAssembler
    NodeCoordinator --> IConsensusEngine
```

### 4.2 Cryptographic Identity, Wallet Recovery & E2EE Model

```mermaid
classDiagram
    class ICryptoEngine {
        <<interface>>
        +hash256(data) Hash256
        +generate_keypair() KeyPair
        +sign(msg, sk) Signature
        +verify(msg, sig, pk) bool
    }

    class StandardCryptoEngine {
        +derive_keypair_from_seed(seed) KeyPair
        +verify(msg, sig, pk) bool
    }

    class Bip39 {
        +generate_mnemonic(word_count) string
        +validate_mnemonic(phrase) MnemonicValidationResult
        +mnemonic_to_seed(phrase, passphrase) bytes64
    }

    class Slip0010Ed25519 {
        +master_from_seed(seed) Slip10ExtendedKey
        +derive_child(parent, index) Slip10ExtendedKey
        +derive_path(seed, path_str) Slip10ExtendedKey
        +derive_address(pubkey) string
    }

    class HDWallet {
        +create_new(words, passphrase, out_mnemonic) HDWallet
        +restore_from_mnemonic(mnemonic, passphrase) HDWallet
        +derive_address(account, change, index) DerivedAddressInfo
        +sign_transaction(tx, addr, crypto) bool
        +lock()
    }

    class WalletBlockchainScanner {
        +rescan(chain, wallet, opts) RescanResult
        +load_checkpoint(key) bool
        +save_checkpoint(key) bool
        +verify_against_ledger(ledger) bool
    }

    class DoubleRatchetSession {
        +encrypt(plaintext) RatchetMessage
        +decrypt(msg) bytes
        +generate_x25519_keypair(sk, pk)
    }

    class ContentManager {
        +prepare_and_store_file(...) ContentProcessingResult
        +retrieve_and_reassemble(root_cid, addr, key) bytes
    }

    ICryptoEngine <|-- StandardCryptoEngine
    HDWallet --> Bip39
    HDWallet --> Slip0010Ed25519
    WalletBlockchainScanner --> HDWallet
    DoubleRatchetSession ..> StandardCryptoEngine : CSPRNG & AEAD
    ContentManager ..> StandardCryptoEngine : CSPRNG & SHA256
```

---

## 5. Consensus, Fork Choice & Reorganization Model

### 5.1 Proof-of-Work Consensus (`PoWConsensusEngine`)
For each block $B$ at height $H > 0$, validity requires:
1. **Structural Integrity:** Valid `tx_id` hashes, unique `tx_id`s within the block (preventing `CVE-2012-2459` duplicate-leaf malleability), valid `merkle_root`, and `SHA256(header.serialize()) == block_hash`.
2. **Temporal Bounds:** $\text{Timestamp}(B_{\text{parent}}) \le \text{Timestamp}(B) \le \text{Now} + 7200\text{s}$, preventing backward timestamps and future-timestamp difficulty suppression.
3. **Target Satisfaction:** $\text{LeadingZeroBits}(\text{block\_hash}) \ge \text{RequiredDifficulty}(H)$.
4. **Fork Choice & Reorganization:** Competing branches are evaluated by accumulated work up to `MAX_REORG_DEPTH = 100`. When a heavier valid branch triggers a reorganization, `NodeCoordinator` reconstructs a sandbox `AccountLedger` from the Lowest Common Ancestor (`LCA`), replays all branch blocks, atomically swaps ledger state, removes newly confirmed transactions, and returns non-conflicting reverted transactions to `Mempool`.

### 5.2 Proof-of-Authority Consensus (`PoAConsensusEngine`)
For permissioned DevNet and testing deployments, `PoAConsensusEngine` selects the scheduled proposer $V_{H \bmod k}$ and verifies:
* Parent block hash and height linkage (`B.height == parent.height + 1`).
* Ed25519 signature by the registered validator key over the index-0 proposer transaction.
* Header binding inside the signed payload (`BBUM_POA:<previous_hash>`), preventing post-signing header swaps or transaction injection.

---

## 6. Monetary Policy & Economic Model

BlockBum implements a fixed-cap, disinflationary emission curve inspired by Bitcoin, expressed in 6-decimal atomic units (`1 BUM = 1,000,000` atomic units):

$$\text{Subsidy}(H) = \left\lfloor \frac{50 \times 10^6}{2^{\lfloor H / 210{,}000 \rfloor}} \right\rfloor$$

| Parameter | Specification |
| :--- | :--- |
| **Maximum Supply (`MAX_BUM_SUPPLY`)** | `21,000,000 BUM` (`21,000,000,000,000` atomic units) |
| **Initial Block Reward** | `50.0 BUM` (`50,000,000` atomic units) |
| **Halving Interval** | `210,000` blocks |
| **Minimum Relay / Inclusion Fee** | `max(1,000, 10 * tx_bytes)` atomic units |
| **Transaction Fee Distribution** | `80%` (`8,000 bps`) to Block Proposer / `20%` (`2,000 bps`) to Community Treasury |
| **Treasury Address** | `bb1communitytreasury0000000000000000000000` (`bb1` compliant) |
| **Maximum Block Limits** | `1,000,000` bytes / `2,000` transactions per block |

---

## 7. Cryptographic Wallet, Standards Compatibility & Recovery

### 7.1 Ed25519 Verification Hardening
`StandardCryptoEngine::verify` enforces strict RFC 8032 canonical verification on top of Monocypher:
* Rejects non-canonical curve encodings ($y \ge 2^{255} - 19$) and non-canonical scalars ($s \ge L$).
* Rejects all 8 small-order torsion points on both public keys $A$ and signature commitments $R$, blocking identity-point signature forgery (`{0x01, 0...}`).
* Draws key entropy directly from OS CSPRNG (`BCryptGenRandom` on Windows, `/dev/urandom` on POSIX) and erases secrets via `crypto_wipe`.

### 7.2 Hierarchical Deterministic Key Tree (`BIP-39` + `SLIP-0010`)
* **Mnemonic Generation & Validation (`Bip39`):** 2048-word canonical English wordlist, SHA-256 checksum validation, 12/15/18/21/24-word support, optional passphrase, and 2,048-round `PBKDF2-HMAC-SHA512`.
* **Path Schema:** `m / 44' / 8888' / account' / change' / index'` using `SLIP-0010` Ed25519 hardened-only derivation (`index >= 0x80000000`). Non-hardened paths are explicitly rejected because Ed25519 clamped private keys do not support classical secp256k1 BIP-32 public-key child derivation.

### 7.3 Account-Based Rescanning (`WalletBlockchainScanner`)
Upon restoration from mnemonic on a fresh node, `WalletBlockchainScanner`:
1. Pre-derives external (`change = 0`) and internal (`change = 1`) lookahead windows across accounts up to `gap_limit`.
2. Scans archival blocks from height `0` or an authenticated `StateSnapshot` (`state_root` verified against block hash).
3. Discovers incoming transfers, outgoing spends (`amount + fee`, advancing sequential `nonce`), and block rewards, persisting incremental `RescanCheckpoint` state for crash-safe resumption and automatic reorg rewinding.

---

## 8. Encrypted Messaging & Content-Addressed Storage

* **Double Ratchet Messaging (`DoubleRatchetSession`):** Generates ephemeral `X25519` keys from OS CSPRNG (`fill_os_csprng`), performs root/chain KDF stepping, enforces Poly1305 AEAD verification **before** committing ratchet state updates (preventing forged-packet desynchronization), and wipes ephemeral keys after use.
* **Encrypted Local History (`HistoryStore`):** Stores local conversations under `"BHS2"` framing with a fresh random 64-bit AEAD nonce on every disk save.
* **Content-Addressed Storage (`ContentManager` & `ContentStore`):** Encrypts each uploaded file with an independent random 256-bit key (`fill_os_csprng`), splits ciphertext into verified chunks (`cid_sha256_<hash>`), validates `cid` characters against path traversal, and rejects AEAD authentication failures without zero-padding.

---

## 9. Security Verification & Empirical Performance

### 9.1 Test Environment
* **Hardware:** `11th Gen Intel(R) Core(TM) i5-1135G7 @ 2.40GHz` (4 cores / 8 logical CPUs), `7.74 GB` RAM
* **Operating System & Compiler:** Windows 11 `10.0.26300`, WinLibs `GCC 16.2.0` (`-O3 -std=c++20`)

### 9.2 Automated & Adversarial Verification Results (`c1df1ce`)
* **Unit & Integration Suite (`blockbum_tests.exe`):** **`128 / 128 PASSED`** across 22 suites (`8,206 ms`).
* **Adversarial & Fuzzing Harness (`adversarial_audit_fixed.exe`):**
  * **Mutation Fuzzing:** `50,000` random mutations across transactions, blocks, and P2P frames handled with `0` crashes (`101,254` exceptions caught safely).
  * **Exploit Regression Checks:** Wire `0xFFFFFFFF` OOM bomb blocked; Ed25519 identity-point signature forgery rejected; duplicate-tx blocks rejected; height-0 genesis reset rejected; PoA header-swap hijack rejected; Year-2100 PoW retarget suppression blocked; Ratchet predictable key check failed (`FALSE`); CAS keystream reuse eliminated; malformed hex/0-byte tx deserialization rejected; `COMMUNITY_TREASURY_ADDRESS` validated (`TRUE`).
  * **Live Multi-Node TCP Sync:** Dual-node loopback test (`127.0.0.1:19000` → `19001`) synced a fresh node from genesis to height `#2` with matching tip hash and `[VALID]` full-chain verification.

### 9.3 Measured Throughput Benchmarks

| Operation | Workload | Measured Time | Result / Throughput |
| :--- | :--- | ---: | :--- |
| **Ed25519 Signing** | `2,000` transactions | `669.75 ms` | `2,986.17 tx/s` |
| **Ed25519 Verification** | `2,000` transactions | `1,334.15 ms` | `1,499.08 tx/s` |
| **Merkle Root** | `2,000` transactions | `8.78 ms` | `2,000` leaves |
| **Mempool Ingestion** | `2,000` valid transactions | `1,835.58 ms` | `2,000 / 2,000` accepted |
| **BlockAssembler Template** | `2,000` txs (`548,119 B`) | `1,769.84 ms` | Full block built |
| **NodeCoordinator Commit** | `2,001` txs (incl. coinbase) | `1,560.74 ms` | `invariants=VALID` |
| **HD Wallet Rescan** | `100` blocks (3 accounts × gap 10) | `43.08 ms` | `ledger_match=TRUE` |
| **FileStorageEngine Flush** | `200` sequential `1 KB` `put()`s | `7,520.78 ms` | `"BBDB"` CRC + atomic rename |

---

## 10. Conclusion & Pre-Launch Scope Note

BlockBum demonstrates that an account-based Proof-of-Work cryptocurrency, deterministic `SLIP-0010` Ed25519 recovery, and forward-secret encrypted messaging can operate cohesively inside a single C++20 protocol implementation.

**Pre-Launch Operational Disclosures:** Prior to open Mainnet genesis with public economic value, operators and contributors should complete three remaining operational milestones documented in `docs/PHASE22_MAINNET_SECURITY_AUDIT_REPORT.md`: (1) wire the Qt/Desktop/Web/Mobile UI shells from local simulation state to live `blockbum_node` JSON-RPC and `HDWallet` backends, (2) provision offline/HSM Release Authority keys and commercial Windows/macOS code-signing certificates alongside `release/sbom.cdx.json`, and (3) complete a multi-VPS public Testnet soak and independent third-party human security audit.

---

## References
1. S. Nakamoto, *"Bitcoin: A Peer-to-Peer Electronic Cash System,"* 2008.
2. S. Josefsson & I. Liusvaara, *"Edwards-Curve Digital Signature Algorithm (EdDSA) — RFC 8032,"* 2017.
3. M. Palatinus, P. Rusnak, A. Voisine, S. Bowe, *"BIP-39: Mnemonic code for generating deterministic keys,"* 2013.
4. SatoshiLabs, *"SLIP-0010: Universal private key derivation from master private key,"* 2016.
5. T. Perrin & M. Marlinspike, *"The Double Ratchet Algorithm,"* 2016.
6. BlockBum Protocol Specifications (`docs/protocol/v1/`, `docs/CONSENSUS_DECISION.md`, `docs/PHASE22_MAINNET_SECURITY_AUDIT_REPORT.md`).
