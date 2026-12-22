'use strict';

// 星页原生版桥接层：用 WebView2 的 postMessage 等价替换 Electron 的 preload，
// 向页面暴露同一套 window.api（接口签名与 electron 版 preload.js 一致）。
(function () {
  const host = window.chrome && window.chrome.webview;
  if (!host) return;

  const boot = window.__spBoot || {};
  const pending = new Map();
  let sequence = 0;

  const listeners = {
    sysAppearance: [],
    quickNote: [],
    beforeHide: [],
    beforeQuit: [],
    toggleCloseToTray: [],
    maximizeChange: [],
    syncStatus: [],
    storeRemote: [],
    attachBase: []
  };

  function invoke(method, args) {
    return new Promise(function (resolve, reject) {
      const id = sequence++;
      pending.set(id, { resolve: resolve, reject: reject });
      host.postMessage(JSON.stringify({ id: id, method: method, args: args === undefined ? null : args }));
    });
  }

  function fire(method, args) {
    invoke(method, args).catch(function () {});
  }

  host.addEventListener('message', function (event) {
    let data = event.data;
    if (typeof data === 'string') {
      try {
        data = JSON.parse(data);
      } catch (err) {
        return;
      }
    }
    if (!data || typeof data !== 'object') return;

    if (data.id !== undefined && pending.has(data.id)) {
      const task = pending.get(data.id);
      pending.delete(data.id);
      if (data.ok) task.resolve(data.result);
      else task.reject(new Error(data.error || '请求失败'));
      return;
    }

    switch (data.event) {
      case 'sys:appearance':
        listeners.sysAppearance.forEach(function (cb) { cb({ appearance: data.appearance || 'dark' }); });
        break;
      case 'app:quick-note':
        listeners.quickNote.forEach(function (cb) { cb({ focus: data.focus !== false }); });
        break;
      case 'app:before-hide':
        listeners.beforeHide.forEach(function (cb) { cb(); });
        break;
      case 'app:before-quit':
        if (!listeners.beforeQuit.length) fire('app:quit-ready');
        listeners.beforeQuit.forEach(function (cb) { cb(); });
        break;
      case 'tray:toggle-close-to-tray':
        listeners.toggleCloseToTray.forEach(function (cb) { cb(); });
        break;
      case 'win:maximized':
        listeners.maximizeChange.forEach(function (cb) { cb(!!data.value); });
        break;
      case 'sync:status':
        listeners.syncStatus.forEach(function (cb) { cb(data.status || {}); });
        break;
      case 'store:remote':
        listeners.storeRemote.forEach(function (cb) { cb(); });
        break;
      case 'attach:base':
        listeners.attachBase.forEach(function (cb) { cb({ baseUrl: data.baseUrl }); });
        break;
      default:
        break;
    }
  });

  // Uint8Array → base64：分块拼接，避免大图触发参数上限
  function toBase64(bytes) {
    if (!bytes || !bytes.length) return '';
    const chunk = 0x8000;
    let binary = '';
    for (let i = 0; i < bytes.length; i += chunk) {
      binary += String.fromCharCode.apply(null, bytes.subarray(i, i + chunk));
    }
    return btoa(binary);
  }

  // 无边框窗口拖动：命中 -webkit-app-region: drag 的区域时交给宿主走系统拖动
  document.addEventListener('mousedown', function (event) {
    if (event.button !== 0) return;
    let node = event.target;
    while (node && node.nodeType === 1) {
      const region = getComputedStyle(node).getPropertyValue('-webkit-app-region');
      if (region === 'no-drag') return;
      if (region === 'drag') {
        event.preventDefault();
        fire('win:drag', { x: event.screenX, y: event.screenY });
        return;
      }
      node = node.parentElement;
    }
  }, true);

  window.api = {
    // 首帧需要的初始状态，由宿主在页面脚本前注入
    initialTheme: boot.theme || 'dark',
    initialGlow: boot.glow !== false,
    initialSysAppearance: boot.sysAppearance === 'light' ? 'light' : 'dark',
    initialAttachBase: boot.attachBase || '',

    // 数据
    loadStore: function () { return invoke('store:load'); },
    saveStore: function (payload) { return invoke('store:save', payload); },
    // 只同步改动过的笔记：打字保存走这条，避免整库正文每次都过一遍 IPC
    saveStoreDelta: function (payload) { return invoke('store:save-delta', payload); },
    // 返回 Promise：窗口关闭前等它 resolve 再回执 quitReady，确保最后一次输入真的落盘
    saveStoreSync: function (payload) { return invoke('store:save-sync', payload); },

    // 主题 / 系统外观
    setTheme: function (payload) { fire('theme:set', payload); },
    onSysAppearance: function (cb) { if (typeof cb === 'function') listeners.sysAppearance.push(cb); },

    // 附件
    attachSave: function (payload) {
      return invoke('attach:save', {
        mime: payload && payload.mime,
        name: payload && payload.name,
        bytes: toBase64(payload && payload.bytes)
      });
    },
    attachBase: function () { return invoke('attach:base'); },
    attachOpenFolder: function () { return invoke('attach:open-folder'); },
    attachListOrphans: function () { return invoke('attach:list-orphans'); },
    attachPrune: function (names) { return invoke('attach:prune', { names: names || [] }); },

    // 账号与云端同步
    authState: function () { return invoke('auth:state'); },
    login: function (server, account) { return invoke('auth:login', { server: server, account: account }); },
    logout: function () { return invoke('auth:logout'); },
    syncNow: function () { return invoke('sync:now'); },
    syncStatus: function () { return invoke('sync:status'); },
    onSyncStatus: function (cb) { if (typeof cb === 'function') listeners.syncStatus.push(cb); },
    onStoreRemote: function (cb) { if (typeof cb === 'function') listeners.storeRemote.push(cb); },
    onAttachBase: function (cb) { if (typeof cb === 'function') listeners.attachBase.push(cb); },

    // 能力探测
    capabilities: function () { return invoke('win:capabilities'); },

    hideToTray: function () { fire('win:hide'); },
    quitApp: function () { fire('app:quit'); },

    // 托盘与全局快捷键
    syncSettings: function (payload) { fire('settings:sync', payload); },
    shortcutSet: function (accelerator) { return invoke('shortcut:set', { accelerator: accelerator }); },
    shortcutGet: function () { return invoke('shortcut:get'); },
    traySet: function (on) { return invoke('tray:set', { on: on === true }); },
    onQuickNote: function (cb) { if (typeof cb === 'function') listeners.quickNote.push(cb); },
    onBeforeHide: function (cb) { if (typeof cb === 'function') listeners.beforeHide.push(cb); },
    onBeforeQuit: function (cb) { if (typeof cb === 'function') listeners.beforeQuit.push(cb); },
    // 页面落盘完成后调用，宿主收到才真正销毁窗口
    quitReady: function () { fire('app:quit-ready'); },
    onToggleCloseToTray: function (cb) { if (typeof cb === 'function') listeners.toggleCloseToTray.push(cb); },

    // 窗口控制
    minimize: function () { fire('win:minimize'); },
    close: function () { fire('win:close'); },
    toggleMaximize: function () { return invoke('win:toggle-maximize'); },
    isMaximized: function () { return invoke('win:is-maximized'); },
    onMaximizeChange: function (cb) { if (typeof cb === 'function') listeners.maximizeChange.push(cb); }
  };
})();
