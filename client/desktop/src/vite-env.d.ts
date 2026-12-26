/// <reference types="vite/client" />

declare module "*.png" {
  const src: string;
  export default src;
}

declare module "*.webp" {
  const src: string;
  export default src;
}

declare module "*.jpg" {
  const src: string;
  export default src;
}

export interface VaultAccountSummary {
  accountIndex: number;
  label: string;
  nextExternalIndex: number;
  nextInternalIndex: number;
}

export interface VaultAddressSummary {
  account: number;
  change: number;
  index: number;
  derivationPath: string;
  address: string;
  publicKeyHex: string;
  label: string;
  used?: boolean;
  balanceAtomic?: number;
  nonce?: number;
}

export interface RestorePreviewSummary {
  valid: boolean;
  wordCount?: number;
  hasPassphrase?: boolean;
  formatVersion?: number;
  minReaderVersion?: number;
  networkId?: string;
  chainId?: number;
  derivationScheme: string;
  derivationPath: string;
  backupCreatedAt?: string | null;
  fingerprint: string;
  primaryAddress: string;
  primaryPath: string;
  publicKeyHex?: string;
  previewAddresses?: { path: string; address: string; label: string }[];
  accounts?: VaultAccountSummary[];
  addresses?: { account: number; change: number; index: number; derivationPath: string; address: string; label: string }[];
  vaultExists: boolean;
  vaultPath: string;
}

export interface NodeSyncResult {
  synced: boolean;
  tipHeight: number;
  blocksScanned: number;
  usedAddressCount: number;
  totalBalanceAtomic: number;
  totalBalanceBum: number;
  transactions: {
    tx_id: string;
    type: 'send' | 'receive' | 'reward';
    counterparty: string;
    walletAddress: string;
    derivationPath: string;
    amount_bum: number;
    fee_bum: number;
    timestamp: string;
    status: 'confirmed' | 'pending';
    block_height: number;
  }[];
  summary: VaultPublicSummary;
}

export interface VaultPublicSummary {
  ok?: boolean;
  unlocked: boolean;
  exists?: boolean;
  fingerprint: string | null;
  derivationSchema?: string;
  primaryAddress?: string;
  primaryPath?: string;
  publicKeyHex?: string;
  accounts: VaultAccountSummary[];
  addresses: VaultAddressSummary[];
  vaultPath: string;
}

export interface BlockBumVaultBridge {
  getStatus: () => Promise<VaultPublicSummary>;
  beginCreate: (opts: { wordCount: 12 | 24 }) => Promise<{
    wordCount: number;
    words: string[];
    challengeIndices: number[];
  }>;
  cancelCreate: () => Promise<{ cancelled: boolean }>;
  completeCreate: (opts: {
    challengeAnswers: Record<number, string>;
    bip39Passphrase?: string;
    password: string;
    accountLabel?: string;
    overwrite?: boolean;
  }) => Promise<VaultPublicSummary>;
  previewMnemonic: (opts: { mnemonic: string; bip39Passphrase?: string }) => Promise<RestorePreviewSummary>;
  restoreMnemonic: (opts: {
    mnemonic: string;
    bip39Passphrase?: string;
    password: string;
    accountLabel?: string;
    overwrite?: boolean;
  }) => Promise<VaultPublicSummary>;
  pickBackupFile: () => Promise<{ canceled: boolean; filePath?: string }>;
  previewBackupFile: (opts: { srcPath: string; backupPassword: string }) => Promise<RestorePreviewSummary>;
  restoreBackupPath: (opts: {
    srcPath: string;
    backupPassword: string;
    localPassword: string;
    overwrite?: boolean;
  }) => Promise<VaultPublicSummary>;
  checkNode: (opts: { nodeUrl: string; authToken?: string }) => Promise<{
    connected: boolean;
    network: string;
    version: string;
    currentHeight: number;
    tipHash: string;
    peerCount: number;
    syncStatus: string;
  }>;
  syncNode: (opts: {
    nodeUrl: string;
    authToken?: string;
    gapLimit?: number;
    maxAccounts?: number;
  }) => Promise<NodeSyncResult>;
  unlock: (opts: { password: string }) => Promise<VaultPublicSummary>;
  lock: () => Promise<{ locked: boolean }>;
  changePassword: (opts: { currentPassword: string; newPassword: string }) => Promise<{
    ok: boolean;
    fingerprint: string;
  }>;
  createAccount: (opts: { label: string }) => Promise<{
    account: VaultAccountSummary;
    address: VaultAddressSummary;
    summary: VaultPublicSummary;
  }>;
  deriveNextAddress: (opts?: { account?: number; change?: number; label?: string }) => Promise<{
    derived: VaultAddressSummary;
    summary: VaultPublicSummary;
  }>;
  exportBackup: (opts: { currentPassword: string; backupPassword: string }) => Promise<{
    ok?: boolean;
    verified?: boolean;
    canceled?: boolean;
    destPath?: string;
    formatVersion?: number;
    networkId?: string;
    chainId?: number;
    derivationScheme?: string;
    derivationPath?: string;
    backupCreatedAt?: string;
    fingerprint?: string;
    addressCount?: number;
  }>;
  restoreBackup: (opts: { backupPassword: string; localPassword: string }) => Promise<VaultPublicSummary & { canceled?: boolean }>;
}

declare global {
  interface Window {
    blockbumVault?: BlockBumVaultBridge;
  }
}
