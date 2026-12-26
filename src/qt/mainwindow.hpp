#pragma once

#include <QMainWindow>
#include <QTabWidget>
#include <QLabel>
#include <QAction>
#include <memory>
#include "blockbum/crypto/wallet_vault.hpp"

namespace blockbum::qt {

class OverviewPage;

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() override = default;

private slots:
    void showSendDialog();
    void showReceiveDialog();
    void showAboutDialog();
    void showCryptoAuditDialog();
    void createNewWallet();
    void unlockVault();
    void lockVault();
    void backupWallet();
    void restoreFromBackupFile();
    void restoreFromRecoveryPhrase();
    void rescanBlockchain();

private:
    void createActions();
    void createMenus();
    void createToolBars();
    void createStatusBar();
    void setupCentralWidget();
    void refreshWalletOverview();

    QTabWidget* tab_widget_{nullptr};
    OverviewPage* overview_page_{nullptr};
    std::unique_ptr<crypto::WalletVault> vault_;
    QString vault_path_{"data/wallet/default.bbwallet"};
    QString data_dir_{"data/devnet"};

    // Actions
    QAction* create_wallet_action_{nullptr};
    QAction* unlock_vault_action_{nullptr};
    QAction* backup_wallet_action_{nullptr};
    QAction* restore_file_action_{nullptr};
    QAction* restore_phrase_action_{nullptr};
    QAction* rescan_action_{nullptr};
    QAction* send_action_{nullptr};
    QAction* receive_action_{nullptr};
    QAction* lock_vault_action_{nullptr};
    QAction* about_action_{nullptr};
    QAction* crypto_audit_action_{nullptr};
    QAction* quit_action_{nullptr};

    // Status bar widgets
    QLabel* status_height_label_{nullptr};
    QLabel* status_peers_label_{nullptr};
    QLabel* status_crypto_label_{nullptr};
    QLabel* status_vault_label_{nullptr};
};

} // namespace blockbum::qt
