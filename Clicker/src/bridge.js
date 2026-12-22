'use strict';

// 连点器原生版桥接层：用 WebView2 的 postMessage 替代原 Python 主进程的进程内调用。
(function () {
  const host = window.chrome && window.chrome.webview;
  if (!host) return;

  const boot = window.__clBoot || {};
  const pending = new Map();
  let sequence = 0;

  const listeners = {
    clickerStatus: [],
    captureKey: [],
    captureCancel: [],
    playerDone: [],
    inputWarning: []
  };

  function invoke(method, args) {
    return new Promise(function (resolve, reject) {
      const id = sequence++;
      // 宿主卡住或渲染进程异常时，别让页面永远等一个不会到的回包
      const timer = setTimeout(function () {
        if (!pending.has(id)) return;
        pending.delete(id);
        reject(new Error('宿主无响应'));
      }, 6000);
      pending.set(id, {
        resolve: function (value) {
          clearTimeout(timer);
          resolve(value);
        },
        reject: function (error) {
          clearTimeout(timer);
          reject(error);
        }
      });
      host.postMessage(JSON.stringify({
        id: id,
        method: method,
        args: args === undefined ? null : args
      }));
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
      case 'clicker:status':
        listeners.clickerStatus.forEach(function (cb) { cb(data); });
        break;
      case 'capture:key':
        listeners.captureKey.forEach(function (cb) { cb(data.name || ''); });
        break;
      case 'capture:cancel':
        listeners.captureCancel.forEach(function (cb) { cb(); });
        break;
      case 'player:done':
        listeners.playerDone.forEach(function (cb) { cb(); });
        break;
      case 'input:warning':
        listeners.inputWarning.forEach(function (cb) { cb(data.text || ''); });
        break;
      default:
        break;
    }
  });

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
    bootConfig: boot.config || {},
    bootState: boot.state || { running: false, count: 0 },

    init: function () { return invoke('app:init'); },

    saveClickSettings: function (payload) { return invoke('config:save-click', payload); },
    saveOptions: function (payload) { return invoke('settings:save', payload); },
    cursorPos: function () { return invoke('cursor:pos'); },
    startClick: function (payload) { return invoke('clicker:start', payload); },
    stopClick: function () { return invoke('clicker:stop'); },
    clickState: function () { return invoke('clicker:state'); },

    saveMappings: function (mappings) { return invoke('mappings:save', { mappings: mappings }); },
    testMapping: function (mapping) { return invoke('mapping:test', { mapping: mapping }); },

    captureStart: function () { return invoke('capture:start'); },
    captureStop: function () { return invoke('capture:stop'); },
    setModal: function (open) { return invoke('ui:modal', { open: open === true }); },

    minimize: function () { fire('win:minimize'); },
    close: function () { fire('win:close'); },
    quit: function () { fire('app:quit'); },

    onStatus: function (cb) { if (typeof cb === 'function') listeners.clickerStatus.push(cb); },
    onCaptureKey: function (cb) { if (typeof cb === 'function') listeners.captureKey.push(cb); },
    onCaptureCancel: function (cb) { if (typeof cb === 'function') listeners.captureCancel.push(cb); },
    onPlayerDone: function (cb) { if (typeof cb === 'function') listeners.playerDone.push(cb); },
    onInputWarning: function (cb) { if (typeof cb === 'function') listeners.inputWarning.push(cb); }
  };
})();
