'use strict'

const { contextBridge, ipcRenderer } = require('electron')

// 从主进程传入的启动参数中读取初始主题 / 光晕 / 附件目录，供页面首帧同步应用，避免闪烁
function readArg(prefix, fallback) {
  const hit = process.argv.find((arg) => arg.startsWith(prefix))
  return hit ? hit.slice(prefix.length) : fallback
}

const initialTheme = readArg('--glass-theme=', 'dark')
const initialGlow = readArg('--glass-glow=', '1') !== '0'
// 启动瞬间系统的真实深浅色，供「跟随系统」下渲染首帧直接选中对应主题
const initialSysAppearance = readArg('--glass-sysapp=', '') === 'light' ? 'light' : 'dark'
// 附件目录以 file:// 绝对地址传入，可能含空格/中文，需解码
const initialAttachBase = decodeURIComponent(readArg('--glass-attach=', ''))

contextBridge.exposeInMainWorld('api', {
  // 数据
  loadStore: () => ipcRenderer.invoke('store:load'),
  saveStore: (payload) => ipcRenderer.invoke('store:save', payload),
  saveStoreSync: (payload) => ipcRenderer.sendSync('store:save-sync', payload),

  // 主题：切换系统材质外观与回退底色
  setTheme: (payload) => ipcRenderer.send('theme:set', payload),
  initialTheme,
  initialGlow,
  initialSysAppearance,
  initialAttachBase,
  onSysAppearance: (callback) => {
    ipcRenderer.on('sys:appearance', (_event, payload) => callback(payload))
  },

  // 附件
  attachSave: (payload) => ipcRenderer.invoke('attach:save', payload),
  attachBase: () => ipcRenderer.invoke('attach:base'),
  attachOpenFolder: () => ipcRenderer.invoke('attach:open-folder'),
  attachListOrphans: () => ipcRenderer.invoke('attach:list-orphans'),
  attachPrune: (names) => ipcRenderer.invoke('attach:prune', { names }),

  // 账号与云端同步
  authState: () => ipcRenderer.invoke('auth:state'),
  login: (server, account) => ipcRenderer.invoke('auth:login', { server, account }),
  logout: () => ipcRenderer.invoke('auth:logout'),
  syncNow: () => ipcRenderer.invoke('sync:now'),
  syncStatus: () => ipcRenderer.invoke('sync:status'),
  onSyncStatus: (callback) => {
    ipcRenderer.on('sync:status', (_event, payload) => callback(payload))
  },
  onAttachBase: (callback) => {
    ipcRenderer.on('attach:base', (_event, payload) => callback(payload))
  },

  // 能力探测
  capabilities: () => ipcRenderer.invoke('win:capabilities'),

  hideToTray: () => ipcRenderer.send('win:hide'),
  quitApp: () => ipcRenderer.send('app:quit'),

  // 托盘与全局快捷键（C 组）：设置以渲染侧为唯一写入方，主进程只接收同步
  syncSettings: (payload) => ipcRenderer.send('settings:sync', payload),
  shortcutSet: (accelerator) => ipcRenderer.invoke('shortcut:set', { accelerator }),
  shortcutGet: () => ipcRenderer.invoke('shortcut:get'),
  traySet: (on) => ipcRenderer.invoke('tray:set', { on }),
  onQuickNote: (callback) => {
    ipcRenderer.on('app:quick-note', () => callback())
  },
  onBeforeHide: (callback) => {
    ipcRenderer.on('app:before-hide', () => callback())
  },
  onToggleCloseToTray: (callback) => {
    ipcRenderer.on('tray:toggle-close-to-tray', () => callback())
  },

  // 窗口控制
  minimize: () => ipcRenderer.send('win:minimize'),
  close: () => ipcRenderer.send('win:close'),
  toggleMaximize: () => ipcRenderer.invoke('win:toggle-maximize'),
  isMaximized: () => ipcRenderer.invoke('win:is-maximized'),
  onMaximizeChange: (callback) => {
    ipcRenderer.on('win:maximized', (_event, value) => callback(value))
  }
})
