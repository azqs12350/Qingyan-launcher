// 重复检测界面逻辑：扫描参数、结果分组、批量选择、删除与统计/日志。
(function () {
  'use strict';

  var api = window.dedupe;
  var S = {
    config: {},
    dirs: [],
    multi: false,
    mode: null,
    groups: [],
    folders: [],
    selected: new Set(),
    scanning: false,
    deleting: false,
    shown: 0,
    threshold: 5,
    videoThreshold: 3,
    recycle: true,
    recursive: true,
    minSize: 0,
    batch: 50,
    pane: 'list',
    startedAt: 0
  };

  var el = {};

  /* ------------------------------------------------------------ 基础工具 */

  function esc(text) {
    return String(text === undefined || text === null ? '' : text)
      .replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;')
      .replace(/"/g, '&quot;').replace(/'/g, '&#39;');
  }

  function fmtSize(bytes) {
    var value = Number(bytes) || 0;
    var units = ['B', 'KB', 'MB', 'GB', 'TB'];
    var unit = 0;
    while (value >= 1024 && unit < units.length - 1) { value /= 1024; unit += 1; }
    return value.toFixed(2) + ' ' + units[unit];
  }

  function base64Url(text) {
    var bytes = new TextEncoder().encode(String(text));
    var binary = '';
    for (var i = 0; i < bytes.length; i += 1) binary += String.fromCharCode(bytes[i]);
    return btoa(binary).replace(/\+/g, '-').replace(/\//g, '_').replace(/=+$/, '');
  }

  function fileUrl(path) {
    return 'https://file.dedupe.local/f/' + base64Url(path);
  }

  function dirOf(path) {
    var clean = String(path || '');
    var slash = clean.lastIndexOf('\\');
    return slash > 0 ? clean.slice(0, slash) : clean;
  }

  function fmtDuration(seconds) {
    var total = Math.round(Number(seconds) || 0);
    var minute = Math.floor(total / 60);
    var second = total % 60;
    return (minute < 10 ? '0' : '') + minute + ':' + (second < 10 ? '0' : '') + second;
  }

  function formatMeta(item, mode) {
    var parts = [];
    if (item.size !== undefined) parts.push(fmtSize(item.size));
    if (item.ext) parts.push(String(item.ext).replace('.', '').toUpperCase());
    if (item.width && item.height) parts.push(item.width + '×' + item.height);
    if (item.duration) parts.push(fmtDuration(item.duration));
    if (item.created) parts.push('创建 ' + item.created);
    return parts.join(' · ');
  }

  function toast(text, isError) {
    el.toast.textContent = text;
    el.toast.classList.toggle('error', !!isError);
    el.toast.classList.add('show');
    clearTimeout(toast._timer);
    toast._timer = setTimeout(function () { el.toast.classList.remove('show'); }, 1800);
  }

  function showModal(html) {
    el.modal.innerHTML = html;
    el.modalMask.classList.remove('hidden');
  }

  function hideModal() {
    el.modalMask.classList.add('hidden');
    el.modal.innerHTML = '';
  }

  function confirmDialog(options) {
    return new Promise(function (resolve) {
      var danger = options.danger ? ' danger' : '';
      showModal(
        '<h3>' + esc(options.title || '确认') + '</h3>' +
        '<div class="body">' + esc(options.body || '') + '</div>' +
        '<div class="actions">' +
        '<button class="btn" data-role="cancel">' + esc(options.cancelText || '取消') + '</button>' +
        '<button class="btn' + danger + '" data-role="ok">' + esc(options.confirmText || '确定') + '</button>' +
        '</div>'
      );
      var done = function (value) { hideModal(); resolve(value); };
      el.modal.querySelector('[data-role="cancel"]').onclick = function () { done(false); };
      el.modal.querySelector('[data-role="ok"]').onclick = function () { done(true); };
    });
  }

  /* ---------------------------------------------------------- 配置与目录 */

  // 阈值 0 是合法取值，不能用 || 兜底
  function normalizeThreshold(value, max, fallback) {
    var number = Number(value);
    var fallbackValue = fallback === undefined ? 5 : fallback;
    if (value === null || value === undefined || value === '' || isNaN(number)) return fallbackValue;
    return Math.min(max || 10, Math.max(0, Math.round(number)));
  }

  function thresholdText(value, isVideo) {
    if (value === 0) return isVideo ? '0 = 每帧几乎一致' : '0 = 只找几乎完全相同';
    if (value <= 2) return value + ' = 严格比对';
    if (value <= 6) return value + ' = 标准比对';
    if (value <= 9) return value + ' = 宽松比对';
    if (value <= 12) return value + ' = 非常宽松';
    return value + ' = 极易误判';
  }

  function updateThresholdHint() {
    el.thresholdHint.textContent = '图片 ' + thresholdText(S.threshold, false) +
      ' · 视频 ' + thresholdText(S.videoThreshold, true);
  }

  function collectDirs() {
    if (S.multi) return S.dirs.slice();
    var raw = el.dirInput.value.trim().replace(/^"|"$/g, '');
    return raw ? [raw] : [];
  }

  function refreshDirPresentation() {
    if (S.multi) {
      el.dirInput.value = S.dirs.length ? ('已选择 ' + S.dirs.length + ' 个文件夹') : '';
      el.dirInput.placeholder = '点击「浏览」选择多个文件夹';
      el.dirInput.readOnly = true;
    } else {
      el.dirInput.readOnly = false;
      el.dirInput.value = S.dirs[0] || el.dirInput.value;
      el.dirInput.placeholder = '点击「浏览」选择要扫描的文件夹';
    }
  }

  function persistConfig() {
    api.saveConfig({
      lastDirectory: collectDirs()[0] || '',
      imageThreshold: S.threshold,
      videoThreshold: S.videoThreshold,
      useRecycleBin: S.recycle,
      recursive: S.recursive,
      minFileSize: S.minSize
    }).catch(function () {});
  }

  async function browse() {
    var picked = await api.pickFolder({ multi: S.multi, initial: collectDirs()[0] || '' });
    if (!picked || !picked.ok) return;
    var paths = picked.paths || [];
    if (S.multi) {
      S.dirs = paths;
      refreshDirPresentation();
      persistConfig();
      toast('已选择 ' + paths.length + ' 个文件夹');
    } else if (paths.length) {
      S.dirs = [paths[0]];
      el.dirInput.value = paths[0];
      persistConfig();
    }
  }

  function openMultiDialog() {
    var body = S.dirs.length
      ? S.dirs.map(function (path, index) {
          return '<div class="item"><span>' + esc(path) + '</span>' +
                 '<button class="icon-btn danger" data-remove="' + index + '">✕</button></div>';
        }).join('')
      : '<div class="empty-line">还没有添加文件夹</div>';

    showModal(
      '<h3>多文件夹扫描</h3>' +
      '<div class="modal-list">' + body + '</div>' +
      '<div class="actions">' +
      '<button class="btn" data-role="add">添加文件夹</button>' +
      '<button class="btn ghost" data-role="clear">清空列表</button>' +
      '<button class="btn primary" data-role="ok">完成</button>' +
      '</div>'
    );

    el.modal.querySelector('[data-role="ok"]').onclick = function () {
      hideModal();
      refreshDirPresentation();
      persistConfig();
    };
    el.modal.querySelector('[data-role="clear"]').onclick = function () {
      S.dirs = [];
      hideModal();
      refreshDirPresentation();
      persistConfig();
    };
    el.modal.querySelector('[data-role="add"]').onclick = async function () {
      var picked = await api.pickFolder({ multi: true, initial: S.dirs[0] || '' });
      if (!picked || !picked.ok) return;
      (picked.paths || []).forEach(function (path) {
        if (S.dirs.indexOf(path) < 0) S.dirs.push(path);
      });
      openMultiDialog();
    };
    Array.prototype.forEach.call(el.modal.querySelectorAll('[data-remove]'), function (button) {
      button.onclick = function () {
        S.dirs.splice(Number(button.getAttribute('data-remove')), 1);
        openMultiDialog();
      };
    });
  }

  /* -------------------------------------------------------------- 结果区 */

  function resetResults() {
    S.groups = [];
    S.folders = [];
    S.selected.clear();
    S.shown = 0;
    el.groupList.innerHTML = '';
    el.moreWrap.innerHTML = '';
    el.listEmpty.classList.add('hidden');
    updateSelectionInfo();
  }

  function groupTotal(group) {
    var total = 1;
    if (group.dups) total += group.dups.length;
    return total;
  }

  function groupReclaim(group) {
    if (typeof group.reclaim === 'number') return group.reclaim;
    return (group.dups || []).reduce(function (sum, item) {
      return sum + (item.hardlink ? 0 : (Number(item.size) || 0));
    }, 0);
  }

  function fileRow(item, isKeep, mode) {
    var checked = S.selected.has(item.path) ? ' checked' : '';
    var glyph = mode === 'video' ? '🎬' : '📄';
    var thumb = mode === 'image'
      ? '<img loading="lazy" src="' + esc(fileUrl(item.path)) + '" alt="">'
      : '<span class="glyph">' + glyph + '</span>';
    var keep = isKeep ? '<span class="keep-badge">默认保留</span>' : '';
    // 硬链接：同一份文件多一个名字，删掉不释放空间，删之前得让用户知道
    var link = item.hardlink
      ? '<span class="link-badge" title="与保留文件是同一份物理数据（硬链接），删除不会释放空间">硬链接</span>'
      : '';
    return (
      '<div class="file">' +
        '<input type="checkbox" data-select="' + esc(item.path) + '"' + checked + '>' +
        '<div class="thumb" data-action="open" data-path="' + esc(item.path) + '">' + thumb + '</div>' +
        '<div class="file-main">' +
          '<div class="file-name" data-action="open" data-path="' + esc(item.path) + '">' + esc(item.name) + '</div>' +
          '<div class="file-meta">' + esc(formatMeta(item, mode)) + '</div>' +
          '<div class="file-path">' + esc(dirOf(item.path)) + '</div>' +
        '</div>' +
        '<div class="file-side">' + keep + link +
          '<button class="icon-btn" data-action="reveal" data-path="' + esc(item.path) + '" title="在资源管理器中显示">📂</button>' +
          '<button class="icon-btn danger" data-action="delete" data-path="' + esc(item.path) + '" title="删除">🗑</button>' +
        '</div>' +
      '</div>'
    );
  }

  function folderRow(item) {
    var checked = S.selected.has(item.path) ? ' checked' : '';
    return (
      '<div class="folder-row">' +
        '<input type="checkbox" data-select-folder="' + esc(item.path) + '"' + checked + '>' +
        '<span class="glyph">📁</span>' +
        '<div class="file-main">' +
          '<div class="file-name">' + esc(item.name) + '</div>' +
          '<div class="file-path">' + esc(item.path) + '</div>' +
        '</div>' +
        '<div class="file-side">' +
          '<button class="icon-btn" data-action="reveal" data-path="' + esc(item.path) + '" title="在资源管理器中显示">📂</button>' +
          '<button class="icon-btn danger" data-action="delete" data-path="' + esc(item.path) + '" title="删除空文件夹">🗑</button>' +
        '</div>' +
      '</div>'
    );
  }

  function groupCard(group, index) {
    var total = groupTotal(group);
    var reclaim = groupReclaim(group);
    var dups = group.dups || [];
    // 单个大组（同一张图几百份副本）整组展开会把 DOM 撑爆，先折叠只显示前几条
    var collapsed = !group._expanded && dups.length > 5;
    var rows = [fileRow(group.keep, true, S.mode)];
    var visible = collapsed ? dups.slice(0, 4) : dups;
    visible.forEach(function (item) { rows.push(fileRow(item, false, S.mode)); });
    var fold = collapsed
      ? '<div class="group-actions fold-actions"><button class="mini" data-action="expand-group" data-group="' +
        index + '">展开其余 ' + (dups.length - 4) + ' 个</button></div>'
      : '';
    return (
      '<div class="group" data-group="' + index + '">' +
        '<div class="group-head">' +
          '<div class="group-title">重复组 ' + (index + 1) +
            '<span class="count">' + total + ' 个文件</span>' +
            (reclaim > 0 ? '<span class="reclaim">可释放 ' + esc(fmtSize(reclaim)) + '</span>' : '') +
          '</div>' +
          '<div class="group-actions">' +
            '<button class="mini" data-action="select-group" data-group="' + index + '">全选本组</button>' +
            '<button class="mini" data-action="clear-group" data-group="' + index + '">取消本组</button>' +
          '</div>' +
        '</div>' +
        rows.join('') +
        fold +
      '</div>'
    );
  }

  function renderList() {
    if (S.mode === 'empty_folder') {
      el.groupList.innerHTML = S.folders.length
        ? S.folders.map(folderRow).join('')
        : '<div class="empty">没有发现空文件夹</div>';
      el.moreWrap.innerHTML = '';
      return;
    }

    var groups = S.groups;
    if (!groups.length) {
      el.groupList.innerHTML = S.mode
        ? '<div class="empty">没有发现重复文件</div>'
        : '';
      el.moreWrap.innerHTML = '';
      return;
    }

    var limit = Math.min(groups.length, S.shown);
    var html = '';
    for (var i = 0; i < limit; i += 1) html += groupCard(groups[i], i);
    el.groupList.innerHTML = html;

    if (limit < groups.length) {
      el.moreWrap.innerHTML = '<button class="btn" id="loadMoreBtn">加载更多（剩余 ' +
        (groups.length - limit) + ' 组）</button>';
      document.getElementById('loadMoreBtn').onclick = function () {
        S.shown = Math.min(S.groups.length, S.shown + S.batch);
        renderList();
      };
    } else {
      el.moreWrap.innerHTML = '';
    }
  }

  function updateSelectionInfo() {
    var count = S.selected.size;
    if (S.mode === 'empty_folder') {
      el.selectedInfo.textContent = count
        ? '已选择: ' + count + ' 个空文件夹'
        : '已选择: 0 个文件夹';
      return;
    }
    var size = 0;
    var links = 0;
    for (var i = 0; i < S.groups.length; i += 1) {
      var group = S.groups[i];
      if (S.selected.has(group.keep.path)) {
        if (group.keep.hardlink) links += 1; else size += Number(group.keep.size) || 0;
      }
      (group.dups || []).forEach(function (item) {
        if (!S.selected.has(item.path)) return;
        if (item.hardlink) links += 1; else size += Number(item.size) || 0;
      });
    }
    el.selectedInfo.textContent = count
      ? '已选择: ' + count + ' 个 · ' + fmtSize(size) + (links ? '（' + links + ' 个硬链接不释放空间）' : '')
      : '已选择: 0 个文件';
  }

  function addGroupToSelection(index) {
    var group = S.groups[index];
    if (!group) return;
    // 只勾副本：代表文件是「默认保留」那一份，一起勾上很容易把原图也删掉；
    // 硬链接删除不释放空间，也不默认勾选
    (group.dups || []).forEach(function (item) { if (!item.hardlink) S.selected.add(item.path); });
  }

  function removeGroupFromSelection(index) {
    var group = S.groups[index];
    if (!group) return;
    S.selected.delete(group.keep.path);
    (group.dups || []).forEach(function (item) { S.selected.delete(item.path); });
  }

  /* -------------------------------------------------------------- 删除 */

  function pruneGroups(deletedSet) {
    var groups = [];
    S.groups.forEach(function (group) {
      var keepDeleted = deletedSet.has(group.keep.path);
      var dups = (group.dups || []).filter(function (item) { return !deletedSet.has(item.path); });
      var keep = group.keep;
      if (keepDeleted) {
        // 代表文件被删：把第一个剩余副本提升为代表，只剩一个文件时整组消失
        if (!dups.length) return;
        keep = dups.shift();
        // 提升出来的这份是新的“默认保留”，必须退出选中集合，否则下一轮会被误删
        S.selected.delete(keep.path);
      }
      if (!dups.length) return;
      groups.push({ keep: keep, dups: dups, reclaim: dups.reduce(function (sum, item) {
        // 硬链接只是同一份文件多一个名字，删掉不释放空间，不计入可释放体积
        return sum + (item.hardlink ? 0 : (Number(item.size) || 0));
      }, 0) });
    });
    S.groups = groups;
    if (S.shown > 0 && S.shown < S.batch) S.shown = Math.max(S.batch, S.shown);
    if (S.shown === 0) S.shown = Math.min(S.groups.length, S.batch);
  }

  async function deletePaths(paths, kind) {
    if (S.deleting) { toast('正在删除，请稍候', true); return; }
    if (!paths.length) {
      toast('请先选择要删除的项目', true);
      return;
    }
    var size = 0;
    for (var i = 0; i < S.groups.length; i += 1) {
      var group = S.groups[i];
      if (paths.indexOf(group.keep.path) >= 0) size += Number(group.keep.size) || 0;
      (group.dups || []).forEach(function (item) {
        if (paths.indexOf(item.path) >= 0) size += Number(item.size) || 0;
      });
    }
    var lines = [];
    if (kind === 'folder') {
      lines.push(S.recycle
        ? ('即将把 ' + paths.length + ' 个空文件夹移到回收站，之后可从回收站还原。')
        : ('即将永久删除 ' + paths.length + ' 个空文件夹。\n删除后不可恢复，确认继续？'));
    } else {
      lines.push(S.recycle
        ? ('即将把 ' + paths.length + ' 个文件' + (size ? '（共 ' + fmtSize(size) + '）' : '') +
           '移到回收站，之后可从回收站还原。')
        : ('即将永久删除 ' + paths.length + ' 个文件' + (size ? '，共 ' + fmtSize(size) : '') +
           '。\n此操作不可恢复，确认继续？'));
    }

    // 删除前预检：回收站模式下也有条目根本进不了回收站（路径过长、非固定磁盘、超过配额），
    // 会被系统直接永久删除——必须在确认框里明确告知，而不是删完才说
    if (S.recycle) {
      var plan = null;
      try { plan = await api.deletePlan(paths, kind); } catch (error) { plan = null; }
      if (plan && plan.ok) {
        var permanent = plan.permanent || [];
        var risky = plan.risky || [];
        if (permanent.length) {
          lines.push('');
          lines.push('⚠ 其中 ' + permanent.length + ' 个无法进回收站，将被永久删除（不可还原）：');
          permanent.slice(0, 5).forEach(function (item) { lines.push('  · ' + item.name); });
          if (permanent.length > 5) lines.push('  · …其余 ' + (permanent.length - 5) + ' 个');
        }
        if (risky.length) {
          lines.push('');
          lines.push('⚠ 其中 ' + risky.length + ' 个可能无法进回收站，会被直接永久删除：');
          risky.slice(0, 3).forEach(function (item) {
            lines.push('  · ' + item.name + '：' + item.text);
          });
          if (risky.length > 3) lines.push('  · …其余 ' + (risky.length - 3) + ' 个');
        }
      }
    }

    var ok = await confirmDialog({
      title: kind === 'folder' ? '确认删除空文件夹' : '确认删除文件',
      body: lines.join('\n'),
      confirmText: '删除',
      danger: true
    });
    if (!ok) return;

    S.deleting = true;
    try {
      var result = await api.deletePaths(paths, kind);
      var deleted = new Set(result.deleted || []);
      deleted.forEach(function (path) { S.selected.delete(path); });

      if (kind === 'folder') {
        S.folders = S.folders.filter(function (item) { return !deleted.has(item.path); });
        renderList();
        setStatus('已删除 ' + (result.deletedCount || 0) + ' 个空文件夹');
      } else {
        pruneGroups(deleted);
        if (S.groups.length) {
          S.shown = Math.min(Math.max(S.shown, S.batch), S.groups.length);
        }
        renderList();
        setStatus('本次删除 ' + (result.deletedCount || 0) + ' 个文件，剩余 ' +
          S.groups.length + ' 组重复');
      }

      updateSelectionInfo();
      renderStats();
      if (S.pane === 'log') refreshLog();
      var failed = result.failed || [];
      var reason = failed.length && failed[0] && failed[0].message ? ('：' + failed[0].message) : '';
      var fallback = Number(result.permanentFallback) || 0;
      var tip = '已删除 ' + (result.deletedCount || 0) + ' 个' + (kind === 'folder' ? '文件夹' : '文件');
      if (fallback) tip += '，其中 ' + fallback + ' 个路径过长已永久删除（不可还原）';
      if (failed.length) tip += '，' + failed.length + ' 个失败' + reason;
      toast(tip, failed.length > 0 || fallback > 0);
    } catch (error) {
      toast('删除失败: ' + error.message, true);
    } finally {
      S.deleting = false;
    }
  }

  /* -------------------------------------------------------------- 统计 */

  function renderStats() {
    if (!S.mode) {
      el.statsText.textContent = '暂无统计数据';
      return;
    }
    var lines = [];
    var dirs = collectDirs();
    lines.push('扫描类型: ' + ({ image: '重复图片', video: '重复视频', file: '重复文件', empty_folder: '空文件夹' }[S.mode] || S.mode));
    lines.push('扫描目录: ' + (dirs.length ? dirs.join('; ') : '-'));
    lines.push('扫描时间: ' + new Date().toLocaleString('zh-CN', { hour12: false }));

    if (S.mode === 'empty_folder') {
      lines.push('空文件夹数量: ' + S.folders.length);
      lines.push('');
      lines.push(S.folders.length ? '空文件夹列表:' : '未发现空文件夹');
      S.folders.forEach(function (item, index) { lines.push('  ' + (index + 1) + '. ' + item.path); });
    } else {
      var duplicateCount = 0;
      var reclaim = 0;
      S.groups.forEach(function (group) {
        duplicateCount += (group.dups || []).length;
        reclaim += groupReclaim(group);
      });
      lines.push('重复组数: ' + S.groups.length);
      lines.push('重复文件数: ' + duplicateCount);
      lines.push('可释放空间: ' + fmtSize(reclaim));
      lines.push('');
      lines.push('说明: 「重复文件数」只统计副本，默认保留的那份不计入删除范围。');
    }
    el.statsText.textContent = lines.join('\n');
  }

  /* -------------------------------------------------------------- 日志 */

  async function refreshLog() {
    try {
      var result = await api.logRead();
      el.logText.textContent = result.text || '暂无分析日志';
      el.logText.scrollTop = el.logText.scrollHeight;
    } catch (error) {
      el.logText.textContent = '日志读取失败: ' + error.message;
    }
  }

  /* -------------------------------------------------------------- 界面 */

  function setStatus(text) {
    el.status.textContent = text;
  }

  function setProgress(value) {
    el.progressFill.style.width = Math.max(0, Math.min(1, value)) * 100 + '%';
  }

  function updateScanUi() {
    Array.prototype.forEach.call(document.querySelectorAll('.scan-row .btn'), function (button) {
      button.disabled = S.scanning;
    });
    el.cancelBtn.classList.toggle('hidden', !S.scanning);
    el.browseBtn.disabled = S.scanning;
    el.multiCheck.disabled = S.scanning;
  }

  function switchPane(name) {
    S.pane = name;
    Array.prototype.forEach.call(document.querySelectorAll('.tab'), function (tab) {
      tab.classList.toggle('active', tab.getAttribute('data-pane') === name);
    });
    el.paneList.classList.toggle('hidden', name !== 'list');
    el.paneStats.classList.toggle('hidden', name !== 'stats');
    el.paneLog.classList.toggle('hidden', name !== 'log');
    el.listActions.classList.toggle('hidden', name === 'log');
    el.logActions.classList.toggle('hidden', name !== 'log');
    if (name === 'stats') renderStats();
    if (name === 'log') refreshLog();
  }

  function handleResult(result) {
    if (!result || result.ok === false) {
      if (result && result.message) toast(result.message, true);
      setStatus(result && result.message ? result.message : '扫描失败');
      resetResults();
      return;
    }

    var elapsed = ((Date.now() - S.startedAt) / 1000).toFixed(1);
    var cancelled = !!result.cancelled;
    var cancelledNote = cancelled ? '已取消扫描，以下为不完整结果' : '';
    var linkNote = result.skippedLinks > 0
      ? '，另有 ' + result.skippedLinks + ' 个链接/云端占位项未扫描' : '';
    if (S.mode === 'empty_folder') {
      S.folders = result.folders || [];
      S.folders.forEach(function (item) { S.selected.add(item.path); });
      el.listEmpty.classList.add('hidden');
      renderList();
      setStatus((cancelled ? cancelledNote + '：' : '') + '发现 ' + S.folders.length +
        ' 个空文件夹（用时 ' + elapsed + ' 秒）' + linkNote);
      if (cancelled) toast('扫描已取消，结果不完整', true);
    } else {
      S.groups = result.groups || [];
      S.shown = Math.min(S.groups.length, S.batch);
      // 与旧版一致：扫描完成后自动勾选「副本」，默认保留的那份不动；
      // 硬链接不默认勾选（删除不释放空间）
      S.groups.forEach(function (group) {
        (group.dups || []).forEach(function (item) {
          if (!item.hardlink) S.selected.add(item.path);
        });
      });
      el.listEmpty.classList.add('hidden');
      renderList();
      var duplicateCount = 0;
      S.groups.forEach(function (group) { duplicateCount += (group.dups || []).length; });
      var suffix = '';
      if (result.hardlinkDups > 0) suffix += '，其中 ' + result.hardlinkDups + ' 个是硬链接（删除不省空间）';
      if (result.skipped > 0) suffix += '，另有 ' + result.skipped + ' 个文件读不了已跳过';
      suffix += linkNote;
      setStatus((cancelled ? cancelledNote + '：' : '') + '发现 ' + S.groups.length + ' 组重复，共 ' +
        duplicateCount + ' 个副本（用时 ' + elapsed + ' 秒）' + suffix);
      if (cancelled) toast('扫描已取消，结果不完整', true);
      else if (result.skipped > 0) toast(result.skipped + ' 个文件被占用或无权限，已跳过', true);
    }

    updateSelectionInfo();
    renderStats();
    if (S.pane === 'log') refreshLog();
    switchPane('list');
    // 扫描结束后短暂满格，再把进度条复位成空轨道
    setProgress(1);
    clearTimeout(S.progressTimer);
    S.progressTimer = setTimeout(function () { setProgress(0); }, 600);
  }

  async function startScan(mode) {
    if (S.scanning) return;
    var dirs = collectDirs();
    if (!dirs.length) {
      toast('请先选择要扫描的文件夹', true);
      return;
    }
    S.mode = mode;
    S.startedAt = Date.now();
    resetResults();
    S.scanning = true;
    updateScanUi();
    setProgress(0);
    setStatus('正在准备扫描...');

    try {
      var result = await api.scan({
        mode: mode,
        dirs: dirs,
        recursive: S.recursive,
        threshold: S.threshold,
        videoThreshold: S.videoThreshold,
        minSize: S.minSize
      });
      handleResult(result);
    } catch (error) {
      setStatus('扫描失败');
      toast('扫描失败: ' + error.message, true);
    } finally {
      S.scanning = false;
      updateScanUi();
    }
  }

  /* -------------------------------------------------------------- 事件 */

  function bindEvents() {
    Array.prototype.forEach.call(document.querySelectorAll('.win-btn'), function (button) {
      button.onclick = function () {
        var act = button.getAttribute('data-act');
        if (act === 'minimize') api.minimize();
        if (act === 'maximize') api.toggleMaximize();
        if (act === 'close') {
          // 删除进行中不允许关窗口：进程被杀会让删了一半的批次和日志停在半途
          if (S.deleting) { toast('正在删除文件，请稍候再关闭窗口', true); return; }
          api.close();
        }
      };
    });

    el.browseBtn.onclick = function () {
      if (S.multi) openMultiDialog();
      else browse();
    };

    el.multiCheck.onchange = function () {
      S.multi = el.multiCheck.checked;
      if (S.multi) {
        var current = el.dirInput.value.trim();
        if (current && S.dirs.indexOf(current) < 0) S.dirs = [current];
        refreshDirPresentation();
        openMultiDialog();
      } else {
        S.dirs = S.dirs.slice(0, 1);
        el.dirInput.value = S.dirs[0] || '';
        refreshDirPresentation();
      }
      persistConfig();
    };

    el.threshold.oninput = function () {
      S.threshold = normalizeThreshold(el.threshold.value, 15);
      el.thresholdValue.textContent = String(S.threshold);
      updateThresholdHint();
      clearTimeout(el.threshold._timer);
      el.threshold._timer = setTimeout(persistConfig, 500);
    };

    el.videoThreshold.oninput = function () {
      S.videoThreshold = normalizeThreshold(el.videoThreshold.value, 10, 3);
      el.videoThresholdValue.textContent = String(S.videoThreshold);
      updateThresholdHint();
      clearTimeout(el.videoThreshold._timer);
      el.videoThreshold._timer = setTimeout(persistConfig, 500);
    };

    el.recycleCheck.onchange = function () {
      S.recycle = el.recycleCheck.checked;
      persistConfig();
    };

    el.recursiveCheck.onchange = function () {
      S.recursive = el.recursiveCheck.checked;
      persistConfig();
    };

    el.minSizeCheck.onchange = function () {
      // 勾上就跳过 1KB 以下的文件：缩略图、占位文件互相判重没有意义
      S.minSize = el.minSizeCheck.checked ? 1024 : 0;
      persistConfig();
    };

    Array.prototype.forEach.call(document.querySelectorAll('.scan-row .btn'), function (button) {
      button.onclick = function () { startScan(button.getAttribute('data-mode')); };
    });

    el.cancelBtn.onclick = function () {
      api.cancelScan();
      setStatus('正在取消扫描...');
    };

    Array.prototype.forEach.call(document.querySelectorAll('.tab'), function (tab) {
      tab.onclick = function () { switchPane(tab.getAttribute('data-pane')); };
    });

    el.selectAllBtn.onclick = function () {
      if (S.mode === 'empty_folder') {
        S.folders.forEach(function (item) { S.selected.add(item.path); });
      } else {
        S.groups.forEach(function (group, index) { addGroupToSelection(index); });
      }
      refreshCheckboxes();
      updateSelectionInfo();
    };

    el.deselectAllBtn.onclick = function () {
      S.selected.clear();
      refreshCheckboxes();
      updateSelectionInfo();
    };

    el.deleteSelectedBtn.onclick = function () {
      deletePaths(Array.from(S.selected), S.mode === 'empty_folder' ? 'folder' : 'file');
    };

    // 缩略图加载失败（WIC/浏览器解不了的格式）：CSP 禁用了内联 onerror，这里在捕获阶段统一兜底
    el.groupList.addEventListener('error', function (event) {
      var target = event.target;
      if (target && target.tagName === 'IMG' && target.parentNode &&
          target.parentNode.classList && target.parentNode.classList.contains('thumb')) {
        target.parentNode.innerHTML = '<span class="glyph">🖼</span>';
      }
    }, true);

    el.groupList.addEventListener('change', function (event) {
      var target = event.target;
      if (target.matches('[data-select]')) {
        var path = target.getAttribute('data-select');
        if (target.checked) S.selected.add(path); else S.selected.delete(path);
        updateSelectionInfo();
      } else if (target.matches('[data-select-folder]')) {
        var folder = target.getAttribute('data-select-folder');
        if (target.checked) S.selected.add(folder); else S.selected.delete(folder);
        updateSelectionInfo();
      }
    });

    el.groupList.addEventListener('click', function (event) {
      var actionEl = event.target.closest('[data-action]');
      if (!actionEl) return;
      var action = actionEl.getAttribute('data-action');
      var path = actionEl.getAttribute('data-path');
      if (action === 'open') {
        api.openFile(path).catch(function () { toast('无法打开该文件', true); });
      } else if (action === 'reveal') {
        api.reveal(path);
      } else if (action === 'delete') {
        deletePaths([path], S.mode === 'empty_folder' ? 'folder' : 'file');
      } else if (action === 'select-group') {
        addGroupToSelection(Number(actionEl.getAttribute('data-group')));
        refreshCheckboxes();
        updateSelectionInfo();
      } else if (action === 'clear-group') {
        removeGroupFromSelection(Number(actionEl.getAttribute('data-group')));
        refreshCheckboxes();
        updateSelectionInfo();
      } else if (action === 'expand-group') {
        var targetGroup = S.groups[Number(actionEl.getAttribute('data-group'))];
        if (targetGroup) targetGroup._expanded = true;
        renderList();
        refreshCheckboxes();
      }
    });

    el.logClearBtn.onclick = async function () {
      var ok = await confirmDialog({
        title: '清空日志',
        body: '将清空 analysis_log.txt 的内容，确认继续？',
        confirmText: '清空',
        danger: true
      });
      if (!ok) return;
      await api.logClear();
      refreshLog();
      toast('日志已清空');
    };

    el.logSaveBtn.onclick = async function () {
      try {
        var result = await api.logSave();
        if (result && result.ok) toast('日志已保存');
        else if (result && !result.cancel) toast('日志保存失败', true);
      } catch (error) {
        toast('日志保存失败: ' + error.message, true);
      }
    };

    el.logRefreshBtn.onclick = refreshLog;

    el.modalMask.addEventListener('mousedown', function (event) {
      if (event.target === el.modalMask && el.modal.querySelector('[data-role="cancel"]')) {
        var cancel = el.modal.querySelector('[data-role="cancel"]');
        cancel.click();
      }
    });

    document.addEventListener('keydown', function (event) {
      if (event.key === 'Escape' && !el.modalMask.classList.contains('hidden')) {
        var cancel = el.modal.querySelector('[data-role="cancel"]');
        if (cancel) cancel.click();
      }
    });

    if (api.on) {
      api.on('scan:progress', function (payload) {
        setProgress(payload.value || 0);
        if (payload.message) setStatus(payload.message);
      });
      api.on('scan:state', function (payload) {
        S.scanning = !!payload.scanning;
        updateScanUi();
      });
    }
  }

  function refreshCheckboxes() {
    Array.prototype.forEach.call(el.groupList.querySelectorAll('[data-select], [data-select-folder]'), function (box) {
      var path = box.getAttribute('data-select') || box.getAttribute('data-select-folder');
      box.checked = S.selected.has(path);
    });
  }

  /* -------------------------------------------------------------- 启动 */

  async function init() {
    el.dirInput = document.getElementById('dirInput');
    el.browseBtn = document.getElementById('browseBtn');
    el.multiCheck = document.getElementById('multiCheck');
    el.threshold = document.getElementById('threshold');
    el.thresholdValue = document.getElementById('thresholdValue');
    el.videoThreshold = document.getElementById('videoThreshold');
    el.videoThresholdValue = document.getElementById('videoThresholdValue');
    el.thresholdHint = document.getElementById('thresholdHint');
    el.recycleCheck = document.getElementById('recycleCheck');
    el.recursiveCheck = document.getElementById('recursiveCheck');
    el.minSizeCheck = document.getElementById('minSizeCheck');
    el.cancelBtn = document.getElementById('cancelBtn');
    el.progressFill = document.getElementById('progressFill');
    el.status = document.getElementById('status');
    el.formats = document.getElementById('formats');
    el.groupList = document.getElementById('groupList');
    el.moreWrap = document.getElementById('moreWrap');
    el.listEmpty = document.getElementById('listEmpty');
    el.paneList = document.getElementById('paneList');
    el.paneStats = document.getElementById('paneStats');
    el.paneLog = document.getElementById('paneLog');
    el.statsText = document.getElementById('statsText');
    el.logText = document.getElementById('logText');
    el.selectedInfo = document.getElementById('selectedInfo');
    el.listActions = document.getElementById('listActions');
    el.logActions = document.getElementById('logActions');
    el.selectAllBtn = document.getElementById('selectAllBtn');
    el.deselectAllBtn = document.getElementById('deselectAllBtn');
    el.deleteSelectedBtn = document.getElementById('deleteSelectedBtn');
    el.logClearBtn = document.getElementById('logClearBtn');
    el.logSaveBtn = document.getElementById('logSaveBtn');
    el.logRefreshBtn = document.getElementById('logRefreshBtn');
    el.toast = document.getElementById('toast');
    el.modalMask = document.getElementById('modalMask');
    el.modal = document.getElementById('modal');

    var boot = api.boot ? api.boot() : {};
    var config = boot && boot.lastDirectory !== undefined ? boot : await api.config();
    S.config = config || {};
    S.batch = Math.max(10, Number(config.batchSize) || 50);
    S.threshold = normalizeThreshold(
      config.imageThreshold !== undefined ? config.imageThreshold : config.threshold, 15);
    S.videoThreshold = normalizeThreshold(
      config.videoThreshold !== undefined ? config.videoThreshold : 3, 10, 3);
    S.recycle = config.useRecycleBin !== false;
    S.recursive = config.recursive !== false;
    S.minSize = Number(config.minFileSize) > 0 ? Number(config.minFileSize) : 0;

    el.threshold.value = String(S.threshold);
    el.thresholdValue.textContent = String(S.threshold);
    el.videoThreshold.value = String(S.videoThreshold);
    el.videoThresholdValue.textContent = String(S.videoThreshold);
    el.recycleCheck.checked = S.recycle;
    el.minSizeCheck.checked = S.minSize > 0;
    updateThresholdHint();
    el.recursiveCheck.checked = S.recursive;
    el.formats.textContent = config.formatsText || '支持格式: 加载失败';

    if (config.lastDirectory) {
      S.dirs = [config.lastDirectory];
      el.dirInput.value = config.lastDirectory;
    }

    bindEvents();
    switchPane('list');
    setStatus('就绪');
  }

  if (document.readyState === 'loading') {
    document.addEventListener('DOMContentLoaded', init);
  } else {
    init();
  }
})();
