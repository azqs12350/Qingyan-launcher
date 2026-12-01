'use strict';

// 内存清理原生版桥接层：用 WebView2 的 postMessage 承载 JSON-RPC，
// 向页面暴露与宿主约定的 window.qingm 接口。
(function () {
  const host = window.chrome && window.chrome.webview;
  if (!host) return;

  const boot = window.__mcBoot || {};
  const pending = new Map();
  let sequence = 0;

  const listeners = {
    stepStart: [],
    stepDone: [],
    cleanStarted: [],
    cleanDone: [],
    configChanged: [],
    resultUpdate: []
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
      case 'step:start':
        listeners.stepStart.forEach(function (cb) { cb(Number(data.index) || 0); });
        break;
      case 'step:done':
        listeners.stepDone.forEach(function (cb) {
          cb(Number(data.index) || 0, String(data.status || ''), String(data.message || ''));
        });
        break;
      case 'clean:started':
        listeners.cleanStarted.forEach(function (cb) {
          cb({ mode: data.mode || 'manual', depth: data.depth === 'deep' ? 'deep' : 'light' });
        });
        break;
      case 'clean:done':
        listeners.cleanDone.forEach(function (cb) {
          cb({ result: data.result || null, mode: data.mode || 'manual' });
        });
        break;
      case 'config:changed':
        listeners.configChanged.forEach(function (cb) { cb(data.config || {}); });
        break;
      case 'result:update':
        listeners.resultUpdate.forEach(function (cb) { cb(data.result || null); });
        break;
      default:
        break;
    }
  });

  // 无边框窗口拖动：标题栏区域交给宿主走系统拖动
  document.addEventListener('mousedown', function (event) {
    if (event.button !== 0) return;
    if (event.target.closest('.win-controls')) return;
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

  window.qingm = {
    boot: boot,

    initial: function () { return invoke('app:initial'); },
    memoryStatus: function () { return invoke('mem:status'); },
    clean: function (payload) { return invoke('mem:clean', payload || {}); },
    saveConfig: function (patch) { return invoke('config:save', patch || {}); },
    lastResult: function () { return invoke('result:last'); },
    capabilities: function () { return invoke('win:capabilities'); },

    minimize: function () { fire('win:minimize'); },
    close: function () { fire('win:close'); },
    relaunchAsAdmin: function () { return invoke('admin:relaunch'); },
    quit: function () { fire('app:quit'); },

    onStepStart: function (cb) { if (typeof cb === 'function') listeners.stepStart.push(cb); },
    onStepDone: function (cb) { if (typeof cb === 'function') listeners.stepDone.push(cb); },
    onCleanStarted: function (cb) { if (typeof cb === 'function') listeners.cleanStarted.push(cb); },
    onCleanDone: function (cb) { if (typeof cb === 'function') listeners.cleanDone.push(cb); },
    onConfigChanged: function (cb) { if (typeof cb === 'function') listeners.configChanged.push(cb); },
    onResultUpdate: function (cb) { if (typeof cb === 'function') listeners.resultUpdate.push(cb); }
  };
})();
