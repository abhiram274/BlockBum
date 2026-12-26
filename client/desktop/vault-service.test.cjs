const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const http = require('node:http');
const os = require('node:os');
const path = require('node:path');
const { DesktopVaultService } = require('./vault-service');

function makeTmpDir(name) {
  const dir = path.join(os.tmpdir(), `blockbum_desktop_vault_${name}_${Date.now()}_${Math.random().toString(16).slice(2, 6)}`);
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

  const created = await svcA.beginWalletCreation({ wordCount: 24 });
  assert.equal(created.words.length, 24);
  assert.equal(created.challengeIndices.length, 3);

  const wrongAnswers = {};
  for (const idx of created.challengeIndices) wrongAnswers[idx] = 'wrongword';
  await assert.rejects(
    () => svcA.completeWalletCreation({ challengeAnswers: wrongAnswers, password: 'StrongDesktop#1' }),
    /Verification failed/
  );

  const okAnswers = {};
  for (const idx of created.challengeIndices) okAnswers[idx] = created.words[idx];
  const summary = await svcA.completeWalletCreation({
    challengeAnswers: okAnswers,
    bip39Passphrase: '25thWordSecret',
    password: 'StrongDesktop#1',
    accountLabel: 'Main'
  });

  const origFp = summary.fingerprint;
  const origAddr = summary.primaryAddress;
  const next0 = await svcA.deriveNextAddress({ account: 0, change: 0, label: 'Receive 1' });
  assert.equal(next0.derived.derivationPath, "m/44'/8888'/0'/0'/1'");
  const acc1 = await svcA.createAccount({ label: 'Treasury' });
  assert.equal(acc1.address.derivationPath, "m/44'/8888'/1'/0'/0'");

  assert.throws(
    () => svcA.exportBackupToFile({
      currentPassword: 'WrongCurrentPassword',
      destPath: backupFile,
      backupPassword: 'PortableBackup#77'
    }),
    /Current wallet password confirmation failed/
  );
  assert.equal(fs.existsSync(backupFile), false);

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

  const rawText = fs.readFileSync(backupFile, 'utf8');
  assert.equal(rawText.includes('StrongDesktop#1'), false);
  assert.equal(rawText.includes('PortableBackup#77'), false);
  assert.equal(rawText.includes('25thWordSecret'), false);
  assert.equal(rawText.includes(created.words.join(' ')), false);
  assert.equal(rawText.includes('masterSeedHex'), false);
  assert.equal(rawText.includes('Treasury'), false);

  assert.equal(svcA.verifyBackupFile({ backupPath: backupFile, backupPassword: 'WrongPassword' }).valid, false);

  const parsed = JSON.parse(rawText);
  const modHeaderPath = path.join(dirB, 'mod_header.json');
  fs.writeFileSync(modHeaderPath, JSON.stringify({ ...parsed, header: { ...parsed.header, networkId: 'tampered' } }));
  assert.equal(svcA.verifyBackupFile({ backupPath: modHeaderPath, backupPassword: 'PortableBackup#77' }).valid, false);

  const corruptPath = path.join(dirB, 'corrupt.json');
  fs.writeFileSync(corruptPath, '{not valid json');
  assert.equal(svcA.verifyBackupFile({ backupPath: corruptPath, backupPassword: 'PortableBackup#77' }).valid, false);

  const futurePath = path.join(dirB, 'future_v99.json');
  fs.writeFileSync(futurePath, JSON.stringify({ ...parsed, header: { ...parsed.header, minReaderVersion: 99 } }));
  const futureCheck = svcA.verifyBackupFile({ backupPath: futurePath, backupPassword: 'PortableBackup#77' });
  assert.equal(futureCheck.valid, false);
  assert.match(futureCheck.error, /newer BlockBum version/);

  svcA.changePassword({ currentPassword: 'StrongDesktop#1', newPassword: 'RotatedDesktop#2' });
  svcA.lockVault();
  await assert.rejects(() => svcA.unlockVault({ password: 'StrongDesktop#1' }), /decryption failed/i);

  const svcB = new DesktopVaultService(dirB);
  const preview = await svcB.previewRestoreBackupFile({ srcPath: backupFile, backupPassword: 'PortableBackup#77' });
  assert.equal(preview.fingerprint, origFp);
  assert.equal(preview.primaryAddress, origAddr);
  assert.equal(preview.vaultExists, false);

  const restored = await svcB.restoreFromBackupFile({
    srcPath: backupFile,
    backupPassword: 'PortableBackup#77',
    localPassword: 'NewMachinePassword#88',
    overwrite: false
  });
  assert.equal(restored.fingerprint, origFp);
  assert.equal(restored.primaryAddress, origAddr);
  assert.equal(restored.accounts.length, 2);
  assert.equal(restored.addresses.length, 3);

  svcB.lockVault();
  fs.rmSync(dirA, { recursive: true, force: true });
  fs.rmSync(dirB, { recursive: true, force: true });
});

test('Restore Existing Wallet recovers 12-word, 24-word, encrypted backup, multi-account balances via RPC sync, and enforces overwrite protection', async () => {
  const dirOrig12 = makeTmpDir('orig12');
  const dirFresh12 = makeTmpDir('fresh12');
  const dirFresh24 = makeTmpDir('fresh24');
  const dirWrongPass = makeTmpDir('wrongpass');

  // 1. Original laptop creates a 12-word wallet with Account 0 and Account 1 and multiple addresses
  const svc12 = new DesktopVaultService(dirOrig12);
  const created12 = await svc12.beginWalletCreation({ wordCount: 12 });
  const phrase12 = created12.words.join(' ');
  const ans12 = {};
  for (const idx of created12.challengeIndices) ans12[idx] = created12.words[idx];
  const sum12 = await svc12.completeWalletCreation({
    challengeAnswers: ans12,
    bip39Passphrase: 'laptop-pass',
    password: 'OldLaptop#1'
  });
  const orig12_a0_0 = sum12.primaryAddress;
  const orig12_a0_2 = (await (async () => {
    await svc12.deriveNextAddress({ account: 0, change: 0 });
    return (await svc12.deriveNextAddress({ account: 0, change: 0 })).derived.address;
  })());
  const orig12_a1_0 = (await svc12.createAccount({ label: 'Business' })).address.address;
  const orig12_fp = sum12.fingerprint;
  svc12.lockVault();
  fs.rmSync(dirOrig12, { recursive: true, force: true }); // Old laptop destroyed!

  // 2. Spin up local mock BlockBum archival JSON-RPC server & verify NO secret material is ever sent over HTTP
  const observedRpcBodies = [];
  const server = http.createServer((req, res) => {
    let body = '';
    req.on('data', (c) => { body += c; });
    req.on('end', () => {
      observedRpcBodies.push(body);
      const parsed = JSON.parse(body);
      res.writeHead(200, { 'Content-Type': 'application/json' });
      if (parsed.method === 'blockbum_getNodeInfo') {
        res.end(JSON.stringify({
          jsonrpc: '2.0',
          id: parsed.id,
          result: { network: 'blockbum-mainnet', version: '0.2.0', current_height: 2, tip_hash: '0xabcd', peer_count: 4 }
        }));
        return;
      }
      if (parsed.method === 'blockbum_getBlocksRange') {
        res.end(JSON.stringify({
          jsonrpc: '2.0',
          id: parsed.id,
          result: {
            tip_height: 2,
            start_height: 0,
            blocks: [
              { height: 0, transactions: [] },
              {
                height: 1,
                transactions: [
                  { tx_id: '0x1111', sender: 'bb1external000000000000000000000000000000', recipient: orig12_a0_0, amount_atomic: 2000000, fee_atomic: 1000, nonce: 1, timestamp: 1700000100 },
                  { tx_id: '0x2222', sender: 'bb1external000000000000000000000000000000', recipient: orig12_a1_0, amount_atomic: 5000000, fee_atomic: 1000, nonce: 2, timestamp: 1700000101 }
                ]
              },
              {
                height: 2,
                transactions: [
                  { tx_id: '0x3333', sender: orig12_a0_0, recipient: orig12_a0_2, amount_atomic: 500000, fee_atomic: 2000, nonce: 1, timestamp: 1700000200 }
                ]
              }
            ]
          }
        }));
        return;
      }
      res.end(JSON.stringify({ jsonrpc: '2.0', id: parsed.id, error: { code: -32601, message: 'Method not found' } }));
    });
  });
  await new Promise((resolve) => server.listen(0, '127.0.0.1', resolve));
  const nodeUrl = `http://127.0.0.1:${server.address().port}`;

  try {
    // 3. New fresh installation recovers 12-word wallet -> previews -> saves -> syncs multi-account history
    const fresh12 = new DesktopVaultService(dirFresh12);
    const preview12 = await fresh12.previewRestoreMnemonic({ mnemonic: phrase12, bip39Passphrase: 'laptop-pass' });
    assert.equal(preview12.wordCount, 12);
    assert.equal(preview12.fingerprint, orig12_fp);
    assert.equal(preview12.primaryAddress, orig12_a0_0);

    await fresh12.restoreFromMnemonic({
      mnemonic: phrase12,
      bip39Passphrase: 'laptop-pass',
      password: 'NewLaptop#1',
      overwrite: false
    });

    // Overwrite protection must block overwriting without explicit overwrite=true
    await assert.rejects(
      () => fresh12.restoreFromMnemonic({ mnemonic: phrase12, password: 'OtherPassword#1', overwrite: false }),
      /Explicit confirmation is required/
    );

    const syncRes = await fresh12.syncWithNode({ nodeUrl, gapLimit: 10, maxAccounts: 3 });
    assert.equal(syncRes.synced, true);
    assert.equal(syncRes.tipHeight, 2);
    assert.equal(syncRes.blocksScanned, 3);
    // Block 1 has 2 incoming txs (Account 0 #0 & Account 1 #0); Block 2 self-transfer records 1 outgoing + 1 incoming = 4 records
    assert.equal(syncRes.transactions.length, 4);
    // Account 0 #0: 2,000,000 - 502,000 = 1,498,000; Account 0 #2: +500,000; Account 1 #0: +5,000,000 => 6,998,000 = 6.998 BUM
    assert.equal(syncRes.totalBalanceAtomic, 6998000);
    assert.equal(syncRes.summary.accounts.length, 2);
    assert.ok(syncRes.summary.addresses.some((a) => a.address === orig12_a0_2 && a.used));
    assert.ok(syncRes.summary.addresses.some((a) => a.address === orig12_a1_0 && a.used));

    // Verify zero secrets ever crossed RPC wire
    const allRpc = observedRpcBodies.join('\n');
    assert.equal(allRpc.includes(phrase12), false);
    assert.equal(allRpc.includes('laptop-pass'), false);
    assert.equal(allRpc.includes('OldLaptop#1'), false);
    assert.equal(allRpc.includes('NewLaptop#1'), false);

    // 4. Wrong passphrase produces different fingerprint & address and 0 balance
    const wrongSvc = new DesktopVaultService(dirWrongPass);
    const wrongSum = await wrongSvc.restoreFromMnemonic({
      mnemonic: phrase12,
      bip39Passphrase: 'wrong-passphrase',
      password: 'WrongPassTest#1'
    });
    assert.notEqual(wrongSum.fingerprint, orig12_fp);
    assert.notEqual(wrongSum.primaryAddress, orig12_a0_0);
    const wrongSync = await wrongSvc.syncWithNode({ nodeUrl, gapLimit: 10, maxAccounts: 2 });
    assert.equal(wrongSync.totalBalanceAtomic, 0);
    assert.equal(wrongSync.transactions.length, 0);
    wrongSvc.lockVault();

    // 5. 24-word deterministic restoration across two fresh instances reproduces identical address & fingerprint
    const svc24 = new DesktopVaultService(dirFresh24);
    const vec24 = 'all hour make first leader extend hole alien behind guard gospel lava path output census museum junior mass reopen famous sing advance salt reform';
    const pre24 = await svc24.previewRestoreMnemonic({ mnemonic: vec24, bip39Passphrase: 'TREZOR' });
    const rest24 = await svc24.restoreFromMnemonic({ mnemonic: vec24, bip39Passphrase: 'TREZOR', password: 'Fresh24Pass#1' });
    assert.equal(rest24.fingerprint, pre24.fingerprint);
    assert.equal(rest24.primaryAddress, pre24.primaryAddress);
    svc24.lockVault();
    fresh12.lockVault();
  } finally {
    await new Promise((resolve) => server.close(resolve));
    fs.rmSync(dirFresh12, { recursive: true, force: true });
    fs.rmSync(dirFresh24, { recursive: true, force: true });
    fs.rmSync(dirWrongPass, { recursive: true, force: true });
  }
});
