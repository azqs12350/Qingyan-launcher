"""
配置管理模块
用于保存和加载用户设置
"""

import json
import os
from typing import Dict, Any


class ConfigManager:
    """配置管理器"""
    
    def __init__(self, config_file: str = 'config.json'):
        self.config_file = config_file
        self.default_config = {
            'click_interval': 100,  # 毫秒
            'click_button': 'left',  # left/right/middle
            'max_clicks': 0,  # 0表示无限
            'window_position': None,  # [x, y]
            'window_size': None,  # [width, height]
            'hotkey_enabled': True,
            'key_mappings': []  # [{"triggers": ["f6","1"], "sequence": [...], "interval_ms": 50, "repeat": 0, "enabled": true}, ...]
        }
        self.config = self.load_config()
    
    def load_config(self) -> Dict[str, Any]:
        """加载配置文件"""
        if os.path.exists(self.config_file):
            try:
                with open(self.config_file, 'r', encoding='utf-8') as f:
                    config = json.load(f)
                    # 合并默认配置，确保所有键都存在
                    merged_config = self.default_config.copy()
                    merged_config.update(config)
                    # 兼容旧格式：dict 转为 list
                    km = merged_config.get('key_mappings')
                    if isinstance(km, dict):
                        merged_config['key_mappings'] = [
                            {'triggers': [k], **v} for k, v in km.items()
                        ]
                    return merged_config
            except Exception as e:
                print(f"加载配置失败: {e}")
                return self.default_config.copy()
        else:
            return self.default_config.copy()
    
    def save_config(self):
        """保存配置文件"""
        try:
            with open(self.config_file, 'w', encoding='utf-8') as f:
                json.dump(self.config, f, indent=4, ensure_ascii=False)
            return True
        except Exception as e:
            print(f"保存配置失败: {e}")
            return False
    
    def get(self, key: str, default=None):
        """获取配置项"""
        return self.config.get(key, default)
    
    def set(self, key: str, value: Any):
        """设置配置项"""
        self.config[key] = value
    
    def save_window_geometry(self, x: int, y: int, width: int, height: int):
        """保存窗口位置和大小"""
        self.set('window_position', [x, y])
        self.set('window_size', [width, height])
        self.save_config()
    
    def get_window_geometry(self):
        """获取窗口位置和大小"""
        position = self.get('window_position')
        size = self.get('window_size')
        return position, size

