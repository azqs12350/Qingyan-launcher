'use strict';

const { contextBridge, ipcRenderer, webUtils } = require('electron');

contextBridge.exposeInMainWorld('qingyan', {
  list: () => ipcRenderer.invoke('launcher:list'),
  add: () => ipcRenderer.invoke('launcher:add'),
  addPaths: (paths) => ipcRenderer.invoke('launcher:add-paths', paths),
  remove: (id) => ipcRenderer.invoke('launcher:remove', id),
  removeMissing: () => ipcRenderer.invoke('launcher:remove-missing'),
  favorite: (id) => ipcRenderer.invoke('launcher:favorite', id),
  reorder: (ids) => ipcRenderer.invoke('launcher:reorder', ids),
  launch: (id) => ipcRenderer.invoke('launcher:launch', id),
  memClean: () => ipcRenderer.invoke('memclean:clean'),
  reveal: (id) => ipcRenderer.invoke('launcher:reveal', id),
  openAppDir: (id) => ipcRenderer.invoke('launcher:open-app-dir', id),
  clearAll: () => ipcRenderer.invoke('launcher:clear'),
  openDataDir: () => ipcRenderer.invoke('app:open-data-dir'),

  settings: () => ipcRenderer.invoke('settings:get'),
  setTheme: (theme) => ipcRenderer.invoke('settings:theme', theme),
  setAppIcon: (id) => ipcRenderer.invoke('settings:icon', id),
  icons: () => ipcRenderer.invoke('app:icons'),
  info: () => ipcRenderer.invoke('app:info'),

  pathForFile: (file) => {
    try {
      return webUtils.getPathForFile(file);
    } catch {
      return '';
    }
  },

  minimize: () => ipcRenderer.send('window:minimize'),
  toggleMaximize: () => ipcRenderer.send('window:toggle-maximize'),
  close: () => ipcRenderer.send('window:close'),

  onWindowState: (callback) => {
    ipcRenderer.on('window:state', (_event, state) => callback(state));
  }
});
