const { contextBridge, ipcRenderer } = require('electron');

contextBridge.exposeInMainWorld('blockbumVault', {
  getStatus: () => ipcRenderer.invoke('vault:status'),
  beginCreate: (opts) => ipcRenderer.invoke('vault:beginCreate', opts),
  cancelCreate: () => ipcRenderer.invoke('vault:cancelCreate'),
  completeCreate: (opts) => ipcRenderer.invoke('vault:completeCreate', opts),
  restoreMnemonic: (opts) => ipcRenderer.invoke('vault:restoreMnemonic', opts),
  unlock: (opts) => ipcRenderer.invoke('vault:unlock', opts),
  lock: () => ipcRenderer.invoke('vault:lock'),
  changePassword: (opts) => ipcRenderer.invoke('vault:changePassword', opts),
  createAccount: (opts) => ipcRenderer.invoke('vault:createAccount', opts),
  deriveNextAddress: (opts) => ipcRenderer.invoke('vault:deriveNextAddress', opts),
  exportBackup: (opts) => ipcRenderer.invoke('vault:exportBackup', opts),
  restoreBackup: (opts) => ipcRenderer.invoke('vault:restoreBackup', opts)
});
