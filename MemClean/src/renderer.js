'use strict';

// 内存清理 · 页面逻辑（原生宿主的渲染层，行为对齐原 PyQt 版 gui.py）

(function () {
  const api = window.qingm;
  if (!api) return;

  const STATUS_TEXT = {
    pending: '待清理',
    running: '清理中…',
    done: '已完成',
    partial: '部分完成',
    excluded: '未启用',
    skipped: '已跳过',
    failed: '失败'
  };

  // 定时清理预设（分钟；null 表示自定义）
  const PRESETS = [
    [0, '关闭'],
    [30, '每 30 分钟'],
    [60, '每 1 小时'],
    [120, '每 2 小时'],
    [360, '每 6 小时'],
    [null, '自定义…']
  ];

  const DEFAULT_INTERVAL = 60;

  const dom = {
    shell: document.getElementById('shell'),
    content: document.getElementById('content'),
    titlebar: document.getElementById('titlebar'),
    winMin: document.getElementById('winMin'),
    winClose: document.getElementById('winClose'),
    availValue: document.getElementById('availValue'),
    totalLabel: document.getElementById('totalLabel'),
    loadLabel: document.getElementById('loadLabel'),
    memoryBar: document.getElementById('memoryBar'),
    depthHint: document.getElementById('depthHint'),
    depthButtons: Array.from(document.querySelectorAll('.depth-option')),
    cleanBtn: document.getElementById('cleanBtn'),
    progressLabel: document.getElementById('progressLabel'),
    stepBar: document.getElementById('stepBar'),
    resultCard: document.getElementById('resultCard'),
    resultTitle: document.getElementById('resultTitle'),
    resultSub: document.getElementById('resultSub'),
    resultBreak: document.getElementById('resultBreak'),
    stepList: document.getElementById('stepList'),
    scheduleStatus: document.getElementById('scheduleStatus'),
    intervalSelect: document.getElementById('intervalSelect'),
    customWrap: document.getElementById('customWrap'),
    customMinutes: document.getElementById('customMinutes'),
    adminCard: document.getElementById('adminCard'),
    adminBtn: document.getElementById('adminBtn'),
    footer: document.getElementById('footer')
  };

  const state = {
    config: {},
    steps: [],
    admin: false,
    lastResult: null,
    displayedAt: '',
    cleaning: false,
    lastMinutes: null,
    loading: false,
    rows: []
  };

  /* ------------------------------------------------------------- 文本工具 */

  function formatBytes(value) {
    let number = Math.abs(Number(value) || 0);
    const units = ['B', 'KB', 'MB', 'GB', 'TB'];
    let index = 0;
    while (number >= 1024 && index < units.length - 1) {
      number /= 1024;
      index += 1;
    }
    const text = index <= 1 ? String(Math.round(number)) : number < 10 ? number.toFixed(2) : number.toFixed(1);
    return `${text} ${units[index]}`;
  }

  function formatMinutes(minutes) {
    const value = Number(minutes) || 0;
    if (value <= 0) return '关闭';
    if (value % 60 === 0) return `${value / 60} 小时`;
    if (value > 60) return `${Math.floor(value / 60)} 小时 ${value % 60} 分`;
    return `${value} 分钟`;
  }

  function timeText(isoText) {
    const moment = new Date(String(isoText || ''));
    if (Number.isNaN(moment.getTime())) return '';
    const now = new Date();
    const pad = (n) => String(n).padStart(2, '0');
    const sameDay =
      moment.getFullYear() === now.getFullYear() &&
      moment.getMonth() === now.getMonth() &&
      moment.getDate() === now.getDate();
    const hm = `${pad(moment.getHours())}:${pad(moment.getMinutes())}`;
    return sameDay ? `今天 ${hm}` : `${pad(moment.getMonth() + 1)}-${pad(moment.getDate())} ${hm}`;
  }

  function depthText(depth) {
    return depth === 'deep' ? '深度' : '轻度';
  }

  // 分项度量：修剪前后可用内存增量 / 待机缓存变化 / 文件缓存变化（未测到的项不显示）
  function metricsText(data) {
    const metrics = data && data.metrics;
    if (!metrics) return '';
    const parts = [];
    const trimmed = Number(metrics.trimmed_bytes);
    if (Number.isFinite(trimmed) && trimmed > 0) {
      parts.push(`可用内存 +${formatBytes(trimmed)}`);
    }
    const standbyBefore = Number(metrics.standby_before);
    const standbyAfter = Number(metrics.standby_after);
    if (Number.isFinite(standbyBefore) && Number.isFinite(standbyAfter) && standbyBefore >= 0 && standbyAfter >= 0) {
      const freed = standbyBefore - standbyAfter;
      parts.push(freed > 16 * 1024 * 1024 ? `待机 -${formatBytes(freed)}` : '待机未变');
    }
    const cacheBefore = Number(metrics.cache_before);
    const cacheAfter = Number(metrics.cache_after);
    if (Number.isFinite(cacheBefore) && Number.isFinite(cacheAfter) && cacheBefore > 0 && cacheAfter > 0) {
      const freed = cacheBefore - cacheAfter;
      parts.push(freed > 0 && freed >= cacheBefore * 0.01 ? `缓存 -${formatBytes(freed)}` : '缓存未变');
    }
    return parts.join(' · ');
  }

  function renderMetrics(data) {
    const text = metricsText(data);
    dom.resultBreak.textContent = text;
    dom.resultBreak.hidden = !text;
  }

  /* ------------------------------------------------------------- 内存显示 */

  function renderMemory(memory) {
    if (!memory || memory.ok === false) return;
    dom.availValue.textContent = formatBytes(memory.available);
    dom.totalLabel.textContent = `总内存 ${formatBytes(memory.total)}`;
    dom.loadLabel.textContent = `占用 ${Math.round(memory.load)}%`;
    const load = Math.max(0, Math.min(100, Math.round(Number(memory.load) || 0)));
    dom.memoryBar.style.width = `${load}%`;
  }

  function refreshMemory() {
    return api
      .memoryStatus()
      .then(renderMemory)
      .catch(function () {});
  }

  /* ------------------------------------------------------------- 力度 / 按钮 */

  function renderDepth() {
    const deep = state.config.depth === 'deep';
    dom.depthButtons.forEach(function (button) {
      button.classList.toggle('is-active', button.dataset.depth === (deep ? 'deep' : 'light'));
    });

    if (deep) {
      dom.depthHint.textContent =
        '深度：包含进程工作集、系统工作集、文件缓存、已修改页面、待机列表共 5 项，清理后短时间内系统可能变慢，仅建议手动触发；定时与自动触发始终只用轻度。';
      dom.depthHint.classList.add('is-warning');
    } else {
      dom.depthHint.textContent =
        '轻度：修剪各进程工作集，管理员权限下顺带回收低优先级待机缓存；不执行深度项（系统工作集、文件缓存等），清理后不易卡顿。';
      dom.depthHint.classList.remove('is-warning');
    }

    if (!state.cleaning) {
      dom.cleanBtn.textContent = deep ? '立即深度清理' : '立即清理';
    }
  }

  function applyConfig(config) {
    state.config = config || {};
    renderDepth();
    renderSchedule();
  }

  function saveConfig(patch) {
    return api
      .saveConfig(patch)
      .then(function (config) {
        state.config = config || state.config;
        renderDepth();
        renderSchedule();
        return config;
      })
      .catch(function () {});
  }

  function setDepth(depth) {
    const value = depth === 'deep' ? 'deep' : 'light';
    if (value === state.config.depth) {
      renderDepth();
      return;
    }
    saveConfig({ depth: value });
  }

  /* --------------------------------------------------------------- 清理项 */

  function buildRows() {
    dom.stepList.replaceChildren();
    state.rows = [];
    state.steps.forEach(function (step) {
      const row = document.createElement('div');
      row.className = 'step-row';

      const text = document.createElement('div');
      text.className = 'step-text';
      const name = document.createElement('span');
      name.className = 'step-name';
      name.textContent = step.title;
      const hint = document.createElement('span');
      hint.className = 'step-hint';
      hint.textContent = step.hint;
      text.append(name, hint);

      const status = document.createElement('span');
      status.className = 'step-status';
      status.textContent = STATUS_TEXT.pending;

      row.append(text, status);
      dom.stepList.append(row);
      state.rows.push({ hint: hint, status: status });
    });
  }

  function setRowStatus(index, status) {
    const row = state.rows[index];
    if (!row) return;
    row.status.textContent = STATUS_TEXT[status] || status;
    row.status.className = `step-status is-${status}`;
  }

  function setRowHint(index, text) {
    const row = state.rows[index];
    if (!row) return;
    row.hint.textContent = text;
  }

  /* --------------------------------------------------------------- 定时清理 */

  function presetIndexFor(minutes) {
    for (let i = 0; i < PRESETS.length; i += 1) {
      if (PRESETS[i][0] === minutes) return i;
    }
    return PRESETS.length - 1;
  }

  function nextRunText(minutes) {
    const next = new Date(Date.now() + minutes * 60 * 1000);
    return `${String(next.getHours()).padStart(2, '0')}:${String(next.getMinutes()).padStart(2, '0')}`;
  }

  function fillIntervalSelect() {
    dom.intervalSelect.replaceChildren();
    PRESETS.forEach(function (preset, index) {
      const option = document.createElement('option');
      option.value = String(index);
      option.textContent = preset[1];
      dom.intervalSelect.append(option);
    });
  }

  function renderSchedule() {
    const config = state.config || {};
    const minutes = Number(config.intervalMinutes) || DEFAULT_INTERVAL;
    const enabled = Boolean(config.enabled) && minutes > 0;

    let index = 0;
    if (enabled || config.paused) index = presetIndexFor(minutes);
    const custom = PRESETS[index][0] === null;

    state.loading = true;
    dom.intervalSelect.value = String(index);
    dom.customMinutes.value = String(Math.min(Math.max(minutes, 5), 1440));
    dom.customWrap.hidden = !custom;
    state.loading = false;

    if (!enabled) {
      if (minutes <= 0 || !config.configured) {
        dom.scheduleStatus.textContent = '已关闭';
      } else if (config.paused) {
        dom.scheduleStatus.textContent = `已暂停 · 每 ${formatMinutes(minutes)}`;
      } else {
        dom.scheduleStatus.textContent = '已关闭';
      }
      return;
    }
    dom.scheduleStatus.textContent = `每 ${formatMinutes(minutes)} · 下次 ${nextRunText(minutes)}`;
  }

  /* --------------------------------------------------------------- 最近结果 */

  function showStoredResult(data) {
    if (!data) return;
    const delta = Number(data.delta) || 0;
    const depth = data.depth;
    const prefix = depth === 'deep' ? '上次深度清理' : depth === 'light' ? '上次轻度清理' : '上次清理';
    dom.resultTitle.textContent =
      delta > 0 ? `${prefix} · 可用内存 +${formatBytes(delta)}` : `${prefix} · 可用内存无明显变化`;

    const counts = data.counts || {};
    dom.resultSub.textContent = `${timeText(data.at)} · 清理前 ${formatBytes(data.before)} → ${formatBytes(
      data.after
    )} · 跳过 ${Number(counts.skipped) || 0} 项 · 失败 ${Number(counts.failed) || 0} 项`;
    renderMetrics(data);
    dom.resultCard.hidden = false;
  }

  /* --------------------------------------------------------------- 清理流程 */

  function setBusy(depth) {
    state.cleaning = true;
    dom.cleanBtn.disabled = true;
    dom.cleanBtn.textContent = '正在清理…';
    dom.resultCard.hidden = true;
    dom.stepBar.style.width = '0%';
    dom.progressLabel.textContent = `正在执行${depthText(depth)}清理…`;

    state.steps.forEach(function (step, index) {
      setRowStatus(index, 'pending');
      setRowHint(index, step.hint);
    });
  }

  function startClean(mode) {
    if (state.cleaning) return;
    api
      .clean({ mode: mode || 'manual' })
      .then(function (response) {
        if (!response || !response.started) {
          // 宿主侧已经在清理，交给 clean:started 事件推进界面；
          // 原因是清理锁被另一个进程（--clean 无头清理）占着时给出明确提示
          state.cleaning = false;
          if (response && response.reason === 'locked') {
            dom.progressLabel.textContent = '另一个内存清理进程正在执行，请稍后再试';
          }
        }
      })
      .catch(function (error) {
        state.cleaning = false;
        dom.cleanBtn.disabled = false;
        renderDepth();
        dom.progressLabel.textContent = `清理失败：${error && error.message ? error.message : error}`;
      });
  }

  api.onCleanStarted(function (payload) {
    setBusy(payload.depth);
  });

  api.onStepStart(function (index) {
    setRowStatus(index, 'running');
    const step = state.steps[index];
    if (step) dom.progressLabel.textContent = `正在${step.title}…`;
  });

  api.onStepDone(function (index, status, message) {
    setRowStatus(index, status);
    setRowHint(index, message);
    const total = Math.max(1, state.steps.length);
    dom.stepBar.style.width = `${Math.min(100, ((index + 1) / total) * 100)}%`;
  });

  api.onCleanDone(function (payload) {
    const result = payload.result;
    state.cleaning = false;
    if (!result) {
      dom.cleanBtn.disabled = false;
      renderDepth();
      return;
    }

    state.lastResult = result;
    state.displayedAt = String(result.at || '');

    const counts = result.counts || {};
    const depth = result.depth === 'deep' ? 'deep' : 'light';
    const delta = Number(result.delta) || 0;

    dom.stepBar.style.width = '100%';
    renderMemory({
      ok: true,
      available: Number(result.after) || 0,
      total: Number(result.total) || 0,
      load: Number(result.load) || 0
    });

    dom.resultTitle.textContent =
      delta > 0 ? `可用内存 +${formatBytes(delta)}` : '可用内存无明显变化';
    dom.resultSub.textContent = `${depthText(depth)}清理 · 清理前 ${formatBytes(
      result.before
    )} · 清理后 ${formatBytes(result.after)} · 用时 ${(Number(result.elapsed) || 0).toFixed(1)} 秒`;
    renderMetrics(result);
    dom.resultCard.hidden = false;

    const finished = (Number(counts.done) || 0) + (Number(counts.partial) || 0);
    let summary = `${depthText(depth)}清理完成 · 完成 ${finished} 项`;
    if (Number(counts.partial)) summary += `（部分完成 ${Number(counts.partial)} 项）`;
    if (Number(counts.excluded)) summary += ` · 深度项未启用 ${Number(counts.excluded)} 项`;
    summary += ` · 跳过 ${Number(counts.skipped) || 0} 项 · 失败 ${Number(counts.failed) || 0} 项`;
    dom.progressLabel.textContent = `${summary}（详见下方每项状态）`;

    dom.cleanBtn.disabled = false;
    // 按当前配置的力度恢复按钮文案：后台可能是定时的轻度清理，不能覆盖掉用户选的深度文案
    renderDepth();

    renderSchedule();
    refreshMemory();
  });

  api.onResultUpdate(function (data) {
    if (state.cleaning || !data) return;
    const at = String(data.at || '');
    if (!at || at === state.displayedAt) return;
    state.lastResult = data;
    state.displayedAt = at;
    showStoredResult(data);
  });

  api.onConfigChanged(function (config) {
    applyConfig(config);
  });

  /* ---------------------------------------------------------------- 事件绑定 */

  dom.winMin.addEventListener('click', function () {
    api.minimize();
  });

  dom.winClose.addEventListener('click', function () {
    api.close();
  });

  dom.depthButtons.forEach(function (button) {
    button.addEventListener('click', function () {
      setDepth(button.dataset.depth);
    });
  });

  dom.cleanBtn.addEventListener('click', function () {
    startClean('manual');
  });

  dom.intervalSelect.addEventListener('change', function () {
    if (state.loading) return;
    const index = Number(dom.intervalSelect.value) || 0;
    const preset = PRESETS[index][0];
    dom.customWrap.hidden = preset !== null;

    let minutes;
    let enabled;
    if (index === 0) {
      minutes = state.lastMinutes || Number(state.config.intervalMinutes) || DEFAULT_INTERVAL;
      enabled = false;
    } else if (preset === null) {
      minutes = Number(dom.customMinutes.value) || DEFAULT_INTERVAL;
      enabled = true;
    } else {
      minutes = preset;
      enabled = true;
    }

    if (minutes) state.lastMinutes = minutes;
    saveConfig({ enabled: enabled, paused: false, intervalMinutes: minutes });
  });

  dom.customMinutes.addEventListener('change', function () {
    if (state.loading) return;
    const index = Number(dom.intervalSelect.value);
    if (PRESETS[index][0] !== null) return;
    const minutes = Math.min(1440, Math.max(5, Number(dom.customMinutes.value) || DEFAULT_INTERVAL));
    dom.customMinutes.value = String(minutes);
    state.lastMinutes = minutes;
    saveConfig({ enabled: true, paused: false, intervalMinutes: minutes });
  });

  dom.adminBtn.addEventListener('click', function () {
    api
      .relaunchAsAdmin()
      .then(function (response) {
        if (response && response.ok) return;
        dom.footer.textContent =
          (response && response.message) || '没有获得管理员权限，系统级清理项仍会被跳过。';
      })
      .catch(function (error) {
        dom.footer.textContent = `提权失败：${error && error.message ? error.message : error}`;
      });
  });

  /* ------------------------------------------------------------------ 启动 */

  function applyBoot(boot) {
    state.steps = Array.isArray(boot.steps) ? boot.steps : [];
    state.admin = Boolean(boot.admin);
    state.config = boot.config || {};
    buildRows();
    fillIntervalSelect();
    renderMemory(boot.memory);
    renderDepth();
    renderSchedule();

    if (state.admin) {
      dom.adminCard.hidden = true;
    }
    dom.footer.textContent = state.admin
      ? '管理员权限 · 全部清理项可执行；不会结束任何进程'
      : '普通用户权限 · 系统级清理项将跳过；不会结束任何进程';

    if (boot.lastResult) {
      state.lastResult = boot.lastResult;
      state.displayedAt = String(boot.lastResult.at || '');
      showStoredResult(boot.lastResult);
    }
  }

  api
    .initial()
    .then(function (initial) {
      if (initial && initial.steps && initial.steps.length) {
        applyBoot(initial);
      } else {
        applyBoot(api.boot || {});
      }
    })
    .catch(function () {
      applyBoot(api.boot || {});
    });

  // 可用内存定时刷新（清理进行中不动，避免数字跳回去）
  setInterval(function () {
    if (!state.cleaning) refreshMemory();
  }, 2000);
})();
