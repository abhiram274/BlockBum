import React, { useState } from "react";
import type { VaultPublicSummary } from "./vite-env";

export type WalletModalMode =
  | "create"
  | "restore_phrase"
  | "unlock"
  | "export_backup"
  | "restore_backup"
  | "change_password"
  | null;

interface Props {
  mode: WalletModalMode;
  onClose: () => void;
  onVaultUpdated: (summary: VaultPublicSummary, message: string) => void;
}

export const WalletWizardModal: React.FC<Props> = ({ mode, onClose, onVaultUpdated }) => {
  const [step, setStep] = useState<1 | 2 | 3 | 4 | 5>(1);
  const [wordCount, setWordCount] = useState<12 | 24>(24);
  const [accountLabel, setAccountLabel] = useState("Primary");
  const [generatedWords, setGeneratedWords] = useState<string[]>([]);
  const [challengeIndices, setChallengeIndices] = useState<number[]>([]);
  const [challengeInputs, setChallengeInputs] = useState<Record<number, string>>({});
  const [ackOfflineWarning, setAckOfflineWarning] = useState(false);

  const [mnemonicInput, setMnemonicInput] = useState("");
  const [bip39Passphrase, setBip39Passphrase] = useState("");
  const [password, setPassword] = useState("");
  const [confirmPassword, setConfirmPassword] = useState("");
  const [backupPassword, setBackupPassword] = useState("");
  const [confirmBackupPassword, setConfirmBackupPassword] = useState("");

  const [createdSummary, setCreatedSummary] = useState<VaultPublicSummary | null>(null);
  const [exportSuccessMeta, setExportSuccessMeta] = useState<{
    destPath?: string;
    formatVersion?: number;
    networkId?: string;
    chainId?: number;
    fingerprint?: string;
    addressCount?: number;
  } | null>(null);
  const [errorMsg, setErrorMsg] = useState<string | null>(null);
  const [busy, setBusy] = useState(false);

  if (!mode) return null;

  const vaultApi = window.blockbumVault;

  const resetSensitiveState = async () => {
    setGeneratedWords([]);
    setChallengeIndices([]);
    setChallengeInputs({});
    setMnemonicInput("");
    setBip39Passphrase("");
    setPassword("");
    setConfirmPassword("");
    setBackupPassword("");
    setConfirmBackupPassword("");
    setExportSuccessMeta(null);
    setAckOfflineWarning(false);
    setErrorMsg(null);
    try {
      await vaultApi?.cancelCreate();
    } catch {
      // Ignore cleanup errors
    }
    onClose();
  };

  const handleGeneratePhrase = async () => {
    setErrorMsg(null);
    if (!vaultApi) {
      setErrorMsg("Encrypted local vault requires launching via the BlockBum Desktop Electron runtime.");
      return;
    }
    setBusy(true);
    try {
      const res = await vaultApi.beginCreate({ wordCount });
      setGeneratedWords(res.words);
      setChallengeIndices(res.challengeIndices);
      setChallengeInputs({});
      setAckOfflineWarning(false);
      setStep(2);
    } catch (e: unknown) {
      setErrorMsg(e instanceof Error ? e.message : "Failed to generate recovery phrase.");
    } finally {
      setBusy(false);
    }
  };

  const handleVerifyWordsStep = () => {
    setErrorMsg(null);
    for (const idx of challengeIndices) {
      const entered = (challengeInputs[idx] || "").trim().toLowerCase();
      if (!entered || entered !== generatedWords[idx]) {
        setErrorMsg(`Word #${idx + 1} does not match your generated recovery phrase. Check carefully.`);
        return;
      }
    }
    // Clear displayed phrase words once verified before moving to password step
    setGeneratedWords([]);
    setStep(4);
  };

  const handleCompleteCreate = async (e: React.FormEvent) => {
    e.preventDefault();
    setErrorMsg(null);
    if (!vaultApi) {
      setErrorMsg("Desktop Electron vault bridge unavailable.");
      return;
    }
    if (password.length < 8) {
      setErrorMsg("Wallet encryption password must be at least 8 characters.");
      return;
    }
    if (password !== confirmPassword) {
      setErrorMsg("Passwords do not match.");
      return;
    }
    setBusy(true);
    try {
      const summary = await vaultApi.completeCreate({
        challengeAnswers: challengeInputs,
        bip39Passphrase,
        password,
        accountLabel,
        overwrite: true
      });
      setChallengeInputs({});
      setBip39Passphrase("");
      setPassword("");
      setConfirmPassword("");
      setCreatedSummary(summary);
      setStep(5);
      onVaultUpdated(summary, `HD Wallet encrypted & saved (${summary.primaryAddress})`);
    } catch (err: unknown) {
      setErrorMsg(err instanceof Error ? err.message : "Failed to save encrypted vault.");
    } finally {
      setBusy(false);
    }
  };

  const handleRestorePhrase = async (e: React.FormEvent) => {
    e.preventDefault();
    setErrorMsg(null);
    if (!vaultApi) {
      setErrorMsg("Desktop Electron vault bridge unavailable.");
      return;
    }
    if (password.length < 8 || password !== confirmPassword) {
      setErrorMsg("Enter a matching encryption password of at least 8 characters.");
      return;
    }
    setBusy(true);
    try {
      const summary = await vaultApi.restoreMnemonic({
        mnemonic: mnemonicInput.trim(),
        bip39Passphrase,
        password,
        accountLabel,
        overwrite: true
      });
      setMnemonicInput("");
      setBip39Passphrase("");
      setPassword("");
      setConfirmPassword("");
      setCreatedSummary(summary);
      setStep(5);
      onVaultUpdated(summary, `Restored deterministic HD wallet (${summary.primaryAddress})`);
    } catch (err: unknown) {
      setErrorMsg(err instanceof Error ? err.message : "Recovery failed.");
    } finally {
      setBusy(false);
    }
  };

  const handleUnlock = async (e: React.FormEvent) => {
    e.preventDefault();
    setErrorMsg(null);
    if (!vaultApi) {
      setErrorMsg("Desktop Electron vault bridge unavailable.");
      return;
    }
    setBusy(true);
    try {
      const summary = await vaultApi.unlock({ password });
      setPassword("");
      onVaultUpdated(summary, `Unlocked encrypted vault (${summary.fingerprint})`);
      onClose();
    } catch (err: unknown) {
      setErrorMsg(err instanceof Error ? err.message : "Incorrect password or corrupted vault.");
    } finally {
      setBusy(false);
    }
  };

  const handleExportBackup = async (e: React.FormEvent) => {
    e.preventDefault();
    setErrorMsg(null);
    if (!vaultApi) {
      setErrorMsg("Desktop Electron vault bridge unavailable.");
      return;
    }
    if (!password) {
      setErrorMsg("Confirm your current wallet encryption password first.");
      return;
    }
    if (backupPassword.length < 8 || backupPassword !== confirmBackupPassword) {
      setErrorMsg("Backup password must match and be at least 8 characters.");
      return;
    }
    setBusy(true);
    try {
      const res = await vaultApi.exportBackup({ currentPassword: password, backupPassword });
      setPassword("");
      setBackupPassword("");
      setConfirmBackupPassword("");
      if (!res.canceled && res.ok && res.verified) {
        setExportSuccessMeta(res);
      }
    } catch (err: unknown) {
      setErrorMsg(err instanceof Error ? err.message : "Failed to export encrypted backup.");
    } finally {
      setBusy(false);
    }
  };

  const handleChangePassword = async (e: React.FormEvent) => {
    e.preventDefault();
    setErrorMsg(null);
    if (!vaultApi) {
      setErrorMsg("Desktop Electron vault bridge unavailable.");
      return;
    }
    if (!password || backupPassword.length < 8 || backupPassword !== confirmBackupPassword) {
      setErrorMsg("Enter current password and matching new password (min 8 chars).");
      return;
    }
    setBusy(true);
    try {
      const res = await vaultApi.changePassword({ currentPassword: password, newPassword: backupPassword });
      setPassword("");
      setBackupPassword("");
      setConfirmBackupPassword("");
      onClose();
      alert(`Wallet encryption password updated cleanly.\nVault Fingerprint: ${res.fingerprint}`);
    } catch (err: unknown) {
      setErrorMsg(err instanceof Error ? err.message : "Failed to change password.");
    } finally {
      setBusy(false);
    }
  };

  const handleRestoreBackup = async (e: React.FormEvent) => {
    e.preventDefault();
    setErrorMsg(null);
    if (!vaultApi) {
      setErrorMsg("Desktop Electron vault bridge unavailable.");
      return;
    }
    if (!backupPassword || password.length < 8 || password !== confirmPassword) {
      setErrorMsg("Provide the backup password and a new local password (min 8 chars, matching).");
      return;
    }
    setBusy(true);
    try {
      const res = await vaultApi.restoreBackup({ backupPassword, localPassword: password });
      setBackupPassword("");
      setPassword("");
      setConfirmPassword("");
      if (!res.canceled) {
        onVaultUpdated(res, `Restored wallet from portable backup (${res.primaryAddress})`);
        onClose();
      }
    } catch (err: unknown) {
      setErrorMsg(err instanceof Error ? err.message : "Backup restoration failed.");
    } finally {
      setBusy(false);
    }
  };

  return (
    <div
      style={{
        position: "fixed",
        inset: 0,
        backgroundColor: "rgba(15, 23, 42, 0.65)",
        display: "flex",
        alignItems: "center",
        justifyContent: "center",
        zIndex: 3500
      }}
      onClick={resetSensitiveState}
    >
      <div
        style={{
          backgroundColor: "#FFFFFF",
          border: "1px solid #CBD5E1",
          borderRadius: "6px",
          padding: "24px 28px",
          width: "600px",
          maxWidth: "94vw",
          maxHeight: "90vh",
          overflowY: "auto",
          boxShadow: "0 12px 32px rgba(0,0,0,0.22)"
        }}
        onClick={(e) => e.stopPropagation()}
      >
        {/* CREATE NEW HD WALLET WIZARD */}
        {mode === "create" && (
          <>
            <div style={{ display: "flex", justifyContent: "space-between", alignItems: "center", marginBottom: "12px" }}>
              <h3 style={{ margin: 0, fontSize: "17px", fontWeight: "bold", color: "#0F172A" }}>
                Create New HD Wallet (BIP-39 + SLIP-0010 Ed25519)
              </h3>
              <span style={{ fontSize: "12px", fontWeight: "bold", color: "#EA580C" }}>Step {step} of 5</span>
            </div>

            {step === 1 && (
              <div style={{ display: "flex", flexDirection: "column", gap: "14px" }}>
                <p style={{ margin: 0, fontSize: "13px", color: "#475569", lineHeight: "1.5" }}>
                  BlockBum derives deterministic keys locally from OS CSPRNG entropy along path{" "}
                  <code>m/44&apos;/8888&apos;/account&apos;/change&apos;/index&apos;</code>. Phrases and private keys never leave your computer.
                </p>
                <div>
                  <label style={{ display: "block", fontSize: "13px", fontWeight: "bold", marginBottom: "6px" }}>
                    Primary Account Name
                  </label>
                  <input
                    value={accountLabel}
                    onChange={(e) => setAccountLabel(e.target.value)}
                    placeholder="Primary"
                    style={{ width: "100%", padding: "8px 10px", border: "1px solid #CBD5E1", borderRadius: "4px", fontSize: "14px" }}
                  />
                </div>
                <div>
                  <label style={{ display: "block", fontSize: "13px", fontWeight: "bold", marginBottom: "6px" }}>
                    Recovery Phrase Length
                  </label>
                  <div style={{ display: "flex", gap: "12px" }}>
                    {[12, 24].map((wc) => (
                      <button
                        key={wc}
                        type="button"
                        onClick={() => setWordCount(wc as 12 | 24)}
                        style={{
                          flex: 1,
                          padding: "10px",
                          borderRadius: "4px",
                          border: wordCount === wc ? "2px solid #EA580C" : "1px solid #CBD5E1",
                          backgroundColor: wordCount === wc ? "#FFF7ED" : "#F8FAFC",
                          fontWeight: "bold",
                          cursor: "pointer"
                        }}
                      >
                        {wc} Words ({wc === 12 ? "128-bit" : "256-bit Recommended"})
                      </button>
                    ))}
                  </div>
                </div>
                <div style={{ display: "flex", justifyContent: "flex-end", gap: "10px", marginTop: "8px" }}>
                  <button type="button" onClick={resetSensitiveState} style={{ padding: "8px 16px", border: "1px solid #CBD5E1", borderRadius: "4px", backgroundColor: "#F8FAFC", cursor: "pointer" }}>
                    Cancel
                  </button>
                  <button
                    type="button"
                    disabled={busy}
                    onClick={handleGeneratePhrase}
                    style={{ padding: "8px 18px", border: "none", borderRadius: "4px", backgroundColor: "#EA580C", color: "#FFF", fontWeight: "bold", cursor: "pointer" }}
                  >
                    Generate Recovery Phrase
                  </button>
                </div>
              </div>
            )}

            {step === 2 && (
              <div style={{ display: "flex", flexDirection: "column", gap: "14px" }}>
                <div style={{ backgroundColor: "#FEF2F2", border: "1px solid #FECACA", padding: "12px", borderRadius: "4px", color: "#991B1B", fontSize: "13px", lineHeight: "1.45" }}>
                  <strong>WARNING — NEVER SHARE THIS PHRASE:</strong> Write these {generatedWords.length} words offline in exact order. Anyone with this phrase controls your coins. No BlockBum server ever stores or asks for it.
                </div>
                <div style={{ display: "grid", gridTemplateColumns: "repeat(3, 1fr)", gap: "8px" }}>
                  {generatedWords.map((word, idx) => (
                    <div
                      key={idx}
                      style={{
                        backgroundColor: "#F8FAFC",
                        border: "1px solid #CBD5E1",
                        borderRadius: "4px",
                        padding: "7px 10px",
                        fontFamily: "monospace",
                        fontSize: "13px",
                        display: "flex",
                        gap: "6px"
                      }}
                    >
                      <span style={{ color: "#94A3B8", width: "22px" }}>{idx + 1}.</span>
                      <strong style={{ color: "#0F172A" }}>{word}</strong>
                    </div>
                  ))}
                </div>
                <label style={{ display: "flex", alignItems: "center", gap: "8px", fontSize: "13px", cursor: "pointer" }}>
                  <input
                    type="checkbox"
                    checked={ackOfflineWarning}
                    onChange={(e) => setAckOfflineWarning(e.target.checked)}
                  />
                  <span>I have written down my recovery phrase offline and understand BlockBum cannot recover a lost seed.</span>
                </label>
                <div style={{ display: "flex", justifyContent: "space-between", marginTop: "6px" }}>
                  <button type="button" onClick={resetSensitiveState} style={{ padding: "8px 16px", border: "1px solid #CBD5E1", borderRadius: "4px", backgroundColor: "#F8FAFC", cursor: "pointer" }}>
                    Cancel
                  </button>
                  <button
                    type="button"
                    disabled={!ackOfflineWarning}
                    onClick={() => { setErrorMsg(null); setStep(3); }}
                    style={{
                      padding: "8px 18px",
                      border: "none",
                      borderRadius: "4px",
                      backgroundColor: ackOfflineWarning ? "#0F172A" : "#94A3B8",
                      color: "#FFF",
                      fontWeight: "bold",
                      cursor: ackOfflineWarning ? "pointer" : "not-allowed"
                    }}
                  >
                    Next: Verify Words
                  </button>
                </div>
              </div>
            )}

            {step === 3 && (
              <div style={{ display: "flex", flexDirection: "column", gap: "14px" }}>
                <p style={{ margin: 0, fontSize: "13px", color: "#475569" }}>
                  Confirm your offline backup by entering these selected words from your recovery phrase:
                </p>
                {challengeIndices.map((idx) => (
                  <div key={idx}>
                    <label style={{ display: "block", fontSize: "13px", fontWeight: "bold", marginBottom: "4px" }}>
                      Word #{idx + 1}
                    </label>
                    <input
                      autoComplete="off"
                      value={challengeInputs[idx] || ""}
                      onChange={(e) => setChallengeInputs({ ...challengeInputs, [idx]: e.target.value })}
                      placeholder={`Enter word #${idx + 1}`}
                      style={{ width: "100%", padding: "8px 10px", border: "1px solid #CBD5E1", borderRadius: "4px", fontFamily: "monospace", fontSize: "14px" }}
                    />
                  </div>
                ))}
                <div style={{ display: "flex", justifyContent: "space-between", marginTop: "6px" }}>
                  <button type="button" onClick={() => setStep(2)} style={{ padding: "8px 16px", border: "1px solid #CBD5E1", borderRadius: "4px", backgroundColor: "#F8FAFC", cursor: "pointer" }}>
                    Back
                  </button>
                  <button type="button" onClick={handleVerifyWordsStep} style={{ padding: "8px 18px", border: "none", borderRadius: "4px", backgroundColor: "#EA580C", color: "#FFF", fontWeight: "bold", cursor: "pointer" }}>
                    Verify Selected Words
                  </button>
                </div>
              </div>
            )}

            {step === 4 && (
              <form onSubmit={handleCompleteCreate} style={{ display: "flex", flexDirection: "column", gap: "12px" }}>
                <p style={{ margin: 0, fontSize: "13px", color: "#475569" }}>
                  Set a strong local encryption password to protect your vault on disk (AES-256-GCM + scrypt).
                </p>
                <div>
                  <label style={{ display: "block", fontSize: "13px", fontWeight: "bold", marginBottom: "4px" }}>
                    Wallet Encryption Password (min 8 chars)
                  </label>
                  <input
                    type="password"
                    value={password}
                    onChange={(e) => setPassword(e.target.value)}
                    style={{ width: "100%", padding: "8px 10px", border: "1px solid #CBD5E1", borderRadius: "4px", fontSize: "14px" }}
                  />
                </div>
                <div>
                  <label style={{ display: "block", fontSize: "13px", fontWeight: "bold", marginBottom: "4px" }}>
                    Confirm Password
                  </label>
                  <input
                    type="password"
                    value={confirmPassword}
                    onChange={(e) => setConfirmPassword(e.target.value)}
                    style={{ width: "100%", padding: "8px 10px", border: "1px solid #CBD5E1", borderRadius: "4px", fontSize: "14px" }}
                  />
                </div>
                <div>
                  <label style={{ display: "block", fontSize: "13px", fontWeight: "bold", marginBottom: "4px" }}>
                    Optional BIP-39 Passphrase (25th word, leave blank if unused)
                  </label>
                  <input
                    type="password"
                    value={bip39Passphrase}
                    onChange={(e) => setBip39Passphrase(e.target.value)}
                    style={{ width: "100%", padding: "8px 10px", border: "1px solid #CBD5E1", borderRadius: "4px", fontSize: "14px" }}
                  />
                </div>
                <div style={{ display: "flex", justifyContent: "space-between", marginTop: "6px" }}>
                  <button type="button" onClick={resetSensitiveState} style={{ padding: "8px 16px", border: "1px solid #CBD5E1", borderRadius: "4px", backgroundColor: "#F8FAFC", cursor: "pointer" }}>
                    Cancel
                  </button>
                  <button type="submit" disabled={busy} style={{ padding: "8px 18px", border: "none", borderRadius: "4px", backgroundColor: "#059669", color: "#FFF", fontWeight: "bold", cursor: "pointer" }}>
                    Encrypt & Save Wallet
                  </button>
                </div>
              </form>
            )}

            {step === 5 && createdSummary && (
              <div style={{ display: "flex", flexDirection: "column", gap: "12px" }}>
                <div style={{ backgroundColor: "#ECFDF5", border: "1px solid #A7F3D0", padding: "12px", borderRadius: "4px", color: "#065F46", fontSize: "13px" }}>
                  <strong>Wallet Created & Saved Securely!</strong> Your deterministic SLIP-0010 Ed25519 keys are encrypted on disk.
                </div>
                <div style={{ backgroundColor: "#F8FAFC", border: "1px solid #CBD5E1", padding: "12px", borderRadius: "4px" }}>
                  <div style={{ fontSize: "12px", color: "#64748B", fontWeight: "bold" }}>First Receiving Address ({createdSummary.primaryPath}):</div>
                  <div style={{ fontFamily: "monospace", fontSize: "13px", fontWeight: "bold", wordBreak: "break-all", marginTop: "4px" }}>
                    {createdSummary.primaryAddress}
                  </div>
                  <div style={{ fontSize: "12px", color: "#64748B", marginTop: "8px" }}>
                    Vault Fingerprint: <code>{createdSummary.fingerprint}</code>
                  </div>
                </div>
                <div style={{ display: "flex", justifyContent: "flex-end" }}>
                  <button type="button" onClick={resetSensitiveState} style={{ padding: "8px 20px", border: "none", borderRadius: "4px", backgroundColor: "#0F172A", color: "#FFF", fontWeight: "bold", cursor: "pointer" }}>
                    Done
                  </button>
                </div>
              </div>
            )}
          </>
        )}

        {/* RESTORE FROM BIP-39 PHRASE */}
        {mode === "restore_phrase" && (
          <>
            <h3 style={{ margin: "0 0 12px 0", fontSize: "17px", fontWeight: "bold", color: "#0F172A" }}>
              Restore HD Wallet from Recovery Phrase
            </h3>
            {step !== 5 ? (
              <form onSubmit={handleRestorePhrase} style={{ display: "flex", flexDirection: "column", gap: "12px" }}>
                <p style={{ margin: 0, fontSize: "13px", color: "#475569" }}>
                  Enter your 12 or 24-word BIP-39 recovery phrase. Keys are derived locally and never sent over the network.
                </p>
                <textarea
                  rows={3}
                  value={mnemonicInput}
                  onChange={(e) => setMnemonicInput(e.target.value)}
                  placeholder="Enter 12 or 24 words separated by spaces..."
                  style={{ width: "100%", padding: "8px 10px", border: "1px solid #CBD5E1", borderRadius: "4px", fontFamily: "monospace", fontSize: "13px" }}
                />
                <input
                  type="password"
                  value={bip39Passphrase}
                  onChange={(e) => setBip39Passphrase(e.target.value)}
                  placeholder="Optional BIP-39 passphrase (leave blank if none)"
                  style={{ width: "100%", padding: "8px 10px", border: "1px solid #CBD5E1", borderRadius: "4px", fontSize: "13px" }}
                />
                <input
                  type="password"
                  value={password}
                  onChange={(e) => setPassword(e.target.value)}
                  placeholder="New local vault encryption password (min 8 chars)"
                  style={{ width: "100%", padding: "8px 10px", border: "1px solid #CBD5E1", borderRadius: "4px", fontSize: "13px" }}
                />
                <input
                  type="password"
                  value={confirmPassword}
                  onChange={(e) => setConfirmPassword(e.target.value)}
                  placeholder="Confirm local vault password"
                  style={{ width: "100%", padding: "8px 10px", border: "1px solid #CBD5E1", borderRadius: "4px", fontSize: "13px" }}
                />
                <div style={{ display: "flex", justifyContent: "flex-end", gap: "10px" }}>
                  <button type="button" onClick={resetSensitiveState} style={{ padding: "8px 16px", border: "1px solid #CBD5E1", borderRadius: "4px", backgroundColor: "#F8FAFC", cursor: "pointer" }}>
                    Cancel
                  </button>
                  <button type="submit" disabled={busy} style={{ padding: "8px 18px", border: "none", borderRadius: "4px", backgroundColor: "#EA580C", color: "#FFF", fontWeight: "bold", cursor: "pointer" }}>
                    Validate & Restore Wallet
                  </button>
                </div>
              </form>
            ) : (
              createdSummary && (
                <div style={{ display: "flex", flexDirection: "column", gap: "12px" }}>
                  <div style={{ backgroundColor: "#ECFDF5", border: "1px solid #A7F3D0", padding: "12px", borderRadius: "4px", color: "#065F46", fontSize: "13px" }}>
                    <strong>Wallet Restored Deterministically!</strong>
                  </div>
                  <div style={{ fontFamily: "monospace", fontSize: "13px", wordBreak: "break-all" }}>
                    Primary Address: <strong>{createdSummary.primaryAddress}</strong><br />
                    Fingerprint: <code>{createdSummary.fingerprint}</code>
                  </div>
                  <button type="button" onClick={resetSensitiveState} style={{ padding: "8px 20px", border: "none", borderRadius: "4px", backgroundColor: "#0F172A", color: "#FFF", fontWeight: "bold", cursor: "pointer", alignSelf: "flex-end" }}>
                    Done
                  </button>
                </div>
              )
            )}
          </>
        )}

        {/* UNLOCK VAULT */}
        {mode === "unlock" && (
          <form onSubmit={handleUnlock} style={{ display: "flex", flexDirection: "column", gap: "12px" }}>
            <h3 style={{ margin: 0, fontSize: "17px", fontWeight: "bold", color: "#0F172A" }}>
              Unlock Encrypted HD Vault
            </h3>
            <input
              type="password"
              value={password}
              onChange={(e) => setPassword(e.target.value)}
              placeholder="Enter vault password"
              style={{ width: "100%", padding: "8px 10px", border: "1px solid #CBD5E1", borderRadius: "4px", fontSize: "14px" }}
            />
            <div style={{ display: "flex", justifyContent: "flex-end", gap: "10px" }}>
              <button type="button" onClick={resetSensitiveState} style={{ padding: "8px 16px", border: "1px solid #CBD5E1", borderRadius: "4px", backgroundColor: "#F8FAFC", cursor: "pointer" }}>
                Cancel
              </button>
              <button type="submit" disabled={busy} style={{ padding: "8px 18px", border: "none", borderRadius: "4px", backgroundColor: "#0F172A", color: "#FFF", fontWeight: "bold", cursor: "pointer" }}>
                Unlock Vault
              </button>
            </div>
          </form>
        )}

        {/* EXPORT PORTABLE BACKUP */}
        {mode === "export_backup" && (
          exportSuccessMeta ? (
            <div style={{ display: "flex", flexDirection: "column", gap: "12px" }}>
              <h3 style={{ margin: 0, fontSize: "17px", fontWeight: "bold", color: "#065F46" }}>
                Encrypted Backup Written &amp; Verified
              </h3>
              <div style={{ backgroundColor: "#ECFDF5", border: "1px solid #A7F3D0", padding: "12px", borderRadius: "4px", fontSize: "13px", color: "#065F46" }}>
                <div><strong>Status:</strong> AES-256-GCM + scrypt integrity verified after disk write</div>
                <div style={{ marginTop: "4px" }}><strong>Format:</strong> v{exportSuccessMeta.formatVersion} | <strong>Network:</strong> {exportSuccessMeta.networkId} (chainId {exportSuccessMeta.chainId})</div>
                <div style={{ marginTop: "4px" }}><strong>Fingerprint:</strong> <code>{exportSuccessMeta.fingerprint}</code> | <strong>Addresses:</strong> {exportSuccessMeta.addressCount}</div>
                <div style={{ marginTop: "4px", wordBreak: "break-all" }}><strong>File:</strong> <code>{exportSuccessMeta.destPath}</code></div>
              </div>
              <div style={{ backgroundColor: "#FFFBEB", border: "1px solid #FDE68A", padding: "12px", borderRadius: "4px", fontSize: "12px", color: "#92400E", lineHeight: "1.5" }}>
                <strong>Store Separately &amp; Test Restoration:</strong>
                <ul style={{ margin: "6px 0 0 18px", padding: 0 }}>
                  <li>Move or copy this backup onto offline removable storage separate from this computer (never auto-synced to public cloud).</li>
                  <li>Test restoration using <em>Settings &rarr; Restore from Encrypted Backup...</em> to verify your backup password before relying on it.</li>
                </ul>
              </div>
              <button
                type="button"
                onClick={resetSensitiveState}
                style={{ padding: "8px 20px", border: "none", borderRadius: "4px", backgroundColor: "#0F172A", color: "#FFF", fontWeight: "bold", cursor: "pointer", alignSelf: "flex-end" }}
              >
                Done
              </button>
            </div>
          ) : (
            <form onSubmit={handleExportBackup} style={{ display: "flex", flexDirection: "column", gap: "12px" }}>
              <h3 style={{ margin: 0, fontSize: "17px", fontWeight: "bold", color: "#0F172A" }}>
                Backup Wallet — Export Portable Encrypted File
              </h3>
              <div style={{ backgroundColor: "#F8FAFC", border: "1px solid #CBD5E1", padding: "10px 12px", borderRadius: "4px", fontSize: "12px", color: "#334155", lineHeight: "1.5" }}>
                <strong>Backup File vs. Recovery Phrase:</strong> An <strong>encrypted backup file</strong> protects your master seed, account labels, and address discovery state under a password (requiring <em>both</em> file + password). Your <strong>12/24-word recovery phrase</strong> reconstructs keys directly from words alone. Neither mechanism uses any central server.
              </div>
              <input
                type="password"
                value={password}
                onChange={(e) => setPassword(e.target.value)}
                placeholder="Confirm current wallet encryption password"
                style={{ width: "100%", padding: "8px 10px", border: "1px solid #CBD5E1", borderRadius: "4px", fontSize: "14px" }}
              />
              <input
                type="password"
                value={backupPassword}
                onChange={(e) => setBackupPassword(e.target.value)}
                placeholder="New portable backup password (min 8 chars)"
                style={{ width: "100%", padding: "8px 10px", border: "1px solid #CBD5E1", borderRadius: "4px", fontSize: "14px" }}
              />
              <input
                type="password"
                value={confirmBackupPassword}
                onChange={(e) => setConfirmBackupPassword(e.target.value)}
                placeholder="Confirm portable backup password"
                style={{ width: "100%", padding: "8px 10px", border: "1px solid #CBD5E1", borderRadius: "4px", fontSize: "14px" }}
              />
              <div style={{ display: "flex", justifyContent: "flex-end", gap: "10px" }}>
                <button type="button" onClick={resetSensitiveState} style={{ padding: "8px 16px", border: "1px solid #CBD5E1", borderRadius: "4px", backgroundColor: "#F8FAFC", cursor: "pointer" }}>
                  Cancel
                </button>
                <button type="submit" disabled={busy} style={{ padding: "8px 18px", border: "none", borderRadius: "4px", backgroundColor: "#EA580C", color: "#FFF", fontWeight: "bold", cursor: "pointer" }}>
                  Confirm, Choose File &amp; Export
                </button>
              </div>
            </form>
          )
        )}

        {/* CHANGE WALLET PASSWORD */}
        {mode === "change_password" && (
          <form onSubmit={handleChangePassword} style={{ display: "flex", flexDirection: "column", gap: "12px" }}>
            <h3 style={{ margin: 0, fontSize: "17px", fontWeight: "bold", color: "#0F172A" }}>
              Change Wallet Encryption Password
            </h3>
            <input
              type="password"
              value={password}
              onChange={(e) => setPassword(e.target.value)}
              placeholder="Current wallet password"
              style={{ width: "100%", padding: "8px 10px", border: "1px solid #CBD5E1", borderRadius: "4px", fontSize: "14px" }}
            />
            <input
              type="password"
              value={backupPassword}
              onChange={(e) => setBackupPassword(e.target.value)}
              placeholder="New wallet password (min 8 chars)"
              style={{ width: "100%", padding: "8px 10px", border: "1px solid #CBD5E1", borderRadius: "4px", fontSize: "14px" }}
            />
            <input
              type="password"
              value={confirmBackupPassword}
              onChange={(e) => setConfirmBackupPassword(e.target.value)}
              placeholder="Confirm new wallet password"
              style={{ width: "100%", padding: "8px 10px", border: "1px solid #CBD5E1", borderRadius: "4px", fontSize: "14px" }}
            />
            <div style={{ display: "flex", justifyContent: "flex-end", gap: "10px" }}>
              <button type="button" onClick={resetSensitiveState} style={{ padding: "8px 16px", border: "1px solid #CBD5E1", borderRadius: "4px", backgroundColor: "#F8FAFC", cursor: "pointer" }}>
                Cancel
              </button>
              <button type="submit" disabled={busy} style={{ padding: "8px 18px", border: "none", borderRadius: "4px", backgroundColor: "#0F172A", color: "#FFF", fontWeight: "bold", cursor: "pointer" }}>
                Rotate Salt &amp; Save Password
              </button>
            </div>
          </form>
        )}

        {/* RESTORE FROM PORTABLE BACKUP FILE */}
        {mode === "restore_backup" && (
          <form onSubmit={handleRestoreBackup} style={{ display: "flex", flexDirection: "column", gap: "12px" }}>
            <h3 style={{ margin: 0, fontSize: "17px", fontWeight: "bold", color: "#0F172A" }}>
              Restore Wallet from Encrypted Backup File
            </h3>
            <input
              type="password"
              value={backupPassword}
              onChange={(e) => setBackupPassword(e.target.value)}
              placeholder="Backup file decryption password"
              style={{ width: "100%", padding: "8px 10px", border: "1px solid #CBD5E1", borderRadius: "4px", fontSize: "14px" }}
            />
            <input
              type="password"
              value={password}
              onChange={(e) => setPassword(e.target.value)}
              placeholder="New local vault password (min 8 chars)"
              style={{ width: "100%", padding: "8px 10px", border: "1px solid #CBD5E1", borderRadius: "4px", fontSize: "14px" }}
            />
            <input
              type="password"
              value={confirmPassword}
              onChange={(e) => setConfirmPassword(e.target.value)}
              placeholder="Confirm new local password"
              style={{ width: "100%", padding: "8px 10px", border: "1px solid #CBD5E1", borderRadius: "4px", fontSize: "14px" }}
            />
            <div style={{ display: "flex", justifyContent: "flex-end", gap: "10px" }}>
              <button type="button" onClick={resetSensitiveState} style={{ padding: "8px 16px", border: "1px solid #CBD5E1", borderRadius: "4px", backgroundColor: "#F8FAFC", cursor: "pointer" }}>
                Cancel
              </button>
              <button type="submit" disabled={busy} style={{ padding: "8px 18px", border: "none", borderRadius: "4px", backgroundColor: "#0F172A", color: "#FFF", fontWeight: "bold", cursor: "pointer" }}>
                Select Backup &amp; Restore
              </button>
            </div>
          </form>
        )}

        {errorMsg && (
          <div style={{ marginTop: "12px", backgroundColor: "#FEF2F2", border: "1px solid #FECACA", padding: "10px", borderRadius: "4px", color: "#B91C1C", fontSize: "13px" }}>
            {errorMsg}
          </div>
        )}
      </div>
    </div>
  );
};
