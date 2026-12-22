'use strict';

// WebView2 桥接层：等价替换 Electron 的 preload，向页面暴露 window.qingyan。
(function () {
  const host = window.chrome && window.chrome.webview;
  if (!host) return;

  const pending = new Map();
  let sequence = 0;

  const windowStateListeners = [];
  const dragListeners = [];
  const dropListeners = [];

  // 宿主每次都会回包，但万一队列卡住或窗口在退出，必须让调用方有机会失败而不是永远挂住
  function invoke(method, args, timeoutMs) {
    const limit = timeoutMs === undefined ? 12000 : timeoutMs;
    return new Promise((resolve, reject) => {
      const id = sequence++;
      let timer = null;
      if (limit > 0) {
        timer = setTimeout(() => {
          pending.delete(id);
          reject(new Error(`请求超时：${method}`));
        }, limit);
      }
      pending.set(id, { resolve, reject, timer });
      host.postMessage(JSON.stringify({ id, method, args: args === undefined ? null : args }));
    });
  }

  host.addEventListener('message', (event) => {
    let data = event.data;
    if (typeof data === 'string') {
      try {
        data = JSON.parse(data);
      } catch {
        return;
      }
    }
    if (!data || typeof data !== 'object') return;

    if (data.id !== undefined && pending.has(data.id)) {
      const task = pending.get(data.id);
      pending.delete(data.id);
      if (task.timer) clearTimeout(task.timer);
      if (data.ok) task.resolve(data.result);
      else task.reject(new Error(data.error || '请求失败'));
      return;
    }

    if (data.event === 'window:state') {
      windowStateListeners.forEach((callback) => callback(data.state || {}));
      return;
    }

    if (data.event === 'drag') {
      dragListeners.forEach((callback) => callback(data.state || 'leave'));
      return;
    }

    if (data.event === 'drop') {
      dropListeners.forEach((callback) => callback(data.paths || []));
    }
  });

  window.qingyan = {
    list: () => invoke('launcher:list'),
    // 选文件框是模态的，等用户操作，不设超时
    add: () => invoke('launcher:add', undefined, 0),
    addPaths: (paths) => invoke('launcher:add-paths', paths || []),
    remove: (id) => invoke('launcher:remove', id),
    removeMissing: () => invoke('launcher:remove-missing'),
    favorite: (id) => invoke('launcher:favorite', id),
    reorder: (ids) => invoke('launcher:reorder', ids || []),
    launch: (id) => invoke('launcher:launch', id),
    // 内存清理内含一次最长 120 秒的子进程等待，单独放宽
    memClean: () => invoke('memclean:clean', undefined, 150000),
    reveal: (id) => invoke('launcher:reveal', id),
    openAppDir: (id) => invoke('launcher:open-app-dir', id),
    clearAll: () => invoke('launcher:clear'),
    openDataDir: () => invoke('app:open-data-dir'),

    settings: () => invoke('settings:get'),
    setTheme: (theme) => invoke('settings:theme', theme),
    setAppIcon: (id) => invoke('settings:icon', id),
    setAutoStart: (enabled) => invoke('settings:autostart', Boolean(enabled)),
    icons: () => invoke('app:icons'),
    info: () => invoke('app:info'),

    // 拖放路径由宿主 CDropTarget 提供，不再需要 Electron 的 webUtils
    pathForFile: () => '',

    minimize: () => invoke('window:minimize'),
    toggleMaximize: () => invoke('window:toggle-maximize'),
    close: () => invoke('window:close'),

    onWindowState: (callback) => {
      if (typeof callback === 'function') windowStateListeners.push(callback);
    },

    onDragState: (callback) => {
      if (typeof callback === 'function') dragListeners.push(callback);
    },

    onDrop: (callback) => {
      if (typeof callback === 'function') dropListeners.push(callback);
    },

    // 无边框窗口拖动：页面把按下事件交给宿主走系统拖动
    beginWindowDrag: () => invoke('window:drag'),
  };
})();
