/* ==========================================================================
   极简 Markdown 渲染器（无第三方依赖）
   支持：标题 / 段落 / 粗体 / 斜体 / 删除线 / 行内代码 / 代码块（可高亮）/
        有序无序列表（含嵌套与任务清单）/ 引用 / 分割线 / 链接 / 图片 / 表格 / 公式

   渲染顺序：①逐行扫描把围栏代码块、块级公式抽进 stash，并用「首行占位、其余置空」
            的等长掩码替换（保证掩码后的行号与原文完全一致，供任务清单回写定位）
           → ②按块解析掩码后的原文（此时 > # - 仍是原字符）
           → ③行内层：先抽取行内代码与行内公式，再对剩余文本转义并做行内语法替换
           → ④统一还原 stash
   ========================================================================== */

(function (global) {
  'use strict'

  var stash = []

  function pushStash(html) {
    stash.push(html)
    return '\u0001' + (stash.length - 1) + '\u0001'
  }

  function escapeHtml(str) {
    return String(str)
      .replace(/&/g, '&amp;')
      .replace(/</g, '&lt;')
      .replace(/>/g, '&gt;')
      .replace(/"/g, '&quot;')
  }

  function encodeUrl(url) {
    // 传进来的 url 已经过整段 escapeHtml（& → &amp;），这里先还原再统一转义一次，
    // 否则含查询参数（?a=1&b=2）的链接和图片会被二次转义成 &amp;amp; 打不开
    return escapeHtml(String(url).replace(/&amp;/g, '&')).replace(/\s/g, '%20')
  }

  /** 图片地址：正文里只存附件文件名，预览时拼上附件目录的 file:// 前缀 */
  function resolveImage(src) {
    var url = String(src)
    if (/^(https?:|data:|file:|blob:)/i.test(url)) return url
    var base = global.glassImageBase
    if (!base || url.indexOf('/') !== -1) return url
    return base + url
  }

  /** 围栏标记：0~3 空格缩进 + 3 个以上反引号或波浪号 */
  var FENCE_RE = /^ {0,3}(`{3,}|~{3,})(.*)$/

  function safeLang(lang) {
    return /^[a-z0-9+#-]{1,15}$/i.test(lang) ? lang.toLowerCase() : ''
  }

  /** 代码块内容：有高亮器就交给它，否则仅转义 */
  function renderCode(code, lang) {
    if (lang && typeof global.glassHighlight === 'function') {
      try {
        return global.glassHighlight(code, lang)
      } catch (err) {
        console.error('[markdown] 代码高亮失败：', err)
      }
    }
    return escapeHtml(code)
  }

  function renderCodeBlock(code, lang) {
    return '<pre class="md-pre"><code' + (lang ? ' class="lang-' + lang + '"' : '') + '>' +
      renderCode(code, lang) + '</code></pre>'
  }

  /** 公式：交给本地 KaTeX 渲染；不可用时降级为原始文本 */
  function renderMath(tex, displayMode) {
    var source = String(tex).replace(/\u0002/g, '$')
    var katex = global.katex
    if (katex && typeof katex.renderToString === 'function') {
      try {
        return katex.renderToString(source, {
          displayMode: !!displayMode,
          throwOnError: false,
          trust: false, // 禁止 \href / \url 生成可点击外链
          strict: 'ignore',
          output: 'html',
          maxSize: 20,
          errorColor: '#ff5a5f'
        })
      } catch (err) {
        console.error('[markdown] 公式渲染失败：', err)
      }
    }
    return '<code class="md-math-raw">' + escapeHtml(source) + '</code>'
  }

  /* ---------------- 阶段①：等长掩码 ---------------- */

  /* 逐行扫描，把多行块级结构抽进 stash：
     首行写入占位符，其后的行一律置空 —— 掩码后行号与原文完全一致 */
  function maskBlocks(src) {
    var lines = String(src).split('\n')
    var out = new Array(lines.length)
    var i = 0

    while (i < lines.length) {
      var open = FENCE_RE.exec(lines[i])
      if (open && open[2].indexOf('`') === -1) {
        var marker = open[1].charAt(0)
        var lang = safeLang(open[2].trim())
        var body = []
        var j = i + 1
        var closed = false

        while (j < lines.length) {
          var end = FENCE_RE.exec(lines[j])
          if (end && end[1].charAt(0) === marker && end[1].length >= open[1].length &&
              end[2].trim() === '') {
            closed = true
            break
          }
          body.push(lines[j])
          j++
        }

        // 未闭合时把剩余全部当作代码体，末行即最后一行，仍保持总行数不变
        var last = closed ? j : lines.length - 1
        out[i] = pushStash(renderCodeBlock(body.join('\n'), lang))
        for (var k = i + 1; k <= last; k++) out[k] = ''
        i = last + 1
        continue
      }

      // 块级公式 $$ ... $$（单行或多行）
      if (/^ {0,3}\$\$/.test(lines[i])) {
        var single = /^ {0,3}\$\$\s*([\s\S]*?)\s*\$\$\s*$/.exec(lines[i])
        var math = []
        var mathEnd

        if (single) {
          math.push(single[1])
          mathEnd = i
        } else {
          math.push(lines[i].replace(/^ {0,3}\$\$\s?/, ''))
          var q = i + 1
          var mathClosed = false
          while (q < lines.length) {
            var closeAt = /\$\$\s*$/.exec(lines[q])
            if (closeAt) {
              var head = lines[q].slice(0, closeAt.index)
              if (head) math.push(head)
              mathClosed = true
              break
            }
            math.push(lines[q])
            q++
          }
          mathEnd = mathClosed ? q : lines.length - 1
        }

        out[i] = pushStash(renderMath(math.join('\n'), true))
        for (var mk = i + 1; mk <= mathEnd; mk++) out[mk] = ''
        i = mathEnd + 1
        continue
      }

      out[i] = lines[i]
      i++
    }

    return out
  }

  /* ---------------- 阶段③：行内语法 ---------------- */

  /** 行内代码与行内公式先抽取，避免整体转义破坏内容 */
  function inline(text) {
    // \$ 先转成字面美元符号，最后统一还原
    var raw = String(text).replace(/\\\$/g, '\u0002')

    var out = raw.replace(/`([^`\n]+)`/g, function (_m, code) {
      return pushStash('<code class="md-code">' + escapeHtml(code) + '</code>')
    })

    // 行内公式：原始 TeX 直接交给 KaTeX（前一位不能是 $ 或 \，后一位不能是数字，避免误判金额）
    out = out.replace(/(^|[^$\\])\$(?![\s$])([^\n$]+?)\$(?![0-9$])/g, function (whole, pre, tex) {
      if (!tex.trim() || /^\s/.test(tex) || /\s$/.test(tex) || tex.indexOf('\u0001') !== -1) return whole
      return pre + pushStash(renderMath(tex, false))
    })

    out = escapeHtml(out)

    return out
      .replace(/!\[([^\]]*)\]\(([^)\s]+)(?:\s+(?:&quot;|")(.*?)(?:&quot;|"))?\)/g,
        function (_m, alt, src, title) {
          return '<img class="md-img" src="' + encodeUrl(resolveImage(src)) + '" alt="' + alt + '"' +
            (title ? ' title="' + title + '"' : '') + '>'
        })
      .replace(/\[([^\]]*)\]\(([^)\s]+)(?:\s+(?:&quot;|")(.*?)(?:&quot;|"))?\)/g,
        function (_m, label, href, title) {
          return '<a class="md-link" href="' + encodeUrl(href) + '" target="_blank" rel="noreferrer"' +
            (title ? ' title="' + title + '"' : '') + '>' + label + '</a>'
        })
      .replace(/(\*\*\*|___)([^\n]+?)(\*\*\*|___)/g, '<strong><em>$2</em></strong>')
      .replace(/(\*\*|__)([^\n]+?)(\*\*|__)/g, '<strong>$2</strong>')
      .replace(/(^|[^\w*])\*([^\n*]+?)\*(?=[^\w*]|$)/g, '$1<em>$2</em>')
      .replace(/(^|[^\w_])_([^\n_]+?)_(?=[^\w_]|$)/g, '$1<em>$2</em>')
      .replace(/~~([^\n~]+?)~~/g, '<del>$1</del>')
  }

  /* ---------------- 表格 ---------------- */

  function isTableDelim(line) {
    if (!line || line.indexOf('-') === -1) return false
    return /^\s*\|?\s*:?-{1,}:?\s*(?:\|\s*:?-{1,}:?\s*)*\|?\s*$/.test(line)
  }

  function splitRow(line) {
    var text = String(line).trim().replace(/^\|/, '').replace(/\|$/, '')
    var cells = []
    var cur = ''
    for (var i = 0; i < text.length; i++) {
      var ch = text.charAt(i)
      if (ch === '\\' && text.charAt(i + 1) === '|') {
        cur += '|'
        i++
        continue
      }
      if (ch === '|') {
        cells.push(cur)
        cur = ''
        continue
      }
      cur += ch
    }
    cells.push(cur)
    return cells.map(function (s) { return s.trim() })
  }

  function isTableRow(line) {
    return line.indexOf('|') !== -1 && splitRow(line).length > 1
  }

  function alignmentsOf(delimCells) {
    return delimCells.map(function (cell) {
      var left = cell.charAt(0) === ':'
      var right = cell.charAt(cell.length - 1) === ':'
      if (left && right) return 'c'
      if (right) return 'r'
      return 'l'
    })
  }

  function renderTable(header, aligns, rows) {
    var out = ['<div class="md-table-wrap"><table class="md-table"><thead><tr>']
    header.forEach(function (cell, idx) {
      out.push('<th class="md-th--' + aligns[idx] + '">' + inline(cell) + '</th>')
    })
    out.push('</tr></thead><tbody>')
    rows.forEach(function (row) {
      out.push('<tr>')
      for (var i = 0; i < header.length; i++) {
        out.push('<td class="md-td--' + aligns[i] + '">' + inline(row[i] || '') + '</td>')
      }
      out.push('</tr>')
    })
    out.push('</tbody></table></div>')
    return out.join('')
  }

  /** 该行是否会开启一个新的块级元素（段落据此判断何时收尾） */
  function isBlockStart(line) {
    return /^\s*$/.test(line) ||
      /^#{1,6}\s/.test(line) ||
      /^( *)([-*+]|\d+[.)])\s/.test(line) ||
      /^\s*>\s?/.test(line) ||
      /^\s*(-{3,}|\*{3,}|_{3,})\s*$/.test(line) ||
      /^\s*\u0001\d+\u0001\s*$/.test(line) ||
      /^ {0,3}\$\$/.test(line)
  }

  function render(src) {
    stash = []
    var lines = maskBlocks(String(src == null ? '' : src).replace(/\r\n?/g, '\n'))

    var out = []
    var stack = [] // 列表层级：{ indent, tag, itemOpen }

    function closeLevel() {
      var lvl = stack.pop()
      if (lvl.itemOpen) out.push('</li>')
      out.push('</' + lvl.tag + '>')
    }

    function closeAllLists() {
      while (stack.length) closeLevel()
    }

    function openList(tag) {
      out.push('<' + tag + ' class="md-list">')
      stack.push({ indent: 0, tag: tag, itemOpen: false })
    }

    function openItem(indent, tag, content, lineIndex) {
      while (stack.length && stack[stack.length - 1].indent > indent) closeLevel()

      var top = stack[stack.length - 1]
      if (!top || top.indent < indent || top.tag !== tag) {
        if (top && top.tag !== tag && top.indent === indent) closeLevel()
        openList(tag)
      }

      var cur = stack[stack.length - 1]
      cur.indent = indent
      if (cur.itemOpen) out.push('</li>')

      var task = content.match(/^\[([ xX])\]\s*(.*)$/)
      if (task) {
        // data-line 为原文行号，供预览区点击后回写正文
        out.push('<li class="md-task"><input type="checkbox"' +
          (task[1].toLowerCase() === 'x' ? ' checked' : '') +
          ' data-line="' + lineIndex + '"><span>' + inline(task[2]) + '</span>')
      } else {
        out.push('<li>' + inline(content))
      }
      cur.itemOpen = true
    }

    var i = 0
    while (i < lines.length) {
      var line = lines[i]

      // 空行
      if (/^\s*$/.test(line)) {
        closeAllLists()
        i++
        continue
      }

      // 表格：表头行 + 分隔行，列数一致才渲染
      if (isTableRow(line) && i + 1 < lines.length && isTableDelim(lines[i + 1])) {
        var header = splitRow(line)
        var aligns = alignmentsOf(splitRow(lines[i + 1]))
        if (aligns.length === header.length) {
          closeAllLists()
          var rows = []
          var r = i + 2
          while (r < lines.length && isTableRow(lines[r])) {
            rows.push(splitRow(lines[r]))
            r++
          }
          out.push(renderTable(header, aligns, rows))
          closeAllLists()
          i = r
          continue
        }
      }

      // 代码块 / 块级公式占位行
      var fence = line.match(/^\s*\u0001(\d+)\u0001\s*$/)
      if (fence) {
        closeAllLists()
        out.push('\u0001' + fence[1] + '\u0001')
        i++
        continue
      }

      // 分割线
      if (/^\s*(-{3,}|\*{3,}|_{3,})\s*$/.test(line)) {
        closeAllLists()
        out.push('<hr class="md-hr">')
        i++
        continue
      }

      // 标题
      var heading = line.match(/^(#{1,6})\s+(.*?)(?:\s+#+\s*)?$/)
      if (heading) {
        closeAllLists()
        var level = heading[1].length
        out.push('<h' + level + '>' + inline(heading[2]) + '</h' + level + '>')
        i++
        continue
      }

      // 引用（连续行合并为一个引用块）
      if (/^\s*>\s?/.test(line)) {
        closeAllLists()
        var quote = []
        while (i < lines.length && /^\s*>\s?/.test(lines[i])) {
          quote.push(lines[i].replace(/^\s*>\s?/, ''))
          i++
        }
        out.push('<blockquote class="md-quote">' + quote.map(inline).join('<br>') + '</blockquote>')
        continue
      }

      // 列表
      var listItem = line.match(/^( *)([-*+]|\d+[.)])\s+(.*)$/)
      if (listItem) {
        var indentLevel = Math.floor(listItem[1].replace(/\t/g, '    ').length / 2)
        openItem(indentLevel, /^\d/.test(listItem[2]) ? 'ol' : 'ul', listItem[3], i)
        i++
        continue
      }

      // 段落（连续的非块起始行合并；遇到表格起手行也收尾）
      closeAllLists()
      var para = [line]
      i++
      while (i < lines.length && !isBlockStart(lines[i]) &&
             !(isTableRow(lines[i]) && i + 1 < lines.length && isTableDelim(lines[i + 1]))) {
        para.push(lines[i])
        i++
      }
      out.push('<p>' + para.map(inline).join('<br>') + '</p>')
    }

    closeAllLists()

    // 阶段④：还原 stash（行内代码 + 代码块 + 公式），并还原字面美元符号
    return out.join('\n').replace(/\u0001(\d+)\u0001/g, function (m, idx) {
      var stored = stash[Number(idx)]
      return stored === undefined ? m : stored
    }).replace(/\u0002/g, '$')
  }

  global.renderMarkdown = render
})(window)
