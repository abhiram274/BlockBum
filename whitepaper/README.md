# BlockBum Technical Whitepaper

This directory contains the formal technical whitepaper, rendered vector architecture diagrams, and version metadata for the **BlockBum Network** — a decentralized peer-to-peer digital currency (`BUM`), end-to-end encrypted communication network, and content-addressed storage protocol built in C++20.

---

## Contents

| Artifact | Description |
| :--- | :--- |
| [BlockBum-Technical-Whitepaper.pdf](./BlockBum-Technical-Whitepaper.pdf) | Full formatted technical whitepaper (architecture, transaction lifecycle, UML class models, PoW/PoA consensus, monetary policy, `BBW2` HD wallet recovery, E2EE/CAS, and pre-launch verification). |
| [VERSION.md](./VERSION.md) | Component versions, protocol compatibility identifiers, cryptographic parameters, and whitepaper revision log. |
| [diagrams/01-system-architecture.svg](./diagrams/01-system-architecture.svg) | Layered system architecture across CLI/RPC/Qt/Electron clients, `NodeCoordinator`, consensus, storage, and `BBW2` vault subsystems ([source](./diagrams/01-system-architecture.mmd)). |
| [diagrams/02-transaction-lifecycle.svg](./diagrams/02-transaction-lifecycle.svg) | End-to-end sequence diagram from `WalletVault` signing and `Mempool` admission to `BlockAssembler`, PoW mining, and atomic `AccountLedger` settlement ([source](./diagrams/02-transaction-lifecycle.mmd)). |
| [diagrams/03-core-consensus-uml.svg](./diagrams/03-core-consensus-uml.svg) | UML class model for `Transaction`, `Block`, `NodeCoordinator`, `Mempool`, `BlockAssembler`, `AccountLedger`, `Blockchain`, `IConsensusEngine`, and `RpcServer` ([source](./diagrams/03-core-consensus-uml.mmd)). |
| [diagrams/04-wallet-vault-recovery-uml.svg](./diagrams/04-wallet-vault-recovery-uml.svg) | UML class model for `WalletVault` (`BBW2`), `HDWallet`, `Bip39`, `Slip0010Ed25519`, `WalletBlockchainScanner`, `DoubleRatchetSession`, and `ContentManager` ([source](./diagrams/04-wallet-vault-recovery-uml.mmd)). |

---

## Version Summary

* **Whitepaper Version:** `1.1.0` (`2026-12-28`)
* **Author:** Abhiram (Founder, BlockBum Network)
* **BlockBum Core (`blockbum_node`):** `0.1.0` ([CMakeLists.txt](../CMakeLists.txt))
* **Desktop Client & Release Manifest:** `0.2.0` ([client/desktop/package.json](../client/desktop/package.json), [release/update.json](../release/update.json))
* **TypeScript SDK (`@blockbum/sdk`):** `1.0.0` ([sdk/typescript/package.json](../sdk/typescript/package.json))
* **Protocol Standard:** `v1.0.0` (`BBUM/1.0`, `RPC/2.0`, Magic `0x4D554242` — [docs/protocol/v1/](../docs/protocol/v1/README.md))
* **Encrypted Vault Container:** `BBW2` `v1` (`Argon2id` + `XChaCha20-Poly1305` AEAD, `SLIP-0010` Ed25519 `m/44'/8888'/account'/change'/index'`)

See [VERSION.md](./VERSION.md) for the complete version matrix and cryptographic constants.

---

## Architecture Diagrams

### 1. System Architecture
![BlockBum Layered System Architecture](./diagrams/01-system-architecture.svg)

### 2. Transaction Lifecycle (Wallet to Confirmed Block)
![BlockBum Transaction Lifecycle Sequence](./diagrams/02-transaction-lifecycle.svg)

### 3. Core Blockchain, Consensus & RPC Class Model
![BlockBum Core and Consensus UML](./diagrams/03-core-consensus-uml.svg)

### 4. Encrypted Vault, HD Wallet Recovery & E2EE/CAS Class Model
![BlockBum Wallet Vault and E2EE UML](./diagrams/04-wallet-vault-recovery-uml.svg)

---

## Related Repository Documentation

* [System Architecture Overview](../docs/ARCHITECTURE.md)
* [Blockchain Core Specification](../docs/BLOCKCHAIN_CORE_SPECIFICATION.md)
* [Consensus Decision Document](../docs/CONSENSUS_DECISION.md)
* [Block Production & HD Wallet Specification](../docs/BLOCK_PRODUCTION_AND_HD_WALLET.md)
* [Protocol v1 Specification & Test Vectors](../docs/protocol/v1/README.md)
* [Mainnet Security Audit & Readiness Report](../docs/MAINNET_SECURITY_AUDIT_REPORT.md)
