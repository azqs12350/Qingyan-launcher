'use strict';

(function () {
  const api = window.api || {};
  const boot = api.bootConfig || {};
  const bootState = api.bootState || { running: false, count: 0 };

  const state = {
    mappings: [],
    selection: -1,
    running: bootState.running === true,
    count: Number(bootState.count || 0),
    page: 0,
    capture: null,
    statusTimer: 0,
    layers: []
  };

  const el = {
    min: document.getElementById('btnMin'),
    close: document.getElementById('btnClose'),
    navItems: Array.prototype.slice.call(document.querySelectorAll('.nav-item')),
    pages: [
      document.getElementById('page-clicker'),
      document.getElementById('page-keyboard')
    ],
    interval: document.getElementById('intervalInput'),
    button: document.getElementById('buttonSelect'),
    hold: document.getElementById('holdInput'),
    maxClicks: document.getElementById('maxClicksInput'),
    clickMode: document.getElementById('clickModeSelect'),
    clickX: document.getElementById('clickXInput'),
    clickY: document.getElementById('clickYInput'),
    fixedRow: document.getElementById('fixedRow'),
    pickPoint: document.getElementById('btnPickPoint'),
    jitter: document.getElementById('jitterInput'),
    swallow: document.getElementById('swallowToggle'),
    process: document.getElementById('processInput'),
    autostart: document.getElementById('autostartToggle'),
    statusDot: document.getElementById('stateDot'),
    statusValue: document.getElementById('statusValue'),
    countValue: document.getElementById('countValue'),
    start: document.getElementById('btnStart'),
    stop: document.getElementById('btnStop'),
    list: document.getElementById('mappingList'),
    empty: document.getElementById('mappingEmpty'),
    add: document.getElementById('btnAdd'),
    edit: document.getElementById('btnEdit'),
    deleteBtn: document.getElementById('btnDelete'),
    test: document.getElementById('btnTest'),
    statusMessage: document.getElementById('statusMessage')
  };

  function clamp(value, min, max) {
    const number = Number(value);
    if (!isFinite(number)) return min;
    return Math.min(max, Math.max(min, Math.round(number)));
  }

  function setStatus(text, timeout) {
    el.statusMessage.textContent = text;
    if (state.statusTimer) clearTimeout(state.statusTimer);
    if (timeout) {
      state.statusTimer = setTimeout(function () { el.statusMessage.textContent = '就绪'; }, timeout);
    }
  }

  /* ------------------------------------------------------------ 点击设置 */

  function applyClickConfig(config) {
    if (!config) return;
    el.interval.value = clamp(config.click_interval || 100, 10, 10000);
    el.button.value = config.click_button || 'left';
    el.hold.value = clamp(config.click_hold || 0, 0, 1000);
    el.maxClicks.value = clamp(config.max_clicks || 0, 0, 1000000);
    el.clickMode.value = config.click_mode === 'fixed' ? 'fixed' : 'cursor';
    el.clickX.value = clamp(config.click_x || 0, -9999, 9999);
    el.clickY.value = clamp(config.click_y || 0, -9999, 9999);
    el.jitter.value = clamp(config.click_jitter || 0, 0, 100);
    syncFixedRow();
  }

  function syncFixedRow() {
    el.fixedRow.hidden = el.clickMode.value !== 'fixed';
  }

  function applyOptions(config) {
    if (!config) return;
    el.swallow.checked = config.swallow_triggers === true;
    el.process.value = typeof config.only_processes === 'string' ? config.only_processes : '';
    el.autostart.checked = config.autostart === true;
  }

  function clickPayload() {
    const intervalMs = clamp(el.interval.value, 10, 10000);
    // 按下时长必须短于间隔，否则点击节奏会被拖慢
    const holdMs = Math.min(clamp(el.hold.value, 0, 1000), intervalMs - 1);
    const fixed = el.clickMode.value === 'fixed';
    return {
      intervalMs: intervalMs,
      button: el.button.value || 'left',
      holdMs: holdMs,
      maxClicks: clamp(el.maxClicks.value, 0, 1000000),
      clickMode: fixed ? 'fixed' : 'cursor',
      clickX: fixed ? clamp(el.clickX.value, -9999, 9999) : 0,
      clickY: fixed ? clamp(el.clickY.value, -9999, 9999) : 0,
      clickJitter: fixed ? clamp(el.jitter.value, 0, 100) : 0
    };
  }

  let optionsTimer = 0;
  function scheduleOptionsSave() {
    if (optionsTimer) clearTimeout(optionsTimer);
    optionsTimer = setTimeout(function () {
      optionsTimer = 0;
      if (!api.saveOptions) return;
      api.saveOptions({
        swallowTriggers: el.swallow.checked,
        onlyProcesses: el.process.value.trim(),
        autostart: el.autostart.checked
      }).then(function (result) {
        if (result && result.autostart_error) {
          el.autostart.checked = false;
          setStatus('开机自启写注册表失败，已恢复关闭', 3000);
        }
      }).catch(function () {
        setStatus('设置保存失败', 2500);
      });
    }, 300);
  }

  let saveTimer = 0;
  function scheduleSave() {
    if (state.running) return;
    if (saveTimer) clearTimeout(saveTimer);
    saveTimer = setTimeout(function () {
      saveTimer = 0;
      const payload = clickPayload();
      el.interval.value = payload.intervalMs;
      el.hold.value = payload.holdMs;
      el.maxClicks.value = payload.maxClicks;
      if (api.saveClickSettings) api.saveClickSettings(payload).catch(function () {});
    }, 250);
  }

  function setRunningUi(running) {
    state.running = running;
    el.interval.disabled = running;
    el.button.disabled = running;
    el.hold.disabled = running;
    el.maxClicks.disabled = running;
    el.clickMode.disabled = running;
    el.clickX.disabled = running;
    el.clickY.disabled = running;
    el.jitter.disabled = running;
    el.pickPoint.disabled = running;
    el.start.disabled = running;
    el.stop.disabled = !running;
    [el.interval, el.hold, el.maxClicks, el.clickX, el.clickY, el.jitter].forEach(function (input) {
      const field = input.closest('.field');
      if (field) field.classList.toggle('disabled', running);
    });
    el.button.classList.toggle('disabled', running);
    el.clickMode.classList.toggle('disabled', running);
  }

  const STATUS_TEXT = {
    running: '运行中',
    stopped: '已停止',
    completed: '已完成'
  };

  function renderStatus(stateName, count) {
    const name = STATUS_TEXT[stateName] ? stateName : 'stopped';
    el.statusValue.textContent = STATUS_TEXT[name];
    el.statusValue.className = 'status-value' + (name === 'running' ? ' running' : name === 'completed' ? ' completed' : '');
    el.statusDot.className = 'state-dot' + (name === 'running' ? ' running' : name === 'completed' ? ' completed' : '');
    el.countValue.textContent = '已点击 ' + count + ' 次';
    setRunningUi(name === 'running');
  }

  function startClicking() {
    const payload = clickPayload();
    el.interval.value = payload.intervalMs;
    el.hold.value = payload.holdMs;
    el.maxClicks.value = payload.maxClicks;
    if (!api.startClick) return;
    api.startClick(payload).then(function (result) {
      if (result && result.ok) {
        setStatus('连点已开始！按 F8 切换或 F9 紧急停止', 3000);
      } else {
        setStatus((result && result.message) || '连点已在运行中', 2000);
      }
    }).catch(function (err) {
      setStatus(err && err.message ? err.message : '启动失败', 2000);
    });
  }

  function stopClicking() {
    if (!api.stopClick) return;
    api.stopClick().then(function (result) {
      if (result && result.ok) setStatus('连点已停止', 2000);
    }).catch(function () {});
  }

  /* ------------------------------------------------------------ 映射列表 */

  function triggersText(mapping) {
    return (mapping.triggers || []).join(', ');
  }

  function sequenceText(sequence) {
    return (sequence || []).map(function (step) {
      return Array.isArray(step) ? step.join('+') : String(step);
    }).join(', ');
  }

  function mappingText(mapping) {
    const mark = mapping.enabled === false ? '✗' : '✓';
    const repeat = Number(mapping.repeat || 0);
    const repeatText = repeat === 0 ? '∞' : String(repeat);
    return ' [' + mark + '] ' + triggersText(mapping) + '  →  ' + sequenceText(mapping.sequence) + '  ×' + repeatText;
  }

  function renderMappings() {
    el.list.innerHTML = '';
    state.mappings.forEach(function (mapping, index) {
      const item = document.createElement('li');
      item.textContent = mappingText(mapping);
      item.dataset.index = String(index);
      if (index === state.selection) item.classList.add('selected');
      item.addEventListener('click', function () {
        state.selection = index;
        renderMappings();
        updateButtons();
      });
      item.addEventListener('dblclick', function () {
        state.selection = index;
        renderMappings();
        editMapping();
      });
      el.list.appendChild(item);
    });
    if (state.selection >= state.mappings.length) state.selection = -1;
    el.empty.classList.toggle('show', state.mappings.length === 0);
    updateButtons();
  }

  function updateButtons() {
    const hasSelection = state.selection >= 0 && state.selection < state.mappings.length;
    el.edit.disabled = !hasSelection;
    el.deleteBtn.disabled = !hasSelection;
    el.test.disabled = !hasSelection;
  }

  function persistMappings(message) {
    if (!api.saveMappings) return Promise.resolve();
    return api.saveMappings(state.mappings).then(function (result) {
      if (result && result.mappings) {
        const selected = state.selection;
        state.mappings = result.mappings;
        state.selection = Math.min(selected, state.mappings.length - 1);
        renderMappings();
      }
      if (message) setStatus(message, 2000);
    }).catch(function (err) {
      setStatus(err && err.message ? err.message : '保存失败', 2000);
    });
  }

  /* -------------------------------------------------------------- 弹窗层 */

  function showDialog(dialog) {
    const layer = document.createElement('div');
    layer.className = 'modal-layer';
    layer.appendChild(dialog);
    document.body.appendChild(layer);
    state.layers.push(layer);
    if (api.setModal) api.setModal(true).catch(function () {});
    return layer;
  }

  function hideDialog(layer) {
    const index = state.layers.indexOf(layer);
    if (index >= 0) state.layers.splice(index, 1);
    if (layer && layer.parentNode) layer.parentNode.removeChild(layer);
    if (api.setModal) api.setModal(state.layers.length > 0).catch(function () {});
  }

  function button(label, className) {
    const btn = document.createElement('button');
    btn.className = 'btn ' + (className || 'plain');
    btn.textContent = label;
    return btn;
  }

  function confirmDialog(title, text) {
    return new Promise(function (resolve) {
      const dialog = document.createElement('div');
      dialog.className = 'dialog small';

      const heading = document.createElement('div');
      heading.className = 'dialog-title';
      heading.textContent = title;

      const body = document.createElement('p');
      body.className = 'dialog-text';
      body.textContent = text;

      const actions = document.createElement('div');
      actions.className = 'dialog-actions';
      const cancel = button('取消', 'plain');
      const ok = button('确定', 'primary');
      actions.appendChild(cancel);
      actions.appendChild(ok);

      dialog.appendChild(heading);
      dialog.appendChild(body);
      dialog.appendChild(actions);
      const layer = showDialog(dialog);

      cancel.addEventListener('click', function () { hideDialog(layer); resolve(false); });
      ok.addEventListener('click', function () { hideDialog(layer); resolve(true); });
    });
  }

  /* ------------------------------------------------------ 触发键捕获对话框 */

  function captureKeyDialog(promptText) {
    return new Promise(function (resolve) {
      const dialog = document.createElement('div');
      dialog.className = 'dialog small';

      const prompt = document.createElement('div');
      prompt.className = 'capture-prompt';
      prompt.textContent = promptText || '请按下要设置的触发键…';

      const hint = document.createElement('p');
      hint.className = 'dialog-hint';
      hint.style.textAlign = 'center';
      hint.textContent = '按 Esc 取消 · 可切到别的窗口再按键';

      const actions = document.createElement('div');
      actions.className = 'dialog-actions';
      actions.style.justifyContent = 'center';
      const cancel = button('取消', 'plain');
      actions.appendChild(cancel);

      dialog.appendChild(prompt);
      dialog.appendChild(hint);
      dialog.appendChild(actions);
      const layer = showDialog(dialog);

      let finished = false;
      function finish(value) {
        if (finished) return;
        finished = true;
        state.capture = null;
        if (api.captureStop) api.captureStop().catch(function () {});
        hideDialog(layer);
        resolve(value);
      }

      state.capture = { finish: finish, setPrompt: function (text) { prompt.textContent = text; } };
      if (api.captureStart) api.captureStart().catch(function () {});
      cancel.addEventListener('click', function () { finish(null); });
    });
  }

  api.onCaptureKey && api.onCaptureKey(function (name) {
    if (state.capture && name) state.capture.finish(name);
  });

  api.onCaptureCancel && api.onCaptureCancel(function () {
    if (state.capture) state.capture.finish(null);
  });

  // 输入被系统拦截（如目标窗口权限更高）时的提示
  api.onInputWarning && api.onInputWarning(function (text) {
    setStatus('⚠ ' + (text || '输入未生效'), 6000);
  });

  /* ------------------------------------------------------- 键盘映射对话框 */

  function parseSequenceText(text) {
    const result = [];
    const chunks = String(text || '').replace(/，/g, ',').split(',');
    chunks.forEach(function (raw) {
      const chunk = raw.trim();
      if (!chunk) return;
      if (chunk === '+') {
        // 单独一个加号表示「+」键本身，不是组合键
        result.push('+');
        return;
      }
      const parts = [];
      let part = '';
      for (let i = 0; i < chunk.length; i += 1) {
        const c = chunk[i];
        if (c === '\\' && chunk[i + 1] === '+') {
          part += '+';
          i += 1;
        } else if (c === '+' && i > 0 && i + 1 < chunk.length) {
          parts.push(part);
          part = '';
        } else {
          part += c;
        }
      }
      parts.push(part);
      const names = parts.map(function (p) { return p.trim().toLowerCase(); }).filter(Boolean);
      if (names.length > 1) result.push(names);
      else if (names.length === 1) result.push(names[0]);
    });
    return result;
  }

  function mappingDialog(options) {
    const editing = options.mapping || null;
    const captured = editing ? (editing.triggers || []).slice() : [];
    const occupied = options.occupied || [];

    return new Promise(function (resolve) {
      const dialog = document.createElement('div');
      dialog.className = 'dialog';
      dialog.innerHTML =
        '<div class="dialog-title">键盘映射设置</div>' +
        '<div class="form-row"><label>触发键:</label><div class="form-field">' +
        '<input class="text-input" id="dlgTriggers" readonly placeholder="点击右侧“捕获按键”按钮，然后按键" />' +
        '<button class="btn plain" id="dlgCapture">捕获按键</button>' +
        '<button class="btn plain" id="dlgClear">清空</button></div></div>' +
        '<p class="dialog-hint">支持多个触发键，用逗号分隔，任何一个按下都会触发</p>' +
        '<div class="form-row"><label>按键序列:</label><input class="text-input" id="dlgSequence" placeholder="示例: a, b, c, ctrl+c, enter" /></div>' +
        '<div class="form-row"><label>按键间隔:</label><div class="form-field">' +
        '<input class="text-input" id="dlgInterval" type="number" min="10" max="5000" step="10" />' +
        '<span class="suffix">ms</span></div></div>' +
        '<div class="form-row"><label>循环次数:</label><div class="form-field">' +
        '<input class="text-input" id="dlgRepeat" type="number" min="0" max="10000" step="1" /></div></div>' +
        '<div class="checkbox-row"><input type="checkbox" id="dlgEnabled" checked /><label for="dlgEnabled">启用此映射</label></div>' +
        '<div class="dialog-error" id="dlgError"></div>' +
        '<div class="dialog-actions"><button class="btn plain" id="dlgCancel">取消</button>' +
        '<button class="btn primary" id="dlgSave">保存</button></div>';

      const triggersInput = dialog.querySelector('#dlgTriggers');
      const sequenceInput = dialog.querySelector('#dlgSequence');
      const intervalInput = dialog.querySelector('#dlgInterval');
      const repeatInput = dialog.querySelector('#dlgRepeat');
      const enabledInput = dialog.querySelector('#dlgEnabled');
      const errorText = dialog.querySelector('#dlgError');

      function syncTriggers() {
        triggersInput.value = captured.join(', ');
      }
      syncTriggers();

      intervalInput.value = editing ? clamp(editing.interval_ms || 50, 10, 5000) : 50;
      repeatInput.value = editing ? clamp(editing.repeat || 0, 0, 10000) : 0;
      sequenceInput.value = editing ? sequenceText(editing.sequence) : '';
      enabledInput.checked = editing ? editing.enabled !== false : true;

      const layer = showDialog(dialog);

      dialog.querySelector('#dlgCapture').addEventListener('click', function () {
        captureKeyDialog().then(function (name) {
          if (!name) return;
          if (occupied.indexOf(name) >= 0 || captured.indexOf(name) >= 0) {
            errorText.textContent = '“' + name + '” 已被占用，请按另一个键';
            return;
          }
          captured.push(name);
          syncTriggers();
          errorText.textContent = '';
        });
      });

      dialog.querySelector('#dlgClear').addEventListener('click', function () {
        captured.length = 0;
        syncTriggers();
      });

      function cancel() { hideDialog(layer); resolve(null); }
      dialog.querySelector('#dlgCancel').addEventListener('click', cancel);

      dialog.querySelector('#dlgSave').addEventListener('click', function () {
        errorText.textContent = '';
        if (!captured.length) {
          errorText.textContent = '请先捕获至少一个触发键';
          return;
        }
        const sequence = parseSequenceText(sequenceInput.value);
        if (!sequence.length) {
          errorText.textContent = '请填写要执行的按键序列';
          return;
        }
        const mapping = {
          triggers: captured.slice(),
          sequence: sequence,
          interval_ms: clamp(intervalInput.value, 10, 5000),
          repeat: clamp(repeatInput.value, 0, 10000),
          enabled: enabledInput.checked
        };
        hideDialog(layer);
        resolve(mapping);
      });
    });
  }

  /* ---------------------------------------------------------- 增删改查动作 */

  function usedTriggerKeys(excludeIndex) {
    const keys = ['f8', 'f9'];
    state.mappings.forEach(function (mapping, index) {
      if (index === excludeIndex) return;
      (mapping.triggers || []).forEach(function (key) { keys.push(key); });
    });
    return keys;
  }

  function addMapping() {
    mappingDialog({ occupied: usedTriggerKeys(-1) }).then(function (mapping) {
      if (!mapping) return;
      state.mappings.push(mapping);
      state.selection = state.mappings.length - 1;
      persistMappings('已添加触发键: ' + triggersText(mapping));
    });
  }

  function editMapping() {
    const index = state.selection;
    if (index < 0 || index >= state.mappings.length) {
      setStatus('请先选择一条映射', 2000);
      return;
    }
    mappingDialog({
      mapping: state.mappings[index],
      occupied: usedTriggerKeys(index)
    }).then(function (mapping) {
      if (!mapping) return;
      state.mappings[index] = mapping;
      persistMappings('已更新触发键: ' + triggersText(mapping));
    });
  }

  function deleteMapping() {
    const index = state.selection;
    if (index < 0 || index >= state.mappings.length) return;
    const mapping = state.mappings[index];
    confirmDialog('确认', '确定删除触发键 "' + triggersText(mapping) + '" 的映射？').then(function (ok) {
      if (!ok) return;
      state.mappings.splice(index, 1);
      state.selection = Math.min(index, state.mappings.length - 1);
      persistMappings('已删除 1 条映射');
    });
  }

  function testMapping() {
    const index = state.selection;
    if (index < 0 || index >= state.mappings.length) {
      setStatus('请先选择一条映射', 2000);
      return;
    }
    if (!api.testMapping) return;
    api.testMapping(state.mappings[index]).then(function (result) {
      if (result && result.ok) setStatus('正在测试按键序列…', 2000);
      else setStatus((result && result.message) || '按键序列为空，无法测试', 2000);
    }).catch(function () {});
  }

  /* -------------------------------------------------------------- 页面切换 */

  function switchPage(index) {
    state.page = index;
    el.pages.forEach(function (page, i) { page.classList.toggle('active', i === index); });
    el.navItems.forEach(function (item, i) { item.classList.toggle('active', i === index); });
  }

  el.navItems.forEach(function (item) {
    item.addEventListener('click', function () {
      switchPage(Number(item.dataset.page) || 0);
    });
  });

  /* ---------------------------------------------------------------- 绑定 */

  el.min.addEventListener('click', function () { api.minimize && api.minimize(); });
  el.close.addEventListener('click', function () { api.close && api.close(); });

  el.interval.addEventListener('input', scheduleSave);
  el.interval.addEventListener('change', scheduleSave);
  el.button.addEventListener('change', scheduleSave);
  el.hold.addEventListener('input', scheduleSave);
  el.hold.addEventListener('change', scheduleSave);
  el.maxClicks.addEventListener('input', scheduleSave);
  el.maxClicks.addEventListener('change', scheduleSave);
  el.clickMode.addEventListener('change', function () {
    syncFixedRow();
    scheduleSave();
  });
  [el.clickX, el.clickY, el.jitter].forEach(function (input) {
    input.addEventListener('input', scheduleSave);
    input.addEventListener('change', scheduleSave);
  });
  el.pickPoint.addEventListener('click', function () {
    if (!api.cursorPos) return;
    api.cursorPos().then(function (point) {
      if (!point) return;
      el.clickMode.value = 'fixed';
      el.clickX.value = clamp(point.x, -9999, 9999);
      el.clickY.value = clamp(point.y, -9999, 9999);
      syncFixedRow();
      scheduleSave();
      setStatus('已记录坐标 ' + point.x + ', ' + point.y, 2500);
    }).catch(function () {});
  });

  el.swallow.addEventListener('change', scheduleOptionsSave);
  el.process.addEventListener('change', scheduleOptionsSave);
  el.process.addEventListener('blur', scheduleOptionsSave);
  el.autostart.addEventListener('change', scheduleOptionsSave);

  el.start.addEventListener('click', startClicking);
  el.stop.addEventListener('click', stopClicking);

  el.add.addEventListener('click', addMapping);
  el.edit.addEventListener('click', editMapping);
  el.deleteBtn.addEventListener('click', deleteMapping);
  el.test.addEventListener('click', testMapping);

  api.onStatus && api.onStatus(function (payload) {
    const count = Number(payload.count || 0);
    renderStatus(payload.state || 'stopped', count);
    setStatus((STATUS_TEXT[payload.state] || '已停止') + ' · 已点击 ' + count + ' 次');
  });

  api.onPlayerDone && api.onPlayerDone(function () {
    setStatus('按键序列执行完毕', 2000);
  });

  document.addEventListener('keydown', function (event) {
    if (event.key !== 'Escape' || state.capture) return;
    const top = state.layers[state.layers.length - 1];
    if (!top) return;
    const cancel = top.querySelector('.dialog-actions button');
    if (cancel) cancel.click();
  });

  /* ---------------------------------------------------------------- 启动 */

  applyClickConfig(boot);
  applyOptions(boot);
  state.mappings = Array.isArray(boot.key_mappings) ? boot.key_mappings : [];
  renderMappings();
  renderStatus(state.running ? 'running' : 'stopped', state.count);

  if (api.init) {
    api.init().then(function (result) {
      if (!result) return;
      if (result.config) {
        applyClickConfig(result.config);
        applyOptions(result.config);
        state.mappings = Array.isArray(result.config.key_mappings) ? result.config.key_mappings : [];
        renderMappings();
      }
      if (result.state) renderStatus(result.state.running ? 'running' : 'stopped', Number(result.state.count || 0));
    }).catch(function () {});
  }
})();
