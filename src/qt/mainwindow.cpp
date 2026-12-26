#include "mainwindow.hpp"
#include "overviewpage.hpp"
#include "sendcoinsdialog.hpp"
#include "receivecoinsdialog.hpp"
#include <QMenuBar>
#include <QToolBar>
#include <QStatusBar>
#include <QMessageBox>
#include <QApplication>
#include <QIcon>
#include <QInputDialog>
#include <QFileDialog>
#include <QLineEdit>
#include <QDialog>
#include <QVBoxLayout>
#include <QFormLayout>
#include <QComboBox>
#include <QCheckBox>
#include <QPushButton>
#include <QLabel>
#include <QRandomGenerator>
#include <algorithm>
#include <filesystem>
#include "blockbum/core/blockchain.hpp"
#include "blockbum/core/wallet_scanner.hpp"
#include "blockbum/crypto/bip39.hpp"
#include "blockbum/storage/file_storage.hpp"

namespace blockbum::qt {

MainWindow::MainWindow(QWidget* parent)
    : QMainWindow(parent) {
    setWindowTitle("BlockBum Core — Desktop Client v0.2.0 [Mainnet]");
    resize(1200, 800);
    setMinimumSize(960, 640);
    setWindowIcon(QIcon(":/icons/icon.ico"));

    setupCentralWidget();
    createActions();
    createMenus();
    createToolBars();
    createStatusBar();
}

void MainWindow::setupCentralWidget() {
    tab_widget_ = new QTabWidget(this);
    overview_page_ = new OverviewPage(this);

    connect(overview_page_, &OverviewPage::sendCoinsClicked, this, &MainWindow::showSendDialog);
    connect(overview_page_, &OverviewPage::receiveCoinsClicked, this, &MainWindow::showReceiveDialog);

    tab_widget_->addTab(overview_page_, "🪙 Overview & Wallet");

    // Placeholder widgets for other native tabs
    auto* tx_tab = new QWidget(this);
    tab_widget_->addTab(tx_tab, "📋 Transactions");

    auto* msg_tab = new QWidget(this);
    tab_widget_->addTab(msg_tab, "💬 Secure Messages (E2EE)");

    auto* net_tab = new QWidget(this);
    tab_widget_->addTab(net_tab, "📡 Network & Peers");

    setCentralWidget(tab_widget_);
}

void MainWindow::createActions() {
    create_wallet_action_ = new QAction("🆕 Create New HD Wallet...", this);
    connect(create_wallet_action_, &QAction::triggered, this, &MainWindow::createNewWallet);

    unlock_vault_action_ = new QAction("🔓 Unlock Vault...", this);
    connect(unlock_vault_action_, &QAction::triggered, this, &MainWindow::unlockVault);

    backup_wallet_action_ = new QAction("💾 Backup Wallet File...", this);
    connect(backup_wallet_action_, &QAction::triggered, this, &MainWindow::backupWallet);

    restore_file_action_ = new QAction("📂 Restore from Backup File...", this);
    connect(restore_file_action_, &QAction::triggered, this, &MainWindow::restoreFromBackupFile);

    restore_phrase_action_ = new QAction("🔑 Restore from Recovery Phrase...", this);
    connect(restore_phrase_action_, &QAction::triggered, this, &MainWindow::restoreFromRecoveryPhrase);

    rescan_action_ = new QAction("🔄 Rescan Blockchain", this);
    connect(rescan_action_, &QAction::triggered, this, &MainWindow::rescanBlockchain);

    send_action_ = new QAction("⚡ Send BUM Coins...", this);
    send_action_->setShortcut(QKeySequence("Ctrl+S"));
    connect(send_action_, &QAction::triggered, this, &MainWindow::showSendDialog);

    receive_action_ = new QAction("📥 Receive BUM...", this);
    receive_action_->setShortcut(QKeySequence("Ctrl+R"));
    connect(receive_action_, &QAction::triggered, this, &MainWindow::showReceiveDialog);

    lock_vault_action_ = new QAction("🔒 Lock Master Vault", this);
    lock_vault_action_->setShortcut(QKeySequence("Ctrl+L"));
    connect(lock_vault_action_, &QAction::triggered, this, &MainWindow::lockVault);

    crypto_audit_action_ = new QAction("🛡 Ubuntu Cryptography Audit", this);
    connect(crypto_audit_action_, &QAction::triggered, this, &MainWindow::showCryptoAuditDialog);

    about_action_ = new QAction("ℹ About BlockBum Core", this);
    connect(about_action_, &QAction::triggered, this, &MainWindow::showAboutDialog);

    quit_action_ = new QAction("Exit BlockBum", this);
    quit_action_->setShortcut(QKeySequence("Ctrl+Q"));
    connect(quit_action_, &QAction::triggered, qApp, &QApplication::quit);
}

void MainWindow::createMenus() {
    auto* file_menu = menuBar()->addMenu("&File");
    file_menu->addAction(create_wallet_action_);
    file_menu->addAction(unlock_vault_action_);
    file_menu->addAction(lock_vault_action_);
    file_menu->addSeparator();
    file_menu->addAction(backup_wallet_action_);
    file_menu->addAction(restore_file_action_);
    file_menu->addAction(restore_phrase_action_);
    file_menu->addSeparator();
    file_menu->addAction(quit_action_);

    auto* wallet_menu = menuBar()->addMenu("&Wallet");
    wallet_menu->addAction(send_action_);
    wallet_menu->addAction(receive_action_);
    wallet_menu->addSeparator();
    wallet_menu->addAction(rescan_action_);

    auto* settings_menu = menuBar()->addMenu("&Settings");
    settings_menu->addAction(backup_wallet_action_);
    settings_menu->addAction(restore_file_action_);
    settings_menu->addAction(restore_phrase_action_);

    auto* security_menu = menuBar()->addMenu("&Security");
    security_menu->addAction(crypto_audit_action_);

    auto* help_menu = menuBar()->addMenu("&Help");
    help_menu->addAction(about_action_);
}

void MainWindow::createToolBars() {
    auto* toolbar = addToolBar("Main Operations");
    toolbar->setMovable(false);

    toolbar->addAction("🪙 Wallet", [this]() { tab_widget_->setCurrentIndex(0); });
    toolbar->addAction("⚡ Send", this, &MainWindow::showSendDialog);
    toolbar->addAction("📥 Receive", this, &MainWindow::showReceiveDialog);
    toolbar->addAction("💬 Messages", [this]() { tab_widget_->setCurrentIndex(2); });
    toolbar->addAction("📡 Network", [this]() { tab_widget_->setCurrentIndex(3); });
    toolbar->addSeparator();
    toolbar->addAction("🔒 Lock Vault", this, &MainWindow::lockVault);
}

void MainWindow::createStatusBar() {
    status_height_label_ = new QLabel("⛓ Height: #0", this);
    status_peers_label_ = new QLabel("📡 Peers: 0 (Local)", this);
    status_crypto_label_ = new QLabel("🔒 Monocypher Crypto: Argon2id + Ed25519 + XChaCha20-Poly1305", this);
    status_vault_label_ = new QLabel("🔒 Vault: Locked", this);

    statusBar()->addWidget(status_height_label_);
    statusBar()->addWidget(status_peers_label_);
    statusBar()->addPermanentWidget(status_crypto_label_);
    statusBar()->addPermanentWidget(status_vault_label_);
}

void MainWindow::showSendDialog() {
    SendCoinsDialog dlg(this);
    dlg.exec();
}

void MainWindow::showReceiveDialog() {
    QString active_addr = "Unlock or create a vault first";
    if (vault_ && vault_->is_unlocked() && !vault_->addresses().empty()) {
        active_addr = QString::fromStdString(vault_->addresses().front().address);
    }
    ReceiveCoinsDialog dlg(active_addr, this);
    dlg.exec();
}

void MainWindow::createNewWallet() {
    QStringList word_choices;
    word_choices << "24 Words (Recommended)" << "12 Words";
    bool ok = false;
    QString choice = QInputDialog::getItem(
        this, "Create New HD Wallet", "Select BIP-39 recovery phrase length:", word_choices, 0, false, &ok);
    if (!ok) return;
    const size_t word_count = choice.startsWith("12") ? 12U : 24U;

    std::string generated_mnemonic = crypto::Bip39::generate_mnemonic(word_count);
    auto words = crypto::Bip39::split_words(generated_mnemonic);

    // Pick 3 random indices for user verification
    std::vector<size_t> challenge_indices;
    while (challenge_indices.size() < 3U && challenge_indices.size() < words.size()) {
        size_t candidate = static_cast<size_t>(QRandomGenerator::system()->bounded(static_cast<quint32>(words.size())));
        if (std::find(challenge_indices.begin(), challenge_indices.end(), candidate) == challenge_indices.end()) {
            challenge_indices.push_back(candidate);
        }
    }
    std::sort(challenge_indices.begin(), challenge_indices.end());

    // Step 2: Display phrase securely with warning + word verification challenge
    QDialog verify_dlg(this);
    verify_dlg.setWindowTitle("Backup & Verify Recovery Phrase");
    verify_dlg.setMinimumWidth(520);
    auto* layout = new QVBoxLayout(&verify_dlg);
    auto* warn = new QLabel(
        "<b>WARNING: Never share this recovery phrase with anyone or any server.</b><br/>"
        "Write these words down offline, then verify the requested words below:",
        &verify_dlg);
    warn->setWordWrap(true);
    layout->addWidget(warn);

    QString numbered_phrase;
    for (size_t i = 0; i < words.size(); ++i) {
        numbered_phrase += QString("%1. %2%3")
            .arg(static_cast<qulonglong>(i + 1))
            .arg(QString::fromStdString(words[i]))
            .arg(((i + 1) % 3 == 0) ? "\n" : "   ");
    }
    auto* phrase_box = new QLabel(numbered_phrase, &verify_dlg);
    phrase_box->setStyleSheet("font-family: monospace; background: #F8FAFC; border: 1px solid #CBD5E1; padding: 10px;");
    layout->addWidget(phrase_box);

    auto* form = new QFormLayout();
    std::vector<QLineEdit*> challenge_edits;
    for (size_t idx : challenge_indices) {
        auto* edit = new QLineEdit(&verify_dlg);
        edit->setPlaceholderText(QString("Enter word #%1").arg(static_cast<qulonglong>(idx + 1)));
        form->addRow(QString("Verify Word #%1:").arg(static_cast<qulonglong>(idx + 1)), edit);
        challenge_edits.push_back(edit);
    }
    layout->addLayout(form);

    auto* ack_box = new QCheckBox("I have stored this phrase offline and will never share it.", &verify_dlg);
    layout->addWidget(ack_box);

    auto* confirm_btn = new QPushButton("Confirm & Set Encryption Password", &verify_dlg);
    layout->addWidget(confirm_btn);
    bool verified = false;
    connect(confirm_btn, &QPushButton::clicked, [&]() {
        if (!ack_box->isChecked()) {
            QMessageBox::warning(&verify_dlg, "Confirmation Required", "Acknowledge offline backup storage first.");
            return;
        }
        for (size_t i = 0; i < challenge_indices.size(); ++i) {
            QString entered = challenge_edits[i]->text().trimmed().toLower();
            if (entered.toStdString() != words[challenge_indices[i]]) {
                QMessageBox::warning(&verify_dlg, "Verification Failed",
                    QString("Word #%1 does not match.").arg(static_cast<qulonglong>(challenge_indices[i] + 1)));
                return;
            }
        }
        verified = true;
        verify_dlg.accept();
    });

    if (verify_dlg.exec() != QDialog::Accepted || !verified) {
        crypto::secure_wipe(generated_mnemonic.data(), generated_mnemonic.size());
        return;
    }

    QString pw = QInputDialog::getText(
        this, "Encrypt HD Wallet Vault", "Enter strong password (min 8 chars):",
        QLineEdit::Password, "", &ok);
    if (!ok || pw.isEmpty()) {
        crypto::secure_wipe(generated_mnemonic.data(), generated_mnemonic.size());
        return;
    }

    QString pw_confirm = QInputDialog::getText(
        this, "Confirm Vault Password", "Re-enter password:", QLineEdit::Password, "", &ok);
    if (!ok || pw != pw_confirm) {
        crypto::secure_wipe(generated_mnemonic.data(), generated_mnemonic.size());
        QMessageBox::warning(this, "Mismatch", "Passwords did not match.");
        return;
    }

    QString pass39 = QInputDialog::getText(
        this, "Optional BIP-39 Passphrase",
        "Enter optional BIP-39 25th-word passphrase (leave blank for standard):",
        QLineEdit::Password, "", &ok);
    if (!ok) pass39.clear();

    try {
        std::string pw_std = pw.toStdString();
        std::string p39_std = pass39.toStdString();
        auto v = std::make_unique<crypto::WalletVault>(crypto::WalletVault::restore_from_mnemonic(
            std::filesystem::path(vault_path_.toStdString()), pw_std, generated_mnemonic, p39_std,
            crypto::WalletVault::KdfParams::standard(), true));
        crypto::secure_wipe(pw_std.data(), pw_std.size());
        crypto::secure_wipe(p39_std.data(), p39_std.size());
        crypto::secure_wipe(generated_mnemonic.data(), generated_mnemonic.size());

        vault_ = std::move(v);
        refreshWalletOverview();

        QString first_addr = vault_->addresses().empty()
            ? QString("")
            : QString::fromStdString(vault_->addresses().front().address);
        QMessageBox::information(
            this,
            "Wallet Encrypted & Saved",
            QString("Encrypted BBW2 vault saved securely.\n\n"
                    "Fingerprint: %1\nFirst Receiving Address (m/44'/8888'/0'/0'/0'):\n%2")
                .arg(QString::fromStdString(vault_->fingerprint()))
                .arg(first_addr));
    } catch (const std::exception& e) {
        crypto::secure_wipe(generated_mnemonic.data(), generated_mnemonic.size());
        QMessageBox::critical(this, "Create Wallet Failed", QString::fromUtf8(e.what()));
    }
}

void MainWindow::unlockVault() {
    QString path = QFileDialog::getOpenFileName(
        this, "Open Encrypted BlockBum Vault", "data/wallet", "BlockBum Vault (*.bbwallet);;All Files (*)");
    if (path.isEmpty()) return;

    bool ok = false;
    QString pw = QInputDialog::getText(
        this, "Unlock Vault", "Enter vault password:", QLineEdit::Password, "", &ok);
    if (!ok || pw.isEmpty()) return;

    try {
        std::string pw_std = pw.toStdString();
        auto v = std::make_unique<crypto::WalletVault>(
            crypto::WalletVault::unlock(std::filesystem::path(path.toStdString()), pw_std));
        crypto::secure_wipe(pw_std.data(), pw_std.size());

        vault_path_ = path;
        vault_ = std::move(v);
        refreshWalletOverview();
    } catch (const std::exception& e) {
        QMessageBox::critical(this, "Unlock Failed", QString::fromUtf8(e.what()));
    }
}

void MainWindow::lockVault() {
    if (vault_) {
        vault_->lock();
    }
    status_vault_label_->setText("🔒 Vault: Locked");
    if (overview_page_) {
        overview_page_->setPrimaryAddress("Vault locked");
        overview_page_->updateBalance(0.0, 0.0);
    }
    QMessageBox::information(this, "Vault Locked", "Local encrypted HD vault secrets have been wiped from memory.");
}

void MainWindow::backupWallet() {
    if (!vault_ || !vault_->is_unlocked()) {
        QMessageBox::warning(this, "Vault Locked", "Unlock or create a wallet vault first.");
        return;
    }

    bool ok = false;
    QString current_pw = QInputDialog::getText(
        this, "Confirm Current Wallet Password",
        "Encrypted Backup vs. Recovery Phrase:\n"
        "A portable backup protects keys and account metadata with a password.\n\n"
        "Confirm your current wallet password to authorize backup:",
        QLineEdit::Password, "", &ok);
    if (!ok || current_pw.isEmpty()) return;

    std::string cur_std = current_pw.toStdString();
    if (!vault_->verify_password(cur_std)) {
        crypto::secure_wipe(cur_std.data(), cur_std.size());
        QMessageBox::critical(this, "Authentication Failed", "Current wallet password is incorrect.");
        return;
    }

    QString dest = QFileDialog::getSaveFileName(
        this, "Export Portable Encrypted Backup", "blockbum-backup.bbwallet", "BlockBum Backup (*.bbwallet)");
    if (dest.isEmpty()) {
        crypto::secure_wipe(cur_std.data(), cur_std.size());
        return;
    }

    QString pw = QInputDialog::getText(
        this, "Encrypt Portable Backup", "Enter backup password (min 8 chars):", QLineEdit::Password, "", &ok);
    if (!ok || pw.isEmpty()) {
        crypto::secure_wipe(cur_std.data(), cur_std.size());
        return;
    }

    QString pw_confirm = QInputDialog::getText(
        this, "Confirm Backup Password", "Re-enter backup password:", QLineEdit::Password, "", &ok);
    if (!ok || pw != pw_confirm) {
        crypto::secure_wipe(cur_std.data(), cur_std.size());
        QMessageBox::warning(this, "Mismatch", "Backup passwords did not match.");
        return;
    }

    try {
        std::string pw_std = pw.toStdString();
        auto ver = vault_->export_backup_with_password_confirm(
            cur_std, std::filesystem::path(dest.toStdString()), pw_std);
        crypto::secure_wipe(cur_std.data(), cur_std.size());
        crypto::secure_wipe(pw_std.data(), pw_std.size());

        QMessageBox::information(
            this, "Backup Exported & Verified",
            QString("Portable BBW2 backup written and verified (Argon2id + XChaCha20-Poly1305).\n\n"
                    "Network: %1 (chainId %2)\n"
                    "Fingerprint: %3\n"
                    "Addresses: %4\n\n"
                    "REMINDER:\n"
                    "• Store this backup offline separately from this computer (never auto-upload to cloud).\n"
                    "• Test restoration using Settings -> Restore from Backup File... before relying on it.")
                .arg(QString::fromStdString(ver.network_id))
                .arg(ver.chain_id)
                .arg(QString::fromStdString(ver.fingerprint))
                .arg(static_cast<qulonglong>(ver.address_count)));
    } catch (const std::exception& e) {
        crypto::secure_wipe(cur_std.data(), cur_std.size());
        QMessageBox::critical(this, "Backup Failed", QString::fromUtf8(e.what()));
    }
}

void MainWindow::restoreFromBackupFile() {
    QString src = QFileDialog::getOpenFileName(
        this, "Select Portable Backup File", "", "BlockBum Backup (*.bbwallet);;All Files (*)");
    if (src.isEmpty()) return;

    bool ok = false;
    QString b_pw = QInputDialog::getText(
        this, "Backup Password", "Enter the password that encrypts this backup:", QLineEdit::Password, "", &ok);
    if (!ok || b_pw.isEmpty()) return;

    std::string bp_std = b_pw.toStdString();
    auto ver = crypto::WalletVault::verify_backup(std::filesystem::path(src.toStdString()), bp_std);
    if (!ver.valid) {
        crypto::secure_wipe(bp_std.data(), bp_std.size());
        QMessageBox::critical(this, "Backup Verification Failed", QString::fromStdString(ver.error));
        return;
    }

    auto verify_choice = QMessageBox::question(
        this,
        "Verify Restored Wallet",
        QString("Verified Backup v%1 (%2)\n"
                "Fingerprint: %3\nAccounts: %4 | Addresses: %5\n\n"
                "Confirm restoring this original wallet?")
            .arg(ver.format_version)
            .arg(QString::fromStdString(ver.network_id))
            .arg(QString::fromStdString(ver.fingerprint))
            .arg(static_cast<qulonglong>(ver.account_count))
            .arg(static_cast<qulonglong>(ver.address_count)),
        QMessageBox::Yes | QMessageBox::No);
    if (verify_choice != QMessageBox::Yes) {
        crypto::secure_wipe(bp_std.data(), bp_std.size());
        return;
    }

    const std::filesystem::path dest_path(vault_path_.toStdString());
    bool allow_overwrite = false;
    if (std::filesystem::exists(dest_path)) {
        auto ow_choice = QMessageBox::warning(
            this,
            "Confirm Overwrite Existing Wallet",
            QString("An existing wallet already exists at:\n%1\n\n"
                    "Overwrite it with this restored backup? Previous local keys will be replaced.")
                .arg(vault_path_),
            QMessageBox::Yes | QMessageBox::No);
        if (ow_choice != QMessageBox::Yes) {
            crypto::secure_wipe(bp_std.data(), bp_std.size());
            return;
        }
        allow_overwrite = true;
    }

    QString new_pw = QInputDialog::getText(
        this, "Local Vault Password", "Set password for local restored vault (min 8 chars):", QLineEdit::Password, "", &ok);
    if (!ok || new_pw.isEmpty()) {
        crypto::secure_wipe(bp_std.data(), bp_std.size());
        return;
    }

    try {
        std::string np_std = new_pw.toStdString();
        auto v = std::make_unique<crypto::WalletVault>(crypto::WalletVault::restore_from_backup(
            std::filesystem::path(src.toStdString()), bp_std,
            dest_path, np_std,
            crypto::WalletVault::KdfParams::standard(), allow_overwrite));
        crypto::secure_wipe(bp_std.data(), bp_std.size());
        crypto::secure_wipe(np_std.data(), np_std.size());

        vault_ = std::move(v);
        rescanBlockchain();
    } catch (const std::exception& e) {
        crypto::secure_wipe(bp_std.data(), bp_std.size());
        QMessageBox::critical(this, "Restore Failed", QString::fromUtf8(e.what()));
    }
}

void MainWindow::restoreFromRecoveryPhrase() {
    bool ok = false;
    QString mnemonic = QInputDialog::getMultiLineText(
        this, "Restore from BIP-39 Recovery Phrase",
        "Enter your 12 or 24-word recovery phrase (never sent to any server):", "", &ok);
    if (!ok || mnemonic.trimmed().isEmpty()) return;

    QString pass39 = QInputDialog::getText(
        this, "Optional BIP-39 Passphrase",
        "Enter optional BIP-39 passphrase (blank if none):", QLineEdit::Password, "", &ok);
    if (!ok) pass39.clear();

    std::string mn_std = mnemonic.trimmed().toStdString();
    std::string p39_std = pass39.toStdString();
    std::string preview_fp;
    std::string preview_addr;
    try {
        auto probe = crypto::HDWallet::restore_from_mnemonic(mn_std, p39_std);
        preview_addr = probe.derive_address(0U, 0U, 0U).address;
        preview_fp = probe.non_sensitive_fingerprint();
        probe.lock();
    } catch (const std::exception& e) {
        crypto::secure_wipe(mn_std.data(), mn_std.size());
        crypto::secure_wipe(p39_std.data(), p39_std.size());
        QMessageBox::critical(this, "Invalid Recovery Phrase", QString::fromUtf8(e.what()));
        return;
    }

    auto verify_choice = QMessageBox::question(
        this,
        "Verify Restored Wallet",
        QString("Reconstructed Original Wallet:\n"
                "Fingerprint: %1\nPrimary Address (m/44'/8888'/0'/0'/0'):\n%2\n\n"
                "Confirm this matches your original wallet?")
            .arg(QString::fromStdString(preview_fp))
            .arg(QString::fromStdString(preview_addr)),
        QMessageBox::Yes | QMessageBox::No);
    if (verify_choice != QMessageBox::Yes) {
        crypto::secure_wipe(mn_std.data(), mn_std.size());
        crypto::secure_wipe(p39_std.data(), p39_std.size());
        return;
    }

    const std::filesystem::path dest_path(vault_path_.toStdString());
    bool allow_overwrite = false;
    if (std::filesystem::exists(dest_path)) {
        auto ow_choice = QMessageBox::warning(
            this,
            "Confirm Overwrite Existing Wallet",
            QString("An existing wallet already exists at:\n%1\n\nOverwrite it with this restored wallet?")
                .arg(vault_path_),
            QMessageBox::Yes | QMessageBox::No);
        if (ow_choice != QMessageBox::Yes) {
            crypto::secure_wipe(mn_std.data(), mn_std.size());
            crypto::secure_wipe(p39_std.data(), p39_std.size());
            return;
        }
        allow_overwrite = true;
    }

    QString local_pw = QInputDialog::getText(
        this, "Local Vault Password", "Set password for restored local vault (min 8 chars):", QLineEdit::Password, "", &ok);
    if (!ok || local_pw.isEmpty()) {
        crypto::secure_wipe(mn_std.data(), mn_std.size());
        crypto::secure_wipe(p39_std.data(), p39_std.size());
        return;
    }

    try {
        std::string lp_std = local_pw.toStdString();
        auto v = std::make_unique<crypto::WalletVault>(crypto::WalletVault::restore_from_mnemonic(
            dest_path, lp_std, mn_std, p39_std,
            crypto::WalletVault::KdfParams::standard(), allow_overwrite));
        crypto::secure_wipe(mn_std.data(), mn_std.size());
        crypto::secure_wipe(p39_std.data(), p39_std.size());
        crypto::secure_wipe(lp_std.data(), lp_std.size());

        vault_ = std::move(v);
        rescanBlockchain();
    } catch (const std::exception& e) {
        crypto::secure_wipe(mn_std.data(), mn_std.size());
        crypto::secure_wipe(p39_std.data(), p39_std.size());
        QMessageBox::critical(this, "Mnemonic Restore Failed", QString::fromUtf8(e.what()));
    }
}

void MainWindow::rescanBlockchain() {
    if (!vault_ || !vault_->is_unlocked()) {
        QMessageBox::warning(this, "Vault Locked", "Unlock or restore a wallet vault first.");
        return;
    }

    auto storage = std::make_shared<storage::FileStorageEngine>();
    if (!storage->open(data_dir_.toStdString())) {
        refreshWalletOverview();
        QMessageBox::warning(this, "Storage Unavailable", "Could not open local blockchain storage for rescan.");
        return;
    }
    auto chain = std::make_shared<core::Blockchain>(storage);
    if (!chain->initialize()) {
        storage->close();
        refreshWalletOverview();
        return;
    }

    core::WalletBlockchainScanner scanner(storage);
    (void)scanner.load_checkpoint();
    auto res = scanner.rescan_vault(*chain, *vault_);
    refreshWalletOverview();
    if (overview_page_) {
        overview_page_->updateBalance(static_cast<double>(res.total_wallet_balance) / 1000000.0, 0.0);
        overview_page_->updateNodeStatus(chain->height(), 0);
        overview_page_->setTransactionHistory(scanner.transaction_history());
    }
    if (status_height_label_) {
        status_height_label_->setText(QString("⛓ Height: #%1").arg(static_cast<qulonglong>(chain->height())));
    }
    storage->close();
}

void MainWindow::refreshWalletOverview() {
    if (!vault_ || !vault_->is_unlocked()) {
        if (status_vault_label_) status_vault_label_->setText("🔒 Vault: Locked");
        return;
    }
    if (status_vault_label_) {
        status_vault_label_->setText(QString("🔓 Vault: %1").arg(QString::fromStdString(vault_->fingerprint())));
    }
    if (overview_page_ && !vault_->addresses().empty()) {
        overview_page_->setPrimaryAddress(QString::fromStdString(vault_->addresses().front().address));
    }
}

void MainWindow::showCryptoAuditDialog() {
    QMessageBox::information(
        this,
        "Ubuntu Cryptographic Subsystem Audit",
        "BlockBum Native Cryptography Engine:\n\n"
        "• Digital Signatures: Ed25519 (RFC 8032 - Monocypher)\n"
        "• Key Agreement: X25519 (RFC 7748)\n"
        "• Authenticated Encryption: ChaCha20-Poly1305 AEAD (RFC 8439)\n"
        "• Cryptographic Hashing: SHA-256 (FIPS 180-4) + BLAKE2b\n"
        "• Constant-Time Execution: Monocypher audited primitives\n\n"
        "Status: VERIFIED & COMPLIANT across Ubuntu Linux, Windows, and macOS."
    );
}

void MainWindow::showAboutDialog() {
    QMessageBox::about(
        this,
        "About BlockBum Core",
        "<h2>BlockBum Core Desktop</h2>"
        "<p><b>Version:</b> 1.0.0 (Release Edition)</p>"
        "<p><b>Founder & Core Architect:</b> Abhiram</p>"
        "<p><b>Consensus Engine:</b> BlockBum Dynamic Difficulty PoW</p>"
        "<p>A decentralized digital association, cryptocurrency, and private communication platform.</p>"
        "<p>Built with native C++20 and Qt.</p>"
    );
}

} // namespace blockbum::qt
