"""
键盘按键执行模块
支持按键序列、组合键（ctrl+c）、间隔和循环
"""

import time
import threading
from typing import List, Optional, Callable
from pynput.keyboard import Controller, Key


# 特殊键字符串 → pynput Key 对象
SPECIAL_KEYS = {
    'ctrl': Key.ctrl, 'control': Key.ctrl,
    'shift': Key.shift,
    'alt': Key.alt,
    'tab': Key.tab,
    'enter': Key.enter, 'return': Key.enter,
    'esc': Key.esc, 'escape': Key.esc,
    'space': Key.space,
    'backspace': Key.backspace,
    'delete': Key.delete, 'del': Key.delete,
    'insert': Key.insert,
    'home': Key.home,
    'end': Key.end,
    'pageup': Key.page_up, 'page_up': Key.page_up,
    'pagedown': Key.page_down, 'page_down': Key.page_down,
    'up': Key.up, 'down': Key.down, 'left': Key.left, 'right': Key.right,
    'capslock': Key.caps_lock, 'caps_lock': Key.caps_lock,
    'numlock': Key.num_lock, 'num_lock': Key.num_lock,
    'scrolllock': Key.scroll_lock,
    'printscreen': Key.print_screen, 'print_screen': Key.print_screen, 'prtsc': Key.print_screen,
    'pause': Key.pause,
}
# F1 ~ F12
for _i in range(1, 13):
    SPECIAL_KEYS[f'f{_i}'] = getattr(Key, f'f{_i}')


def parse_key(key_str: str):
    """解析单个按键字符串 → pynput Key 或字符"""
    if not isinstance(key_str, str):
        return None
    s = key_str.strip().lower()
    if not s:
        return None
    if s in SPECIAL_KEYS:
        return SPECIAL_KEYS[s]
    # 普通字符
    return s[0]


def parse_sequence(sequence_str) -> List:
    """
    解析按键序列 → 按键步骤列表
    支持格式:
        "a, b, c, enter"              → [a, b, c, enter]
        "ctrl+c, alt+tab"             → [[ctrl, c], [alt, tab]]
        ["a", "b", ["ctrl", "c"]]     → 直接是列表形式（来自配置）
    组合键: list 表示同时按下的多个键
    """
    result = []
    if isinstance(sequence_str, list):
        for item in sequence_str:
            if isinstance(item, list):
                combo = [parse_key(k) for k in item]
                combo = [k for k in combo if k is not None]
                if combo:
                    result.append(combo)
            else:
                k = parse_key(item)
                if k is not None:
                    result.append(k)
        return result

    # 字符串形式
    steps = [s.strip() for s in sequence_str.split(',') if s.strip()]
    for step in steps:
        if '+' in step:
            parts = [p.strip() for p in step.split('+') if p.strip()]
            combo = [parse_key(p) for p in parts]
            combo = [k for k in combo if k is not None]
            if combo:
                result.append(combo)
        else:
            k = parse_key(step)
            if k is not None:
                result.append(k)
    return result


def key_to_str(key) -> str:
    """把 pynput Key 对象转成可显示的字符串（反向映射）"""
    if key is None:
        return ''
    # 反向查 SPECIAL_KEYS
    for name, obj in SPECIAL_KEYS.items():
        if obj == key:
            return name
    # 普通字符
    if isinstance(key, str):
        return key
    # KeyCode
    if hasattr(key, 'char') and key.char:
        return key.char.lower()
    if hasattr(key, 'name') and key.name:
        return key.name.lower()
    return str(key)


class KeyboardPlayer:
    """按键序列执行器"""

    def __init__(self):
        self.keyboard = Controller()
        self._is_running = False
        self._thread: Optional[threading.Thread] = None

    @property
    def is_running(self) -> bool:
        return self._is_running

    def execute(self, sequence: List, interval_ms: int = 50, repeat: int = 1,
                on_complete: Optional[Callable] = None, async_exec: bool = True) -> bool:
        """
        执行按键序列
        :param sequence:    parse_sequence 返回的步骤列表
        :param interval_ms: 每步之间的间隔（毫秒）
        :param repeat:      循环次数，0 表示无限
        :param on_complete: 全部执行完毕后的回调
        :param async_exec:  True 后台线程执行，False 阻塞当前线程
        """
        if self._is_running:
            return False
        if not sequence:
            return False

        def _run():
            try:
                self._is_running = True
                count = 0
                while True:
                    if not self._is_running:
                        break
                    if repeat > 0 and count >= repeat:
                        break
                    count += 1
                    for step in sequence:
                        if not self._is_running:
                            break
                        try:
                            if isinstance(step, list):
                                # 组合键
                                for k in step:
                                    self.keyboard.press(k)
                                for k in reversed(step):
                                    self.keyboard.release(k)
                            else:
                                self.keyboard.press(step)
                                self.keyboard.release(step)
                        except Exception as e:
                            print(f"按键错误: {e}")
                        time.sleep(interval_ms / 1000.0)
            finally:
                self._is_running = False
                if on_complete:
                    try:
                        on_complete()
                    except Exception as e:
                        print(f"回调错误: {e}")

        if async_exec:
            self._thread = threading.Thread(target=_run, daemon=True)
            self._thread.start()
        else:
            _run()
        return True

    def stop(self):
        self._is_running = False
