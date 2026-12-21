# BlockBum: Peer-to-Peer Digital Cash and Private Encrypted Communication

**Author:** Abhiram (Founder, BlockBum Network)  
**Edition:** Pre-Launch Protocol Paper (`BlockBum Core v0.2.0` / `c1df1ce`)  
**Date:** December 21, 2026

---

## Abstract

BlockBum is an open-source peer-to-peer digital currency (`BUM`) and encrypted communication network built in C++20. Most blockchains handle payments well enough, yet still force their users back onto centralized chat apps and cloud storage whenever they want to talk or share files. BlockBum brings value transfer, encrypted messaging, and content-addressed file sharing together under one cryptographic identity. Every user generates a single `BIP-39` mnemonic and `SLIP-0010` Ed25519 key tree (`bb1...` addresses), which simultaneously powers account-based Proof-of-Work transactions, Double Ratchet end-to-end encrypted messaging, and chunked Content-Addressed Storage (`CAS`). This paper walks through why BlockBum was built, how a transaction moves from a wallet to a confirmed block, how the core software components fit together, and what real-world benchmarks the node achieves before launch.

---

## 1. Why BlockBum Exists

### 1.1 The Gap in Today's Crypto Networks
If you look closely at how crypto communities actually operate, there is an obvious mismatch:

1. **Money is decentralized, but communication isn't.** People hold coins on a trustless blockchain, then coordinate trades, governance, and group chats on centralized servers that can ban accounts, leak metadata, or go offline.
2. **File sharing depends on trusted hosts.** Even when communities pay for storage or media on-chain, the files themselves usually sit on unencrypted or centralized servers.
3. **Too many keys to manage.** Expecting everyday users to back up one seed for coins, another key for encrypted chat, and separate credentials for storage leads to mistakes and lost accounts.

### 1.2 What BlockBum Is Built For
BlockBum solves those problems with one C++20 core protocol:
* **Digital Cash (`BUM`):** Fast account-based payments (`1 BUM = 1,000,000` atomic units) with predictable size-based fees, strict nonce ordering against replay attacks, and a hard cap of `21,000,000 BUM`.
* **Private Communities & Direct Chat:** Forward-secret `X25519` Double Ratchet messaging (`DoubleRatchetSession`) and encrypted local chat logs (`HistoryStore`) using the same cryptographic identity model.
* **Trustless Media Storage (`CAS`):** Files are encrypted locally with a fresh random key per upload, split into SHA-256 verified chunks (`cid_sha256_<hash>`), and stored without trusting the storage peer.
* **Simple Single-Phrase Recovery:** One 12-word or 24-word `BIP-39` phrase deterministically restores every derived address, transaction history, and balance by rescanning the blockchain.

---

## 2. How the System Is Structured

BlockBum keeps consensus, wallet cryptography, networking, and storage cleanly separated. Clients and UIs never invent their own rules—everything authoritative runs inside the C++20 node (`NodeCoordinator`).

```mermaid
flowchart TB
    subgraph L1["1. User & Application Layer"]
        direction LR
        CLI["blockbum_node CLI"]
        RPC["RpcServer (JSON-RPC 2.0)"]
        SDK["TypeScript SDK & Client Apps"]
    end

    subgraph L2["2. Core Node Pipeline (NodeCoordinator)"]
        direction LR
        MP["Mempool (Validate Tx)"]
        BA["BlockAssembler (Select Txs)"]
        BP["BlockProducer (PoW / PoA)"]
        AL["AccountLedger (Balances & Nonces)"]
        BC["Blockchain (Fork Choice)"]
    end

    subgraph L3["3. Network, Storage & Crypto"]
        direction LR
        P2P["NodeSyncManager & Dual-Stack TCP"]
        FS["FileStorageEngine (BBDB + CRC)"]
        HD["HDWallet (BIP-39 / SLIP-0010)"]
        E2EE["DoubleRatchet & CAS Storage"]
    end

    CLI --> MP
    RPC --> MP
    SDK --> RPC
    MP --> BA --> BP --> BC
    BC --> AL
    BC --> FS
    P2P <--> BC
    HD --> MP
    HD --> E2EE
```

Three design rules hold this architecture together:
1. **Miners don't hand-pick transactions.** `BlockAssembler` automatically chooses valid, highest-value transactions from `Mempool`, and `PoWBlockProducer` / `PoABlockProducer` simply seal whatever template it produces.
2. **State changes are all-or-nothing.** `AccountLedger::apply_block` clones the ledger into a sandbox first. If even one signature, nonce, or coinbase reward is wrong, the whole block is discarded with zero side effects.
3. **Every node verifies for itself.** Incoming blocks and transactions over P2P are checked independently by `NodeCoordinator`—peers are never trusted on faith.

---

## 3. How a Transaction Works (From Wallet to Confirmed Block)

BlockBum uses an **account-based model** (similar to Ethereum's balance + nonce model rather than Bitcoin's UTXOs), which keeps wallet state, nonce tracking, and historical rescans simple and fast.

Every `Transaction` contains:
* `sender` (`bb1` + first 40 hex chars of `sender_pubkey`) and `recipient` (`bb1...`)
* `amount` and `fee` (in atomic units, with `fee >= max(1000, tx_bytes * 10)`)
* `nonce` (strictly `confirmed_nonce + 1` so old transactions can never be replayed)
* `sender_pubkey` (32-byte Ed25519 key), `signature` (64-byte RFC 8032 signature), and `tx_id` (SHA-256 hash)

### Step-by-Step Lifecycle

```mermaid
sequenceDiagram
    participant W as Sender Wallet
    participant M as Mempool
    participant N as P2P Sync
    participant A as BlockAssembler
    participant P as PoW Miner
    participant C as NodeCoordinator
    participant L as AccountLedger

    W->>W: Derive key & set nonce = confirmed + 1
    W->>W: Sign tx with Ed25519
    W->>M: submit_transaction(tx)
    M->>M: Check bb1 address, fee, signature, nonce, balance
    M-->>W: Accepted (tx_id)
    C->>N: Gossip tx to peers

    A->>M: Pull pending transactions
    A->>A: Sort by CPFP fee rate & sequential nonces
    A-->>P: BlockTemplate (coinbase + txs + merkle_root)
    P->>P: Solve SHA-256 PoW (leading_zeros >= target_bits)
    P->>C: submit_block(mined_block)

    C->>C: Check parent hash, Merkle root, duplicate txs, PoW
    C->>L: apply_block(mined_block)
    L->>L: Debit sender, credit recipient, split fees 80/20
    L-->>C: State committed
    C->>M: Evict confirmed txs & revalidate pool
    C->>N: Broadcast block to network
```

1. **Signing & Admission:** Your wallet signs the transaction locally and sends it to `Mempool`, which verifies the Ed25519 signature, checks that you have enough confirmed balance across all your pending transactions, and shares it with connected peers.
2. **Automatic Selection:** `BlockAssembler` scans `Mempool`, groups transactions by sender nonce, handles chained intra-block spends (for example, Alice's nonce 2 spending funds unlocked by nonce 1), and packs up to `1,000,000` bytes / `2,000` transactions into a `BlockTemplate`.
3. **Sealing & Confirmation:** `PoWBlockProducer` hashes the 92-byte header (cycling `extra_nonce` in the coinbase payload when needed) until it meets the difficulty target, then submits the block to `NodeCoordinator`, which updates balances atomically and clears confirmed transactions from `Mempool`.

---

## 4. Core Software Model (UML Class Diagrams)

### 4.1 Blockchain, Consensus & Ledger Classes

```mermaid
classDiagram
    direction TB

    class Transaction {
        +uint32 version
        +string sender
        +string recipient
        +uint64 amount
        +uint64 fee
        +uint64 nonce
        +Hash256 tx_id
        +serialize_for_id() bytes
        +deserialize(d) Transaction
    }

    class Block {
        +BlockHeader header
        +vector~Transaction~ transactions
        +Hash256 block_hash
        +serialize() bytes
        +deserialize(d) Block
    }

    class BlockHeader {
        +uint32 version
        +uint64 height
        +Hash256 previous_hash
        +Hash256 merkle_root
        +uint64 timestamp
        +uint64 nonce
    }

    class NodeCoordinator {
        +submit_transaction(tx)
        +create_block_template(opts)
        +assemble_produce_and_submit(opts)
        +submit_block(block)
        +rebuild_ledger_from_canonical_chain()
    }

    class Mempool {
        +submit_transaction(tx, ledger, crypto)
        +remove_confirmed(txs)
        +revalidate_against_ledger(ledger, crypto)
        +get_pending_entries()
    }

    class BlockAssembler {
        +create_block_template(...) BlockAssemblyResult
    }

    class AccountLedger {
        +get_balance(addr) uint64
        +get_nonce(addr) uint64
        +apply_block(block, crypto, proposer) bool
        +verify_state_invariants() bool
    }

    class Blockchain {
        +validate_block(block, prev) ValidationResult
        +add_block_with_fork_choice(block, consensus)
    }

    class IConsensusEngine {
        <<interface>>
        +validate_block_consensus(block, parent) bool
        +calculate_block_work(header) uint64
    }

    Block *-- BlockHeader
    Block *-- Transaction
    NodeCoordinator --> Mempool
    NodeCoordinator --> BlockAssembler
    NodeCoordinator --> AccountLedger
    NodeCoordinator --> Blockchain
    NodeCoordinator --> IConsensusEngine
```

### 4.2 Wallet, Recovery & Encrypted Messaging Classes

```mermaid
classDiagram
    direction TB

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

    class HDWallet {
        +create_new(words, pass, out_mnemonic)
        +restore_from_mnemonic(mnemonic, pass)
        +derive_address(acct, chg, idx)
        +sign_transaction(tx, addr, crypto) bool
        +lock()
    }

    class Bip39 {
        +generate_mnemonic(words) string
        +validate_mnemonic(phrase) Result
        +mnemonic_to_seed(phrase, pass) bytes64
    }

    class Slip0010Ed25519 {
        +master_from_seed(seed) ExtendedKey
        +derive_path(seed, path) ExtendedKey
        +derive_address(pubkey) string
    }

    class WalletBlockchainScanner {
        +rescan(chain, wallet, opts) RescanResult
        +load_checkpoint(key) bool
        +verify_against_ledger(ledger) bool
    }

    class DoubleRatchetSession {
        +encrypt(plaintext) RatchetMessage
        +decrypt(msg) bytes
        +generate_x25519_keypair(sk, pk)
    }

    class ContentManager {
        +prepare_and_store_file(...) Result
        +retrieve_and_reassemble(cid, addr, key)
    }

    ICryptoEngine <|-- StandardCryptoEngine
    HDWallet --> Bip39
    HDWallet --> Slip0010Ed25519
    WalletBlockchainScanner --> HDWallet
    DoubleRatchetSession ..> StandardCryptoEngine : CSPRNG and AEAD
    ContentManager ..> StandardCryptoEngine : CSPRNG and SHA256
```

---

## 5. Consensus, Fork Choice & Reorganization

### 5.1 Mainnet Proof-of-Work (`PoWConsensusEngine`)
Every non-genesis block must clear four checks before entering the active chain:
1. **Clean Structure:** Valid transaction hashes, no duplicate `tx_id`s inside the same block (closing `CVE-2012-2459` Merkle malleability), matching `merkle_root`, and valid `block_hash`.
2. **Timestamp Guard:** $\text{Timestamp}(B_{\text{parent}}) \le \text{Timestamp}(B) \le \text{Now} + 7200\text{s}$ so miners cannot backdate blocks or push timestamps into the future to game difficulty retargets.
3. **Proof-of-Work Target:** $\text{LeadingZeroBits}(\text{block\_hash}) \ge \text{RequiredDifficulty}(H)$.
4. **Safe Chain Reorganizations:** If a competing branch accumulates more valid work (within `MAX_REORG_DEPTH = 100`), `NodeCoordinator` rebuilds a fresh sandbox `AccountLedger` from the common ancestor, validates every block on the new branch, atomically swaps state, and returns unconfirmed transactions back to `Mempool`.

### 5.2 DevNet Proof-of-Authority (`PoAConsensusEngine`)
For fast local testing and permissioned DevNets, `PoAConsensusEngine` rotates block proposers round-robin (`height % validators.size()`) and requires an Ed25519 validator signature over a payload bound directly to `BBUM_POA:<previous_hash>`, stopping post-signing header swaps.

---

## 6. Monetary Policy & Fee Economics

BlockBum follows a fixed-cap emission schedule inspired by Bitcoin, using 6 decimal places (`1 BUM = 1,000,000` atomic units):

$$\text{Subsidy}(H) = \left\lfloor \frac{50 \times 10^6}{2^{\lfloor H / 210{,}000 \rfloor}} \right\rfloor$$

| Policy Rule | Setting | Why It Matters |
| :--- | :--- | :--- |
| **Hard Supply Cap** | `21,000,000 BUM` (`21,000,000,000,000` atomic units) | Enforced in both `AccountLedger` and `TestnetFaucet` |
| **Initial Block Reward** | `50.0 BUM` (`50,000,000` atomic units) | Fair distribution to PoW block producers |
| **Halving Schedule** | Every `210,000` blocks | Predictable, disinflationary issuance |
| **Minimum Fee** | `max(1,000, 10 * tx_bytes)` atomic units | Prevents zero-fee mempool spam |
| **Fee Split** | `80%` Proposer / `20%` Community Treasury | Funds ongoing ecosystem maintenance |
| **Treasury Address** | `bb1communitytreasury0000000000000000000000` | Valid `bb1` format accepted by `Mempool` |
| **Block Limits** | `1,000,000` bytes / `2,000` transactions | Keeps validation fast on consumer hardware |

---

## 7. Cryptographic Keys, HD Wallets & Recovery

* **Hardened Ed25519 Verification:** `StandardCryptoEngine::verify` enforces strict RFC 8032 canonical encodings ($y < 2^{255} - 19$ and $s < L$) and blocks all 8 low-order torsion points, eliminating identity-point signature forgery (`{0x01, 0...}`). Seeds are drawn from the OS CSPRNG (`BCryptGenRandom` on Windows, `/dev/urandom` on POSIX) and wiped from memory via `crypto_wipe`.
* **BIP-39 + SLIP-0010 Derivation:** Wallets generate 12-word or 24-word English mnemonics with SHA-256 checksums, optional passphrases, and 2,048-round `PBKDF2-HMAC-SHA512`, then derive keys strictly along hardened paths `m / 44' / 8888' / account' / change' / index'`. Non-hardened paths are rejected by design.
* **Account-Based Blockchain Rescan (`WalletBlockchainScanner`):** Restoring a wallet on a clean machine automatically scans archival blocks (or verified `StateSnapshot` checkpoints), discovers used external and internal addresses within `gap_limit`, reconstructs exact balances and sequential nonces, and handles chain reorgs cleanly.

---

## 8. Encrypted Messaging & Content-Addressed Storage

* **Double Ratchet Chat (`DoubleRatchetSession`):** Ephemeral `X25519` keys come directly from the OS CSPRNG, and Poly1305 AEAD verification must pass *before* advancing ratchet state—so forged packets cannot desynchronize a chat session.
* **Encrypted Chat History (`HistoryStore`):** Saved under `"BHS2"` framing with a fresh random 64-bit nonce on every write.
* **Content-Addressed Storage (`ContentManager` & `ContentStore`):** Each uploaded file gets its own random 256-bit key, chunks are bound to `cid_sha256_<hash>` (preventing path traversal and hash substitution), and corrupted decryptions fail explicitly instead of padding zeros.

---

## 9. Testing, Security Verification & Benchmarks

All measurements below were recorded on commit `c1df1ce` using an `11th Gen Intel Core i5-1135G7 @ 2.40GHz` (4 cores / 8 threads, `7.74 GB` RAM, Windows 11 `10.0.26300`, WinLibs `GCC 16.2.0 -O3 -std=c++20`):

* **Automated Unit Suite (`blockbum_tests.exe`):** **`128 / 128 PASSED`** across 22 suites (`8,206 ms`).
* **Adversarial & Fuzz Testing (`adversarial_audit_fixed.exe`):**
  * Handled `50,000` random byte mutations across transactions, blocks, and P2P packets with `0` crashes (`101,254` exceptions caught cleanly).
  * Verified rejection of `0xFFFFFFFF` OOM allocation bombs, identity-point Ed25519 signatures, duplicate-tx blocks, height-0 genesis resets, PoA header hijacks, Year-2100 PoW retarget suppression, predictable Ratchet keys, static CAS keystream reuse, and malformed hex/tx deserialization.
* **Live 2-Node TCP Sync:** A fresh node connected to a local seed (`127.0.0.1:19000` → `19001`), synced from genesis to height `#2`, and passed full `[VALID]` chain verification.

| Benchmark | Workload | Measured Time | Outcome |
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

## 10. Conclusion & Pre-Launch Milestones

BlockBum shows that a single C++20 codebase can deliver Bitcoin-inspired Proof-of-Work settlement alongside deterministic `SLIP-0010` Ed25519 recovery, forward-secret chat, and encrypted content storage.

**Before Public Mainnet Genesis:** As documented in `docs/PHASE22_MAINNET_SECURITY_AUDIT_REPORT.md`, three operational steps remain ahead of public Mainnet launch: (1) wiring the desktop, web, and mobile UI shells from local simulation state to live `blockbum_node` JSON-RPC and `HDWallet` backends, (2) provisioning offline/HSM release signing keys and commercial Windows/macOS codesigning certificates alongside `release/sbom.cdx.json`, and (3) completing a multi-VPS public Testnet soak and an independent third-party human security audit.

---

## References
1. S. Nakamoto, *"Bitcoin: A Peer-to-Peer Electronic Cash System,"* 2008.
2. S. Josefsson & I. Liusvaara, *"Edwards-Curve Digital Signature Algorithm (EdDSA) — RFC 8032,"* 2017.
3. M. Palatinus, P. Rusnak, A. Voisine, S. Bowe, *"BIP-39: Mnemonic code for generating deterministic keys,"* 2013.
4. SatoshiLabs, *"SLIP-0010: Universal private key derivation from master private key,"* 2016.
5. T. Perrin & M. Marlinspike, *"The Double Ratchet Algorithm,"* 2016.
6. BlockBum Core Specifications (`docs/protocol/v1/`, `docs/CONSENSUS_DECISION.md`, `docs/PHASE22_MAINNET_SECURITY_AUDIT_REPORT.md`).
