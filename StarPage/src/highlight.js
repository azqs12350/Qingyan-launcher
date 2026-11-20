/* ==========================================================================
   极简代码高亮器（零第三方依赖）
   用法：window.glassHighlight(code, lang) → 已转义并带 <span class="tok-*"> 的 HTML
   做法：每种语言一组规则（规则内部一律用非捕获组），拼成一条正则单遍扫描；
        命中即产出 span，未命中按单字符前进（lastIndex 单调递增，整体 O(n)）
   支持：js/ts/json · py · bash/sh · css · html/xml/svg，其余语言仅转义
   ========================================================================== */

(function (global) {
  'use strict'

  function escapeHtml(str) {
    return String(str)
      .replace(/&/g, '&amp;')
      .replace(/</g, '&lt;')
      .replace(/>/g, '&gt;')
      .replace(/"/g, '&quot;')
  }

  function words(list) {
    return new RegExp('\\b(?:' + list.join('|') + ')\\b')
  }

  var JS_KEYS = words([
    'var', 'let', 'const', 'function', 'return', 'if', 'else', 'for', 'while', 'do',
    'break', 'continue', 'new', 'class', 'extends', 'super', 'this', 'typeof',
    'instanceof', 'in', 'of', 'try', 'catch', 'finally', 'throw', 'switch', 'case',
    'default', 'delete', 'void', 'yield', 'await', 'async', 'import', 'export',
    'from', 'as', 'static', 'get', 'set', 'null', 'true', 'false', 'undefined', 'NaN'
  ])

  var PY_KEYS = words([
    'def', 'class', 'return', 'if', 'elif', 'else', 'for', 'while', 'in', 'not',
    'and', 'or', 'is', 'None', 'True', 'False', 'import', 'from', 'as', 'with',
    'try', 'except', 'finally', 'raise', 'lambda', 'yield', 'global', 'nonlocal',
    'pass', 'break', 'continue', 'del', 'assert', 'async', 'await', 'print', 'self'
  ])

  var SH_KEYS = words([
    'if', 'then', 'else', 'elif', 'fi', 'for', 'while', 'do', 'done', 'case', 'esac',
    'function', 'return', 'echo', 'cd', 'export', 'source', 'local', 'set', 'unset',
    'readonly', 'shift', 'exit', 'sudo', 'test', 'nul'
  ])

  var C_LIKE = [
    { cls: 'cmt', re: /\/\/[^\n]*|\/\*[\s\S]*?\*\// },
    { cls: 'str', re: /"(?:[^"\\\n]|\\.)*"|'(?:[^'\\\n]|\\.)*'|`(?:[^`\\]|\\.)*`/ },
    { cls: 'num', re: /\b(?:0[xXbBoO][0-9a-fA-F_]+|\d[\d_]*(?:\.[\d_]+)?(?:[eE][+-]?\d+)?)\b/ },
    { cls: 'key', re: JS_KEYS },
    { cls: 'fn', re: /[A-Za-z_$][\w$]*(?=\s*\()/ },
    { cls: 'op', re: /=>|===|!==|==|!=|<=|>=|&&|\|\||\?\?|\*\*|[+\-*/%=<>!&|^~?:]/ }
  ]

  var JSON_RULES = [
    { cls: 'str', re: /"(?:[^"\\\n]|\\.)*"/ },
    { cls: 'num', re: /-?\b\d+(?:\.\d+)?(?:[eE][+-]?\d+)?\b/ },
    { cls: 'key', re: words(['true', 'false', 'null']) },
    { cls: 'op', re: /[{}[\],:]/ }
  ]

  var PY_RULES = [
    { cls: 'cmt', re: /#[^\n]*/ },
    { cls: 'str', re: /"(?:[^"\\\n]|\\.)*"|'(?:[^'\\\n]|\\.)*'|"""[\s\S]*?"""|'''[\s\S]*?'''/ },
    { cls: 'num', re: /\b(?:0[xXbBoO][0-9a-fA-F_]+|\d[\d_]*(?:\.[\d_]+)?(?:[eE][+-]?\d+)?)\b/ },
    { cls: 'key', re: PY_KEYS },
    { cls: 'fn', re: /[A-Za-z_]\w*(?=\s*\()/ },
    { cls: 'op', re: /==|!=|<=|>=|\*\*|\/\/|[+\-*/%=<>!&|^~:]/ }
  ]

  var SH_RULES = [
    { cls: 'cmt', re: /#[^\n]*/ },
    { cls: 'str', re: /"(?:[^"\\\n]|\\.)*"|'(?:[^'\\\n]|\\.)*'/ },
    { cls: 'var', re: /\$\{[^}\n]*\}|\$[A-Za-z_]\w*|\$[0-9?!*#@]/ },
    { cls: 'num', re: /\b\d+\b/ },
    { cls: 'key', re: SH_KEYS },
    { cls: 'op', re: /\|\||&&|>>|<<|[|&;()<>+\-*/%=!]/ }
  ]

  var CSS_RULES = [
    { cls: 'cmt', re: /\/\*[\s\S]*?\*\// },
    { cls: 'str', re: /"(?:[^"\\\n]|\\.)*"|'(?:[^'\\\n]|\\.)*'/ },
    { cls: 'key', re: /@[\w-]+|!important\b/ },
    { cls: 'num', re: /#[0-9a-fA-F]{3,8}\b|\b\d+(?:\.\d+)?(?:px|em|rem|%|vh|vw|vmin|vmax|s|ms|deg|fr)?\b/ },
    { cls: 'fn', re: /[\w-]+(?=\()/ },
    { cls: 'attr', re: /[-a-zA-Z]+(?=\s*:)/ },
    { cls: 'op', re: /[{};:,>+~*]/ }
  ]

  var HTML_RULES = [
    { cls: 'cmt', re: /<!--[\s\S]*?-->/ },
    { cls: 'key', re: /<!DOCTYPE[^>]*>/i },
    { cls: 'tag', re: /<\/?[A-Za-z][\w:.-]*/ },
    { cls: 'str', re: /"(?:[^"\\\n]|\\.)*"|'(?:[^'\\\n]|\\.)*'/ },
    { cls: 'attr', re: /[A-Za-z_:][\w:.-]*(?==)/ },
    { cls: 'op', re: /\/?>|=/ }
  ]

  var LANG_ALIAS = {
    js: 'js', javascript: 'js', jsx: 'js', ts: 'js', typescript: 'js', tsx: 'js', mjs: 'js', cjs: 'js',
    json: 'json',
    py: 'py', python: 'py',
    sh: 'sh', bash: 'sh', shell: 'sh', zsh: 'sh', bat: 'sh', cmd: 'sh',
    css: 'css', scss: 'css', less: 'css',
    html: 'html', htm: 'html', xml: 'html', svg: 'html', vue: 'html'
  }

  var RULE_SET = {
    js: C_LIKE,
    json: JSON_RULES,
    py: PY_RULES,
    sh: SH_RULES,
    css: CSS_RULES,
    html: HTML_RULES
  }

  /** 单遍扫描：命中规则 → 产出 span；未命中 → 单字符前进 */
  function tokenize(text, rules) {
    var source = rules.map(function (r) { return '(' + r.re.source + ')' }).join('|')
    var re = new RegExp(source, 'g')
    var out = ''
    var last = 0
    var m

    while ((m = re.exec(text)) !== null) {
      if (m[0] === '') { re.lastIndex++; continue }

      if (m.index > last) out += escapeHtml(text.slice(last, m.index))

      var cls = ''
      for (var g = 1; g < m.length; g++) {
        if (m[g] !== undefined) { cls = rules[g - 1].cls; break }
      }
      out += '<span class="tok-' + cls + '">' + escapeHtml(m[0]) + '</span>'
      last = m.index + m[0].length
    }

    if (last < text.length) out += escapeHtml(text.slice(last))
    return out
  }

  function highlight(code, lang) {
    var key = LANG_ALIAS[String(lang || '').toLowerCase()]
    var rules = key ? RULE_SET[key] : null
    if (!rules) return escapeHtml(code)
    try {
      return tokenize(String(code), rules)
    } catch (err) {
      console.error('[highlight] 解析失败：', err)
      return escapeHtml(code)
    }
  }

  global.glassHighlight = highlight
})(window)
