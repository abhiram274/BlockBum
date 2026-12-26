import * as crypto from 'node:crypto';
import { BIP39_ENGLISH_WORDS } from './bip39_wordlist.js';
import { deriveAddress, toHex } from './crypto.js';

export const HARDENED_BIT = 0x80000000;
export const BLOCKBUM_BIP44_PURPOSE = 44;
export const BLOCKBUM_COIN_TYPE = 8888;
const ED25519_PKCS8_PREFIX = Buffer.from('302e020100300506032b657004220420', 'hex');

const WORD_INDEX_MAP: Map<string, number> = new Map(
  BIP39_ENGLISH_WORDS.map((w, i) => [w, i])
);

export type MnemonicStatus =
  | 'valid'
  | 'invalid_word_count'
  | 'unknown_word'
  | 'invalid_checksum';

export interface MnemonicValidationResult {
  isValid: boolean;
  status: MnemonicStatus;
  wordCount: number;
  detail: string;
}

export interface Slip10ExtendedKey {
  key: Uint8Array;
  chainCode: Uint8Array;
}

export interface DerivedAddressInfo {
  account: number;
  change: number;
  index: number;
  derivationPath: string;
  address: string;
  publicKey: Uint8Array;
}

export function wipeBytes(buf: Uint8Array | null | undefined): void {
  if (buf && buf.length > 0) {
    buf.fill(0);
  }
}

export class Bip39 {
  public static readonly PBKDF2_ITERATIONS = 2048;

  public static splitWords(mnemonic: string): string[] {
    return mnemonic
      .trim()
      .toLowerCase()
      .split(/\s+/)
      .filter((w) => w.length > 0);
  }

  public static entropyToMnemonic(entropy: Uint8Array): string {
    const entBytes = entropy.length;
    if (![16, 20, 24, 28, 32].includes(entBytes)) {
      throw new Error('BIP-39 entropy must be 16, 20, 24, 28, or 32 bytes');
    }
    const entBits = entBytes * 8;
    const csBits = entBits / 32;
    const wordCount = (entBits + csBits) / 11;
    const checksum = new Uint8Array(crypto.createHash('sha256').update(entropy).digest());

    const readBit = (bitPos: number): number => {
      if (bitPos < entBits) {
        const byte = entropy[Math.floor(bitPos / 8)];
        return (byte >> (7 - (bitPos % 8))) & 1;
      }
      const csPos = bitPos - entBits;
      const byte = checksum[Math.floor(csPos / 8)];
      return (byte >> (7 - (csPos % 8))) & 1;
    };

    const words: string[] = [];
    for (let w = 0; w < wordCount; w++) {
      let idx = 0;
      for (let b = 0; b < 11; b++) {
        idx = (idx << 1) | readBit(w * 11 + b);
      }
      words.push(BIP39_ENGLISH_WORDS[idx]);
    }
    wipeBytes(checksum);
    return words.join(' ');
  }

  public static generateMnemonic(wordCount: 12 | 15 | 18 | 21 | 24 = 24): string {
    const byteMap: Record<number, number> = { 12: 16, 15: 20, 18: 24, 21: 28, 24: 32 };
    const entBytes = byteMap[wordCount];
    if (!entBytes) {
      throw new Error('Unsupported BIP-39 word count (must be 12, 15, 18, 21, or 24)');
    }
    const entropy = new Uint8Array(crypto.randomBytes(entBytes));
    try {
      return Bip39.entropyToMnemonic(entropy);
    } finally {
      wipeBytes(entropy);
    }
  }

  public static validateMnemonic(phrase: string): MnemonicValidationResult {
    const words = Bip39.splitWords(phrase);
    const wc = words.length;
    if (![12, 15, 18, 21, 24].includes(wc)) {
      return {
        isValid: false,
        status: 'invalid_word_count',
        wordCount: wc,
        detail: 'Word count must be 12, 15, 18, 21, or 24'
      };
    }

    const indices: number[] = [];
    for (let i = 0; i < wc; i++) {
      const idx = WORD_INDEX_MAP.get(words[i]);
      if (idx === undefined) {
        return {
          isValid: false,
          status: 'unknown_word',
          wordCount: wc,
          detail: `Word not found in BIP-39 English wordlist at position ${i + 1}`
        };
      }
      indices.push(idx);
    }

    const totalBits = wc * 11;
    const csBits = wc / 3;
    const entBits = totalBits - csBits;
    const entropy = new Uint8Array(entBits / 8);
    let checksumExtracted = 0;

    for (let w = 0; w < wc; w++) {
      const idx = indices[w];
      for (let b = 0; b < 11; b++) {
        const bitPos = w * 11 + b;
        const bit = (idx >> (10 - b)) & 1;
        if (bitPos < entBits) {
          entropy[Math.floor(bitPos / 8)] |= bit << (7 - (bitPos % 8));
        } else {
          checksumExtracted = (checksumExtracted << 1) | bit;
        }
      }
    }

    const digest = new Uint8Array(crypto.createHash('sha256').update(entropy).digest());
    const expectedCs = digest[0] >> (8 - csBits);
    const ok = checksumExtracted === expectedCs;
    wipeBytes(entropy);
    wipeBytes(digest);

    if (!ok) {
      return {
        isValid: false,
        status: 'invalid_checksum',
        wordCount: wc,
        detail: 'BIP-39 checksum mismatch'
      };
    }

    return { isValid: true, status: 'valid', wordCount: wc, detail: 'Valid BIP-39 mnemonic' };
  }

  public static mnemonicToEntropy(phrase: string): Uint8Array {
    const val = Bip39.validateMnemonic(phrase);
    if (!val.isValid) {
      throw new Error(`Invalid BIP-39 mnemonic: ${val.detail}`);
    }
    const words = Bip39.splitWords(phrase);
    const wc = words.length;
    const csBits = wc / 3;
    const entBits = wc * 11 - csBits;
    const entropy = new Uint8Array(entBits / 8);

    for (let w = 0; w < wc; w++) {
      const idx = WORD_INDEX_MAP.get(words[w])!;
      for (let b = 0; b < 11; b++) {
        const bitPos = w * 11 + b;
        if (bitPos < entBits) {
          const bit = (idx >> (10 - b)) & 1;
          entropy[Math.floor(bitPos / 8)] |= bit << (7 - (bitPos % 8));
        }
      }
    }
    return entropy;
  }

  public static mnemonicToSeed(phrase: string, passphrase = ''): Uint8Array {
    const val = Bip39.validateMnemonic(phrase);
    if (!val.isValid) {
      throw new Error(`Invalid BIP-39 mnemonic: ${val.detail}`);
    }
    const normalized = Bip39.splitWords(phrase).join(' ').normalize('NFKD');
    const salt = ('mnemonic' + passphrase).normalize('NFKD');
    return new Uint8Array(
      crypto.pbkdf2Sync(
        Buffer.from(normalized, 'utf8'),
        Buffer.from(salt, 'utf8'),
        Bip39.PBKDF2_ITERATIONS,
        64,
        'sha512'
      )
    );
  }
}

export class Slip0010Ed25519 {
  public static readonly ED25519_MASTER_HMAC_KEY = Buffer.from('ed25519 seed', 'utf8');

  public static masterFromSeed(seed: Uint8Array): Slip10ExtendedKey {
    if (seed.length < 16) {
      throw new Error('SLIP-0010 master seed must be at least 16 bytes');
    }
    const digest = crypto.createHmac('sha512', Slip0010Ed25519.ED25519_MASTER_HMAC_KEY).update(seed).digest();
    const out: Slip10ExtendedKey = {
      key: new Uint8Array(digest.subarray(0, 32)),
      chainCode: new Uint8Array(digest.subarray(32, 64))
    };
    digest.fill(0);
    return out;
  }

  public static deriveChild(parent: Slip10ExtendedKey, index: number): Slip10ExtendedKey {
    const uIdx = index >>> 0;
    if ((uIdx & HARDENED_BIT) === 0) {
      throw new Error('SLIP-0010 Ed25519 strictly prohibits non-hardened child derivation');
    }
    const data = Buffer.alloc(37);
    data[0] = 0x00;
    Buffer.from(parent.key).copy(data, 1);
    data.writeUInt32BE(uIdx, 33);

    const digest = crypto.createHmac('sha512', parent.chainCode).update(data).digest();
    data.fill(0);
    const child: Slip10ExtendedKey = {
      key: new Uint8Array(digest.subarray(0, 32)),
      chainCode: new Uint8Array(digest.subarray(32, 64))
    };
    digest.fill(0);
    return child;
  }

  public static parsePath(pathStr: string): number[] {
    if (!pathStr || pathStr[0] !== 'm') {
      throw new Error("Derivation path must start with 'm'");
    }
    if (pathStr === 'm') return [];
    if (!pathStr.startsWith('m/')) {
      throw new Error(`Malformed derivation path: ${pathStr}`);
    }
    const segments = pathStr.slice(2).split('/');
    const indices: number[] = [];
    for (const seg of segments) {
      if (!seg) throw new Error('Empty segment in derivation path');
      const last = seg[seg.length - 1];
      if (last !== "'" && last !== 'h' && last !== 'H') {
        throw new Error(`Non-hardened path segment '${seg}' unsupported in SLIP-0010 Ed25519`);
      }
      const numPart = seg.slice(0, -1);
      if (!/^\d+$/.test(numPart)) {
        throw new Error(`Invalid numeric segment in path: ${seg}`);
      }
      const val = Number(numPart);
      if (val >= 0x80000000) {
        throw new Error('Path component overflows 31-bit index range');
      }
      indices.push((val | HARDENED_BIT) >>> 0);
    }
    return indices;
  }

  public static formatBlockBumPath(account = 0, change = 0, index = 0): string {
    return `m/${BLOCKBUM_BIP44_PURPOSE}'/${BLOCKBUM_COIN_TYPE}'/${account}'/${change}'/${index}'`;
  }

  public static derivePath(seed: Uint8Array, pathStr: string): Slip10ExtendedKey {
    const indices = Slip0010Ed25519.parsePath(pathStr);
    let current = Slip0010Ed25519.masterFromSeed(seed);
    for (const idx of indices) {
      const next = Slip0010Ed25519.deriveChild(current, idx);
      wipeBytes(current.key);
      wipeBytes(current.chainCode);
      current = next;
    }
    return current;
  }

  public static toEd25519Keypair(node: Slip10ExtendedKey): { publicKey: Uint8Array; secretSeed: Uint8Array } {
    const privObj = crypto.createPrivateKey({
      key: Buffer.concat([ED25519_PKCS8_PREFIX, Buffer.from(node.key)]),
      format: 'der',
      type: 'pkcs8'
    });
    const pubObj = crypto.createPublicKey(privObj);
    const pubRaw = new Uint8Array(pubObj.export({ type: 'spki', format: 'der' }).subarray(-32));
    return {
      publicKey: pubRaw,
      secretSeed: new Uint8Array(node.key)
    };
  }

  public static toSlip10Pubkey(node: Slip10ExtendedKey): Uint8Array {
    const kp = Slip0010Ed25519.toEd25519Keypair(node);
    const out = new Uint8Array(33);
    out[0] = 0x00;
    out.set(kp.publicKey, 1);
    wipeBytes(kp.secretSeed);
    return out;
  }

  public static deriveAddress(pubkey: Uint8Array): string {
    return deriveAddress(pubkey);
  }
}

export class HDWallet {
  private masterSeed: Uint8Array;
  private unlocked: boolean;
  private derivedSeeds: Map<string, { publicKey: Uint8Array; secretSeed: Uint8Array }> = new Map();
  private addressMeta: Map<string, DerivedAddressInfo> = new Map();
  private nextIndexMap: Map<string, number> = new Map();

  private constructor(masterSeed: Uint8Array) {
    this.masterSeed = new Uint8Array(masterSeed);
    this.unlocked = true;
  }

  public static createNew(
    wordCount: 12 | 24 = 24,
    passphrase = ''
  ): { wallet: HDWallet; mnemonic: string } {
    const mnemonic = Bip39.generateMnemonic(wordCount);
    const wallet = HDWallet.restoreFromMnemonic(mnemonic, passphrase);
    wallet.deriveAddress(0, 0, 0);
    return { wallet, mnemonic };
  }

  public static restoreFromMnemonic(mnemonic: string, passphrase = ''): HDWallet {
    const seed = Bip39.mnemonicToSeed(mnemonic, passphrase);
    const wallet = new HDWallet(seed);
    wipeBytes(seed);
    return wallet;
  }

  public static fromMasterSeed(seed64: Uint8Array): HDWallet {
    if (seed64.length !== 64) {
      throw new Error('Master seed must be exactly 64 bytes');
    }
    return new HDWallet(seed64);
  }

  public isUnlocked(): boolean {
    return this.unlocked;
  }

  public deriveAddress(account = 0, change = 0, index = 0): DerivedAddressInfo {
    if (!this.unlocked) {
      throw new Error('HDWallet is locked; cannot derive keys');
    }
    const derivationPath = Slip0010Ed25519.formatBlockBumPath(account, change, index);
    const node = Slip0010Ed25519.derivePath(this.masterSeed, derivationPath);
    const kp = Slip0010Ed25519.toEd25519Keypair(node);
    wipeBytes(node.key);
    wipeBytes(node.chainCode);

    const address = Slip0010Ed25519.deriveAddress(kp.publicKey);
    const info: DerivedAddressInfo = {
      account,
      change,
      index,
      derivationPath,
      address,
      publicKey: new Uint8Array(kp.publicKey)
    };
    this.derivedSeeds.set(address, kp);
    this.addressMeta.set(address, info);

    const acKey = `${account}:${change}`;
    const prevNext = this.nextIndexMap.get(acKey) ?? 0;
    if (index + 1 > prevNext) {
      this.nextIndexMap.set(acKey, index + 1);
    }
    return info;
  }

  public deriveNextAddress(account = 0, change = 0): DerivedAddressInfo {
    const acKey = `${account}:${change}`;
    const idx = this.nextIndexMap.get(acKey) ?? 0;
    return this.deriveAddress(account, change, idx);
  }

  public listAddresses(): DerivedAddressInfo[] {
    return Array.from(this.addressMeta.values());
  }

  public signMessage(address: string, data: Uint8Array): Uint8Array {
    if (!this.unlocked) throw new Error('HDWallet is locked');
    const kp = this.derivedSeeds.get(address);
    if (!kp) throw new Error(`Unknown derived address: ${address}`);
    const privObj = crypto.createPrivateKey({
      key: Buffer.concat([ED25519_PKCS8_PREFIX, Buffer.from(kp.secretSeed)]),
      format: 'der',
      type: 'pkcs8'
    });
    return new Uint8Array(crypto.sign(null, data, privObj));
  }

  public nonSensitiveFingerprint(): string {
    if (!this.unlocked) return 'LOCKED';
    const node = Slip0010Ed25519.derivePath(
      this.masterSeed,
      Slip0010Ed25519.formatBlockBumPath(0, 0, 0)
    );
    const kp = Slip0010Ed25519.toEd25519Keypair(node);
    wipeBytes(node.key);
    wipeBytes(node.chainCode);
    wipeBytes(kp.secretSeed);
    const fp = crypto.createHash('sha256').update(kp.publicKey).digest();
    return toHex(new Uint8Array(fp)).slice(0, 16);
  }

  public lock(): void {
    wipeBytes(this.masterSeed);
    for (const kp of this.derivedSeeds.values()) {
      wipeBytes(kp.secretSeed);
    }
    this.derivedSeeds.clear();
    this.unlocked = false;
  }
}
