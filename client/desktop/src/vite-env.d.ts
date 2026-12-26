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
  restoreMnemonic: (opts: {
    mnemonic: string;
    bip39Passphrase?: string;
    password: string;
    accountLabel?: string;
    overwrite?: boolean;
  }) => Promise<VaultPublicSummary>;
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
