"""
鼠标连点器核心模块
提供鼠标连点功能和控制接口
"""

from pynput.mouse import Button, Controller
from pynput import keyboard
import time
import threading
from typing import Callable, Optional


class MouseClicker:
    """鼠标连点器核心类"""
    
    def __init__(self):
        self.mouse = Controller()
        self.is_running = False
        self.click_interval = 0.1  # 默认100毫秒间隔
        self.click_button = Button.left  # 默认左键
        self.click_count = 0  # 已点击次数
        self.max_clicks = None  # 最大点击次数，None表示无限
        self.click_thread = None
        self.status_callback: Optional[Callable] = None  # 状态更新回调
        
    def start_clicking(self):
        """开始连点"""
        if self.is_running:
            return False
        
        self.is_running = True
        self.click_count = 0
        self.click_thread = threading.Thread(target=self._click_loop, daemon=True)
        self.click_thread.start()
        self._update_status("运行中")
        return True
        
    def stop_clicking(self):
        """停止连点"""
        if not self.is_running:
            return False
        
        self.is_running = False
        self._update_status("已停止")
        return True
        
    def _click_loop(self):
        """连点循环（在独立线程中运行）"""
        while self.is_running:
            # 检查是否达到最大点击次数
            if self.max_clicks is not None and self.click_count >= self.max_clicks:
                self.is_running = False
                self._update_status("已完成")
                break
            
            try:
                self.mouse.click(self.click_button)
                self.click_count += 1
                self._update_status("运行中")
            except Exception as e:
                print(f"点击出错: {e}")
                break
            
            time.sleep(self.click_interval)
    
    def set_interval(self, seconds: float):
        """设置点击间隔（秒）"""
        if seconds > 0:
            self.click_interval = seconds
    
    def set_button(self, button: str):
        """设置点击按钮（'left'/'right'/'middle'）"""
        button_map = {
            'left': Button.left,
            'right': Button.right,
            'middle': Button.middle
        }
        if button.lower() in button_map:
            self.click_button = button_map[button.lower()]
    
    def reset_count(self):
        """重置点击计数"""
        self.click_count = 0
    
    def set_max_clicks(self, count: Optional[int]):
        """设置最大点击次数（None表示无限）"""
        self.max_clicks = count if count and count > 0 else None
    
    def set_status_callback(self, callback: Callable):
        """设置状态更新回调函数"""
        self.status_callback = callback
    
    def _update_status(self, status: str):
        """更新状态并调用回调"""
        if self.status_callback:
            self.status_callback(status, self.click_count)
    
    def get_status(self):
        """获取当前状态"""
        return {
            'is_running': self.is_running,
            'click_count': self.click_count,
            'interval': self.click_interval,
            'button': 'left' if self.click_button == Button.left else 'right' if self.click_button == Button.right else 'middle'
        }


class HotkeyManager:
    """热键管理器 — 支持鼠标连点热键 + 键盘映射热键"""

    # 常用特殊键 → 字符串名（用于触发键匹配）
    _SPECIAL_NAMES = {}
    for _k in ['f1','f2','f3','f4','f5','f6','f7','f8','f9','f10','f11','f12',
               'space','enter','esc','tab','backspace','delete','home','end',
               'page_up','page_down','up','down','left','right','pause']:
        try:
            _SPECIAL_NAMES[getattr(keyboard.Key, _k)] = _k.replace('_', '')
        except AttributeError:
            pass

    def __init__(self, toggle_callback: Callable, stop_callback: Optional[Callable] = None,
                 key_mappings: Optional[list] = None,
                 on_key_mapping: Optional[Callable] = None):
        """
        :param toggle_callback:   F8 开始/停止鼠标连点
        :param stop_callback:     F9 紧急停止
        :param key_mappings:      [{"triggers": ["f6"], "sequence": [...], ...}, ...]
        :param on_key_mapping:    触发键盘映射时的回调 callback(mapping)
        """
        self.toggle_callback = toggle_callback
        self.stop_callback = stop_callback
        self.key_mappings: list = key_mappings or []
        self.on_key_mapping = on_key_mapping
        self.listener = None
        self.is_enabled = True

    def set_key_mappings(self, mappings: list):
        self.key_mappings = mappings or []

    def start(self):
        if self.listener is None:
            self.listener = keyboard.Listener(on_press=self._on_press)
            self.listener.start()

    def stop(self):
        if self.listener:
            self.listener.stop()
            self.listener = None

    @classmethod
    def key_to_name(cls, key) -> str:
        """pynput key → 小写字符串名（'f6', 'a', 'space' 等）"""
        if key in cls._SPECIAL_NAMES:
            return cls._SPECIAL_NAMES[key]
        # KeyCode（普通字符）
        try:
            if key.char:
                return key.char.lower()
        except AttributeError:
            pass
        # 其他特殊键
        if hasattr(key, 'name') and key.name:
            return key.name.lower().replace('_', '')
        return ''

    def _on_press(self, key):
        if not self.is_enabled:
            return

        try:
            name = self.key_to_name(key)
            if name and self.on_key_mapping:
                # 遍历所有映射，只要 name 在 triggers 列表里且已启用 → 触发
                for mapping in self.key_mappings:
                    if mapping.get('enabled', True) and name in mapping.get('triggers', []):
                        self.on_key_mapping(mapping)
        except Exception:
            pass

        # 鼠标连点热键
        try:
            if key == keyboard.Key.f8:
                self.toggle_callback()
            elif self.stop_callback and key == keyboard.Key.f9:
                self.stop_callback()
        except AttributeError:
            pass

    def set_enabled(self, enabled: bool):
        self.is_enabled = enabled

