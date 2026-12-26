import React, { useEffect, useState } from "react";
import type { NodeSyncResult, RestorePreviewSummary, VaultPublicSummary } from "./vite-env";

export type WalletModalMode =
  | "welcome"
  | "create"
  | "restore_wizard"
  | "restore_phrase"
  | "restore_backup"
  | "unlock"
  | "export_backup"
  | "change_password"
  | null;

interface Props {
  mode: WalletModalMode;
  onClose: () => void;
  onSwitchMode: (mode: WalletModalMode) => void;
  onVaultUpdated: (summary: VaultPublicSummary, message: string, syncResult?: NodeSyncResult) => void;
}

export const WalletWizardModal: React.FC<Props> = ({ mode, onClose, onSwitchMode, onVaultUpdated }) => {
  // Create flow state
  const [step, setStep] = useState<1 | 2 | 3 | 4 | 5>(1);
  const [wordCount, setWordCount] = useState<12 | 24>(24);
  const [accountLabel, setAccountLabel] = useState("Primary");
  const [generatedWords, setGeneratedWords] = useState<string[]>([]);
  const [challengeIndices, setChallengeIndices] = useState<number[]>([]);
  const [challengeInputs, setChallengeInputs] = useState<Record<number, string>>({});
  const [ackOfflineWarning, setAckOfflineWarning] = useState(false);

  // Restore onboarding flow state (Steps 1..7 inside restore_wizard)
  // 1=Choose method, 2=Enter recovery info, 3=Verify wallet, 4=Set local password (+overwrite guard),
  // 5=Connect to node, 6=Blockchain sync, 7=Display restored wallet
  const [restoreStep, setRestoreStep] = useState<1 | 2 | 3 | 4 | 5 | 6 | 7>(1);
  const [restoreMethod, setRestoreMethod] = useState<"phrase" | "backup">("phrase");
  const [mnemonicInput, setMnemonicInput] = useState("");
  const [bip39Passphrase, setBip39Passphrase] = useState("");
  const [useBip39Passphrase, setUseBip39Passphrase] = useState(false);
  const [backupFilePath, setBackupFilePath] = useState("");
  const [backupPassword, setBackupPassword] = useState("");
  const [confirmBackupPassword, setConfirmBackupPassword] = useState("");
  const [restorePreview, setRestorePreview] = useState<RestorePreviewSummary | null>(null);
  const [confirmOverwrite, setConfirmOverwrite] = useState(false);
  const [restoredSummary, setRestoredSummary] = useState<VaultPublicSummary | null>(null);

  // Node connection & sync state
  const [nodeUrl, setNodeUrl] = useState("http://127.0.0.1:9545");
  const [rpcToken, setRpcToken] = useState("");
  const [nodeInfo, setNodeInfo] = useState<{
    connected: boolean;
    network: string;
    currentHeight: number;
    tipHash: string;
  } | null>(null);
  const [syncResult, setSyncResult] = useState<NodeSyncResult | null>(null);

  // Shared password & backup export state
  const [password, setPassword] = useState("");
  const [confirmPassword, setConfirmPassword] = useState("");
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

  useEffect(() => {
    setErrorMsg(null);
    if (mode === "restore_phrase") {
      setRestoreMethod("phrase");
      setRestoreStep(2);
    } else if (mode === "restore_backup") {
      setRestoreMethod("backup");
      setRestoreStep(2);
    } else if (mode === "restore_wizard") {
      setRestoreStep(1);
    } else if (mode === "create") {
      setStep(1);
    }
  }, [mode]);

  if (!mode) return null;

  const vaultApi = window.blockbumVault;

  const resetSensitiveState = async () => {
    setGeneratedWords([]);
    setChallengeIndices([]);
    setChallengeInputs({});
    setMnemonicInput("");
    setBip39Passphrase("");
    setUseBip39Passphrase(false);
    setBackupFilePath("");
    setBackupPassword("");
    setConfirmBackupPassword("");
    setPassword("");
    setConfirmPassword("");
    setConfirmOverwrite(false);
    setRestorePreview(null);
    setRestoredSummary(null);
    setNodeInfo(null);
    setSyncResult(null);
    setExportSuccessMeta(null);
    setAckOfflineWarning(false);
    setErrorMsg(null);
    setStep(1);
    setRestoreStep(1);
    try {
      await vaultApi?.cancelCreate();
    } catch {
      // Ignore cleanup errors
    }
    onClose();
  };

  // --- CREATE FLOW HANDLERS ---
  const handleGeneratePhrase = async () => {
    setErrorMsg(null);
    if (!vaultApi) {
      setErrorMsg("Encrypted local vault requires launching via BlockBum Desktop (Electron).");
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
        setErrorMsg(`Word #${idx + 1} does not match your generated recovery phrase.`);
        return;
      }
    }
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
        bip39Passphrase: useBip39Passphrase ? bip39Passphrase : "",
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

  // --- RESTORE ONBOARDING HANDLERS ---
  const handlePickBackupFile = async () => {
    setErrorMsg(null);
    if (!vaultApi) {
      setErrorMsg("Desktop Electron vault bridge unavailable.");
      return;
    }
    const res = await vaultApi.pickBackupFile();
    if (!res.canceled && res.filePath) {
      setBackupFilePath(res.filePath);
    }
  };

  const handlePreviewRestore = async (e: React.FormEvent) => {
    e.preventDefault();
    setErrorMsg(null);
    if (!vaultApi) {
      setErrorMsg("Desktop Electron vault bridge unavailable.");
      return;
    }
    setBusy(true);
    try {
      if (restoreMethod === "phrase") {
        const preview = await vaultApi.previewMnemonic({
          mnemonic: mnemonicInput.trim(),
          bip39Passphrase: useBip39Passphrase ? bip39Passphrase : ""
        });
        setRestorePreview(preview);
        setConfirmOverwrite(false);
        setRestoreStep(3);
      } else {
        if (!backupFilePath) {
          throw new Error("Select a portable BlockBum backup file first.");
        }
        if (!backupPassword) {
          throw new Error("Enter the backup encryption password.");
        }
        const preview = await vaultApi.previewBackupFile({
          srcPath: backupFilePath,
          backupPassword
        });
        setRestorePreview(preview);
        setConfirmOverwrite(false);
        setRestoreStep(3);
      }
    } catch (err: unknown) {
      setErrorMsg(err instanceof Error ? err.message : "Unable to verify recovery data.");
    } finally {
      setBusy(false);
    }
  };

  const handleSaveRestoredWallet = async (e: React.FormEvent) => {
    e.preventDefault();
    setErrorMsg(null);
    if (!vaultApi) {
      setErrorMsg("Desktop Electron vault bridge unavailable.");
      return;
    }
    if (restorePreview?.vaultExists && !confirmOverwrite) {
      setErrorMsg("Explicit confirmation is required before overwriting your existing local wallet.");
      return;
    }
    if (password.length < 8 || password !== confirmPassword) {
      setErrorMsg("Set a matching local encryption password of at least 8 characters.");
      return;
    }
    setBusy(true);
    try {
      let summary: VaultPublicSummary;
      if (restoreMethod === "phrase") {
        summary = await vaultApi.restoreMnemonic({
          mnemonic: mnemonicInput.trim(),
          bip39Passphrase: useBip39Passphrase ? bip39Passphrase : "",
          password,
          accountLabel,
          overwrite: Boolean(confirmOverwrite || !restorePreview?.vaultExists)
        });
        setMnemonicInput("");
        setBip39Passphrase("");
      } else {
        summary = await vaultApi.restoreBackupPath({
          srcPath: backupFilePath,
          backupPassword,
          localPassword: password,
          overwrite: Boolean(confirmOverwrite || !restorePreview?.vaultExists)
        });
        setBackupPassword("");
      }
      setPassword("");
      setConfirmPassword("");
      setRestoredSummary(summary);
      setRestoreStep(5);
    } catch (err: unknown) {
      setErrorMsg(err instanceof Error ? err.message : "Failed to encrypt and save restored wallet.");
    } finally {
      setBusy(false);
    }
  };

  const handleConnectAndCheckNode = async (e: React.FormEvent) => {
    e.preventDefault();
    setErrorMsg(null);
    if (!vaultApi) {
      setErrorMsg("Desktop Electron vault bridge unavailable.");
      return;
    }
    setBusy(true);
    try {
      const info = await vaultApi.checkNode({ nodeUrl, authToken: rpcToken });
      setNodeInfo(info);
      setRestoreStep(6);
    } catch (err: unknown) {
      setErrorMsg(err instanceof Error ? err.message : "Failed to connect to BlockBum node.");
    } finally {
      setBusy(false);
    }
  };

  const handleStartBlockchainSync = async () => {
    setErrorMsg(null);
    if (!vaultApi) {
      setErrorMsg("Desktop Electron vault bridge unavailable.");
      return;
    }
    setBusy(true);
    try {
      const res = await vaultApi.syncNode({ nodeUrl, authToken: rpcToken, gapLimit: 20, maxAccounts: 3 });
      setSyncResult(res);
      setRestoredSummary(res.summary);
      setRestoreStep(7);
      onVaultUpdated(
        res.summary,
        `Wallet restored & synced through block #${res.tipHeight} (${res.totalBalanceBum.toFixed(6)} BUM)`,
        res
      );
    } catch (err: unknown) {
      setErrorMsg(err instanceof Error ? err.message : "Blockchain synchronization failed.");
    } finally {
      setBusy(false);
    }
  };

  const handleSkipSyncOffline = () => {
    if (restoredSummary) {
      onVaultUpdated(
        restoredSummary,
        `Wallet restored locally (${restoredSummary.primaryAddress}). Connect a node to rescan balances.`
      );
    }
    resetSensitiveState();
  };

  // --- UNLOCK / EXPORT / PASSWORD CHANGE ---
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

  const isRestoreMode = mode === "restore_wizard" || mode === "restore_phrase" || mode === "restore_backup";

  return (
    <div
      style={{
        position: "fixed",
        inset: 0,
        backgroundColor: "rgba(15, 23, 42, 0.68)",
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
          width: "640px",
          maxWidth: "94vw",
          maxHeight: "90vh",
          overflowY: "auto",
          boxShadow: "0 14px 36px rgba(0,0,0,0.24)"
        }}
        onClick={(e) => e.stopPropagation()}
      >
        {/* WELCOME ONBOARDING SCREEN */}
        {mode === "welcome" && (
          <div style={{ display: "flex", flexDirection: "column", gap: "16px" }}>
            <div>
              <div style={{ fontSize: "12px", fontWeight: "bold", color: "#EA580C", letterSpacing: "0.04em" }}>
                BLOCKBUM CORE — NON-CUSTODIAL WALLET SETUP
              </div>
              <h2 style={{ margin: "4px 0 6px 0", fontSize: "20px", fontWeight: "bold", color: "#0F172A" }}>
                Welcome to BlockBum
              </h2>
              <p style={{ margin: 0, fontSize: "13px", color: "#475569", lineHeight: "1.5" }}>
                Your wallet belongs strictly to you, not to a single computer or server. Choose whether to create a fresh HD wallet or restore an existing wallet using your recovery phrase or encrypted backup file.
              </p>
            </div>

            <div style={{ backgroundColor: "#FEF2F2", border: "1px solid #FECACA", padding: "12px", borderRadius: "4px", color: "#991B1B", fontSize: "12px", lineHeight: "1.5" }}>
              <strong>Important Notice:</strong> Losing both your recovery phrase and every encrypted backup file can result in <strong>permanent loss of access</strong> to your BUM funds. BlockBum has no central server and cannot reset or recover your wallet.
            </div>

            <div style={{ display: "grid", gridTemplateColumns: "1fr 1fr", gap: "12px" }}>
              <button
                type="button"
                onClick={() => onSwitchMode("create")}
                style={{
                  textAlign: "left",
                  padding: "14px",
                  borderRadius: "5px",
                  border: "1px solid #FDBA74",
                  backgroundColor: "#FFF7ED",
                  cursor: "pointer"
                }}
              >
                <div style={{ fontWeight: "bold", fontSize: "14px", color: "#C2410C" }}>Create New Wallet</div>
                <div style={{ fontSize: "12px", color: "#475569", marginTop: "4px" }}>
                  Generate a fresh 12 or 24-word BIP-39 phrase and encrypted SLIP-0010 vault.
                </div>
              </button>

              <button
                type="button"
                onClick={() => onSwitchMode("restore_wizard")}
                style={{
                  textAlign: "left",
                  padding: "14px",
                  borderRadius: "5px",
                  border: "1px solid #94A3B8",
                  backgroundColor: "#F8FAFC",
                  cursor: "pointer"
                }}
              >
                <div style={{ fontWeight: "bold", fontSize: "14px", color: "#0F172A" }}>Restore Existing Wallet</div>
                <div style={{ fontSize: "12px", color: "#475569", marginTop: "4px" }}>
                  Recover your exact keys, addresses, and balances from a phrase or backup file.
                </div>
              </button>
            </div>

            <div style={{ display: "flex", justifyContent: "flex-end" }}>
              <button
                type="button"
                onClick={resetSensitiveState}
                style={{ padding: "7px 14px", border: "1px solid #CBD5E1", borderRadius: "4px", backgroundColor: "#FFFFFF", fontSize: "12px", cursor: "pointer" }}
              >
                Continue Later
              </button>
            </div>
          </div>
        )}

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
                  <span>I have written down my recovery phrase offline and understand losing it + every backup causes permanent loss.</span>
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
                <input
                  type="password"
                  value={password}
                  onChange={(e) => setPassword(e.target.value)}
                  placeholder="Wallet encryption password (min 8 chars)"
                  style={{ width: "100%", padding: "8px 10px", border: "1px solid #CBD5E1", borderRadius: "4px", fontSize: "14px" }}
                />
                <input
                  type="password"
                  value={confirmPassword}
                  onChange={(e) => setConfirmPassword(e.target.value)}
                  placeholder="Confirm wallet password"
                  style={{ width: "100%", padding: "8px 10px", border: "1px solid #CBD5E1", borderRadius: "4px", fontSize: "14px" }}
                />
                <label style={{ display: "flex", alignItems: "center", gap: "8px", fontSize: "13px", cursor: "pointer" }}>
                  <input
                    type="checkbox"
                    checked={useBip39Passphrase}
                    onChange={(e) => setUseBip39Passphrase(e.target.checked)}
                  />
                  <span>Enable optional BIP-39 25th-word passphrase</span>
                </label>
                {useBip39Passphrase && (
                  <input
                    type="password"
                    value={bip39Passphrase}
                    onChange={(e) => setBip39Passphrase(e.target.value)}
                    placeholder="Optional BIP-39 passphrase"
                    style={{ width: "100%", padding: "8px 10px", border: "1px solid #CBD5E1", borderRadius: "4px", fontSize: "14px" }}
                  />
                )}
                <div style={{ display: "flex", justifyContent: "space-between", marginTop: "6px" }}>
                  <button type="button" onClick={resetSensitiveState} style={{ padding: "8px 16px", border: "1px solid #CBD5E1", borderRadius: "4px", backgroundColor: "#F8FAFC", cursor: "pointer" }}>
                    Cancel
                  </button>
                  <button type="submit" disabled={busy} style={{ padding: "8px 18px", border: "none", borderRadius: "4px", backgroundColor: "#059669", color: "#FFF", fontWeight: "bold", cursor: "pointer" }}>
                    Encrypt &amp; Save Wallet
                  </button>
                </div>
              </form>
            )}

            {step === 5 && createdSummary && (
              <div style={{ display: "flex", flexDirection: "column", gap: "12px" }}>
                <div style={{ backgroundColor: "#ECFDF5", border: "1px solid #A7F3D0", padding: "12px", borderRadius: "4px", color: "#065F46", fontSize: "13px" }}>
                  <strong>Wallet Created &amp; Saved Securely!</strong> Your deterministic SLIP-0010 Ed25519 keys are encrypted on disk.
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

        {/* RESTORE EXISTING WALLET ONBOARDING FLOW */}
        {isRestoreMode && (
          <>
            <div style={{ display: "flex", justifyContent: "space-between", alignItems: "center", marginBottom: "12px" }}>
              <h3 style={{ margin: 0, fontSize: "17px", fontWeight: "bold", color: "#0F172A" }}>
                Restore Existing BlockBum Wallet
              </h3>
              <span style={{ fontSize: "12px", fontWeight: "bold", color: "#EA580C" }}>
                Step {restoreStep} of 7
              </span>
            </div>

            {/* Step 1: Choose Recovery Phrase or Backup File */}
            {restoreStep === 1 && (
              <div style={{ display: "flex", flexDirection: "column", gap: "14px" }}>
                <div style={{ backgroundColor: "#FEF2F2", border: "1px solid #FECACA", padding: "10px 12px", borderRadius: "4px", color: "#991B1B", fontSize: "12px", lineHeight: "1.45" }}>
                  <strong>Permanent Loss Warning:</strong> Losing both your recovery phrase and every encrypted backup file results in permanent loss of access. Recovery runs locally and never contacts any central BlockBum server.
                </div>
                <div style={{ display: "grid", gridTemplateColumns: "1fr 1fr", gap: "12px" }}>
                  <button
                    type="button"
                    onClick={() => { setRestoreMethod("phrase"); setErrorMsg(null); setRestoreStep(2); }}
                    style={{
                      textAlign: "left",
                      padding: "14px",
                      borderRadius: "5px",
                      border: restoreMethod === "phrase" ? "2px solid #EA580C" : "1px solid #CBD5E1",
                      backgroundColor: "#FFF7ED",
                      cursor: "pointer"
                    }}
                  >
                    <div style={{ fontWeight: "bold", fontSize: "14px", color: "#C2410C" }}>Option 1: Recovery Phrase</div>
                    <div style={{ fontSize: "12px", color: "#475569", marginTop: "4px" }}>
                      Enter your 12-word or 24-word BIP-39 phrase (+ optional passphrase).
                    </div>
                  </button>
                  <button
                    type="button"
                    onClick={() => { setRestoreMethod("backup"); setErrorMsg(null); setRestoreStep(2); }}
                    style={{
                      textAlign: "left",
                      padding: "14px",
                      borderRadius: "5px",
                      border: restoreMethod === "backup" ? "2px solid #EA580C" : "1px solid #CBD5E1",
                      backgroundColor: "#F8FAFC",
                      cursor: "pointer"
                    }}
                  >
                    <div style={{ fontWeight: "bold", fontSize: "14px", color: "#0F172A" }}>Option 2: Encrypted Backup File</div>
                    <div style={{ fontSize: "12px", color: "#475569", marginTop: "4px" }}>
                      Select a portable <code>.bbvault.json</code> backup file and decrypt it locally.
                    </div>
                  </button>
                </div>
                <div style={{ display: "flex", justifyContent: "flex-end" }}>
                  <button type="button" onClick={resetSensitiveState} style={{ padding: "8px 16px", border: "1px solid #CBD5E1", borderRadius: "4px", backgroundColor: "#F8FAFC", cursor: "pointer" }}>
                    Cancel
                  </button>
                </div>
              </div>
            )}

            {/* Step 2: Enter Recovery Information */}
            {restoreStep === 2 && (
              <form onSubmit={handlePreviewRestore} style={{ display: "flex", flexDirection: "column", gap: "12px" }}>
                <div style={{ fontSize: "13px", fontWeight: "bold", color: "#334155" }}>
                  {restoreMethod === "phrase"
                    ? "Enter 12-Word or 24-Word BIP-39 Recovery Phrase"
                    : "Select Encrypted Backup File & Enter Backup Password"}
                </div>

                {restoreMethod === "phrase" ? (
                  <>
                    <textarea
                      rows={3}
                      value={mnemonicInput}
                      onChange={(e) => setMnemonicInput(e.target.value)}
                      placeholder="Enter your 12 or 24 words separated by spaces..."
                      style={{ width: "100%", padding: "8px 10px", border: "1px solid #CBD5E1", borderRadius: "4px", fontFamily: "monospace", fontSize: "13px" }}
                    />
                    <label style={{ display: "flex", alignItems: "center", gap: "8px", fontSize: "13px", cursor: "pointer" }}>
                      <input
                        type="checkbox"
                        checked={useBip39Passphrase}
                        onChange={(e) => setUseBip39Passphrase(e.target.checked)}
                      />
                      <span>I enabled an optional BIP-39 passphrase when creating this wallet</span>
                    </label>
                    {useBip39Passphrase && (
                      <input
                        type="password"
                        value={bip39Passphrase}
                        onChange={(e) => setBip39Passphrase(e.target.value)}
                        placeholder="Enter optional BIP-39 passphrase"
                        style={{ width: "100%", padding: "8px 10px", border: "1px solid #CBD5E1", borderRadius: "4px", fontSize: "13px" }}
                      />
                    )}
                  </>
                ) : (
                  <>
                    <div style={{ display: "flex", gap: "8px", alignItems: "center" }}>
                      <input
                        readOnly
                        value={backupFilePath}
                        placeholder="No backup file selected..."
                        style={{ flex: 1, padding: "8px 10px", border: "1px solid #CBD5E1", borderRadius: "4px", fontSize: "13px", backgroundColor: "#F8FAFC" }}
                      />
                      <button
                        type="button"
                        onClick={handlePickBackupFile}
                        style={{ padding: "8px 14px", border: "1px solid #CBD5E1", borderRadius: "4px", backgroundColor: "#FFFFFF", fontWeight: "bold", cursor: "pointer" }}
                      >
                        Choose File...
                      </button>
                    </div>
                    <input
                      type="password"
                      value={backupPassword}
                      onChange={(e) => setBackupPassword(e.target.value)}
                      placeholder="Backup file decryption password"
                      style={{ width: "100%", padding: "8px 10px", border: "1px solid #CBD5E1", borderRadius: "4px", fontSize: "14px" }}
                    />
                  </>
                )}

                <div style={{ display: "flex", justifyContent: "space-between", marginTop: "4px" }}>
                  <button type="button" onClick={() => { setErrorMsg(null); setRestoreStep(1); }} style={{ padding: "8px 16px", border: "1px solid #CBD5E1", borderRadius: "4px", backgroundColor: "#F8FAFC", cursor: "pointer" }}>
                    Back
                  </button>
                  <button type="submit" disabled={busy} style={{ padding: "8px 18px", border: "none", borderRadius: "4px", backgroundColor: "#EA580C", color: "#FFF", fontWeight: "bold", cursor: "pointer" }}>
                    Verify &amp; Preview Wallet
                  </button>
                </div>
              </form>
            )}

            {/* Step 3: Verify Restored Wallet Identity */}
            {restoreStep === 3 && restorePreview && (
              <div style={{ display: "flex", flexDirection: "column", gap: "12px" }}>
                <div style={{ backgroundColor: "#ECFDF5", border: "1px solid #A7F3D0", padding: "12px", borderRadius: "4px", color: "#065F46", fontSize: "13px" }}>
                  <strong>Original Wallet Reconstructed &amp; Verified!</strong> Confirm this matches your original wallet (not a newly generated wallet).
                </div>
                <div style={{ backgroundColor: "#F8FAFC", border: "1px solid #CBD5E1", padding: "12px", borderRadius: "4px", fontSize: "13px", lineHeight: "1.55" }}>
                  <div><strong>Vault Fingerprint:</strong> <code>{restorePreview.fingerprint}</code></div>
                  <div><strong>Scheme:</strong> {restorePreview.derivationScheme} (<code>{restorePreview.derivationPath}</code>)</div>
                  {restorePreview.formatVersion && (
                    <div><strong>Backup Version:</strong> v{restorePreview.formatVersion} | <strong>Network:</strong> {restorePreview.networkId}</div>
                  )}
                  <div style={{ marginTop: "6px", wordBreak: "break-all" }}>
                    <strong>Primary Address ({restorePreview.primaryPath}):</strong><br />
                    <code>{restorePreview.primaryAddress}</code>
                  </div>
                  {restorePreview.previewAddresses && (
                    <div style={{ marginTop: "8px", fontSize: "12px", color: "#475569" }}>
                      <strong>Derived Preview:</strong>
                      {restorePreview.previewAddresses.map((p) => (
                        <div key={p.path} style={{ fontFamily: "monospace", wordBreak: "break-all" }}>
                          {p.path} &rarr; {p.address}
                        </div>
                      ))}
                    </div>
                  )}
                  {restorePreview.accounts && restorePreview.addresses && (
                    <div style={{ marginTop: "8px", fontSize: "12px", color: "#475569" }}>
                      <strong>Preserved Accounts:</strong> {restorePreview.accounts.length} | <strong>Addresses:</strong> {restorePreview.addresses.length}
                    </div>
                  )}
                </div>
                <div style={{ display: "flex", justifyContent: "space-between" }}>
                  <button type="button" onClick={() => setRestoreStep(2)} style={{ padding: "8px 16px", border: "1px solid #CBD5E1", borderRadius: "4px", backgroundColor: "#F8FAFC", cursor: "pointer" }}>
                    Back
                  </button>
                  <button type="button" onClick={() => { setErrorMsg(null); setRestoreStep(4); }} style={{ padding: "8px 18px", border: "none", borderRadius: "4px", backgroundColor: "#0F172A", color: "#FFF", fontWeight: "bold", cursor: "pointer" }}>
                    Confirm Wallet &amp; Continue
                  </button>
                </div>
              </div>
            )}

            {/* Step 4: Set Local Encryption Password (+ Explicit Overwrite Guard) */}
            {restoreStep === 4 && restorePreview && (
              <form onSubmit={handleSaveRestoredWallet} style={{ display: "flex", flexDirection: "column", gap: "12px" }}>
                <p style={{ margin: 0, fontSize: "13px", color: "#475569" }}>
                  Set a local wallet password to protect the restored keys on this computer.
                </p>

                {restorePreview.vaultExists && (
                  <div style={{ backgroundColor: "#FEF2F2", border: "1px solid #FECACA", padding: "12px", borderRadius: "4px", color: "#991B1B", fontSize: "12px" }}>
                    <strong>Existing Wallet Detected at <code>{restorePreview.vaultPath}</code>!</strong>
                    <label style={{ display: "flex", alignItems: "flex-start", gap: "8px", marginTop: "8px", cursor: "pointer", fontWeight: "bold" }}>
                      <input
                        type="checkbox"
                        checked={confirmOverwrite}
                        onChange={(e) => setConfirmOverwrite(e.target.checked)}
                      />
                      <span>I explicitly confirm overwriting my existing local wallet vault and have backed it up beforehand.</span>
                    </label>
                  </div>
                )}

                <input
                  type="password"
                  value={password}
                  onChange={(e) => setPassword(e.target.value)}
                  placeholder="New local vault encryption password (min 8 chars)"
                  style={{ width: "100%", padding: "8px 10px", border: "1px solid #CBD5E1", borderRadius: "4px", fontSize: "14px" }}
                />
                <input
                  type="password"
                  value={confirmPassword}
                  onChange={(e) => setConfirmPassword(e.target.value)}
                  placeholder="Confirm new local password"
                  style={{ width: "100%", padding: "8px 10px", border: "1px solid #CBD5E1", borderRadius: "4px", fontSize: "14px" }}
                />
                <div style={{ display: "flex", justifyContent: "space-between", marginTop: "4px" }}>
                  <button type="button" onClick={() => setRestoreStep(3)} style={{ padding: "8px 16px", border: "1px solid #CBD5E1", borderRadius: "4px", backgroundColor: "#F8FAFC", cursor: "pointer" }}>
                    Back
                  </button>
                  <button type="submit" disabled={busy || (restorePreview.vaultExists && !confirmOverwrite)} style={{ padding: "8px 18px", border: "none", borderRadius: "4px", backgroundColor: (restorePreview.vaultExists && !confirmOverwrite) ? "#94A3B8" : "#059669", color: "#FFF", fontWeight: "bold", cursor: "pointer" }}>
                    Save Locally &amp; Connect Node
                  </button>
                </div>
              </form>
            )}

            {/* Step 5: Connect to a BlockBum Node */}
            {restoreStep === 5 && restoredSummary && (
              <form onSubmit={handleConnectAndCheckNode} style={{ display: "flex", flexDirection: "column", gap: "12px" }}>
                <div style={{ backgroundColor: "#ECFDF5", border: "1px solid #A7F3D0", padding: "10px 12px", borderRadius: "4px", color: "#065F46", fontSize: "13px" }}>
                  <strong>Local Vault Encrypted &amp; Saved.</strong> Now connect to any BlockBum archival node to rescan blocks and rediscover balances &amp; history.
                </div>
                <div>
                  <label style={{ display: "block", fontSize: "12px", fontWeight: "bold", marginBottom: "4px" }}>
                    BlockBum Node RPC URL
                  </label>
                  <input
                    value={nodeUrl}
                    onChange={(e) => setNodeUrl(e.target.value)}
                    placeholder="http://127.0.0.1:9545"
                    style={{ width: "100%", padding: "8px 10px", border: "1px solid #CBD5E1", borderRadius: "4px", fontFamily: "monospace", fontSize: "13px" }}
                  />
                </div>
                <div>
                  <label style={{ display: "block", fontSize: "12px", fontWeight: "bold", marginBottom: "4px" }}>
                    Optional RPC Bearer Token (if enabled via --rpc-token)
                  </label>
                  <input
                    type="password"
                    value={rpcToken}
                    onChange={(e) => setRpcToken(e.target.value)}
                    placeholder="Optional Bearer token"
                    style={{ width: "100%", padding: "8px 10px", border: "1px solid #CBD5E1", borderRadius: "4px", fontSize: "13px" }}
                  />
                </div>
                <div style={{ fontSize: "12px", color: "#64748B" }}>
                  Privacy guarantee: Only public block ranges are fetched; mnemonics and private keys never leave this computer.
                </div>
                <div style={{ display: "flex", justifyContent: "space-between", marginTop: "4px" }}>
                  <button type="button" onClick={handleSkipSyncOffline} style={{ padding: "8px 14px", border: "1px solid #CBD5E1", borderRadius: "4px", backgroundColor: "#F8FAFC", cursor: "pointer" }}>
                    Skip Sync (Open Offline)
                  </button>
                  <button type="submit" disabled={busy} style={{ padding: "8px 18px", border: "none", borderRadius: "4px", backgroundColor: "#EA580C", color: "#FFF", fontWeight: "bold", cursor: "pointer" }}>
                    Connect to Node
                  </button>
                </div>
              </form>
            )}

            {/* Step 6: Start Blockchain Synchronization */}
            {restoreStep === 6 && nodeInfo && (
              <div style={{ display: "flex", flexDirection: "column", gap: "12px" }}>
                <div style={{ backgroundColor: "#F8FAFC", border: "1px solid #CBD5E1", padding: "12px", borderRadius: "4px", fontSize: "13px", lineHeight: "1.5" }}>
                  <div><strong>Connected to BlockBum Node:</strong> <code>{nodeUrl}</code></div>
                  <div><strong>Network:</strong> {nodeInfo.network} | <strong>Tip Height:</strong> #{nodeInfo.currentHeight}</div>
                  <div style={{ wordBreak: "break-all" }}><strong>Tip Hash:</strong> <code>{nodeInfo.tipHash}</code></div>
                </div>
                <p style={{ margin: 0, fontSize: "13px", color: "#475569" }}>
                  Click below to scan blocks <code>0 .. #{nodeInfo.currentHeight}</code> across HD accounts and recover historical transactions, balances, and nonces.
                </p>
                <div style={{ display: "flex", justifyContent: "space-between" }}>
                  <button type="button" onClick={handleSkipSyncOffline} style={{ padding: "8px 14px", border: "1px solid #CBD5E1", borderRadius: "4px", backgroundColor: "#F8FAFC", cursor: "pointer" }}>
                    Cancel &amp; Open Offline
                  </button>
                  <button type="button" disabled={busy} onClick={handleStartBlockchainSync} style={{ padding: "8px 18px", border: "none", borderRadius: "4px", backgroundColor: "#059669", color: "#FFF", fontWeight: "bold", cursor: "pointer" }}>
                    {busy ? "Synchronizing..." : "Start Blockchain Synchronization"}
                  </button>
                </div>
              </div>
            )}

            {/* Step 7: Display Restored Wallet Summary */}
            {restoreStep === 7 && syncResult && restoredSummary && (
              <div style={{ display: "flex", flexDirection: "column", gap: "12px" }}>
                <div style={{ backgroundColor: "#ECFDF5", border: "1px solid #A7F3D0", padding: "12px", borderRadius: "4px", color: "#065F46", fontSize: "13px" }}>
                  <strong>Recovery &amp; Synchronization Complete!</strong>
                </div>
                <div style={{ backgroundColor: "#F8FAFC", border: "1px solid #CBD5E1", padding: "12px", borderRadius: "4px", fontSize: "13px", lineHeight: "1.6" }}>
                  <div><strong>Vault Fingerprint:</strong> <code>{restoredSummary.fingerprint}</code></div>
                  <div style={{ wordBreak: "break-all" }}><strong>Primary Address:</strong> <code>{restoredSummary.primaryAddress}</code></div>
                  <div><strong>Synced Height:</strong> #{syncResult.tipHeight} ({syncResult.blocksScanned} blocks scanned)</div>
                  <div><strong>Discovered Accounts / Used Addresses:</strong> {restoredSummary.accounts.length} accounts / {syncResult.usedAddressCount} used addresses</div>
                  <div><strong>Transactions Found:</strong> {syncResult.transactions.length}</div>
                  <div><strong>Recovered Total Balance:</strong> <strong style={{ color: "#059669" }}>{syncResult.totalBalanceBum.toFixed(6)} BUM</strong></div>
                </div>
                <div style={{ display: "flex", justifyContent: "flex-end" }}>
                  <button type="button" onClick={resetSensitiveState} style={{ padding: "8px 20px", border: "none", borderRadius: "4px", backgroundColor: "#0F172A", color: "#FFF", fontWeight: "bold", cursor: "pointer" }}>
                    Open Restored Wallet
                  </button>
                </div>
              </div>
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

        {errorMsg && (
          <div style={{ marginTop: "12px", backgroundColor: "#FEF2F2", border: "1px solid #FECACA", padding: "10px", borderRadius: "4px", color: "#B91C1C", fontSize: "13px" }}>
            {errorMsg}
          </div>
        )}
      </div>
    </div>
  );
};
