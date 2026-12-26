#include "blockbum/version.hpp"
#include "blockbum/core/types.hpp"
#include "blockbum/core/blockchain.hpp"
#include "blockbum/core/consensus.hpp"
#include "blockbum/core/account_ledger.hpp"
#include "blockbum/core/mempool.hpp"
#include "blockbum/core/block_assembler.hpp"
#include "blockbum/core/block_producer.hpp"
#include "blockbum/core/node_coordinator.hpp"
#include "blockbum/core/wallet_scanner.hpp"
#include "blockbum/storage/file_storage.hpp"
#include "blockbum/network/tcp_transport.hpp"
#include "blockbum/network/sync_manager.hpp"
#include "blockbum/crypto/wallet.hpp"
#include "blockbum/crypto/bip39.hpp"
#include "blockbum/crypto/hd_wallet.hpp"
#include "blockbum/crypto/wallet_vault.hpp"
#include "blockbum/rpc/rpc_server.hpp"
#include "blockbum/rpc/rpc_http_server.hpp"
#include <iostream>
#include <memory>
#include <string>
#include <chrono>
#include <thread>
#if defined(_WIN32)
#include <io.h>
#include <windows.h>
#else
#include <termios.h>
#include <unistd.h>
#endif

namespace {

/// Read sensitive password or recovery phrase without echoing when attached to a terminal.
std::string prompt_secret_line(const std::string& prompt_text) {
    std::cout << prompt_text << std::flush;
    std::string line;
#if defined(_WIN32)
    if (_isatty(_fileno(stdin))) {
        HANDLE hStdin = GetStdHandle(STD_INPUT_HANDLE);
        DWORD mode = 0;
        if (GetConsoleMode(hStdin, &mode)) {
            SetConsoleMode(hStdin, mode & ~ENABLE_ECHO_INPUT);
            std::getline(std::cin, line);
            SetConsoleMode(hStdin, mode);
            std::cout << "\n";
            return line;
        }
    }
#else
    if (isatty(fileno(stdin))) {
        termios oldt{};
        if (tcgetattr(STDIN_FILENO, &oldt) == 0) {
            termios newt = oldt;
            newt.c_lflag &= ~static_cast<tcflag_t>(ECHO);
            tcsetattr(STDIN_FILENO, TCSANOW, &newt);
            std::getline(std::cin, line);
            tcsetattr(STDIN_FILENO, TCSANOW, &oldt);
            std::cout << "\n";
            return line;
        }
    }
#endif
    std::getline(std::cin, line);
    if (!line.empty() && line.back() == '\r') {
        line.pop_back();
    }
    return line;
}

std::string prompt_confirmed_password(const std::string& label) {
    std::string p1 = prompt_secret_line(label + ": ");
    std::string p2 = prompt_secret_line("Confirm " + label + ": ");
    if (p1 != p2) {
        blockbum::crypto::secure_wipe(p1.data(), p1.size());
        blockbum::crypto::secure_wipe(p2.data(), p2.size());
        throw std::runtime_error("Passwords do not match");
    }
    blockbum::crypto::secure_wipe(p2.data(), p2.size());
    return p1;
}

void print_scan_summary(const blockbum::core::WalletBlockchainScanner& scanner,
                        const blockbum::core::RescanResult& scan_res,
                        const blockbum::crypto::WalletVault& vault) {
    std::cout << "[RESCAN] Completed: " << (scan_res.completed ? "YES" : "NO")
              << " | Height: #" << scan_res.last_scanned_height
              << " | Used Addresses: " << scan_res.discovered_used_addresses
              << " | History Txs: " << scan_res.transactions_found
              << " | Total Balance: " << scan_res.total_wallet_balance << " atomic units\n";
    std::cout << "  Vault Fingerprint: " << vault.fingerprint() << "\n";
    for (const auto& acc : scanner.get_discovered_accounts(true)) {
        std::cout << "    [" << acc.derivation_path << "] " << acc.address
                  << " | Balance: " << acc.balance
                  << " | Nonce: " << acc.nonce << "\n";
    }
}

} // namespace

void print_usage() {
    std::cout << "Usage: blockbum_node <command> [options]\n\n"
              << "Blockchain & Mining Commands:\n"
              << "  init                              Initialize genesis block in local storage\n"
              << "  status                            Display current blockchain height and tip hash\n"
              << "  create-block <msg>                Create and append a new block with a payload\n"
              << "  assemble-block <miner_addr>       Assemble a valid BlockTemplate from ledger state\n"
              << "  mine <miner_addr> [diff_bits]     Produce & validate a PoW block using BlockAssembler\n"
              << "  list                              List all blocks in the local chain\n"
              << "  validate                          Validate the entire chain structure and hashes\n"
              << "  run-node [options]                Start P2P node daemon (IPv4/IPv6 dual-stack)\n"
              << "    --port <p>                      P2P listen port (default: 9000)\n"
              << "    --peer <h>                      Connect to remote peer (can repeat)\n"
              << "    --bootstrap <h>                 Connect to bootstrap node\n"
              << "    --no-bootstrap                  Do not connect to default bootstrap nodes\n"
              << "    --peer-file <path>              Path to persistent peer book (default: data/peers.dat)\n"
              << "    --prune <blocks>                Pruned mode: keep last N blocks (0 = archival)\n"
              << "    --max-peers <n>                 Maximum inbound peer connections (default: 32)\n"
              << "    --rpc-port <p>                  Enable loopback HTTP/JSON-RPC server on port p\n"
              << "    --rpc-token <tok>               Require Bearer token on RPC requests\n\n"
              << "Encrypted HD Vault & Recovery Commands (BBW2: Argon2id + XChaCha20-Poly1305 + BIP-39/SLIP-0010):\n"
              << "  wallet-init [--vault <p>] [--words 12|24]   Create encrypted HD vault with offline mnemonic\n"
              << "  wallet-backup --out <file> [--vault <p>]    Export portable encrypted backup (.bbwallet)\n"
              << "  wallet-verify-backup --file <file>          Verify backup signature & integrity\n"
              << "  wallet-restore-file --file <file>           Restore portable backup & rescan blockchain\n"
              << "  wallet-restore-phrase [--vault <p>]         Restore from BIP-39 mnemonic & rescan chain\n"
              << "  wallet-rescan [--vault <p>] [--gap <n>]     Rescan chain into vault & reconstruct history\n"
              << "  wallet-accounts [--vault <p>] [--new-account <lbl>] [--new-address <acct>]\n"
              << "                                              Manage accounts & derived receiving addresses\n"
              << "  wallet-migrate [--legacy-dir <dir>]         Migrate legacy BBWL .wallet files into BBW2\n\n"
              << "HD Ephemeral & Legacy Commands:\n"
              << "  hd-create [12|24]                 Generate ephemeral HD mnemonic (non-persistent)\n"
              << "  hd-recover <words> [idx]          Ephemeral mnemonic rescan summary\n"
              << "  rescan <words>                    Scan local blockchain for mnemonic\n"
              << "  wallet-create <alias>             [Legacy BBWL] Generate single identity keypair\n"
              << "  wallet-list                       [Legacy BBWL] List legacy identities\n"
              << "  wallet-export <alias>             [Legacy BBWL] Export hex secret seed\n"
              << "  wallet-recover <alias> <phrase>   [Legacy BBWL] Recover identity from hex seed\n"
              << "  --version, -v                     Print BlockBum version\n";
}

int main(int argc, char* argv[]) {
    if (argc < 2) {
        std::cout << "==================================================\n";
        std::cout << "  " << blockbum::PROJECT_NAME << " - Core Node Daemon\n";
        std::cout << "  Version: " << blockbum::get_version_string() << "\n";
        std::cout << "  " << blockbum::PROJECT_DESCRIPTION << "\n";
        std::cout << "==================================================\n\n";
        print_usage();
        return 0;
    }

    std::string command = argv[1];

    if (command == "--version" || command == "-v") {
        std::cout << "BlockBum v" << blockbum::get_version_string() << "\n";
        return 0;
    }

    // Encrypted HD Vault (BBW2) offline / pre-storage commands
    auto get_arg = [&](const std::string& flag, const std::string& def_val = "") -> std::string {
        for (int i = 2; i + 1 < argc; ++i) {
            if (argv[i] == flag) return argv[i + 1];
        }
        return def_val;
    };

    if (command == "wallet-init") {
        std::string vault_path = get_arg("--vault", "data/wallet/default.bbwallet");
        size_t words = static_cast<size_t>(std::stoul(get_arg("--words", "24")));
        try {
            std::string pw = prompt_confirmed_password("New Vault Password (min 8 chars)");
            std::string pass39 = prompt_secret_line("Optional BIP-39 Passphrase (press Enter for none): ");
            std::string mnemonic;
            auto vault = blockbum::crypto::WalletVault::create_new(vault_path, pw, words, pass39, mnemonic);
            blockbum::crypto::secure_wipe(pw.data(), pw.size());
            blockbum::crypto::secure_wipe(pass39.data(), pass39.size());

            std::cout << "[SUCCESS] Created encrypted BBW2 HD Wallet Vault at " << vault_path << "\n";
            std::cout << "  Fingerprint:     " << vault.fingerprint() << "\n";
            if (!vault.addresses().empty()) {
                std::cout << "  Primary Address: " << vault.addresses().front().address << "\n";
            }
            std::cout << "  Derivation Path: m/44'/8888'/0'/0'/0'\n";
            std::cout << "  Recovery Phrase (" << words << " words):\n  " << mnemonic << "\n";
            std::cout << "  SECURITY: Write these words offline. They are NOT stored in plain text in the vault.\n";
            blockbum::crypto::secure_wipe(mnemonic.data(), mnemonic.size());
            return 0;
        } catch (const std::exception& e) {
            std::cerr << "Error: " << e.what() << "\n";
            return 1;
        }
    } else if (command == "wallet-backup") {
        std::string vault_path = get_arg("--vault", "data/wallet/default.bbwallet");
        std::string out_path = get_arg("--out");
        if (out_path.empty()) {
            std::cerr << "Error: --out <backup_path> required\n";
            return 1;
        }
        try {
            std::string vault_pw = prompt_secret_line("Current Vault Password: ");
            auto vault = blockbum::crypto::WalletVault::unlock(vault_path, vault_pw);

            std::string export_pw = prompt_confirmed_password("Portable Backup Password (min 8 chars)");
            auto check = vault.export_backup_with_password_confirm(vault_pw, out_path, export_pw);
            blockbum::crypto::secure_wipe(vault_pw.data(), vault_pw.size());
            blockbum::crypto::secure_wipe(export_pw.data(), export_pw.size());

            std::cout << "[SUCCESS] Portable BBW2 backup exported & verified: " << out_path << "\n";
            std::cout << "  Format: v" << check.format_version
                      << " | Network: " << check.network_id << " (chainId " << check.chain_id << ")"
                      << " | Scheme: " << check.derivation_scheme << "\n";
            std::cout << "  Fingerprint: " << check.fingerprint
                      << " | Accounts: " << check.account_count
                      << " | Addresses: " << check.address_count << "\n";
            std::cout << "  NOTE: An encrypted backup file requires BOTH this file and password (unlike a raw recovery phrase).\n";
            std::cout << "  SECURITY: Store this backup offline separately from this computer and test restoration with 'wallet-verify-backup'.\n";
            return 0;
        } catch (const std::exception& e) {
            std::cerr << "Error: " << e.what() << "\n";
            return 1;
        }
    } else if (command == "wallet-verify-backup") {
        std::string file_path = get_arg("--file");
        if (file_path.empty()) {
            std::cerr << "Error: --file <backup_path> required\n";
            return 1;
        }
        try {
            std::string pw = prompt_secret_line("Backup Password: ");
            auto check = blockbum::crypto::WalletVault::verify_backup(file_path, pw);
            blockbum::crypto::secure_wipe(pw.data(), pw.size());
            if (!check.valid) {
                std::cerr << "[INVALID BACKUP] " << check.error << "\n";
                return 1;
            }
            std::cout << "[VERIFIED] Backup format v" << check.format_version << " (Argon2id + XChaCha20-Poly1305)\n";
            std::cout << "  Fingerprint: " << check.fingerprint
                      << " | Accounts: " << check.account_count
                      << " | Addresses: " << check.address_count
                      << " | Legacy Keys: " << check.legacy_key_count
                      << " | Last Scanned Height: #" << check.last_scanned_height << "\n";
            return 0;
        } catch (const std::exception& e) {
            std::cerr << "Error: " << e.what() << "\n";
            return 1;
        }
    } else if (command == "wallet-accounts") {
        std::string vault_path = get_arg("--vault", "data/wallet/default.bbwallet");
        std::string new_acc = get_arg("--new-account");
        std::string new_addr_acct = get_arg("--new-address");
        try {
            std::string pw = prompt_secret_line("Vault Password: ");
            auto vault = blockbum::crypto::WalletVault::unlock(vault_path, pw);
            blockbum::crypto::secure_wipe(pw.data(), pw.size());

            if (!new_acc.empty()) {
                auto acc = vault.create_account(new_acc);
                std::cout << "[CREATED ACCOUNT] #" << acc.account_index << " (" << acc.label << ")\n";
            }
            if (!new_addr_acct.empty()) {
                uint32_t acc_idx = static_cast<uint32_t>(std::stoul(new_addr_acct));
                auto derived = vault.derive_next_address(acc_idx, 0U);
                std::cout << "[DERIVED] " << derived.derivation_path << " -> " << derived.address << "\n";
            }

            std::cout << "Vault Fingerprint: " << vault.fingerprint()
                      << " | Accounts: " << vault.accounts().size()
                      << " | Addresses: " << vault.addresses().size() << "\n";
            for (const auto& a : vault.addresses()) {
                std::cout << "  [m/44'/8888'/" << a.account << "'/" << a.change << "'/" << a.index << "'] "
                          << a.address << (a.used ? " (used)" : "")
                          << (!a.label.empty() ? (" [" + a.label + "]") : "") << "\n";
            }
            return 0;
        } catch (const std::exception& e) {
            std::cerr << "Error: " << e.what() << "\n";
            return 1;
        }
    } else if (command == "wallet-migrate") {
        std::string legacy_dir = get_arg("--legacy-dir", "data/wallet");
        std::string vault_path = get_arg("--vault", "data/wallet/default.bbwallet");
        try {
            if (!std::filesystem::exists(vault_path)) {
                std::string pw = prompt_confirmed_password("New Vault Password (min 8 chars)");
                std::string mnemonic;
                auto vault = blockbum::crypto::WalletVault::create_new(vault_path, pw, 24, "", mnemonic);
                blockbum::crypto::secure_wipe(pw.data(), pw.size());
                size_t n = vault.migrate_legacy_keystore(legacy_dir);
                std::cout << "[MIGRATED] Created BBW2 vault and imported " << n << " legacy identities.\n";
                std::cout << "  Primary HD Recovery Phrase (24 words):\n  " << mnemonic << "\n";
                blockbum::crypto::secure_wipe(mnemonic.data(), mnemonic.size());
                return 0;
            }
            std::string pw = prompt_secret_line("Existing Vault Password: ");
            auto vault = blockbum::crypto::WalletVault::unlock(vault_path, pw);
            blockbum::crypto::secure_wipe(pw.data(), pw.size());
            size_t n = vault.migrate_legacy_keystore(legacy_dir);
            std::cout << "[MIGRATED] Imported " << n << " legacy BBWL identities into " << vault_path
                      << " (original files preserved).\n";
            return 0;
        } catch (const std::exception& e) {
            std::cerr << "Error: " << e.what() << "\n";
            return 1;
        }
    }

    // HD Wallet commands (BIP-39 + SLIP-0010 Ed25519)
    if (command == "hd-create") {
        size_t word_count = 24;
        if (argc >= 3) {
            word_count = static_cast<size_t>(std::stoul(argv[2]));
        }
        try {
            std::string mnemonic;
            auto wallet = blockbum::crypto::HDWallet::create_new(word_count, "", mnemonic);
            auto primary = wallet.derive_address(0, 0, 0);
            std::cout << "[SUCCESS] Created BlockBum HD Wallet (SLIP-0010 Ed25519 / BIP-39)\n";
            std::cout << "  Derivation Path: " << primary.derivation_path << "\n";
            std::cout << "  Primary Address: " << primary.address << "\n";
            std::cout << "  Mnemonic Backup (" << word_count << " words):\n  " << mnemonic << "\n";
            std::cout << "  SECURITY: Write these words offline. Never share or store them unencrypted.\n";
            return 0;
        } catch (const std::exception& e) {
            std::cerr << "Error: " << e.what() << "\n";
            return 1;
        }
    }

    // Wallet commands
    if (command == "wallet-create") {
        if (argc < 3) {
            std::cerr << "Error: alias required. Usage: blockbum_node wallet-create <alias>\n";
            return 1;
        }
        std::string alias = argv[2];
        blockbum::crypto::Wallet wallet("data/wallet");
        try {
            auto id = wallet.create_identity(alias);
            std::cout << "[SUCCESS] Created identity '" << id.alias() << "'\n";
            std::cout << "  Address:    " << id.address() << "\n";
            std::cout << "  Public Key: 0x" << blockbum::core::to_hex(id.public_key()) << "\n";
            std::cout << "  Recovery:   " << id.export_recovery_phrase() << "\n";
            std::cout << "  Note: Keep your recovery phrase safe. Private keys never leave this device.\n";
            return 0;
        } catch (const std::exception& e) {
            std::cerr << "Error: " << e.what() << "\n";
            return 1;
        }
    } else if (command == "wallet-list") {
        blockbum::crypto::Wallet wallet("data/wallet");
        auto list = wallet.list_identities();
        std::cout << "BlockBum Local Wallet (" << list.size() << " identities):\n";
        for (const auto& id : list) {
            std::cout << "  [" << id.alias << "] Address: " << id.address
                      << " | PubKey: " << blockbum::core::to_hex(id.public_key).substr(0, 16) << "...\n";
        }
        return 0;
    } else if (command == "wallet-export") {
        if (argc < 3) {
            std::cerr << "Error: alias required. Usage: blockbum_node wallet-export <alias>\n";
            return 1;
        }
        std::string alias = argv[2];
        blockbum::crypto::Wallet wallet("data/wallet");
        auto id = wallet.get_identity(alias);
        if (!id) {
            std::cerr << "Error: Identity not found: " << alias << "\n";
            return 1;
        }
        std::cout << "Recovery phrase for '" << alias << "':\n";
        std::cout << id->export_recovery_phrase() << "\n";
        return 0;
    } else if (command == "wallet-recover") {
        if (argc < 4) {
            std::cerr << "Error: Usage: blockbum_node wallet-recover <alias> <phrase>\n";
            return 1;
        }
        std::string alias = argv[2];
        std::string phrase = argv[3];
        blockbum::crypto::Wallet wallet("data/wallet");
        try {
            auto id = wallet.recover_identity(alias, phrase);
            std::cout << "[SUCCESS] Recovered identity '" << id.alias() << "'\n";
            std::cout << "  Address: " << id.address() << "\n";
            return 0;
        } catch (const std::exception& e) {
            std::cerr << "Error: " << e.what() << "\n";
            return 1;
        }
    }

    auto storage = std::make_shared<blockbum::storage::FileStorageEngine>();
    std::string data_path = get_arg("--data-dir", "data/devnet");
    if (!storage->open(data_path)) {
        std::cerr << "Error: Failed to open storage at " << data_path << "\n";
        return 1;
    }

    auto chain = std::make_shared<blockbum::core::Blockchain>(storage);
    if (!chain->initialize()) {
        std::cerr << "Error: Failed to initialize blockchain from storage\n";
        return 1;
    }

    if (command == "init") {
        std::cout << "[SUCCESS] Blockchain initialized. Height: " << chain->height() << "\n";
        auto tip = chain->get_tip_block();
        if (tip) {
            std::cout << "Tip Hash: 0x" << blockbum::core::to_hex(tip->block_hash) << "\n";
        }
    } else if (command == "status") {
        std::cout << "Blockchain Status:\n";
        std::cout << "  Current Height: " << chain->height() << "\n";
        auto tip = chain->get_tip_block();
        if (tip) {
            std::cout << "  Tip Hash:       0x" << blockbum::core::to_hex(tip->block_hash) << "\n";
            std::cout << "  Transactions:   " << tip->transactions.size() << "\n";
            std::cout << "  Timestamp:      " << tip->header.timestamp << "\n";
        }
    } else if (command == "create-block") {
        std::string payload_str = (argc >= 3) ? argv[2] : "BlockBum message payload";
        blockbum::core::Transaction tx;
        tx.version = 1;
        tx.sender = "DevNode";
        tx.recipient = "CommunityFeed";
        tx.amount = 10;
        tx.fee = 1;
        tx.nonce = chain->height() + 1;
        tx.payload = std::vector<uint8_t>(payload_str.begin(), payload_str.end());
        auto now = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        tx.timestamp = static_cast<uint64_t>(now);

        auto block = chain->create_next_block({tx}, 42, static_cast<uint64_t>(now));
        if (chain->add_block(block)) {
            std::cout << "[SUCCESS] Block #" << block.header.height << " added!\n";
            std::cout << "  Hash:        0x" << blockbum::core::to_hex(block.block_hash) << "\n";
            std::cout << "  Merkle Root: 0x" << blockbum::core::to_hex(block.header.merkle_root) << "\n";
            std::cout << "  Payload:     " << payload_str << "\n";
        } else {
            std::cerr << "[ERROR] Block validation or insertion failed!\n";
            return 1;
        }
    } else if (command == "assemble-block" || command == "mine") {
        std::string miner_addr = (argc >= 3) ? argv[2] : "bb1miner000000000000000000000000000000000000";
        uint32_t diff_bits = (command == "mine" && argc >= 4) ? static_cast<uint32_t>(std::stoul(argv[3])) : 8U;

        auto ledger = std::make_shared<blockbum::ledger::AccountLedger>();
        auto mempool = std::make_shared<blockbum::core::Mempool>();
        auto pow_engine = std::make_shared<blockbum::consensus::PoWConsensusEngine>(diff_bits);
        auto crypto = std::make_shared<blockbum::crypto::StandardCryptoEngine>();

        blockbum::core::NodeCoordinator coord(chain, ledger, mempool, pow_engine, crypto);
        coord.rebuild_ledger_from_canonical_chain();

        blockbum::core::BlockAssemblyOptions opts;
        opts.producer_id = miner_addr;
        opts.reward_recipient = miner_addr;

        if (command == "assemble-block") {
            auto asm_res = coord.create_block_template(opts);
            if (!asm_res.success) {
                std::cerr << "[ERROR] " << asm_res.error << "\n";
                return 1;
            }
            std::cout << "[TEMPLATE] Height: #" << asm_res.block_template.height
                      << " | Txs: " << asm_res.block_template.block.transactions.size()
                      << " | Difficulty: " << asm_res.block_template.target_difficulty_bits << " bits\n";
        } else {
            auto sub_res = coord.assemble_produce_and_submit(opts);
            if (!sub_res.accepted) {
                std::cerr << "[ERROR] " << sub_res.message << "\n";
                return 1;
            }
            std::cout << "[MINED] Block #" << sub_res.active_height
                      << " accepted! Tip: 0x" << blockbum::core::to_hex(sub_res.active_tip_hash) << "\n";
        }
    } else if (command == "wallet-restore-file") {
        std::string file_path = get_arg("--file");
        std::string vault_path = get_arg("--vault", "data/wallet/default.bbwallet");
        uint32_t gap = static_cast<uint32_t>(std::stoul(get_arg("--gap", "20")));
        bool allow_overwrite = false;
        for (int i = 2; i < argc; ++i) {
            if (std::string(argv[i]) == "--overwrite") allow_overwrite = true;
        }
        if (file_path.empty()) {
            std::cerr << "Error: --file <backup_path> required\n";
            return 1;
        }
        try {
            std::string b_pw = prompt_secret_line("Backup Password: ");
            auto ver = blockbum::crypto::WalletVault::verify_backup(file_path, b_pw);
            if (!ver.valid) {
                blockbum::crypto::secure_wipe(b_pw.data(), b_pw.size());
                std::cerr << "Error: Backup integrity verification failed: " << ver.error << "\n";
                return 1;
            }
            std::cout << "[VERIFIED] Backup format v" << ver.format_version
                      << " | Network: " << ver.network_id
                      << " | Fingerprint: " << ver.fingerprint
                      << " | Accounts: " << ver.account_count
                      << " | Addresses: " << ver.address_count << "\n";

            if (std::filesystem::exists(vault_path) && !allow_overwrite) {
                std::cout << "WARNING: An existing wallet exists at " << vault_path << ".\n"
                          << "Type OVERWRITE to replace it (or cancel with Ctrl+C): " << std::flush;
                std::string ans;
                std::getline(std::cin, ans);
                if (ans != "OVERWRITE") {
                    blockbum::crypto::secure_wipe(b_pw.data(), b_pw.size());
                    std::cerr << "Aborted: existing wallet was not overwritten.\n";
                    return 1;
                }
                allow_overwrite = true;
            }

            std::string new_pw = prompt_confirmed_password("New Local Vault Password (min 8 chars)");
            auto vault = blockbum::crypto::WalletVault::restore_from_backup(
                file_path, b_pw, vault_path, new_pw,
                blockbum::crypto::WalletVault::KdfParams::standard(), allow_overwrite);
            blockbum::crypto::secure_wipe(b_pw.data(), b_pw.size());
            blockbum::crypto::secure_wipe(new_pw.data(), new_pw.size());

            blockbum::core::WalletBlockchainScanner scanner(storage);
            blockbum::core::RescanOptions ropts;
            ropts.gap_limit = gap;
            auto scan_res = scanner.rescan_vault(*chain, vault, ropts);
            std::cout << "[RESTORED FROM BACKUP] Vault saved at " << vault_path << "\n";
            print_scan_summary(scanner, scan_res, vault);
        } catch (const std::exception& e) {
            std::cerr << "Error: " << e.what() << "\n";
            return 1;
        }
    } else if (command == "wallet-restore-phrase") {
        std::string vault_path = get_arg("--vault", "data/wallet/default.bbwallet");
        uint32_t gap = static_cast<uint32_t>(std::stoul(get_arg("--gap", "20")));
        bool allow_overwrite = false;
        for (int i = 2; i < argc; ++i) {
            if (std::string(argv[i]) == "--overwrite") allow_overwrite = true;
        }
        try {
            std::string mnemonic = prompt_secret_line("Enter 12 or 24-word BIP-39 Recovery Phrase: ");
            std::string pass39 = prompt_secret_line("Optional BIP-39 Passphrase (press Enter for none): ");
            {
                auto probe = blockbum::crypto::HDWallet::restore_from_mnemonic(mnemonic, pass39);
                auto primary = probe.derive_address(0U, 0U, 0U);
                std::cout << "[VERIFIED PHRASE] Fingerprint: " << probe.non_sensitive_fingerprint()
                          << " | Primary Address (" << primary.derivation_path << "): " << primary.address << "\n";
                probe.lock();
            }

            if (std::filesystem::exists(vault_path) && !allow_overwrite) {
                std::cout << "WARNING: An existing wallet exists at " << vault_path << ".\n"
                          << "Type OVERWRITE to replace it (or cancel with Ctrl+C): " << std::flush;
                std::string ans;
                std::getline(std::cin, ans);
                if (ans != "OVERWRITE") {
                    blockbum::crypto::secure_wipe(mnemonic.data(), mnemonic.size());
                    blockbum::crypto::secure_wipe(pass39.data(), pass39.size());
                    std::cerr << "Aborted: existing wallet was not overwritten.\n";
                    return 1;
                }
                allow_overwrite = true;
            }

            std::string new_pw = prompt_confirmed_password("New Local Vault Password (min 8 chars)");
            auto vault = blockbum::crypto::WalletVault::restore_from_mnemonic(
                vault_path, new_pw, mnemonic, pass39,
                blockbum::crypto::WalletVault::KdfParams::standard(), allow_overwrite);
            blockbum::crypto::secure_wipe(mnemonic.data(), mnemonic.size());
            blockbum::crypto::secure_wipe(pass39.data(), pass39.size());
            blockbum::crypto::secure_wipe(new_pw.data(), new_pw.size());

            blockbum::core::WalletBlockchainScanner scanner(storage);
            blockbum::core::RescanOptions ropts;
            ropts.gap_limit = gap;
            auto scan_res = scanner.rescan_vault(*chain, vault, ropts);
            std::cout << "[RESTORED FROM PHRASE] Vault saved at " << vault_path << "\n";
            print_scan_summary(scanner, scan_res, vault);
        } catch (const std::exception& e) {
            std::cerr << "Error: " << e.what() << "\n";
            return 1;
        }
    } else if (command == "wallet-rescan") {
        std::string vault_path = get_arg("--vault", "data/wallet/default.bbwallet");
        uint32_t gap = static_cast<uint32_t>(std::stoul(get_arg("--gap", "20")));
        try {
            std::string pw = prompt_secret_line("Vault Password: ");
            auto vault = blockbum::crypto::WalletVault::unlock(vault_path, pw);
            blockbum::crypto::secure_wipe(pw.data(), pw.size());

            blockbum::core::WalletBlockchainScanner scanner(storage);
            (void)scanner.load_checkpoint();
            blockbum::core::RescanOptions ropts;
            ropts.gap_limit = gap;
            auto scan_res = scanner.rescan_vault(*chain, vault, ropts);
            print_scan_summary(scanner, scan_res, vault);
        } catch (const std::exception& e) {
            std::cerr << "Error: " << e.what() << "\n";
            return 1;
        }
    } else if (command == "hd-recover" || command == "rescan") {
        if (argc < 3) {
            std::cerr << "Error: mnemonic phrase required (quoted)\n";
            return 1;
        }
        try {
            auto wallet = blockbum::crypto::HDWallet::restore_from_mnemonic(argv[2]);
            blockbum::core::WalletBlockchainScanner scanner;
            auto scan_res = scanner.rescan(*chain, wallet);
            std::cout << "[RESCAN] Completed: " << (scan_res.completed ? "YES" : "NO")
                      << " | Height: #" << scan_res.last_scanned_height
                      << " | Used Addresses: " << scan_res.discovered_used_addresses
                      << " | History Txs: " << scan_res.transactions_found
                      << " | Total Balance: " << scan_res.total_wallet_balance << " atomic units\n";
        } catch (const std::exception& e) {
            std::cerr << "Error: " << e.what() << "\n";
            return 1;
        }
    } else if (command == "list") {
        std::cout << "Blockchain History (" << (chain->height() + 1) << " blocks):\n";
        for (uint64_t h = 0; h <= chain->height(); ++h) {
            auto b = chain->get_block_by_height(h);
            if (b) {
                std::cout << "  Block #" << b->header.height
                          << " | Hash: " << blockbum::core::to_hex(b->block_hash).substr(0, 16) << "..."
                          << " | Prev: " << blockbum::core::to_hex(b->header.previous_hash).substr(0, 16) << "..."
                          << " | Txs: " << b->transactions.size() << "\n";
            }
        }
    } else if (command == "validate") {
        auto res = chain->validate_entire_chain();
        if (res == blockbum::core::ValidationResult::Valid) {
            std::cout << "[VALID] Entire blockchain is cryptographically consistent and valid.\n";
            std::cout << "  Verified: " << (chain->height() + 1) << " blocks.\n";
        } else {
            std::cout << "[CORRUPTED] Chain validation failed: "
                      << blockbum::core::validation_result_to_string(res) << "\n";
            return 1;
        }
    } else if (command == "run-node") {
        uint16_t port = 9000;
        uint16_t rpc_port = 0;
        std::string rpc_token;
        std::vector<std::string> peers;
        std::string peer_file = "data/peers.dat";
        size_t prune_depth = 0; // 0 = Archival mode
        size_t max_peers = 32;
        bool no_bootstrap = false;

        for (int i = 2; i < argc; ++i) {
            std::string arg = argv[i];
            if (arg == "--port" && i + 1 < argc) {
                port = static_cast<uint16_t>(std::stoi(argv[++i]));
            } else if (arg == "--rpc-port" && i + 1 < argc) {
                rpc_port = static_cast<uint16_t>(std::stoi(argv[++i]));
            } else if (arg == "--rpc-token" && i + 1 < argc) {
                rpc_token = argv[++i];
            } else if (arg == "--peer" && i + 1 < argc) {
                peers.push_back(argv[++i]);
            } else if (arg == "--bootstrap" && i + 1 < argc) {
                peers.push_back(argv[++i]);
            } else if (arg == "--peer-file" && i + 1 < argc) {
                peer_file = argv[++i];
            } else if (arg == "--prune" && i + 1 < argc) {
                prune_depth = static_cast<size_t>(std::stoul(argv[++i]));
            } else if (arg == "--max-peers" && i + 1 < argc) {
                max_peers = static_cast<size_t>(std::stoul(argv[++i]));
            } else if (arg == "--no-bootstrap") {
                no_bootstrap = true;
            }
        }

        auto ledger = std::make_shared<blockbum::ledger::AccountLedger>();
        auto mempool = std::make_shared<blockbum::core::Mempool>();
        auto pow_engine = std::make_shared<blockbum::consensus::PoWConsensusEngine>(8U);
        auto crypto = std::make_shared<blockbum::crypto::StandardCryptoEngine>();
        auto coordinator = std::make_shared<blockbum::core::NodeCoordinator>(
            chain, ledger, mempool, pow_engine, crypto, true);
        coordinator->rebuild_ledger_from_canonical_chain();

        auto peer_book = std::make_shared<blockbum::network::PeerAddressBook>(peer_file);
        auto transport = std::make_shared<blockbum::network::TcpNetworkTransport>(max_peers);
        if (!transport->start(port)) {
            std::cerr << "Failed to start listening on port " << port << "\n";
            return 1;
        }

        std::string node_id = "node_" + std::to_string(port);
        auto sync_mgr = std::make_shared<blockbum::network::NodeSyncManager>(node_id, chain, transport, peer_book);
        sync_mgr->set_consensus_engine(pow_engine);
        sync_mgr->set_block_acceptor([coordinator](const blockbum::core::Block& blk) -> int {
            auto res = coordinator->submit_block(blk);
            if (res.accepted) return 1;
            if (res.already_known) return 2;
            if (res.is_orphan) return -1;
            return 0;
        });
        sync_mgr->set_tx_acceptor([coordinator](const blockbum::core::Transaction& tx) -> bool {
            return coordinator->submit_transaction(tx).accepted;
        });

        std::unique_ptr<blockbum::rpc::RpcHttpServer> rpc_http;
        if (rpc_port > 0) {
            auto rpc_srv = std::make_shared<blockbum::rpc::RpcServer>(chain, ledger, nullptr, coordinator);
            if (!rpc_token.empty()) {
                rpc_srv->set_auth_token(rpc_token);
            }
            rpc_http = std::make_unique<blockbum::rpc::RpcHttpServer>(rpc_srv);
            if (rpc_http->start(rpc_port, true)) {
                std::cout << "[RPC] Loopback JSON-RPC/REST listening on http://127.0.0.1:" << rpc_port
                          << (rpc_token.empty() ? " (open loopback)\n" : " (Bearer auth enabled)\n");
            } else {
                std::cerr << "[RPC] Warning: failed to bind RPC port " << rpc_port << "\n";
            }
        }

        std::cout << "[P2P] BlockBum node " << node_id << " listening on dual-stack port " << port << "...\n";
        std::cout << "[P2P] Consensus & Ledger validation: ACTIVE (NodeCoordinator + PoW + Mempool)\n";
        std::cout << "[P2P] Node Mode: " << (prune_depth > 0 ? ("Pruned (retain last " + std::to_string(prune_depth) + " blocks; warning: wallet rescan limited)") : "Archival (retains full chain history)") << "\n";
        std::cout << "[P2P] Loaded " << peer_book->size() << " known peers from address book (" << peer_file << ")\n";

        // Connect to known peers from local address book first
        sync_mgr->connect_to_known_peers(8);

        if (!no_bootstrap && !peers.empty()) {
            std::cout << "[P2P] Connecting to bootstrap peers...\n";
            sync_mgr->connect_to_bootstrap_nodes(peers);
        }

        std::cout << "[P2P] Node active. Running... (Press Ctrl+C to terminate)\n";
        while (true) {
            std::this_thread::sleep_for(std::chrono::seconds(5));
            sync_mgr->broadcast_status();
            sync_mgr->connect_to_known_peers(8);

            if (prune_depth > 0) {
                chain->prune_history(prune_depth);
            }
        }
    } else {
        std::cerr << "Unknown command: " << command << "\n\n";
        print_usage();
        return 1;
    }

    storage->close();
    return 0;
}
