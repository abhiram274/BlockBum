# BlockBum Whitepaper & Software Version Information

**Whitepaper Document Version:** `1.1.0`  
**Publication Date:** `2026-12-28`  
**Author:** Abhiram (Founder, BlockBum Network)  
**Repository Baseline Commit:** `96e147f`

---

## Component & Protocol Versions

| Component | Version / Format | Source of Truth | Notes |
| :--- | :--- | :--- | :--- |
| **BlockBum Core (`blockbum_node`)** | `0.1.0` | `CMakeLists.txt`, `include/blockbum/version.hpp.in` | C++20 reference node, Mempool, PoW/PoA consensus, `RpcHttpServer` |
| **Desktop Application & Release Manifest** | `0.2.0` | `client/desktop/package.json`, `release/update.json`, `src/qt/main.cpp` | Electron (`client/desktop`) & native Qt (`src/qt`) clients |
| **TypeScript SDK (`@blockbum/sdk`)** | `1.0.0` | `sdk/typescript/package.json` | BIP-39 + SLIP-0010 Ed25519 client key derivation & RPC helpers |
| **Wire & Protocol Standard** | `v1.0.0` (`BBUM/1.0`, `RPC/2.0`) | `docs/protocol/v1/README.md`, `release/update.json` | Magic `0x4D554242`, JSON-RPC 2.0 + REST `/api/v1/*` |
| **Encrypted HD Wallet Vault** | `BBW2` Format `v1` | `src/crypto/include/blockbum/crypto/wallet_vault.hpp` | Argon2id (64 MiB, 3 passes, 1 lane) + XChaCha20-Poly1305 AEAD |
| **Legacy Keystore Migration Format** | `BBWL` | `src/crypto/include/blockbum/crypto/wallet.hpp` | Stream/nonce-framed legacy keypairs imported non-destructively into `BBW2` |

---

## Cryptographic & Consensus Parameters

| Parameter | Value |
| :--- | :--- |
| **Native Currency Unit** | `1 BUM = 1,000,000` atomic units (6 decimals) |
| **Maximum Supply Cap** | `21,000,000 BUM` (`21,000,000,000,000` atomic units) |
| **Initial Block Subsidy & Halving** | `50.0 BUM`, halving every `210,000` blocks |
| **Block Limits** | `1,000,000` bytes / `2,000` transactions per block |
| **Fee Split** | `80%` Block Proposer / `20%` Community Treasury (`bb1communitytreasury0000000000000000000000`) |
| **HD Derivation Standard** | BIP-39 (12/24-word English) + SLIP-0010 Ed25519 `m/44'/8888'/account'/change'/index'` |
| **Address Encoding** | `bb1` + first 40 hex characters of 32-byte Ed25519 public key |
| **Cryptographic Primitives** | Monocypher (Ed25519 strict RFC 8032, X25519, Argon2id, XChaCha20-Poly1305), PicoSHA2 |

---

## Revision History

| Whitepaper Version | Date | Summary |
| :--- | :--- | :--- |
| `1.0.0` | `2026-12-21` | Initial technical paper covering core PoW/PoA consensus, transaction lifecycle, UML models, Double Ratchet E2EE, and CAS. |
| `1.1.0` | `2026-12-28` | Organized into `whitepaper/`, added `BBW2` Argon2id + XChaCha20-Poly1305 vault, `RpcHttpServer`, `135/135` GTest & 4/4 CI verification, vector diagrams, and version manifest. |
