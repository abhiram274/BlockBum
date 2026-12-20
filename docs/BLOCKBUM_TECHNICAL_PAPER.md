# BlockBum: A Decentralized Cryptocurrency and End-to-End Encrypted Communication Protocol

**Author / Founder:** Abhiram  
**Protocol Version:** v1 (`BlockBum Core v0.2.0`)  
**Repository Baseline:** Commit `c1df1ce`  
**Date:** December 20, 2026

---

## Abstract

BlockBum is a C++20 peer-to-peer digital currency (`BUM`) and decentralized encrypted communication network. Rather than separating value transfer from private messaging, BlockBum integrates an account-based Proof-of-Work ledger, deterministic hierarchical wallets (`BIP-39` + `SLIP-0010` Ed25519), a Double Ratchet messaging layer, and Content-Addressed Storage (`CAS`) into a unified node architecture. This paper specifies the BlockBum protocol, its consensus and monetary rules, cryptographic wallet recovery model, security hardening (`Phases 0–22`), and verified performance characteristics ahead of Mainnet launch.

---

## 1. Introduction & Design Goals

Traditional cryptocurrency networks focus exclusively on financial settlement, leaving communities and peer-to-peer coordination dependent on centralized messaging servers. BlockBum addresses both layers under a single cryptographic identity model:

1. **Permissionless Value Settlement:** Nakamoto-style SHA-256 Proof-of-Work (`PoWConsensusEngine`) on Mainnet, paired with an account-based state machine (`AccountLedger`) enforcing strict sequential nonces and balance conservation.
2. **Deterministic Identity & Recovery:** `BIP-39` 12/24-word mnemonics paired with hardened-only `SLIP-0010` Ed25519 derivation (`m/44'/8888'/account'/change'/index'`) and native `bb1...` addresses.
3. **Private Communication & Distributed Content:** X25519/Ed25519 Double Ratchet sessions, `ChaCha20-Poly1305` AEAD encryption, blinded relay mailboxes, and chunked Content-Addressed Storage (`CAS`).
4. **Zero-Trust Verification:** Independent full nodes validate every block, transaction signature, coinbase reward, fee split, and PoW difficulty constraint locally before updating canonical chain state.

---

## 2. System Architecture

BlockBum is organized into modular C++20 core libraries and cross-platform client interfaces:

* **Core Consensus & Ledger (`src/core`):** `Blockchain`, `AccountLedger`, `Mempool`, `BlockAssembler`, `PoWBlockProducer` / `PoABlockProducer`, `NodeCoordinator`, `WalletBlockchainScanner`, `EconomicModel`, `RpcServer`, and `TestnetFaucet`.
* **Cryptography (`src/crypto`):** `StandardCryptoEngine` (Monocypher Ed25519 with strict RFC 8032 canonical and low-order torsion checks), `Bip39`, `Slip0010Ed25519`, `HDWallet`, and `E2EEncryptionEngine` (`X25519` + `ChaCha20-Poly1305`).
* **P2P Networking & Persistence (`src/network`, `src/storage`):** Dual-stack IPv4/IPv6 `TcpNetworkTransport`, `WireProtocol`, `PeerAddressBook`, `NodeSyncManager`, and integrity-checksummed `FileStorageEngine` (`BBDB` envelope).
* **Messaging, Community & Storage (`src/messaging`, `src/content`, `src/community`):** `DoubleRatchetSession`, `HistoryStore`, `RelayMailbox`, `ContentManager`, `ContentStore`, and `CommunityService`.
* **Clients & SDKs (`src/node`, `src/qt`, `client/*`, `sdk/typescript`):** Production `blockbum_node` CLI/P2P daemon, TypeScript SDK, and desktop/mobile/web client shells.

---

## 3. Consensus & Block Production Pipeline

### 3.1 Dual Consensus Architecture
* **Mainnet (`PoWConsensusEngine`):** Uses SHA-256 Proof-of-Work (`count_leading_zero_bits(block_hash) >= target_bits`), cumulative chainwork fork choice, future-timestamp bounds (`<= now + 7200s`), monotonic parent timestamp ordering (`block.timestamp >= parent.timestamp`), and `MAX_REORG_DEPTH = 100`.
* **DevNet (`PoAConsensusEngine`):** Deterministic round-robin proposer schedule (`height % validators.size()`) with Ed25519 validator signatures bound to `BBUM_POA:<previous_hash>` in the index-0 proposer transaction.

### 3.2 Mempool & Automated Block Assembly
1. **Mempool (`Mempool`):** Validates `version == 1`, `bb1[0-9a-z]` format and `sender_pubkey` ownership (`bb1` + first 40 hex chars of `sender_pubkey`), SHA-256 `tx_id` integrity, strict RFC 8032 Ed25519 signature, size-based minimum fee (`max(1000, bytes * 10)`), sequential nonce bounds (`max_nonce_gap = 64`), cumulative confirmed spend, and fee-rate eviction (`max_transactions = 5,000`, `max_bytes = 16 MB`).
2. **Deterministic Selection (`BlockAssembler`):** Selects valid pending transactions without manual intervention, respecting intra-block sequential nonce dependencies, CPFP ancestor fee-rate scoring, `MAX_BLOCK_SIZE_BYTES = 1,000,000`, and `MAX_BLOCK_TRANSACTIONS = 2,000`.
3. **Node Validation (`NodeCoordinator`):** Independently validates structural hashes, duplicate `tx_id` rejection, consensus rules along branch ancestors, sandboxed `AccountLedger::apply_block`, atomic fork reorganization, and `Mempool` reconciliation.

---

## 4. Monetary Policy & Token Economics

BlockBum enforces deterministic issuance in `AccountLedger` and `EconomicModel`:

| Parameter | Value | Description |
| :--- | :--- | :--- |
| **Base Unit** | `1 BUM = 1,000,000 atomic units` | 6-decimal fixed precision |
| **Maximum Supply Cap (`MAX_BUM_SUPPLY`)** | `21,000,000 BUM` (`21,000,000,000,000` atomic units) | Hard cap enforced during block reward & faucet minting |
| **Initial Block Subsidy** | `50 BUM` (`50,000,000` atomic units) | Genesis-era block reward |
| **Halving Interval** | `210,000 blocks` | Integer right-shift `50 BUM >> (height / 210,000)` |
| **Minimum Transaction Fee** | `max(1,000, 10 * tx_bytes)` atomic units | Anti-spam size-proportional fee floor |
| **Fee Split** | `80% Proposer / 20% Community Treasury` | `PROPOSER_FEE_SHARE_BPS = 8000`, `TREASURY_FEE_SHARE_BPS = 2000` |
| **Treasury Address** | `bb1communitytreasury0000000000000000000000` | Valid `bb1` format |

---

## 5. Cryptographic Identity, HD Wallets & Account Rescanning

### 5.1 Key Generation & Signature Verification
* **Curve & Signatures:** Ed25519 via Monocypher, hardened in `StandardCryptoEngine::verify` to reject non-canonical point encodings (`y >= 2^255 - 19`), non-canonical scalars (`s >= L`), and all 8 low-order torsion points (including the order-1 identity point `{0x01, 0...}`).
* **Randomness & Hygiene:** Uses OS CSPRNG (`BCryptGenRandom` on Windows, `/dev/urandom` on POSIX) and `crypto_wipe` across temporary seeds and locked wallet state.

### 5.2 Deterministic Derivation & Account Recovery
* **Mnemonic Standard (`BIP-39`):** Canonical 2048-word English wordlist, 12/15/18/21/24-word phrases with SHA-256 checksum validation, optional passphrase, and 2,048-iteration `PBKDF2-HMAC-SHA512`.
* **Key Tree (`SLIP-0010` Ed25519):** Master key via HMAC-SHA512 (`"ed25519 seed"`) and strict hardened-only derivation along `m/44'/8888'/account'/change'/index'` (non-hardened indices throw `std::invalid_argument`).
* **Account-Based Rescan (`WalletBlockchainScanner`):** Scans archival blocks from genesis or verified `StateSnapshot` checkpoints (`state_root`), discovers used external/internal addresses within configurable `gap_limit`, persists `RescanCheckpoint` for interrupted resume, rewinds on chain reorganizations, and verifies balances/nonces against `AccountLedger`.

---

## 6. Encrypted Communication & Content-Addressed Storage

* **Forward-Secret Messaging (`DoubleRatchetSession`):** X25519 Diffie-Hellman ratchets initialized from OS CSPRNG (`csprng_bytes`), HKDF-like chain-key stepping, skipped-key limits, and pre-AEAD state snapshots so forged ciphertexts roll back cleanly without desynchronizing sessions.
* **Authenticated History & Media (`HistoryStore`, `ContentManager`, `ContentStore`):** Per-upload random 256-bit symmetric keys (`fill_os_csprng`), per-save random 64-bit AEAD nonces (`BHS2` header), strict `cid` character allowlisting preventing path traversal, and strict SHA-256 chunk hash binding (`cid_sha256_<hash>`).

---

## 7. Security Audit & Benchmark Summary (Commit `c1df1ce`)

### 7.1 Measured Hardware & Test Conditions
* **CPU / RAM / OS:** `11th Gen Intel(R) Core(TM) i5-1135G7 @ 2.40GHz` (`4` cores / `8` logical CPUs), `7.74 GB` RAM, Windows 11 `10.0.26300`, WinLibs `GCC 16.2.0 -O3 -std=c++20`.
* **Unit Test Suite (`blockbum_tests.exe`):** **`128 / 128 PASSED`** (`8,206 ms`).
* **Adversarial & Stress Suite (`adversarial_audit_fixed.exe`):**
  * **Fuzzing:** `50,000` random mutations across transactions, blocks, and wire frames (`0` crashes, `101,254` exceptions handled).
  * **Verified Protections:** Wire `0xFFFFFFFF` OOM bomb blocked; Ed25519 identity-point forgery rejected; duplicate-tx block rejected; height-0 genesis reset rejected; PoA header-swap hijack rejected; Year-2100 PoW retarget drop blocked; Ratchet predictable RNG eliminated; CAS static key/nonce reuse eliminated; malformed `from_hex` / 0-byte pubkey-sig deserialization rejected; `COMMUNITY_TREASURY_ADDRESS` validated.
  * **2,000-Tx Full-Block Pipeline:** Sign `669.75 ms` (`2,986.17 tx/s`), Verify `1,334.15 ms` (`1,499.08 tx/s`), Merkle `8.78 ms`, Mempool ingest `1,835.58 ms` (`2,000` accepted), Template assembly `1,769.84 ms` (`548,119 B`), `NodeCoordinator` validation & commit `1,560.74 ms` (`invariants=VALID`).
  * **HD Wallet Rescan:** `100` blocks across 3 accounts × gap 10 in `43.08 ms` (`ledger_match=TRUE`).

---

## 8. Pre-Mainnet Release Checklist & Current Readiness

While the C++20 core node (`blockbum_node`), consensus pipeline, HD wallet recovery, and adversarial regression probes are operational, public Mainnet launch awaits the following operational milestones:

1. **Application Client Integration:** Connect the desktop (`src/qt`, `client/desktop`), web (`client/web`), and mobile (`client/mobile`) UI shells—currently operating as local interactive UI mockups—directly to live `blockbum_node` JSON-RPC and `HDWallet` keystores.
2. **Release Signing & Infrastructure:** Provision offline/HSM Release Authority keys (replacing the DevNet placeholder noted in `docs/REPRODUCIBLE_BUILDS.md`), configure Windows Authenticode and macOS Developer ID signing in `tauri.conf.json`, and verify reproducible multi-party builds alongside `release/sbom.cdx.json`.
3. **External Security Audit & Public Testnet Soak:** Complete an independent third-party human security audit and multi-VPS public Testnet soak prior to cutting the Mainnet genesis block.
