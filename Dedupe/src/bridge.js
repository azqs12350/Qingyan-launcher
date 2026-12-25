// 渲染进程 ↔ 原生宿主 的 JSON-RPC 通道。
// 既被宿主以 AddScriptToExecuteOnDocumentCreated 注入，也在页面里以 <script> 载入，用标记防重复初始化。
(function () {
  if (window.__ddBridgeLoaded) return;
  window.__ddBridgeLoaded = true;

  var host = window.chrome && window.chrome.webview ? window.chrome.webview : null;
  var pending = new Map();
  var sequence = 1;
  var eventHandlers = new Map();

  function emit(name, payload) {
    var handlers = eventHandlers.get(name);
    if (handlers) handlers.forEach(function (fn) { try { fn(payload); } catch (e) { console.error(e); } });
  }

  if (host) {
    host.addEventListener('message', function (event) {
      var data = event.data;
      if (typeof data === 'string') {
        try { data = JSON.parse(data); } catch (e) { return; }
      }
      if (!data) return;

      if (typeof data.id === 'number' && pending.has(data.id)) {
        var entry = pending.get(data.id);
        pending.delete(data.id);
        if (data.ok) entry.resolve(data.result === undefined ? null : data.result);
        else entry.reject(new Error(data.error || 'native error'));
        return;
      }
      if (typeof data.event === 'string') {
        emit(data.event, data);
        if (data.event === 'nav:open') emit('nav:open', data);
      }
    });

    host.addEventListener('sharedbufferreceived', function () { /* no-op */ });
  }

  function invoke(method, args) {
    return new Promise(function (resolve, reject) {
      if (!host) {
        reject(new Error('bridge unavailable'));
        return;
      }
      var id = sequence++;
      pending.set(id, { resolve: resolve, reject: reject });
      host.postMessage({ id: id, method: method, args: args || {} });
    });
  }

  function on(name, handler) {
    if (!eventHandlers.has(name)) eventHandlers.set(name, new Set());
    eventHandlers.get(name).add(handler);
    return function () { eventHandlers.get(name).delete(handler); };
  }

  var boot = window.__ddBoot || {};

  window.dedupe = {
    boot: function () { return boot; },
    config: function () { return invoke('config:get'); },
    saveConfig: function (patch) { return invoke('config:save', patch); },
    pickFolder: function (options) { return invoke('folder:pick', options || {}); },
    scan: function (options) { return invoke('scan:start', options || {}); },
    cancelScan: function () { return invoke('scan:cancel', {}); },
    deletePaths: function (paths, kind) { return invoke('delete:paths', { paths: paths, kind: kind }); },
    deletePlan: function (paths, kind) { return invoke('delete:plan', { paths: paths, kind: kind }); },
    fileInfo: function (path) { return invoke('file:info', { path: path }); },
    logRead: function () { return invoke('log:read'); },
    logClear: function () { return invoke('log:clear'); },
    logSave: function () { return invoke('log:save'); },
    openFile: function (path) { return invoke('open:file', { path: path }); },
    openFolder: function (path) { return invoke('open:folder', { path: path }); },
    reveal: function (path) { return invoke('open:reveal', { path: path }); },
    minimize: function () { return invoke('win:minimize'); },
    close: function () { return invoke('win:close'); },
    toggleMaximize: function () { return invoke('win:toggle-maximize'); },
    isMaximized: function () { return invoke('win:is-maximized'); },
    quit: function () { return invoke('app:quit'); },
    on: on
  };
})();
