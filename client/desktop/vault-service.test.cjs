const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { DesktopVaultService } = require('./vault-service');

function makeTmpDir(name) {
  const dir = path.join(os.tmpdir(), `blockbum_desktop_vault_${name}_${Date.now()}`);
  fs.rmSync(dir, { recursive: true, force: true });
  fs.mkdirSync(dir, { recursive: true });
  return dir;
}

test('DesktopVaultService enforces 3-word verification, password confirmation, tamper/version guards, and portable round trip without secret leakage', async () => {
  const dirA = makeTmpDir('a');
  const dirB = makeTmpDir('b');
  const backupFile = path.join(dirB, 'backup.bbvault.json');

  const svcA = new DesktopVaultService(dirA);
  assert.equal(svcA.hasSavedVault().exists, false);

  // 1. Begin 24-word wallet creation & fail on wrong verification answer
  const created = await svcA.beginWalletCreation({ wordCount: 24 });
  assert.equal(created.words.length, 24);
  assert.equal(created.challengeIndices.length, 3);

  const wrongAnswers = {};
  for (const idx of created.challengeIndices) wrongAnswers[idx] = 'wrongword';
  await assert.rejects(
    () => svcA.completeWalletCreation({ challengeAnswers: wrongAnswers, password: 'StrongDesktop#1' }),
    /Verification failed/
  );

  // 2. Complete creation with verified words
  const okAnswers = {};
  for (const idx of created.challengeIndices) okAnswers[idx] = created.words[idx];
  const summary = await svcA.completeWalletCreation({
    challengeAnswers: okAnswers,
    bip39Passphrase: '25thWordSecret',
    password: 'StrongDesktop#1',
    accountLabel: 'Main'
  });

  assert.equal(summary.unlocked, true);
  assert.ok(summary.primaryAddress.startsWith('bb1'));
  assert.equal(summary.primaryPath, "m/44'/8888'/0'/0'/0'");
  const origFp = summary.fingerprint;
  const origAddr = summary.primaryAddress;

  // 3. Multi-account & sequential address derivation
  const next0 = await svcA.deriveNextAddress({ account: 0, change: 0, label: 'Receive 1' });
  assert.equal(next0.derived.derivationPath, "m/44'/8888'/0'/0'/1'");
  const acc1 = await svcA.createAccount({ label: 'Treasury' });
  assert.equal(acc1.account.accountIndex, 1);
  assert.equal(acc1.address.derivationPath, "m/44'/8888'/1'/0'/0'");

  // 4. Reject backup export when current wallet password confirmation fails
  assert.throws(
    () => svcA.exportBackupToFile({
      currentPassword: 'WrongCurrentPassword',
      destPath: backupFile,
      backupPassword: 'PortableBackup#77'
    }),
    /Current wallet password confirmation failed/
  );
  assert.equal(fs.existsSync(backupFile), false);

  // 5. Export backup, verify integrity & metadata, and audit no plaintext secrets
  const exportRes = svcA.exportBackupToFile({
    currentPassword: 'StrongDesktop#1',
    destPath: backupFile,
    backupPassword: 'PortableBackup#77'
  });
  assert.equal(exportRes.ok, true);
  assert.equal(exportRes.verified, true);
  assert.equal(exportRes.formatVersion, 2);
  assert.equal(exportRes.networkId, 'blockbum-mainnet');
  assert.equal(exportRes.chainId, 8888);
  assert.equal(exportRes.fingerprint, origFp);
  assert.equal(exportRes.addressCount, 3);

  const rawText = fs.readFileSync(backupFile, 'utf8');
  assert.equal(rawText.includes('StrongDesktop#1'), false);
  assert.equal(rawText.includes('PortableBackup#77'), false);
  assert.equal(rawText.includes('25thWordSecret'), false);
  assert.equal(rawText.includes(created.words.join(' ')), false);
  assert.equal(rawText.includes('masterSeedHex'), false);
  assert.equal(rawText.includes('Treasury'), false); // Encrypted inside ciphertext

  // 6. Backup verification & failure modes: wrong password, modified AD/ciphertext, corrupted file, incompatible version
  assert.equal(svcA.verifyBackupFile({ backupPath: backupFile, backupPassword: 'WrongPassword' }).valid, false);

  const parsed = JSON.parse(rawText);
  const modHeader = { ...parsed, header: { ...parsed.header, networkId: 'blockbum-tampered' } };
  const modHeaderPath = path.join(dirB, 'mod_header.json');
  fs.writeFileSync(modHeaderPath, JSON.stringify(modHeader));
  assert.equal(svcA.verifyBackupFile({ backupPath: modHeaderPath, backupPassword: 'PortableBackup#77' }).valid, false);

  const corruptPath = path.join(dirB, 'corrupt.json');
  fs.writeFileSync(corruptPath, '{not valid json');
  assert.equal(svcA.verifyBackupFile({ backupPath: corruptPath, backupPassword: 'PortableBackup#77' }).valid, false);

  const futureVer = { ...parsed, header: { ...parsed.header, minReaderVersion: 99 } };
  const futurePath = path.join(dirB, 'future_v99.json');
  fs.writeFileSync(futurePath, JSON.stringify(futureVer));
  const futureCheck = svcA.verifyBackupFile({ backupPath: futurePath, backupPassword: 'PortableBackup#77' });
  assert.equal(futureCheck.valid, false);
  assert.match(futureCheck.error, /newer BlockBum version/);

  // 7. Password rotation works & invalidates old password
  svcA.changePassword({ currentPassword: 'StrongDesktop#1', newPassword: 'RotatedDesktop#2' });
  svcA.lockVault();
  await assert.rejects(() => svcA.unlockVault({ password: 'StrongDesktop#1' }), /decryption failed/i);
  const unlocked = await svcA.unlockVault({ password: 'RotatedDesktop#2' });
  assert.equal(unlocked.fingerprint, origFp);
  svcA.lockVault();

  // 8. Export -> Import round trip on clean device B
  const svcB = new DesktopVaultService(dirB);
  const restored = await svcB.restoreFromBackupFile({
    srcPath: backupFile,
    backupPassword: 'PortableBackup#77',
    localPassword: 'NewMachinePassword#88'
  });
  assert.equal(restored.fingerprint, origFp);
  assert.equal(restored.primaryAddress, origAddr);
  assert.equal(restored.accounts.length, 2);
  assert.equal(restored.addresses.length, 3);

  svcB.lockVault();
  fs.rmSync(dirA, { recursive: true, force: true });
  fs.rmSync(dirB, { recursive: true, force: true });
});
