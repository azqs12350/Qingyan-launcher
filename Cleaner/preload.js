'use strict';

const { contextBridge, ipcRenderer } = require('electron');

contextBridge.exposeInMainWorld('cleaner', {
  info: () => ipcRenderer.invoke('cleaner:info'),
  catalog: () => ipcRenderer.invoke('cleaner:catalog'),
  scan: () => ipcRenderer.invoke('cleaner:scan'),
  clean: (ids) => ipcRenderer.invoke('cleaner:clean', ids),
  openTarget: (id) => ipcRenderer.invoke('cleaner:open-target', id),
  relaunchAdmin: () => ipcRenderer.invoke('cleaner:relaunch-admin'),

  targetScan: () => ipcRenderer.invoke('cleaner:target-scan'),
  targetTrash: (scope, names) => ipcRenderer.invoke('cleaner:target-trash', scope, names),
  targetOpen: (scope, name) => ipcRenderer.invoke('cleaner:target-open', scope, name),
  targetOpenBase: (scope) => ipcRenderer.invoke('cleaner:target-open-base', scope),

  theme: () => ipcRenderer.invoke('cleaner:theme'),
  setTheme: (theme) => ipcRenderer.invoke('cleaner:set-theme', theme),

  minimize: () => ipcRenderer.send('window:minimize'),
  toggleMaximize: () => ipcRenderer.send('window:toggle-maximize'),
  close: () => ipcRenderer.send('window:close'),

  onWindowState: (callback) => ipcRenderer.on('window:state', (_event, state) => callback(state)),
  onScanProgress: (callback) => ipcRenderer.on('cleaner:scan-progress', (_event, progress) => callback(progress)),
  onCleanProgress: (callback) => ipcRenderer.on('cleaner:clean-progress', (_event, progress) => callback(progress)),
  onTargetProgress: (callback) => ipcRenderer.on('cleaner:target-progress', (_event, progress) => callback(progress))
});
