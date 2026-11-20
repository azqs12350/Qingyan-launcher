/* ==========================================================================
   星页 — 轻量模糊匹配

   window.glassFuzzy(text, query) → { score, positions } | null
     · query 按空白分词后做 AND 匹配，任一 token 未命中即返回 null
     · 整串子串命中给高分 + 位置奖励；否则退化为「字符递增出现」的子序列打分
     · positions：已排序、互不重叠的 [[start, end], …]，单位是原串的 code-unit 偏移
   ========================================================================== */

(function () {
  'use strict'

  var SUB_BASE = 400   // 子串命中基础分（任何子串分数都高于子序列）
  var SEQ_BASE = 120   // 子序列命中基础分

  /** 按 code point 切分，避免代理对被拆成两个字符；s 为该字符的小写形式 */
  function codePoints(text) {
    var arr = []
    for (var i = 0; i < text.length; i++) {
      var c = text.charCodeAt(i)
      if (c >= 0xD800 && c <= 0xDBFF && i + 1 < text.length) {
        var d = text.charCodeAt(i + 1)
        if (d >= 0xDC00 && d <= 0xDFFF) {
          arr.push({ s: text.slice(i, i + 2).toLowerCase(), at: i, len: 2 })
          i++
          continue
        }
      }
      arr.push({ s: text.charAt(i).toLowerCase(), at: i, len: 1 })
    }
    return arr
  }

  function tokenList(query) {
    var raw = String(query == null ? '' : query).trim().toLowerCase()
    if (!raw) return []
    return raw.split(/\s+/).filter(function (t) { return t.length > 0 })
  }

  /** 在 code point 数组里找连续子串，返回起始下标，未命中返回 -1 */
  function findSub(hay, needle, from) {
    var n = hay.length
    var m = needle.length
    if (!m || m > n) return -1
    for (var i = from || 0; i <= n - m; i++) {
      var ok = true
      for (var j = 0; j < m; j++) {
        if (hay[i + j].s !== needle[j]) { ok = false; break }
      }
      if (ok) return i
    }
    return -1
  }

  /** 子序列匹配：返回各字符下标数组，未命中返回 null */
  function findSeq(hay, needle) {
    var idx = []
    var from = 0
    for (var j = 0; j < needle.length; j++) {
      var hit = -1
      for (var i = from; i < hay.length; i++) {
        if (hay[i].s === needle[j]) { hit = i; break }
      }
      if (hit === -1) return null
      idx.push(hit)
      from = hit + 1
    }
    return idx
  }

  function rangeIdx(start, len) {
    var out = []
    for (var i = 0; i < len; i++) out.push(start + i)
    return out
  }

  /** 单个 token 打分：命中返回 { score, idx }，未命中返回 null */
  function scoreToken(hay, needle) {
    var sub = findSub(hay, needle, 0)
    if (sub !== -1) {
      var score = SUB_BASE + Math.min(needle.length, 12) * 14
      score += Math.max(0, 80 - Math.min(sub, 80))      // 位置奖励：越靠前越高
      if (sub === 0) score += 60                        // 前缀命中
      if (sub + needle.length === hay.length) score += 40
      if (needle.length === hay.length) score += 300     // 整串完全相等
      return { score: score, idx: rangeIdx(sub, needle.length) }
    }

    var seq = findSeq(hay, needle)
    if (!seq) return null

    var span = seq[seq.length - 1] - seq[0] + 1
    var streak = 0
    var best = 0
    for (var i = 1; i < seq.length; i++) {
      if (seq[i] === seq[i - 1] + 1) { streak++; if (streak > best) best = streak }
      else streak = 0
    }

    var s = SEQ_BASE + needle.length * 6 + best * 12
    s -= Math.min(Math.max(span - needle.length, 0), 80) * 1.2   // 跨度惩罚
    s -= Math.min(seq[0], 40) * 0.3                              // 起始位置惩罚
    return { score: s, idx: seq }
  }

  /** code point 下标集合 → 合并后的 code-unit 区间 */
  function toRanges(hay, list) {
    var sorted = list.slice().sort(function (a, b) { return a - b })
    var uniq = []
    for (var i = 0; i < sorted.length; i++) {
      if (!uniq.length || uniq[uniq.length - 1] !== sorted[i]) uniq.push(sorted[i])
    }

    var groups = []
    for (var k = 0; k < uniq.length; k++) {
      var last = groups[groups.length - 1]
      if (last && last.end === uniq[k] - 1) last.end = uniq[k]
      else groups.push({ start: uniq[k], end: uniq[k] })
    }

    var out = []
    for (var m = 0; m < groups.length; m++) {
      var s = hay[groups[m].start].at
      var e = hay[groups[m].end].at + hay[groups[m].end].len
      var prev = out[out.length - 1]
      if (prev && s < prev[1]) prev[1] = Math.max(prev[1], e)   // 相邻 token 命中重叠 → 合并
      else out.push([s, e])
    }
    return out
  }

  function glassFuzzy(text, query) {
    var tokens = tokenList(query)
    if (!tokens.length) return null

    var hay = codePoints(String(text == null ? '' : text))
    if (!hay.length) return null

    var total = 0
    var hits = []
    for (var i = 0; i < tokens.length; i++) {
      var needle = codePoints(tokens[i]).map(function (cp) { return cp.s })
      var hit = scoreToken(hay, needle)
      if (!hit) return null
      total += hit.score
      for (var j = 0; j < hit.idx.length; j++) hits.push(hit.idx[j])
    }

    total += (tokens.length - 1) * 30   // 多词全部命中的额外奖励
    return { score: Math.round(total), positions: toRanges(hay, hits) }
  }

  window.glassFuzzy = glassFuzzy
})()
