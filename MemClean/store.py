"""
配置与清理结果存储

- config.json           定时清理设置（enabled / intervalMinutes）
- data/last-result.json 最近一次清理结果（静默、托盘、定时、界面共用）

写入一律走临时文件 + os.replace，避免界面读到半截 JSON。
"""

import json
import os
from datetime import datetime

APP_DIR = os.path.dirname(os.path.abspath(__file__))
DATA_DIR = os.path.join(APP_DIR, 'data')
CONFIG_FILE = os.path.join(APP_DIR, 'config.json')
RESULT_FILE = os.path.join(DATA_DIR, 'last-result.json')

DEFAULT_INTERVAL = 60
DEFAULT_DEPTH = 'light'
DEPTHS = ('light', 'deep')


def _read_json(path):
    try:
        with open(path, 'r', encoding='utf-8') as handle:
            return json.load(handle)
    except Exception:
        return None


def _write_json(path, data):
    folder = os.path.dirname(path)
    if folder:
        os.makedirs(folder, exist_ok=True)
    temp = path + '.tmp'
    with open(temp, 'w', encoding='utf-8') as handle:
        json.dump(data, handle, ensure_ascii=False, indent=2)
    os.replace(temp, path)


# ------------------------------------------------------------------ 配置


def load_config():
    raw = _read_json(CONFIG_FILE)
    configured = isinstance(raw, dict)
    raw = raw or {}
    try:
        minutes = int(raw.get('intervalMinutes'))
    except (TypeError, ValueError):
        minutes = DEFAULT_INTERVAL
    if minutes < 1:
        minutes = 0
    depth = raw.get('depth')
    if depth not in DEPTHS:
        depth = DEFAULT_DEPTH
    return {
        'enabled': bool(raw.get('enabled')) and minutes > 0,
        'intervalMinutes': minutes,
        # 托盘「暂停」与界面「关闭」区分开：暂停保留间隔，关闭不显示倒计时
        'paused': bool(raw.get('paused')) and not bool(raw.get('enabled')) and minutes > 0,
        'depth': depth,
        'configured': configured,
    }


def save_config(patch):
    config = load_config()
    config.update(patch or {})
    # configured 只是读取时的派生状态，不写回文件
    payload = {key: value for key, value in config.items() if key != 'configured'}
    _write_json(CONFIG_FILE, payload)
    return config


# ------------------------------------------------------------------ 结果


def save_result(result, mode):
    """把一次清理结果落盘；返回带上时间与来源的新字典"""
    data = dict(result)
    data['at'] = datetime.now().isoformat(timespec='seconds')
    data['mode'] = mode
    _write_json(RESULT_FILE, data)
    return data


def load_last_result():
    raw = _read_json(RESULT_FILE)
    if not isinstance(raw, dict) or 'delta' not in raw:
        return None
    return raw


def write_report(path, result):
    """给启动器等外部调用方写的单次报告"""
    _write_json(path, {'ok': True, 'result': result})


# ------------------------------------------------------------------ 文本


def format_bytes(value):
    number = float(value or 0)
    units = ['B', 'KB', 'MB', 'GB', 'TB']
    index = 0
    while number >= 1024 and index < len(units) - 1:
        number /= 1024.0
        index += 1
    if index <= 1:
        return '%d %s' % (number, units[index])
    if number < 10:
        return '%.2f %s' % (number, units[index])
    return '%.1f %s' % (number, units[index])


def format_minutes(minutes):
    minutes = int(minutes or 0)
    if minutes <= 0:
        return '关闭'
    if minutes % 60 == 0:
        return '%d 小时' % (minutes // 60)
    if minutes > 60:
        return '%d 小时 %d 分' % (minutes // 60, minutes % 60)
    return '%d 分钟' % minutes


def summary_text(result):
    """一行摘要，用于托盘提示与通知"""
    result = result or {}
    delta = int(result.get('delta') or 0)
    parts = ['释放 %s' % format_bytes(delta) if delta > 0 else '可用内存无明显变化']
    counts = result.get('counts') or {}
    if counts.get('partial'):
        parts.append('部分完成 %d 项' % counts['partial'])
    if counts.get('skipped'):
        parts.append('跳过 %d 项' % counts['skipped'])
    if counts.get('failed'):
        parts.append('失败 %d 项' % counts['failed'])
    return ' · '.join(parts)


def time_text(iso_text):
    """把 ISO 时间转成「今天 12:31 / 11-16 09:20」"""
    try:
        moment = datetime.fromisoformat(iso_text)
    except (TypeError, ValueError):
        return ''
    now = datetime.now()
    if moment.date() == now.date():
        return '今天 %s' % moment.strftime('%H:%M')
    return moment.strftime('%m-%d %H:%M')
