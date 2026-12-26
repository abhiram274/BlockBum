import test from 'node:test';
import assert from 'node:assert/strict';
import * as crypto from 'node:crypto';
import { BIP39_ENGLISH_WORDS } from './bip39_wordlist.js';
import { Bip39, Slip0010Ed25519, HDWallet } from './hd_wallet.js';
import { fromHex, toHex } from './crypto.js';

test('Canonical BIP-39 wordlist SHA-256 matches specification', () => {
  assert.equal(BIP39_ENGLISH_WORDS.length, 2048);
  assert.equal(BIP39_ENGLISH_WORDS[0], 'abandon');
  assert.equal(BIP39_ENGLISH_WORDS[2047], 'zoo');
  const hash = crypto
    .createHash('sha256')
    .update(BIP39_ENGLISH_WORDS.join('\n') + '\n', 'utf8')
    .digest('hex');
  assert.equal(hash, '2f5eed53a4727b4bf8880d8f3f199efc90e58503646d9ff8eff3a2ed3b24dbda');
});

test('Official BIP-39 12-word and 24-word test vectors and seed derivation', () => {
  const z16 = new Uint8Array(16);
  const m12 = Bip39.entropyToMnemonic(z16);
  assert.equal(
    m12,
    'abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon about'
  );
  assert.equal(Bip39.validateMnemonic(m12).isValid, true);
  assert.deepEqual(Bip39.mnemonicToEntropy(m12), z16);

  assert.equal(
    toHex(Bip39.mnemonicToSeed(m12, '')),
    '5eb00bbddcf069084889a8ab9155568165f5c453ccb85e70811aaed6f6da5fc' +
      '19a5ac40b389cd370d086206dec8aa6c43daea6690f20ad3d8d48b2d2ce9e38e4'
  );
  assert.equal(
    toHex(Bip39.mnemonicToSeed(m12, 'TREZOR')),
    'c55257c360c07c72029aebc1b53c05ed0362ada38ead3e3e9efa3708e5349553' +
      '1f09a6987599d18264c1e1c92f2cf141630c7a3c4ab7c81b2f001698e7463b04'
  );

  const m24Vec =
    'all hour make first leader extend hole alien behind guard gospel lava ' +
    'path output census museum junior mass reopen famous sing advance salt reform';
  assert.equal(Bip39.validateMnemonic(m24Vec).isValid, true);
  assert.equal(
    toHex(Bip39.mnemonicToSeed(m24Vec, 'TREZOR')),
    '26e975ec644423f4a4c4f4215ef09b4bd7ef924e85d1d17c4cf3f136c2863cf6' +
      'df0a475045652c57eb5fb41513ca2a2d67722b77e954b4b3fc11f7590449191d'
  );
});

test('CSPRNG 12-word and 24-word generation, validation, and rejection of invalid/checksum mnemonics', () => {
  const g12a = Bip39.generateMnemonic(12);
  const g12b = Bip39.generateMnemonic(12);
  const g24 = Bip39.generateMnemonic(24);
  assert.notEqual(g12a, g12b);
  assert.equal(Bip39.validateMnemonic(g12a).wordCount, 12);
  assert.equal(Bip39.validateMnemonic(g24).wordCount, 24);
  assert.equal(Bip39.validateMnemonic(g12a).isValid, true);
  assert.equal(Bip39.validateMnemonic(g24).isValid, true);

  assert.equal(
    Bip39.validateMnemonic(
      'abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon'
    ).status,
    'invalid_checksum'
  );
  assert.equal(
    Bip39.validateMnemonic(
      'abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon notaword'
    ).status,
    'unknown_word'
  );
  assert.equal(
    Bip39.validateMnemonic('abandon abandon abandon about').status,
    'invalid_word_count'
  );
});

test('Official SLIP-0010 Ed25519 vectors, BlockBum derivation path parity, and multi-account separation', () => {
  const seed1 = fromHex('000102030405060708090a0b0c0d0e0f');

  const nodeM = Slip0010Ed25519.derivePath(seed1, 'm');
  assert.equal(toHex(nodeM.key), '2b4be7f19ee27bbf30c667b642d5f4aa69fd169872f8fc3059c08ebae2eb19e7');
  assert.equal(toHex(nodeM.chainCode), '90046a93de5380a72b5e45010748567d5ea02bbf6522f979e05c0d8d8ca9fffb');
  assert.equal(
    toHex(Slip0010Ed25519.toSlip10Pubkey(nodeM)),
    '00a4b2856bfec510abab89753fac1ac0e1112364e7d250545963f135f2a33188ed'
  );

  const nodeM012 = Slip0010Ed25519.derivePath(seed1, "m/0'/1'/2'");
  assert.equal(toHex(nodeM012.key), '92a5b23c0b8a99e37d07df3fb9966917f5d06e02ddbd909c7e184371463e9fc9');
  assert.equal(
    toHex(Slip0010Ed25519.toSlip10Pubkey(nodeM012)),
    '00ae98736566d30ed0e9d2f4486a64bc95740d89c7db33f52121f8ea8f76ff0fc1'
  );

  assert.throws(() => Slip0010Ed25519.parsePath("m/44'/8888'/0'/0/0"));

  // Exact byte-for-byte parity with C++ BlockBum vector
  const m12 = 'abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon about';
  const w1 = HDWallet.restoreFromMnemonic(m12, '');
  const w2 = HDWallet.restoreFromMnemonic(m12, '');
  const a0 = w1.deriveAddress(0, 0, 0);
  const b0 = w2.deriveAddress(0, 0, 0);
  assert.equal(a0.derivationPath, "m/44'/8888'/0'/0'/0'");
  assert.equal(a0.address, 'bb16e2c4832dec33da729a9660062624d73513ffd7b');
  assert.equal(a0.address, b0.address);
  assert.equal(
    toHex(a0.publicKey),
    '6e2c4832dec33da729a9660062624d73513ffd7b8d3d3536d92f099a8b370319'
  );

  // Different passphrases / different mnemonics produce distinct wallets
  const wPass = HDWallet.restoreFromMnemonic(m12, 'passphrase');
  assert.notEqual(wPass.deriveAddress(0, 0, 0).address, a0.address);

  // Multiple accounts & address indices
  const a0_1 = w1.deriveAddress(0, 0, 1);
  const a1_0 = w1.deriveAddress(1, 0, 0);
  assert.notEqual(a0.address, a0_1.address);
  assert.notEqual(a0.address, a1_0.address);
  assert.notEqual(a0_1.address, a1_0.address);

  w1.lock();
  assert.equal(w1.isUnlocked(), false);
  assert.throws(() => w1.deriveAddress(0, 0, 2));
});
