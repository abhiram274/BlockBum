const crypto = require('node:crypto');
const fs = require('node:fs');
const path = require('node:path');
const { pathToFileURL } = require('node:url');

let sdkPromise = null;
function loadHdSdk() {
  if (!sdkPromise) {
    const candidates = [
      path.join(__dirname, 'sdk-dist', 'hd_wallet.js'),
      path.join(__dirname, '..', '..', 'sdk', 'typescript', 'dist', 'hd_wallet.js')
    ];
    const target = candidates.find((p) => fs.existsSync(p));
    if (!target) {
      throw new Error('BlockBum HD SDK bundle not found. Run npm run build in sdk/typescript.');
    }
    sdkPromise = import(pathToFileURL(target).href);
  }
  return sdkPromise;
}

function wipeBuffer(buf) {
  if (Buffer.isBuffer(buf) || buf instanceof Uint8Array) {
    buf.fill(0);
  }
}

function atomicWriteFile(targetPath, dataBuffer) {
  const dir = path.dirname(targetPath);
  if (!fs.existsSync(dir)) {
    fs.mkdirSync(dir, { recursive: true });
  }
  const tmpPath = `${targetPath}.tmp`;
  const fd = fs.openSync(tmpPath, 'w', 0o600);
  try {
    fs.writeFileSync(fd, dataBuffer);
    fs.fsyncSync(fd);
  } finally {
    fs.closeSync(fd);
  }
  if (fs.existsSync(targetPath)) {
    try {
      fs.copyFileSync(targetPath, `${targetPath}.bak`);
    } catch {
      // Best-effort backup copy
    }
  }
  fs.renameSync(tmpPath, targetPath);
}

class DesktopVaultService {
  constructor(vaultDir) {
    this.vaultDir = vaultDir;
    this.defaultVaultPath = path.join(vaultDir, 'default.bbvault.json');
    this.activeWallet = null;
    this.activeMeta = null;
    this.activeKey = null;
    this.activeSalt = null;
    this.activeKdf = { name: 'scrypt', N: 32768, r: 8, p: 1, keyLen: 32 };
    this.pendingCreation = null;
  }

  hasSavedVault() {
    return {
      exists: fs.existsSync(this.defaultVaultPath),
      unlocked: Boolean(this.activeWallet && this.activeWallet.isUnlocked()),
      vaultPath: this.defaultVaultPath,
      fingerprint: this.activeWallet ? this.activeWallet.nonSensitiveFingerprint() : null,
      accounts: this.activeMeta ? this.activeMeta.accounts : [],
      addresses: this.activeMeta ? this.activeMeta.addresses : []
    };
  }

  async beginWalletCreation({ wordCount = 24 } = {}) {
    if (wordCount !== 12 && wordCount !== 24) {
      throw new Error('Recovery phrase length must be 12 or 24 words.');
    }
    const { Bip39 } = await loadHdSdk();
    const mnemonic = Bip39.generateMnemonic(wordCount);
    const words = mnemonic.split(' ');

    const picked = new Set();
    while (picked.size < 3) {
      picked.add(crypto.randomInt(0, words.length));
    }
    const challengeIndices = Array.from(picked).sort((a, b) => a - b);

    this.pendingCreation = { mnemonic, wordCount, challengeIndices };
    return {
      wordCount,
      words,
      challengeIndices
    };
  }

  cancelWalletCreation() {
    if (this.pendingCreation) {
      this.pendingCreation.mnemonic = '';
      this.pendingCreation = null;
    }
    return { cancelled: true };
  }

  async completeWalletCreation({
    challengeAnswers,
    bip39Passphrase = '',
    password,
    accountLabel = 'Primary',
    overwrite = true
  }) {
    if (!this.pendingCreation) {
      throw new Error('No pending wallet creation session. Generate a phrase first.');
    }
    const { mnemonic, challengeIndices } = this.pendingCreation;
    const words = mnemonic.split(' ');

    for (const idx of challengeIndices) {
      const provided = String((challengeAnswers && challengeAnswers[idx]) || '').trim().toLowerCase();
      if (provided !== words[idx]) {
        throw new Error(`Verification failed for word #${idx + 1}. Please double-check your offline backup.`);
      }
    }

    this._validatePassword(password);
    if (!overwrite && fs.existsSync(this.defaultVaultPath)) {
      throw new Error('A saved vault already exists at default location.');
    }

    const { HDWallet, Bip39 } = await loadHdSdk();
    const seed64 = Bip39.mnemonicToSeed(mnemonic, bip39Passphrase || '');
    this.pendingCreation.mnemonic = '';
    this.pendingCreation = null;

    return this._initializeAndSaveFromSeed(HDWallet, seed64, password, accountLabel);
  }

  async restoreFromMnemonic({
    mnemonic,
    bip39Passphrase = '',
    password,
    accountLabel = 'Primary',
    overwrite = true
  }) {
    this._validatePassword(password);
    if (!overwrite && fs.existsSync(this.defaultVaultPath)) {
      throw new Error('A saved vault already exists.');
    }

    const { HDWallet, Bip39 } = await loadHdSdk();
    const val = Bip39.validateMnemonic(mnemonic);
    if (!val.isValid) {
      throw new Error(`Invalid recovery phrase: ${val.detail}`);
    }
    const seed64 = Bip39.mnemonicToSeed(mnemonic, bip39Passphrase || '');
    return this._initializeAndSaveFromSeed(HDWallet, seed64, password, accountLabel);
  }

  async unlockVault({ password }) {
    if (!fs.existsSync(this.defaultVaultPath)) {
      throw new Error('No encrypted wallet vault found on disk.');
    }
    const raw = JSON.parse(fs.readFileSync(this.defaultVaultPath, 'utf8'));
    const { payload, derivedKey, salt, kdf } = this._decryptVaultObject(raw, password);

    const { HDWallet } = await loadHdSdk();
    const seed64 = Buffer.from(payload.masterSeedHex, 'hex');
    const wallet = HDWallet.fromMasterSeed(new Uint8Array(seed64));
    wipeBuffer(seed64);

    for (const addr of payload.addresses) {
      wallet.deriveAddress(addr.account, addr.change, addr.index);
    }
    if (payload.addresses.length === 0) {
      const p0 = wallet.deriveAddress(0, 0, 0);
      payload.addresses.push({
        account: 0,
        change: 0,
        index: 0,
        derivationPath: p0.derivationPath,
        address: p0.address,
        publicKeyHex: Buffer.from(p0.publicKey).toString('hex'),
        label: 'Primary #0'
      });
    }

    this.lockVault();
    this.activeWallet = wallet;
    this.activeKey = derivedKey;
    this.activeSalt = salt;
    this.activeKdf = kdf;
    this.activeMeta = {
      createdAt: payload.createdAt,
      masterSeedHex: payload.masterSeedHex,
      accounts: payload.accounts,
      addresses: payload.addresses
    };

    return this._publicSummary();
  }

  lockVault() {
    if (this.activeWallet) {
      this.activeWallet.lock();
      this.activeWallet = null;
    }
    wipeBuffer(this.activeKey);
    wipeBuffer(this.activeSalt);
    this.activeKey = null;
    this.activeSalt = null;
    this.activeMeta = null;
    return { locked: true };
  }

  async createAccount({ label }) {
    this._requireUnlocked();
    let nextAcc = 0;
    for (const a of this.activeMeta.accounts) {
      if (a.accountIndex + 1 > nextAcc) nextAcc = a.accountIndex + 1;
    }
    const cleanLabel = String(label || '').trim() || `Account ${nextAcc}`;
    const info = this.activeWallet.deriveAddress(nextAcc, 0, 0);
    const accEntry = {
      accountIndex: nextAcc,
      label: cleanLabel,
      nextExternalIndex: 1,
      nextInternalIndex: 0
    };
    const addrEntry = {
      account: nextAcc,
      change: 0,
      index: 0,
      derivationPath: info.derivationPath,
      address: info.address,
      publicKeyHex: Buffer.from(info.publicKey).toString('hex'),
      label: `${cleanLabel} #0`
    };
    this.activeMeta.accounts.push(accEntry);
    this.activeMeta.addresses.push(addrEntry);
    this._persistCurrentVault();
    return {
      account: accEntry,
      address: addrEntry,
      summary: this._publicSummary()
    };
  }

  async deriveNextAddress({ account = 0, change = 0, label = '' } = {}) {
    this._requireUnlocked();
    let acc = this.activeMeta.accounts.find((a) => a.accountIndex === account);
    if (!acc) {
      acc = {
        accountIndex: account,
        label: account === 0 ? 'Primary' : `Account ${account}`,
        nextExternalIndex: 0,
        nextInternalIndex: 0
      };
      this.activeMeta.accounts.push(acc);
    }
    const idx = change === 0 ? acc.nextExternalIndex : acc.nextInternalIndex;
    const info = this.activeWallet.deriveAddress(account, change, idx);
    if (change === 0) acc.nextExternalIndex = idx + 1;
    else acc.nextInternalIndex = idx + 1;

    const addrEntry = {
      account,
      change,
      index: idx,
      derivationPath: info.derivationPath,
      address: info.address,
      publicKeyHex: Buffer.from(info.publicKey).toString('hex'),
      label: label || `${acc.label} #${idx}`
    };
    this.activeMeta.addresses.push(addrEntry);
    this._persistCurrentVault();
    return {
      derived: addrEntry,
      summary: this._publicSummary()
    };
  }

  exportBackupToFile({ currentPassword, destPath, backupPassword }) {
    this._requireUnlocked();
    if (!this.verifyPassword(currentPassword)) {
      throw new Error('Current wallet password confirmation failed.');
    }
    this._validatePassword(backupPassword);
    const salt = crypto.randomBytes(16);
    const backupKey = crypto.scryptSync(
      backupPassword,
      salt,
      32,
      { N: this.activeKdf.N, r: this.activeKdf.r, p: this.activeKdf.p, maxmem: 128 * 1024 * 1024 }
    );
    const exportedAt = new Date().toISOString();
    const container = this._buildEncryptedContainer(this.activeMeta, backupKey, salt, this.activeKdf, {
      isBackup: true,
      backupCreatedAt: exportedAt
    });
    wipeBuffer(backupKey);
    atomicWriteFile(destPath, Buffer.from(JSON.stringify(container, null, 2), 'utf8'));

    const verification = this.verifyBackupFile({ backupPath: destPath, backupPassword });
    if (!verification.valid) {
      try { fs.unlinkSync(destPath); } catch {}
      throw new Error(`Post-write backup verification failed: ${verification.error}`);
    }
    return {
      ok: true,
      verified: true,
      destPath,
      formatVersion: verification.formatVersion,
      minReaderVersion: verification.minReaderVersion,
      networkId: verification.networkId,
      chainId: verification.chainId,
      derivationScheme: verification.derivationScheme,
      derivationPath: verification.derivationPath,
      backupCreatedAt: verification.backupCreatedAt,
      fingerprint: verification.fingerprint,
      addressCount: verification.addressCount
    };
  }

  verifyBackupFile({ backupPath, backupPassword }) {
    try {
      const raw = JSON.parse(fs.readFileSync(backupPath, 'utf8'));
      const { payload } = this._decryptVaultObject(raw, backupPassword);
      const fpHash = payload.addresses && payload.addresses[0]?.publicKeyHex
        ? crypto.createHash('sha256').update(Buffer.from(payload.addresses[0].publicKeyHex, 'hex')).digest('hex').slice(0, 16)
        : 'EMPTY';
      return {
        valid: true,
        formatVersion: raw.header.formatVersion,
        minReaderVersion: raw.header.minReaderVersion,
        networkId: raw.header.networkId || 'blockbum-mainnet',
        chainId: raw.header.chainId || 8888,
        derivationScheme: raw.header.derivationScheme || 'SLIP-0010 Ed25519',
        derivationPath: raw.header.derivationSchema,
        backupCreatedAt: raw.header.backupCreatedAt || null,
        fingerprint: fpHash,
        accountCount: Array.isArray(payload.accounts) ? payload.accounts.length : 0,
        addressCount: Array.isArray(payload.addresses) ? payload.addresses.length : 0
      };
    } catch (err) {
      return {
        valid: false,
        error: err instanceof Error ? err.message : 'Invalid or corrupted backup file'
      };
    }
  }

  verifyPassword(candidatePassword) {
    this._requireUnlocked();
    const check = crypto.scryptSync(
      String(candidatePassword || ''),
      this.activeSalt,
      32,
      { N: this.activeKdf.N, r: this.activeKdf.r, p: this.activeKdf.p, maxmem: 128 * 1024 * 1024 }
    );
    const ok = check.length === this.activeKey.length && crypto.timingSafeEqual(check, this.activeKey);
    wipeBuffer(check);
    return ok;
  }

  changePassword({ currentPassword, newPassword }) {
    this._requireUnlocked();
    if (!this.verifyPassword(currentPassword)) {
      throw new Error('Current wallet password is incorrect.');
    }
    this._validatePassword(newPassword);
    const newSalt = crypto.randomBytes(16);
    const newKey = crypto.scryptSync(
      newPassword,
      newSalt,
      32,
      { N: this.activeKdf.N, r: this.activeKdf.r, p: this.activeKdf.p, maxmem: 128 * 1024 * 1024 }
    );
    wipeBuffer(this.activeKey);
    wipeBuffer(this.activeSalt);
    this.activeKey = newKey;
    this.activeSalt = newSalt;
    this._persistCurrentVault();
    return { ok: true, fingerprint: this.activeWallet.nonSensitiveFingerprint() };
  }

  async restoreFromBackupFile({ srcPath, backupPassword, localPassword }) {
    this._validatePassword(localPassword);
    const raw = JSON.parse(fs.readFileSync(srcPath, 'utf8'));
    const { payload } = this._decryptVaultObject(raw, backupPassword);
    const { HDWallet } = await loadHdSdk();
    const seed64 = Buffer.from(payload.masterSeedHex, 'hex');
    return this._initializeAndSaveFromSeed(
      HDWallet,
      new Uint8Array(seed64),
      localPassword,
      payload.accounts[0]?.label || 'Primary',
      payload
    );
  }

  _initializeAndSaveFromSeed(HDWallet, seed64, password, accountLabel, existingPayload = null) {
    const seedCopy = new Uint8Array(seed64);
    const wallet = HDWallet.fromMasterSeed(seedCopy);
    const masterSeedHex = Buffer.from(seedCopy).toString('hex');
    wipeBuffer(seedCopy);
    wipeBuffer(seed64);

    let accounts;
    let addresses;
    if (existingPayload && Array.isArray(existingPayload.addresses) && existingPayload.addresses.length > 0) {
      accounts = existingPayload.accounts;
      addresses = [];
      for (const a of existingPayload.addresses) {
        const d = wallet.deriveAddress(a.account, a.change, a.index);
        if (d.address !== a.address) {
          throw new Error('Backup address integrity check failed during deterministic re-derivation.');
        }
        addresses.push({
          ...a,
          publicKeyHex: Buffer.from(d.publicKey).toString('hex')
        });
      }
    } else {
      const p0 = wallet.deriveAddress(0, 0, 0);
      accounts = [
        {
          accountIndex: 0,
          label: String(accountLabel || 'Primary'),
          nextExternalIndex: 1,
          nextInternalIndex: 0
        }
      ];
      addresses = [
        {
          account: 0,
          change: 0,
          index: 0,
          derivationPath: p0.derivationPath,
          address: p0.address,
          publicKeyHex: Buffer.from(p0.publicKey).toString('hex'),
          label: `${accountLabel || 'Primary'} #0`
        }
      ];
    }

    const salt = crypto.randomBytes(16);
    const kdf = { name: 'scrypt', N: 32768, r: 8, p: 1, keyLen: 32 };
    const derivedKey = crypto.scryptSync(password, salt, 32, { N: kdf.N, r: kdf.r, p: kdf.p, maxmem: 128 * 1024 * 1024 });

    this.lockVault();
    this.activeWallet = wallet;
    this.activeKey = derivedKey;
    this.activeSalt = salt;
    this.activeKdf = kdf;
    this.activeMeta = {
      createdAt: existingPayload?.createdAt || new Date().toISOString(),
      masterSeedHex,
      accounts,
      addresses
    };
    this._persistCurrentVault();
    return this._publicSummary();
  }

  _persistCurrentVault() {
    this._requireUnlocked();
    const container = this._buildEncryptedContainer(this.activeMeta, this.activeKey, this.activeSalt, this.activeKdf);
    atomicWriteFile(this.defaultVaultPath, Buffer.from(JSON.stringify(container, null, 2), 'utf8'));
  }

  _buildEncryptedContainer(meta, keyBuf, saltBuf, kdf, opts = {}) {
    const iv = crypto.randomBytes(12);
    const header = {
      magic: 'BLOCKBUM_HD_VAULT_V2',
      formatVersion: 2,
      minReaderVersion: 2,
      networkId: opts.networkId || 'blockbum-mainnet',
      chainId: opts.chainId || 8888,
      walletType: 'slip0010_ed25519',
      derivationScheme: 'SLIP-0010 Ed25519',
      derivationSchema: "m/44'/8888'/account'/change'/index'",
      isBackup: Boolean(opts.isBackup),
      backupCreatedAt: opts.backupCreatedAt || null,
      kdf: {
        name: kdf.name,
        N: kdf.N,
        r: kdf.r,
        p: kdf.p,
        keyLen: kdf.keyLen,
        saltHex: Buffer.from(saltBuf).toString('hex')
      },
      cipher: {
        name: 'aes-256-gcm',
        ivHex: iv.toString('hex')
      }
    };
    const aad = Buffer.from(JSON.stringify(header), 'utf8');
    const cipher = crypto.createCipheriv('aes-256-gcm', keyBuf, iv);
    cipher.setAAD(aad);
    const plaintext = Buffer.from(JSON.stringify(meta), 'utf8');
    const ciphertext = Buffer.concat([cipher.update(plaintext), cipher.final()]);
    plaintext.fill(0);
    const authTag = cipher.getAuthTag();

    return {
      header,
      ciphertextHex: ciphertext.toString('hex'),
      authTagHex: authTag.toString('hex')
    };
  }

  _decryptVaultObject(raw, password) {
    if (!raw || !raw.header || raw.header.magic !== 'BLOCKBUM_HD_VAULT_V2') {
      throw new Error('Unrecognized encrypted wallet vault format.');
    }
    if ((raw.header.minReaderVersion || 2) > 2) {
      throw new Error('Wallet vault requires a newer BlockBum version.');
    }
    const kdf = raw.header.kdf;
    if (!kdf || kdf.name !== 'scrypt' || kdf.N > 262144 || kdf.r > 16 || kdf.p > 8) {
      throw new Error('Unsupported or unsafe KDF parameters in wallet header.');
    }
    const salt = Buffer.from(kdf.saltHex, 'hex');
    const iv = Buffer.from(raw.header.cipher.ivHex, 'hex');
    const authTag = Buffer.from(raw.authTagHex, 'hex');
    const ciphertext = Buffer.from(raw.ciphertextHex, 'hex');
    const aad = Buffer.from(JSON.stringify(raw.header), 'utf8');

    const derivedKey = crypto.scryptSync(
      String(password),
      salt,
      32,
      { N: kdf.N, r: kdf.r, p: kdf.p, maxmem: 128 * 1024 * 1024 }
    );
    try {
      const decipher = crypto.createDecipheriv('aes-256-gcm', derivedKey, iv);
      decipher.setAAD(aad);
      decipher.setAuthTag(authTag);
      const plaintext = Buffer.concat([decipher.update(ciphertext), decipher.final()]);
      const payload = JSON.parse(plaintext.toString('utf8'));
      plaintext.fill(0);
      return { payload, derivedKey, salt, kdf };
    } catch {
      wipeBuffer(derivedKey);
      throw new Error('Vault decryption failed: wrong password or corrupted backup.');
    }
  }

  _validatePassword(password) {
    if (typeof password !== 'string' || password.length < 8) {
      throw new Error('Wallet encryption password must be at least 8 characters.');
    }
  }

  _requireUnlocked() {
    if (!this.activeWallet || !this.activeWallet.isUnlocked() || !this.activeMeta) {
      throw new Error('Wallet vault is locked.');
    }
  }

  _publicSummary() {
    this._requireUnlocked();
    const primary = this.activeMeta.addresses[0] || null;
    return {
      ok: true,
      unlocked: true,
      fingerprint: this.activeWallet.nonSensitiveFingerprint(),
      derivationSchema: "m/44'/8888'/account'/change'/index'",
      primaryAddress: primary ? primary.address : '',
      primaryPath: primary ? primary.derivationPath : "m/44'/8888'/0'/0'/0'",
      publicKeyHex: primary ? primary.publicKeyHex : '',
      accounts: this.activeMeta.accounts.map((a) => ({ ...a })),
      addresses: this.activeMeta.addresses.map((a) => ({ ...a })),
      vaultPath: this.defaultVaultPath
    };
  }
}

module.exports = { DesktopVaultService };
