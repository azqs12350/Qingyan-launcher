'use strict';

const { contextBridge, ipcRenderer } = require('electron');

contextBridge.exposeInMainWorld('api', {
  minimize: () => ipcRenderer.invoke('app:minimize'),
  maximize: () => ipcRenderer.invoke('app:maximize'),
  close: () => ipcRenderer.invoke('app:close'),
  status: () => ipcRenderer.invoke('app:status'),
  pickDir: () => ipcRenderer.invoke('dialog:pickDir'),
  openPath: (p) => ipcRenderer.invoke('shell:open', p),

  killBrowser: (b) => ipcRenderer.invoke('cookies:killBrowser', b),
  scanCookies: (b) => ipcRenderer.invoke('cookies:scan', b),

  startDownload: (job) => ipcRenderer.invoke('download:start', job),
  stopDownload: () => ipcRenderer.send('download:stop'),

  onDownloadLog: (cb) => ipcRenderer.on('download:log', (_e, d) => cb(d)),
  onDownloadProgress: (cb) => ipcRenderer.on('download:progress', (_e, d) => cb(d)),
  onDownloadDone: (cb) => ipcRenderer.on('download:done', (_e, d) => cb(d)),
  onAllDone: (cb) => ipcRenderer.on('download:allDone', (_e, d) => cb(d)),
});
