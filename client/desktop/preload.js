const { contextBridge, ipcRenderer } = require('electron');

contextBridge.exposeInMainWorld('blockbumVault', {
  getStatus: () => ipcRenderer.invoke('vault:status'),
  beginCreate: (opts) => ipcRenderer.invoke('vault:beginCreate', opts),
  cancelCreate: () => ipcRenderer.invoke('vault:cancelCreate'),
  completeCreate: (opts) => ipcRenderer.invoke('vault:completeCreate', opts),
  previewMnemonic: (opts) => ipcRenderer.invoke('vault:previewMnemonic', opts),
  restoreMnemonic: (opts) => ipcRenderer.invoke('vault:restoreMnemonic', opts),
  pickBackupFile: () => ipcRenderer.invoke('vault:pickBackupFile'),
  previewBackupFile: (opts) => ipcRenderer.invoke('vault:previewBackupFile', opts),
  restoreBackupPath: (opts) => ipcRenderer.invoke('vault:restoreBackupPath', opts),
  checkNode: (opts) => ipcRenderer.invoke('vault:checkNode', opts),
  syncNode: (opts) => ipcRenderer.invoke('vault:syncNode', opts),
  unlock: (opts) => ipcRenderer.invoke('vault:unlock', opts),
  lock: () => ipcRenderer.invoke('vault:lock'),
  changePassword: (opts) => ipcRenderer.invoke('vault:changePassword', opts),
  createAccount: (opts) => ipcRenderer.invoke('vault:createAccount', opts),
  deriveNextAddress: (opts) => ipcRenderer.invoke('vault:deriveNextAddress', opts),
  exportBackup: (opts) => ipcRenderer.invoke('vault:exportBackup', opts),
  restoreBackup: (opts) => ipcRenderer.invoke('vault:restoreBackup', opts)
});
