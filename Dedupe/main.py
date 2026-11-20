"""
图片去重工具 - 主程序
"""
import os
import threading
import json
import datetime
import subprocess
import platform
from pathlib import Path
import tkinter.filedialog as filedialog
from typing import Dict, List

import customtkinter as ctk
from PIL import Image

from duplicate_detector import DuplicateDetector
from video_detector import VideoDuplicateDetector
from empty_folder_detector import EmptyFolderDetector
from file_detector import FileDuplicateDetector
from extensions import normalize_extensions
from utils import format_file_size, get_file_size, safe_delete_file, get_file_info


# 配置文件路径
CONFIG_FILE = "config.json"
LOG_FILE = "analysis_log.txt"

# 外观：对齐清砚启动器「夜幕」色板
THEME_FILE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "qingyan_theme.json")
PRIMARY_BG = "#F2F3F7"
PRIMARY_HOVER = "#E7E8EE"
PRIMARY_TEXT = "#14161B"
TEXT_MUTED = "#70747F"
TEXT_SOFT = "#A3A7B3"
SURFACE = "#1F2129"
SURFACE_HOVER = "#2C2F38"
DANGER_BG = "#3A2427"
DANGER_HOVER = "#4A2C30"
DANGER_TEXT = "#FF9D9D"
DANGER_BORDER = "#663B41"
SUCCESS_TEXT = "#8FE0A8"

# 固定使用深色外观，主题色由 qingyan_theme.json 提供
ctk.set_appearance_mode("dark")
ctk.set_default_color_theme(THEME_FILE)


class DuplicateRemoverApp(ctk.CTk):
    """图片去重应用主窗口"""
    
    def __init__(self):
        super().__init__()
        
        self.title("重复检测")
        
        # 加载窗口位置和大小
        window_geometry = self.load_window_geometry()
        if window_geometry:
            self.geometry(window_geometry)
        else:
            # 默认居中显示
            self.geometry("1200x800")
            self.center_window()
        
        self.minsize(1000, 600)
        
        # 绑定窗口关闭事件，保存位置
        self.protocol("WM_DELETE_WINDOW", self.on_closing)
        
        # 状态变量
        self.selected_directory = ""
        self.selected_directories = []  # 多文件夹列表
        self.multi_folder_mode = False  # 是否启用多文件夹模式
        self.duplicate_groups = {}
        self.selected_files = set()
        self.empty_folders = []  # 空文件夹列表
        self.is_scanning = False
        self.scan_mode = "image"  # "image", "video", "empty_folder" 或 "file"
        
        # 文件类型配置
        self.image_extensions = None  # 将在load_config中加载
        self.video_extensions = None  # 将在load_config中加载
        
        # 文件项引用映射（用于快速更新UI）
        self.file_item_widgets = {}  # file_path -> widget_frame
        self.group_item_widgets = {}  # representative -> group_frame
        
        # 性能优化：分批显示相关
        self.display_batch_size = 50  # 默认每次显示50个项目（可在配置文件中修改）
        self.displayed_items = 0  # 已显示的项目数
        self.all_groups_data = []  # 存储所有组数据（用于分批显示）
        self.load_more_btn = None  # "加载更多"按钮
        
        # 加载配置
        self.load_config()
        
        # 创建UI
        self.create_widgets()
        
    def create_widgets(self):
        """创建UI组件"""
        # 主容器（透明，让窗口底色透出）
        main_container = ctk.CTkFrame(self, fg_color="transparent", corner_radius=0, border_width=0)
        main_container.pack(fill="both", expand=True, padx=18, pady=16)
        
        # 页头
        header = ctk.CTkFrame(main_container, fg_color="transparent", corner_radius=0, border_width=0)
        header.pack(fill="x", padx=4, pady=(0, 10))
        ctk.CTkLabel(header, text="重复检测",
                     font=ctk.CTkFont(size=20, weight="bold"), anchor="w").pack(anchor="w")
        ctk.CTkLabel(header, text="扫描重复图片、重复视频、重复文件与空文件夹",
                     font=ctk.CTkFont(size=11), text_color=TEXT_MUTED,
                     anchor="w").pack(anchor="w", pady=(2, 0))
        
        # 顶部控制卡片
        control_frame = ctk.CTkFrame(main_container)
        control_frame.pack(fill="x", padx=0, pady=(0, 12))
        
        # 支持格式显示（从配置读取）
        formats_text = self.get_formats_text() if hasattr(self, 'image_extensions') else "支持格式:图片(JPG/PNG/BMP/GIF/WEBP/TIFF) | 视频(MP4/AVI/MOV/MKV/FLV/WMV/WEBM/M4V/3GP)"
        self.formats_label = ctk.CTkLabel(control_frame, 
                                     text=formats_text, 
                                     font=ctk.CTkFont(size=10), 
                                     text_color=TEXT_MUTED,
                                     anchor="w")
        self.formats_label.pack(fill="x", padx=16, pady=(12, 2))
        
        # 目录选择区域
        dir_frame = ctk.CTkFrame(control_frame, fg_color="transparent", corner_radius=0, border_width=0)
        dir_frame.pack(fill="x", padx=16, pady=6)
        
        ctk.CTkLabel(dir_frame, text="选择文件夹",
                     font=ctk.CTkFont(size=12), text_color=TEXT_SOFT).pack(side="left", padx=(0, 10))
        
        self.dir_entry = ctk.CTkEntry(dir_frame, width=400)
        self.dir_entry.pack(side="left", padx=(0, 8), fill="x", expand=True)
        
        self.browse_btn = ctk.CTkButton(dir_frame, text="浏览", command=self.browse_directory,
                                        width=88, height=32)
        self.browse_btn.pack(side="left", padx=0)
        
        # 多文件夹模式复选框
        self.multi_folder_var = ctk.BooleanVar(value=False)
        self.multi_folder_check = ctk.CTkCheckBox(dir_frame, text="多文件夹", 
                                                 variable=self.multi_folder_var,
                                                 command=self.toggle_multi_folder_mode,
                                                 font=ctk.CTkFont(size=11),
                                                 text_color=TEXT_SOFT)
        self.multi_folder_check.pack(side="left", padx=(12, 0))
        
        # 扫描选项
        options_frame = ctk.CTkFrame(control_frame, fg_color="transparent", corner_radius=0, border_width=0)
        options_frame.pack(fill="x", padx=16, pady=4)
        
        ctk.CTkLabel(options_frame, text="相似度阈值",
                     font=ctk.CTkFont(size=12), text_color=TEXT_SOFT).pack(side="left", padx=(0, 10))
        self.similarity_slider = ctk.CTkSlider(options_frame, from_=0, to=10, number_of_steps=10, width=200)
        
        # 应用保存的相似度阈值（如果有）
        saved_threshold = getattr(self, '_saved_similarity_threshold', 5)
        self.similarity_slider.set(saved_threshold)
        self.similarity_slider.pack(side="left", padx=(0, 10))
        
        self.similarity_label = ctk.CTkLabel(options_frame, text=str(int(saved_threshold)),
                                             font=ctk.CTkFont(size=12), text_color=TEXT_SOFT)
        self.similarity_label.pack(side="left", padx=(0, 6))
        self.similarity_slider.configure(command=lambda value: [self.update_similarity_label(value), self.save_config()])
        
        self.recursive_var = ctk.BooleanVar(value=True)
        self.recursive_check = ctk.CTkCheckBox(options_frame, text="递归扫描子目录", variable=self.recursive_var,
                                               font=ctk.CTkFont(size=11), text_color=TEXT_SOFT)
        self.recursive_check.pack(side="left", padx=(24, 0))
        
        # 扫描按钮区域
        scan_buttons_frame = ctk.CTkFrame(control_frame, fg_color="transparent", corner_radius=0, border_width=0)
        scan_buttons_frame.pack(fill="x", padx=16, pady=(8, 6))
        
        self.scan_image_btn = ctk.CTkButton(scan_buttons_frame, text="图片扫描", command=lambda: self.start_scan("image"), 
                                           font=ctk.CTkFont(size=12, weight="bold"), 
                                           height=34, width=118,
                                           fg_color=PRIMARY_BG, hover_color=PRIMARY_HOVER,
                                           text_color=PRIMARY_TEXT, border_width=0)
        self.scan_image_btn.pack(side="left", padx=(0, 8))
        
        self.scan_video_btn = ctk.CTkButton(scan_buttons_frame, text="视频扫描", command=lambda: self.start_scan("video"), 
                                           font=ctk.CTkFont(size=12, weight="bold"), 
                                           height=34, width=118)
        self.scan_video_btn.pack(side="left", padx=(0, 8))
        
        self.scan_empty_folder_btn = ctk.CTkButton(scan_buttons_frame, text="空文件夹扫描", command=lambda: self.start_scan("empty_folder"), 
                                                   font=ctk.CTkFont(size=12, weight="bold"), 
                                                   height=34, width=118)
        self.scan_empty_folder_btn.pack(side="left", padx=(0, 8))
        
        self.scan_file_btn = ctk.CTkButton(scan_buttons_frame, text="重复文件扫描", command=lambda: self.start_scan("file"), 
                                          font=ctk.CTkFont(size=12, weight="bold"), 
                                          height=34, width=118)
        self.scan_file_btn.pack(side="left", padx=0)
        
        # 进度条
        self.progress_bar = ctk.CTkProgressBar(control_frame, height=6)
        self.progress_bar.pack(fill="x", padx=16, pady=(2, 8))
        self.progress_bar.set(0)
        
        # 状态标签
        self.status_label = ctk.CTkLabel(control_frame, text="就绪", font=ctk.CTkFont(size=11),
                                         text_color=TEXT_MUTED, anchor="w")
        self.status_label.pack(fill="x", padx=16, pady=(0, 12))
        
        # 结果区域（使用Notebook）
        self.notebook = ctk.CTkTabview(main_container)
        self.notebook.pack(fill="both", expand=True, padx=0, pady=0)
        
        # 重复文件列表标签页
        self.duplicates_tab = self.notebook.add("重复文件")
        self.create_duplicates_tab()
        
        # 统计信息标签页
        self.stats_tab = self.notebook.add("统计信息")
        self.create_stats_tab()
        
        # 分析日志标签页
        self.log_tab = self.notebook.add("分析日志")
        self.create_log_tab()
        
    def create_duplicates_tab(self):
        """创建重复文件列表标签页"""
        # 顶部操作栏
        action_frame = ctk.CTkFrame(self.duplicates_tab, fg_color="transparent", corner_radius=0, border_width=0)
        action_frame.pack(fill="x", padx=8, pady=(8, 4))
        
        self.select_all_btn = ctk.CTkButton(action_frame, text="全选", command=self.select_all_duplicates,
                                            width=90, height=30)
        self.select_all_btn.pack(side="left", padx=(0, 8))
        
        self.deselect_all_btn = ctk.CTkButton(action_frame, text="全不选", command=self.deselect_all_duplicates,
                                              width=90, height=30)
        self.deselect_all_btn.pack(side="left", padx=(0, 8))
        
        self.delete_selected_btn = ctk.CTkButton(action_frame, text="删除选中", command=self.delete_selected_files,
                                                 fg_color=DANGER_BG, hover_color=DANGER_HOVER,
                                                 text_color=DANGER_TEXT, border_color=DANGER_BORDER,
                                                 width=110, height=30)
        self.delete_selected_btn.pack(side="left", padx=(0, 8))
        
        self.selected_count_label = ctk.CTkLabel(action_frame, text="已选择: 0 个文件",
                                                 font=ctk.CTkFont(size=11), text_color=TEXT_MUTED)
        self.selected_count_label.pack(side="left", padx=(10, 0))
        
        # 滚动框架
        scroll_frame = ctk.CTkScrollableFrame(self.duplicates_tab, fg_color="transparent",
                                              corner_radius=0, border_width=0)
        scroll_frame.pack(fill="both", expand=True, padx=8, pady=(2, 8))
        self.duplicates_scroll_frame = scroll_frame
        
    def create_stats_tab(self):
        """创建统计信息标签页"""
        self.stats_text = ctk.CTkTextbox(self.stats_tab, font=ctk.CTkFont(size=12))
        self.stats_text.pack(fill="both", expand=True, padx=10, pady=10)
    
    def create_log_tab(self):
        """创建分析日志标签页"""
        # 日志显示区域
        log_frame = ctk.CTkFrame(self.log_tab, fg_color="transparent", corner_radius=0, border_width=0)
        log_frame.pack(fill="both", expand=True, padx=8, pady=8)
        
        # 日志操作按钮
        log_buttons_frame = ctk.CTkFrame(log_frame, fg_color="transparent", corner_radius=0, border_width=0)
        log_buttons_frame.pack(fill="x", pady=(0, 8))
        
        ctk.CTkButton(log_buttons_frame, text="清空日志", command=self.clear_log, 
                     width=90, height=30).pack(side="left", padx=(0, 8))
        ctk.CTkButton(log_buttons_frame, text="保存日志", command=self.save_log, 
                     width=90, height=30).pack(side="left", padx=(0, 8))
        ctk.CTkButton(log_buttons_frame, text="刷新", command=self.refresh_log, 
                     width=90, height=30).pack(side="left", padx=0)
        
        self.log_text = ctk.CTkTextbox(log_frame, font=ctk.CTkFont(size=11))
        self.log_text.pack(fill="both", expand=True)
        
        # 加载已有日志
        self.load_log()
        
    def update_similarity_label(self, value):
        """更新相似度标签"""
        self.similarity_label.configure(text=str(int(value)))
        
    def center_window(self):
        """居中显示窗口"""
        self.update_idletasks()
        width = self.winfo_width()
        height = self.winfo_height()
        x = (self.winfo_screenwidth() // 2) - (width // 2)
        y = (self.winfo_screenheight() // 2) - (height // 2)
        self.geometry(f"{width}x{height}+{x}+{y}")
    
    def load_window_geometry(self):
        """加载窗口位置和大小"""
        try:
            if os.path.exists(CONFIG_FILE):
                with open(CONFIG_FILE, 'r', encoding='utf-8') as f:
                    config = json.load(f)
                    return config.get('window_geometry', None)
        except Exception as e:
            print(f"加载窗口位置失败: {e}")
        return None
    
    def save_window_geometry(self):
        """保存窗口位置和大小"""
        try:
            geometry = self.geometry()
            config = {}
            if os.path.exists(CONFIG_FILE):
                with open(CONFIG_FILE, 'r', encoding='utf-8') as f:
                    config = json.load(f)
            config['window_geometry'] = geometry
            with open(CONFIG_FILE, 'w', encoding='utf-8') as f:
                json.dump(config, f, ensure_ascii=False, indent=2)
        except Exception as e:
            print(f"保存窗口位置失败: {e}")
    
    def on_closing(self):
        """窗口关闭时保存位置"""
        self.save_window_geometry()
        self.destroy()
    
    def load_config(self):
        """加载配置文件"""
        try:
            if os.path.exists(CONFIG_FILE):
                with open(CONFIG_FILE, 'r', encoding='utf-8') as f:
                    config = json.load(f)
                    self.selected_directory = config.get('last_directory', '')
                    
                    # 加载批量显示大小配置
                    batch_size = config.get('display_batch_size', 50)
                    if isinstance(batch_size, int) and 10 <= batch_size <= 500:
                        self.display_batch_size = batch_size
                    else:
                        self.display_batch_size = 50  # 默认值
                    
                    # 加载相似度阈值配置（保存到变量，UI创建后应用）
                    similarity_threshold = config.get('similarity_threshold', 5)
                    if isinstance(similarity_threshold, (int, float)) and 0 <= similarity_threshold <= 10:
                        # 保存到实例变量，UI创建后会自动应用
                        self._saved_similarity_threshold = similarity_threshold
                    else:
                        self._saved_similarity_threshold = 5
                    
                    # 加载文件类型配置
                    file_types = config.get('file_types', {})
                    if file_types:
                        image_exts = file_types.get('image_extensions', [])
                        video_exts = file_types.get('video_extensions', [])
                        if image_exts and isinstance(image_exts, list):
                            self.image_extensions = normalize_extensions(image_exts)
                        if video_exts and isinstance(video_exts, list):
                            self.video_extensions = normalize_extensions(video_exts)
        except Exception as e:
            print(f"加载配置失败: {e}")
    
    def save_config(self):
        """保存配置文件"""
        try:
            config = {}
            if os.path.exists(CONFIG_FILE):
                try:
                    with open(CONFIG_FILE, 'r', encoding='utf-8') as f:
                        config = json.load(f)
                except:
                    pass
            
            config['last_directory'] = self.selected_directory
            config['display_batch_size'] = self.display_batch_size  # 保存批量显示大小
            config['similarity_threshold'] = int(self.similarity_slider.get())  # 保存相似度阈值
            # 窗口位置在关闭时保存，这里不重复保存
            
            with open(CONFIG_FILE, 'w', encoding='utf-8') as f:
                json.dump(config, f, ensure_ascii=False, indent=2)
        except Exception as e:
            print(f"保存配置失败: {e}")
    
    def get_formats_text(self):
        """获取格式文本（从配置读取）"""
        try:
            image_exts = self.image_extensions if self.image_extensions else {'.jpg', '.jpeg', '.png', '.bmp', '.gif', '.webp', '.tiff', '.tif'}
            video_exts = self.video_extensions if self.video_extensions else {'.mp4', '.avi', '.mov', '.mkv', '.flv', '.wmv', '.webm', '.m4v', '.3gp'}
            
            # 确保是集合类型
            if not isinstance(image_exts, (set, list)):
                image_exts = {'.jpg', '.jpeg', '.png', '.bmp', '.gif', '.webp', '.tiff', '.tif'}
            if not isinstance(video_exts, (set, list)):
                video_exts = {'.mp4', '.avi', '.mov', '.mkv', '.flv', '.wmv', '.webm', '.m4v', '.3gp'}
            
            # 转换为列表并排序
            image_list = sorted(list(image_exts))[:10]
            video_list = sorted(list(video_exts))[:10]
            
            # 格式化显示
            if image_list:
                image_str = "/".join([ext[1:].upper() if ext.startswith('.') else ext.upper() for ext in image_list])
                if len(image_exts) > 10:
                    image_str += "..."
            else:
                image_str = "JPG/PNG/BMP"
            
            if video_list:
                video_str = "/".join([ext[1:].upper() if ext.startswith('.') else ext.upper() for ext in video_list])
                if len(video_exts) > 10:
                    video_str += "..."
            else:
                video_str = "MP4/AVI/MOV"
            
            return f"支持格式:图片({image_str}) | 视频({video_str})"
        except Exception as e:
            # 如果出错，返回默认格式
            print(f"获取格式文本失败: {e}")
            return "支持格式:图片(JPG/PNG/BMP/GIF/WEBP/TIFF) | 视频(MP4/AVI/MOV/MKV/FLV/WMV/WEBM/M4V/3GP)"
    
    def browse_directory(self):
        """浏览文件夹（支持单文件夹和多文件夹）"""
        if self.multi_folder_mode:
            # 多文件夹模式：显示自定义对话框
            self.show_multi_folder_dialog()
        else:
            # 单文件夹模式
            initialdir = self.selected_directory if self.selected_directory and os.path.isdir(self.selected_directory) else os.getcwd()
            directory = filedialog.askdirectory(title="选择要扫描的文件夹", initialdir=initialdir)
            if directory:
                self.dir_entry.delete(0, "end")
                self.dir_entry.insert(0, directory)
                self.selected_directory = directory
                self.selected_directories = [directory]
                self.save_config()
    
    def show_multi_folder_dialog(self):
        """显示多文件夹选择对话框"""
        try:
            dialog = ctk.CTkToplevel(self)
            dialog.title("选择多个文件夹")
            dialog.geometry("600x500")
            dialog.transient(self)
            dialog.grab_set()
            
            # 文件夹列表框架
            list_frame = ctk.CTkFrame(dialog)
            list_frame.pack(fill="both", expand=True, padx=16, pady=12)
            
            ctk.CTkLabel(list_frame, text="已选择的文件夹:", font=ctk.CTkFont(size=12, weight="bold")).pack(anchor="w", padx=12, pady=(10, 6))
            
            # 文件夹列表（使用Textbox显示）
            folders_text = ctk.CTkTextbox(list_frame, height=300)
            folders_text.pack(fill="both", expand=True, padx=12, pady=(0, 8))
            
            # 更新文件夹列表显示
            def update_folders_display():
                folders_text.delete("1.0", "end")
                if self.selected_directories:
                    for i, folder in enumerate(self.selected_directories, 1):
                        folders_text.insert("end", f"{i}. {folder}\n")
                else:
                    folders_text.insert("1.0", "（暂无选择的文件夹）\n")
            
            update_folders_display()
            
            # 按钮框架
            buttons_frame = ctk.CTkFrame(dialog, fg_color="transparent", corner_radius=0, border_width=0)
            buttons_frame.pack(fill="x", padx=16, pady=(0, 14))
            
            def add_folder():
                initialdir = self.selected_directory if self.selected_directory and os.path.isdir(self.selected_directory) else os.getcwd()
                directory = filedialog.askdirectory(title="选择文件夹", initialdir=initialdir)
                if directory and directory not in self.selected_directories:
                    self.selected_directories.append(directory)
                    update_folders_display()
                    # 更新默认目录
                    self.selected_directory = directory
            
            def remove_selected():
                # 获取选中的文本行
                try:
                    selection = folders_text.tag_ranges("sel")
                    if selection:
                        start_line = folders_text.index(selection[0]).split(".")[0]
                        idx = int(start_line) - 1
                        if 0 <= idx < len(self.selected_directories):
                            self.selected_directories.pop(idx)
                            update_folders_display()
                except:
                    pass
            
            def clear_all():
                self.selected_directories.clear()
                update_folders_display()
            
            def confirm():
                if self.selected_directories:
                    # 更新显示
                    dirs_text = "; ".join(self.selected_directories)
                    if len(dirs_text) > 100:
                        dirs_text = dirs_text[:100] + "..."
                    self.dir_entry.delete(0, "end")
                    self.dir_entry.insert(0, dirs_text)
                    # 保存第一个作为默认目录
                    self.selected_directory = self.selected_directories[0]
                    self.save_config()
                    dialog.destroy()
                else:
                    self.show_message("提示", "请至少选择一个文件夹！")
            
            def cancel():
                dialog.destroy()
            
            ctk.CTkButton(buttons_frame, text="添加文件夹", command=add_folder, width=100).pack(side="left", padx=(0, 8))
            ctk.CTkButton(buttons_frame, text="移除选中", command=remove_selected, width=100).pack(side="left", padx=(0, 8))
            ctk.CTkButton(buttons_frame, text="清空", command=clear_all, width=80).pack(side="left", padx=0)
            ctk.CTkButton(buttons_frame, text="确定", command=confirm, width=100,
                          fg_color=PRIMARY_BG, hover_color=PRIMARY_HOVER,
                          text_color=PRIMARY_TEXT, border_width=0).pack(side="right", padx=(8, 0))
            ctk.CTkButton(buttons_frame, text="取消", command=cancel, width=100).pack(side="right", padx=0)
            
            # 在窗口创建后居中
            dialog.update_idletasks()
            self.center_dialog(dialog, 600, 500)
            
        except Exception as e:
            import traceback
            error_msg = f"创建对话框失败: {str(e)}\n{traceback.format_exc()}"
            self.show_message("错误", error_msg)
            print(error_msg)
    
    def toggle_multi_folder_mode(self):
        """切换多文件夹模式"""
        self.multi_folder_mode = self.multi_folder_var.get()
        # 切换模式时清空选择
        self.dir_entry.delete(0, "end")
        if self.multi_folder_mode:
            self.selected_directories = []
        else:
            if self.selected_directory:
                self.dir_entry.insert(0, self.selected_directory)
                self.selected_directories = [self.selected_directory]
            
    def start_scan(self, mode: str = "image"):
        """
        开始扫描（支持单文件夹和多文件夹）
        
        Args:
            mode: 扫描模式，"image", "video", "file" 或 "empty_folder"
        """
        if self.is_scanning:
            return
        
        # 确定要扫描的文件夹列表
        if self.multi_folder_mode:
            # 多文件夹模式
            if not self.selected_directories:
                self.show_message("提示", "请先选择要扫描的文件夹！")
                return
            
            # 验证所有文件夹
            valid_dirs = []
            for directory in self.selected_directories:
                if os.path.isdir(directory):
                    valid_dirs.append(directory)
                else:
                    self.show_message("警告", f"文件夹不存在或无效: {directory}")
            
            if not valid_dirs:
                self.show_message("错误", "没有有效的文件夹可以扫描！")
                return
            
            directories = valid_dirs
        else:
            # 单文件夹模式
            directory = self.dir_entry.get().strip()
            if not directory:
                self.show_message("提示", "请先选择要扫描的文件夹！")
                return
            
            if not os.path.isdir(directory):
                self.show_message("错误", "选择的路径不是有效的文件夹！")
                return
            
            directories = [directory]
        
        self.is_scanning = True
        self.scan_mode = mode
        
        # 禁用按钮
        self.scan_image_btn.configure(state="disabled")
        self.scan_video_btn.configure(state="disabled")
        self.scan_empty_folder_btn.configure(state="disabled")
        self.scan_file_btn.configure(state="disabled")
        
        self.progress_bar.set(0)
        if mode == "image":
            mode_text = "图片"
        elif mode == "video":
            mode_text = "视频"
        elif mode == "file":
            mode_text = "重复文件"
        else:
            mode_text = "空文件夹"
        self.status_label.configure(text=f"正在扫描{mode_text}...")
        self.duplicate_groups = {}
        self.selected_files.clear()
        self.empty_folders = []
        
        # 清空结果显示（优化：完全清空并重置状态）
        try:
            # 先销毁所有子组件
            for widget in list(self.duplicates_scroll_frame.winfo_children()):
                try:
                    widget.destroy()
                except:
                    pass
            # 强制更新，确保UI完全清空
            self.duplicates_scroll_frame.update()
        except Exception as e:
            print(f"清空显示失败: {e}")
        
        # 清空统计文本
        self.stats_text.delete("1.0", "end")
        
        # 重置显示状态
        self.displayed_items = 0
        self.all_groups_data = []
        
        # 销毁"加载更多"按钮
        if self.load_more_btn:
            try:
                self.load_more_btn.destroy()
            except:
                pass
            self.load_more_btn = None
        
        # 重置进度条和状态
        self.progress_bar.set(0)
        self.update_selected_count()
        
        # 在新线程中执行扫描
        if mode == "image":
            thread = threading.Thread(target=self.scan_image_duplicates, args=(directories,), daemon=True)
        elif mode == "video":
            thread = threading.Thread(target=self.scan_video_duplicates, args=(directories,), daemon=True)
        elif mode == "file":
            thread = threading.Thread(target=self.scan_file_duplicates, args=(directories,), daemon=True)
        else:  # empty_folder
            thread = threading.Thread(target=self.scan_empty_folders, args=(directories,), daemon=True)
        thread.start()
        
    def scan_image_duplicates(self, directories):
        """扫描重复图片（在后台线程执行，支持多文件夹）"""
        try:
            # 创建检测器（使用配置的文件类型）
            detector = DuplicateDetector(hash_size=8, hashfunc='phash', 
                                       image_extensions=self.image_extensions)
            
            # 获取相似度阈值
            threshold = int(self.similarity_slider.get())
            
            # 进度回调
            def progress_callback(current, total, message=""):
                progress = current / total if total > 0 else 0
                self.after(0, lambda: self.progress_bar.set(progress))
                if message:
                    self.after(0, lambda: self.update_status(message))
                else:
                    self.after(0, lambda: self.update_status(f"正在处理: {current}/{total}"))
            
            # 使用模块的完整方法扫描并查找重复（多线程，支持多文件夹）
            duplicates = detector.scan_and_find_duplicates(
                directories,
                recursive=self.recursive_var.get(),
                similarity_threshold=threshold,
                progress_callback=progress_callback,
                max_workers=None  # 自动检测线程数
            )
            
            # 记录日志（如果有重复）
            if duplicates:
                total_files = sum(1 + len(dups) for dups in duplicates.values())
                dirs_str = "; ".join(directories) if isinstance(directories, list) else directories
                self.after(0, lambda: self.log_scan_result("image", dirs_str, total_files, duplicates))
            
            self.duplicate_groups = duplicates
            
            # 更新UI（无论是否有重复都显示结果）
            self.after(0, self.display_results)
            self.after(0, self.scan_complete)
            
            # 如果有重复，默认选中所有重复文件
            if duplicates:
                self.after(0, self.auto_select_duplicates)
            
        except Exception as e:
            import traceback
            error_msg = f"扫描失败: {str(e)}\n{traceback.format_exc()}"
            self.after(0, lambda: self.show_message("错误", error_msg))
            dirs_str = "; ".join(directories) if isinstance(directories, list) else directories
            self.after(0, lambda: self.log_error("image", dirs_str, str(e)))
            self.after(0, self.scan_complete)
    
    def scan_video_duplicates(self, directories):
        """扫描重复视频（在后台线程执行，支持多文件夹）"""
        try:
            # 创建检测器（使用配置的文件类型）
            detector = VideoDuplicateDetector(hash_size=8, frames_per_video=5,
                                             video_extensions=self.video_extensions)
            
            # 获取相似度阈值（转换为0-1范围）
            threshold_slider = int(self.similarity_slider.get())
            similarity_threshold = 0.5 + (threshold_slider / 10) * 0.4  # 0.5-0.9范围
            
            # 进度回调
            def progress_callback(current, total, message=""):
                progress = current / total if total > 0 else 0
                self.after(0, lambda: self.progress_bar.set(progress))
                if message:
                    self.after(0, lambda: self.update_status(message))
                else:
                    self.after(0, lambda: self.update_status(f"正在处理: {current}/{total}"))
            
            # 使用模块的完整方法扫描并查找重复（多线程，支持多文件夹）
            duplicates = detector.scan_and_find_duplicates(
                directories,
                recursive=self.recursive_var.get(),
                similarity_threshold=similarity_threshold,
                progress_callback=progress_callback,
                max_workers=None  # 自动检测线程数
            )
            
            self.duplicate_groups = duplicates
            
            # 记录日志（如果有重复）
            if duplicates:
                total_files = sum(1 + len(dups) for dups in duplicates.values())
                dirs_str = "; ".join(directories) if isinstance(directories, list) else directories
                self.after(0, lambda: self.log_scan_result("video", dirs_str, total_files, duplicates))
            
            # 更新UI（无论是否有重复都显示结果）
            self.after(0, self.display_results)
            self.after(0, self.scan_complete)
            
            # 如果有重复，默认选中所有重复文件
            if duplicates:
                self.after(0, self.auto_select_duplicates)
            
        except Exception as e:
            import traceback
            error_msg = f"扫描失败: {str(e)}\n{traceback.format_exc()}"
            self.after(0, lambda: self.show_message("错误", error_msg))
            dirs_str = "; ".join(directories) if isinstance(directories, list) else directories
            self.after(0, lambda: self.log_error("video", dirs_str, str(e)))
            self.after(0, self.scan_complete)
            
    def scan_complete(self):
        """扫描完成"""
        self.is_scanning = False
        self.scan_image_btn.configure(state="normal")
        self.scan_video_btn.configure(state="normal")
        self.scan_empty_folder_btn.configure(state="normal")
        self.scan_file_btn.configure(state="normal")
        self.progress_bar.set(1.0)
    
    def scan_empty_folders(self, directories):
        """扫描空文件夹（在后台线程执行，支持多文件夹）"""
        try:
            # 支持单个目录或多个目录
            if isinstance(directories, str):
                directories = [directories]
            
            # 创建检测器
            detector = EmptyFolderDetector()
            
            self.after(0, lambda: self.update_status(f"正在扫描 {len(directories)} 个文件夹中的空文件夹..."))
            
            # 进度回调
            def progress_callback(current, total, current_path):
                progress = (current + 1) / total if total > 0 else 0
                self.after(0, lambda: self.progress_bar.set(progress))
                folder_name = os.path.basename(current_path) if current_path else ""
                self.after(0, lambda: self.update_status(f"正在扫描: {folder_name}..."))
            
            # 查找所有文件夹中的空文件夹
            all_empty_folders = []
            for directory in directories:
                empty_folders = detector.scan_empty_folders(
                    directory,
                    recursive=self.recursive_var.get(),
                    progress_callback=progress_callback
                )
                all_empty_folders.extend(empty_folders)
            
            self.empty_folders = all_empty_folders
            
            # 记录日志
            dirs_str = "; ".join(directories)
            self.after(0, lambda: self.log_empty_folder_scan(dirs_str, all_empty_folders))
            
            # 更新UI
            self.after(0, self.display_empty_folders)
            self.after(0, self.scan_complete)
            
        except Exception as e:
            import traceback
            error_msg = f"扫描失败: {str(e)}\n{traceback.format_exc()}"
            self.after(0, lambda: self.show_message("错误", error_msg))
            self.after(0, lambda: self.log_error("empty_folder", directory, str(e)))
            self.after(0, self.scan_complete)
    
    def scan_file_duplicates(self, directories):
        """扫描重复文件（基于MD5，支持多文件夹）"""
        try:
            # 创建检测器（使用配置的文件类型用于排除）
            detector = FileDuplicateDetector(image_extensions=self.image_extensions,
                                           video_extensions=self.video_extensions)
            
            def progress_callback(current: int, total: int, current_path: str):
                progress = current / total if total > 0 else 0
                self.after(0, lambda: self.progress_bar.set(progress))
                self.after(0, lambda: self.update_status(f"正在扫描文件... ({current}/{total})"))
            
            duplicate_groups = detector.get_duplicate_groups(
                directories,
                recursive=self.recursive_var.get(),
                progress_callback=progress_callback,
                max_workers=None  # 自动检测线程数
            )
            
            self.duplicate_groups = duplicate_groups
            
            # 记录日志
            if duplicate_groups:
                total_files = sum(1 + len(dups) for dups in duplicate_groups.values())
                dirs_str = "; ".join(directories) if isinstance(directories, list) else directories
                self.after(0, lambda: self.log_scan_result("file", dirs_str, total_files, duplicate_groups))
            
            # 更新UI
            self.after(0, self.display_results)
            self.after(0, self.auto_select_duplicates)
            self.after(0, self.scan_complete)
            
        except Exception as e:
            import traceback
            error_msg = f"扫描失败: {str(e)}\n{traceback.format_exc()}"
            self.after(0, lambda: self.show_message("错误", error_msg))
            dirs_str = "; ".join(directories) if isinstance(directories, list) else directories
            self.after(0, lambda: self.log_error("file", dirs_str, str(e)))
            self.after(0, self.scan_complete)
    
    def display_empty_folders(self):
        """显示空文件夹列表"""
        if not self.empty_folders:
            self.update_status("未发现空文件夹")
            self.stats_text.insert("1.0", "未发现空文件夹\n")
            return
        
        # 显示统计信息
        total_count = len(self.empty_folders)
        
        stats_text = f"扫描完成！\n\n"
        stats_text += f"空文件夹数量: {total_count}\n"
        stats_text += "=" * 50 + "\n\n"
        
        # 显示每个空文件夹
        for idx, folder_path in enumerate(self.empty_folders, 1):
            stats_text += f"{idx}. {folder_path}\n"
        
        self.stats_text.insert("1.0", stats_text)
        self.update_status(f"发现 {total_count} 个空文件夹")
        
        # 默认选中所有空文件夹
        self.selected_files = set(self.empty_folders)
        self.update_selected_count()
        
        # 显示空文件夹列表
        self.display_empty_folders_list()
    
    def display_empty_folders_list(self):
        """显示空文件夹列表UI（分批显示优化）"""
        # 重置显示状态
        self.displayed_items = 0
        
        # 如果项目太多，使用分批显示
        if len(self.empty_folders) > self.display_batch_size:
            # 显示提示信息
            info_label = ctk.CTkLabel(self.duplicates_scroll_frame, 
                                     text=f"检测到 {len(self.empty_folders)} 个空文件夹，已显示前 {min(self.display_batch_size, len(self.empty_folders))} 个",
                                     font=ctk.CTkFont(size=12))
            info_label.pack(pady=10)
            
            # 显示第一批
            self.display_folders_batch()
            
            # 如果还有更多，显示"加载更多"按钮
            if self.displayed_items < len(self.empty_folders):
                self.show_load_more_folders_button()
        else:
            # 数量不多，直接显示
            for idx, folder_path in enumerate(self.empty_folders, 1):
                self.create_folder_item(idx, folder_path)
    
    def display_folders_batch(self):
        """分批显示空文件夹（性能优化）"""
        try:
            batch = self.empty_folders[self.displayed_items:self.displayed_items + self.display_batch_size]
            
            for idx, folder_path in enumerate(batch, self.displayed_items + 1):
                self.create_folder_item(idx, folder_path)
            
            self.displayed_items += len(batch)
            
            if self.displayed_items >= len(self.empty_folders):
                # 显示完成提示
                self.update_status(f"已显示所有 {len(self.empty_folders)} 个空文件夹")
        except Exception as e:
            print(f"显示批次失败: {e}")
            import traceback
            traceback.print_exc()
    
    def show_load_more_folders_button(self):
        """显示"加载更多"按钮（空文件夹）"""
        # 如果按钮已存在，先销毁
        if self.load_more_btn:
            try:
                self.load_more_btn.destroy()
            except:
                pass
        
        remaining = len(self.empty_folders) - self.displayed_items
        btn_text = f"加载更多 ({remaining} 个剩余)"
        
        self.load_more_btn = ctk.CTkButton(
            self.duplicates_scroll_frame,
            text=btn_text,
            command=self.load_more_folders,
            font=ctk.CTkFont(size=12, weight="bold"),
            height=35
        )
        self.load_more_btn.pack(pady=15)
    
    def load_more_folders(self):
        """加载更多空文件夹"""
        if self.displayed_items >= len(self.empty_folders):
            if self.load_more_btn:
                self.load_more_btn.destroy()
                self.load_more_btn = None
            return
        
        # 显示下一批
        self.display_folders_batch()
        
        # 更新或移除按钮
        if self.displayed_items >= len(self.empty_folders):
            if self.load_more_btn:
                self.load_more_btn.destroy()
                self.load_more_btn = None
            self.update_status(f"已显示所有 {len(self.empty_folders)} 个空文件夹")
        else:
            # 更新按钮文本
            remaining = len(self.empty_folders) - self.displayed_items
            self.load_more_btn.configure(text=f"加载更多 ({remaining} 个剩余)")
    
    def create_folder_item(self, idx: int, folder_path: str):
        """创建单个空文件夹项UI（优化版本）"""
        try:
            # 创建文件夹项
            item_frame = ctk.CTkFrame(self.duplicates_scroll_frame, fg_color=SURFACE, corner_radius=12)
            item_frame.pack(fill="x", padx=6, pady=4)
            
            # 复选框
            var = ctk.BooleanVar()
            var.set(True)  # 默认选中
            checkbox = ctk.CTkCheckBox(item_frame, text="", variable=var,
                                      command=lambda fp=folder_path, v=var: self.toggle_folder_selection(fp, v))
            checkbox.pack(side="left", padx=5)
            checkbox._folder_path = folder_path
            checkbox._var = var
            
            # 文件夹图标
            folder_icon = ctk.CTkLabel(item_frame, text="📁", width=40, height=40,
                                     font=ctk.CTkFont(size=24))
            folder_icon.pack(side="left", padx=5)
            
            # 文件夹信息
            info_frame = ctk.CTkFrame(item_frame, fg_color="transparent", corner_radius=0, border_width=0)
            info_frame.pack(side="left", fill="both", expand=True, padx=5)
            
            folder_name = os.path.basename(folder_path) if os.path.basename(folder_path) else folder_path
            name_label = ctk.CTkLabel(info_frame, text=folder_name, 
                                     font=ctk.CTkFont(size=12, weight="bold"), anchor="w")
            name_label.pack(fill="x", padx=5, pady=(5, 2))
            
            path_label = ctk.CTkLabel(info_frame, text=folder_path, 
                                     font=ctk.CTkFont(size=9), anchor="w", text_color=TEXT_MUTED)
            path_label.pack(fill="x", padx=5, pady=(2, 5))
            
            # 打开文件夹位置按钮
            location_btn = ctk.CTkButton(item_frame, text="📂", width=30, height=30,
                                        font=ctk.CTkFont(size=14),
                                        command=lambda fp=folder_path: self.open_folder_location(fp),
                                        fg_color="transparent", hover_color=SURFACE_HOVER,
                                        text_color=TEXT_SOFT)
            location_btn.pack(side="right", padx=5)
        except Exception as e:
            print(f"创建文件夹项失败: {e}")
    
    def toggle_folder_selection(self, folder_path: str, var: ctk.BooleanVar):
        """切换文件夹选择状态"""
        if var.get():
            self.selected_files.add(folder_path)
        else:
            self.selected_files.discard(folder_path)
        self.update_selected_count()
    
    def log_empty_folder_scan(self, directory: str, empty_folders: list):
        """记录空文件夹扫描结果到日志"""
        timestamp = datetime.datetime.now().strftime("%Y-%m-%d %H:%M:%S")
        
        log_entry = f"""
{'='*60}
扫描时间: {timestamp}
扫描类型: 空文件夹
扫描目录: {directory}
空文件夹数量: {len(empty_folders)}
"""
        
        if empty_folders:
            log_entry += "\n空文件夹列表:\n"
            for idx, folder_path in enumerate(empty_folders, 1):
                log_entry += f"  {idx}. {folder_path}\n"
        else:
            log_entry += "\n未发现空文件夹\n"
        
        log_entry += f"{'='*60}\n\n"
        
        # 添加到日志显示区域
        self.log_text.insert("end", log_entry)
        self.log_text.see("end")
        
        # 保存到日志文件
        try:
            with open(LOG_FILE, 'a', encoding='utf-8') as f:
                f.write(log_entry)
        except Exception as e:
            print(f"保存日志失败: {e}")
        
    def update_status(self, message: str):
        """更新状态标签"""
        self.status_label.configure(text=message)
        
    def display_results(self):
        """显示扫描结果"""
        if self.scan_mode == "image":
            file_type = "图片"
        elif self.scan_mode == "video":
            file_type = "视频"
        else:  # file
            file_type = "文件"
        
        if not self.duplicate_groups:
            self.update_status(f"未发现重复{file_type}")
            self.stats_text.insert("1.0", f"未发现重复{file_type}\n")
            return
        
        # 显示统计信息
        total_groups = len(self.duplicate_groups)
        total_duplicates = sum(len(dups) for dups in self.duplicate_groups.values())
        total_size = 0
        
        stats_text = f"扫描完成！\n\n"
        stats_text += f"重复{file_type}组数: {total_groups}\n"
        stats_text += f"重复{file_type}总数: {total_duplicates}\n"
        stats_text += f"可释放空间: "
        
        # 计算可释放空间（保留每组第一个文件）
        for representative, duplicates in self.duplicate_groups.items():
            for dup_file in duplicates:
                total_size += get_file_size(dup_file)
        
        stats_text += format_file_size(total_size) + "\n\n"
        stats_text += "=" * 50 + "\n\n"
        
        # 显示每组详细信息
        for idx, (representative, duplicates) in enumerate(self.duplicate_groups.items(), 1):
            stats_text += f"组 {idx}:\n"
            stats_text += f"  保留: {os.path.basename(representative)}\n"
            stats_text += f"  重复文件 ({len(duplicates)} 个):\n"
            for dup in duplicates:
                size = get_file_size(dup)
                stats_text += f"    - {os.path.basename(dup)} ({format_file_size(size)})\n"
            stats_text += "\n"
        
        self.stats_text.insert("1.0", stats_text)
        self.update_status(f"发现 {total_groups} 组重复{file_type}，共 {total_duplicates} 个重复文件")
        
        # 显示重复文件列表
        self.display_duplicate_groups()
        
    def display_duplicate_groups(self):
        """显示重复文件组（分批显示优化）"""
        # 重置显示状态
        self.displayed_items = 0
        # 过滤掉只有一个文件的组（duplicates为空）
        self.all_groups_data = [(rep, dups) for rep, dups in self.duplicate_groups.items() if len(dups) > 0]
        
        # 清空文件项引用
        self.file_item_widgets.clear()
        self.group_item_widgets.clear()
        
        # 如果项目太多，使用分批显示
        if len(self.all_groups_data) > self.display_batch_size:
            # 显示提示信息
            total_groups = len(self.all_groups_data)
            info_label = ctk.CTkLabel(self.duplicates_scroll_frame, 
                                     text=f"检测到 {total_groups} 组重复文件，已显示前 {min(self.display_batch_size, total_groups)} 组",
                                     font=ctk.CTkFont(size=12))
            info_label.pack(pady=10)
            
            # 显示第一批
            self.display_groups_batch()
            
            # 如果还有更多，显示"加载更多"按钮
            if self.displayed_items < len(self.all_groups_data):
                self.show_load_more_button()
        else:
            # 数量不多，直接显示
            for group_idx, (representative, duplicates) in enumerate(self.all_groups_data, 1):
                self.create_group_item(group_idx, representative, duplicates)
    
    def display_groups_batch(self):
        """分批显示重复组（性能优化）"""
        try:
            batch = self.all_groups_data[self.displayed_items:self.displayed_items + self.display_batch_size]
            
            for group_idx, (representative, duplicates) in enumerate(batch, self.displayed_items + 1):
                self.create_group_item(group_idx, representative, duplicates)
            
            self.displayed_items += len(batch)
            
            if self.displayed_items >= len(self.all_groups_data):
                # 显示完成提示
                self.update_status(f"已显示所有 {len(self.all_groups_data)} 组重复文件")
        except Exception as e:
            print(f"显示批次失败: {e}")
            import traceback
            traceback.print_exc()
    
    def show_load_more_button(self):
        """显示"加载更多"按钮"""
        # 如果按钮已存在，先销毁
        if self.load_more_btn:
            try:
                self.load_more_btn.destroy()
            except:
                pass
        
        remaining = len(self.all_groups_data) - self.displayed_items
        btn_text = f"加载更多 ({remaining} 组剩余)"
        
        self.load_more_btn = ctk.CTkButton(
            self.duplicates_scroll_frame,
            text=btn_text,
            command=self.load_more_groups,
            font=ctk.CTkFont(size=12, weight="bold"),
            height=35
        )
        self.load_more_btn.pack(pady=15)
    
    def load_more_groups(self):
        """加载更多组"""
        if self.displayed_items >= len(self.all_groups_data):
            if self.load_more_btn:
                self.load_more_btn.destroy()
                self.load_more_btn = None
            return
        
        # 显示下一批
        self.display_groups_batch()
        
        # 更新或移除按钮
        if self.displayed_items >= len(self.all_groups_data):
            if self.load_more_btn:
                self.load_more_btn.destroy()
                self.load_more_btn = None
            self.update_status(f"已显示所有 {len(self.all_groups_data)} 组重复文件")
        else:
            # 更新按钮文本
            remaining = len(self.all_groups_data) - self.displayed_items
            self.load_more_btn.configure(text=f"加载更多 ({remaining} 组剩余)")
    
    def create_group_item(self, group_idx: int, representative: str, duplicates: list):
        """创建单个重复组UI（优化版本）"""
        try:
            # 创建组容器（减少间距）
            group_frame = ctk.CTkFrame(self.duplicates_scroll_frame, fg_color=SURFACE, corner_radius=14)
            group_frame.pack(fill="x", padx=6, pady=6)
            
            # 保存组引用
            self.group_item_widgets[representative] = group_frame
            
            # 组标题
            title_frame = ctk.CTkFrame(group_frame, fg_color="transparent", corner_radius=0, border_width=0)
            title_frame.pack(fill="x", padx=6, pady=(4, 2))
            
            ctk.CTkLabel(title_frame, text=f"重复组 {group_idx} ({len(duplicates) + 1} 个文件)",
                        font=ctk.CTkFont(size=13, weight="bold")).pack(side="left", padx=3)
            
            # 组操作按钮
            group_buttons_frame = ctk.CTkFrame(title_frame, fg_color="transparent", corner_radius=0, border_width=0)
            group_buttons_frame.pack(side="right", padx=3)
            
            # 全选本组按钮
            select_group_btn = ctk.CTkButton(group_buttons_frame, text="全选本组", 
                                            width=78, height=26, font=ctk.CTkFont(size=10),
                                            command=lambda rep=representative, dups=duplicates: 
                                            self.select_group_files(rep, dups))
            select_group_btn.pack(side="left", padx=(0, 6))
            
            # 取消本组按钮
            deselect_group_btn = ctk.CTkButton(group_buttons_frame, text="取消本组", 
                                              width=78, height=26, font=ctk.CTkFont(size=10),
                                              command=lambda rep=representative, dups=duplicates: 
                                              self.deselect_group_files(rep, dups))
            deselect_group_btn.pack(side="left", padx=0)
            
            # 文件列表容器
            files_frame = ctk.CTkFrame(group_frame, fg_color="transparent", corner_radius=0, border_width=0)
            files_frame.pack(fill="x", padx=6, pady=(2, 6))
            
            # 显示代表文件（保留）
            self.create_file_item(files_frame, representative, is_representative=True, group_frame=group_frame)
            
            # 显示重复文件
            for dup_file in duplicates:
                self.create_file_item(files_frame, dup_file, is_representative=False, group_frame=group_frame)
        except Exception as e:
            print(f"创建组项失败: {e}")
                
    def create_file_item(self, parent, file_path: str, is_representative: bool = False, group_frame=None):
        """创建文件项UI（优化版本，延迟加载缩略图）"""
        try:
            item_frame = ctk.CTkFrame(parent, fg_color="#23262E", corner_radius=10)
            item_frame.pack(fill="x", padx=2, pady=2)
            
            # 保存文件项引用
            self.file_item_widgets[file_path] = {
                'item_frame': item_frame,
                'group_frame': group_frame
            }
            
            # 复选框（所有文件都可以选择，代表文件默认不选中）
            var = ctk.BooleanVar()
            # 如果文件已在选中列表中，设置为选中（代表文件默认不在选中列表中）
            if file_path in self.selected_files:
                var.set(True)
            checkbox = ctk.CTkCheckBox(item_frame, text="", variable=var,
                                      command=lambda fp=file_path, v=var: self.toggle_file_selection(fp, v))
            checkbox.pack(side="left", padx=5)
            # 保存文件路径和变量引用
            checkbox._file_path = file_path
            checkbox._var = var
            
            # 缩略图（图片显示缩略图，视频和文件显示图标，可点击打开）
            is_video = self.scan_mode == "video"
            is_file = self.scan_mode == "file"
            if is_video:
                # 视频文件显示图标
                placeholder = ctk.CTkLabel(item_frame, text="🎬", width=80, height=80,
                                         font=ctk.CTkFont(size=40), cursor="hand2")
                placeholder.pack(side="left", padx=8)
                placeholder.bind("<Button-1>", lambda e, fp=file_path: self.open_file_with_default_app(fp))
            elif is_file:
                # 普通文件显示图标
                placeholder = ctk.CTkLabel(item_frame, text="📄", width=80, height=80,
                                         font=ctk.CTkFont(size=40), cursor="hand2")
                placeholder.pack(side="left", padx=8)
                placeholder.bind("<Button-1>", lambda e, fp=file_path: self.open_file_with_default_app(fp))
            else:
                # 图片文件延迟加载缩略图（性能优化）
                # 先显示占位符，然后异步加载缩略图
                placeholder = ctk.CTkLabel(item_frame, text="[加载中...]", width=80, height=80, 
                                         font=ctk.CTkFont(size=9), cursor="hand2",
                                         text_color=TEXT_MUTED)
                placeholder.pack(side="left", padx=8)
                placeholder.bind("<Button-1>", lambda e, fp=file_path: self.open_file_with_default_app(fp))
                
                # 延迟加载缩略图（使用after延迟，避免阻塞UI）
                self.after(50, lambda fp=file_path, ph=placeholder, iframe=item_frame: 
                          self.load_thumbnail_async(fp, ph, iframe))
            
            # 文件信息（在缩略图之后）
            info_frame = ctk.CTkFrame(item_frame, fg_color="transparent", corner_radius=0, border_width=0)
            info_frame.pack(side="left", fill="both", expand=True, padx=6)
            
            file_name = os.path.basename(file_path)
            file_info = self.get_file_detailed_info(file_path)
            
            # 文件名标签（可点击打开文件）
            name_label = ctk.CTkLabel(info_frame, text=file_name, font=ctk.CTkFont(size=12, weight="bold"), 
                                     anchor="w", cursor="hand2")
            name_label.pack(fill="x", padx=3, pady=(6, 2))
            name_label.bind("<Button-1>", lambda e, fp=file_path: self.open_file_with_default_app(fp))
            
            # 详细文件信息
            details_text = file_info.get('details', '')
            if details_text:
                details_label = ctk.CTkLabel(info_frame, text=details_text, 
                                           font=ctk.CTkFont(size=10), anchor="w", 
                                           text_color=TEXT_SOFT, justify="left")
                details_label.pack(fill="x", padx=3, pady=1)
            
            # 文件路径（可点击打开文件）
            path_label = ctk.CTkLabel(info_frame, text=file_path, 
                                     font=ctk.CTkFont(size=9), anchor="w", text_color=TEXT_MUTED,
                                     cursor="hand2")
            path_label.pack(fill="x", padx=3, pady=(1, 6))
            path_label.bind("<Button-1>", lambda e, fp=file_path: self.open_file_with_default_app(fp))
            
            # 操作按钮区域
            action_frame = ctk.CTkFrame(item_frame, fg_color="transparent", corner_radius=0, border_width=0)
            action_frame.pack(side="right", padx=8)
            
            # 打开文件位置按钮
            location_btn = ctk.CTkButton(action_frame, text="📂", width=30, height=30,
                                        font=ctk.CTkFont(size=14),
                                        command=lambda fp=file_path: self.open_file_location(fp),
                                        fg_color="transparent", hover_color=SURFACE_HOVER,
                                        text_color=TEXT_SOFT)
            location_btn.pack(side="top", pady=(4, 2))
            
            # 删除本文件按钮
            delete_btn = ctk.CTkButton(action_frame, text="🗑️", width=30, height=30,
                                     font=ctk.CTkFont(size=14),
                                     command=lambda fp=file_path, rep=is_representative: self.delete_single_file(fp, rep),
                                     fg_color=DANGER_BG, hover_color=DANGER_HOVER,
                                     text_color=DANGER_TEXT, border_color=DANGER_BORDER)
            delete_btn.pack(side="top", pady=2)
            
            # 标记代表文件（提示，但不影响选择）
            if is_representative:
                keep_label = ctk.CTkLabel(action_frame, text="[默认保留]", 
                                         font=ctk.CTkFont(size=10, weight="bold"),
                                         text_color=SUCCESS_TEXT)
                keep_label.pack(side="top", pady=2)
        except Exception as e:
            print(f"创建文件项失败: {e}")
    
    def load_thumbnail_async(self, file_path: str, placeholder: ctk.CTkLabel, item_frame: ctk.CTkFrame):
        """异步加载缩略图（性能优化）"""
        try:
            img = Image.open(file_path)
            img.thumbnail((80, 80), Image.Resampling.LANCZOS)
            # CustomTkinter需要使用CTkImage而不是PhotoImage
            ctk_image = ctk.CTkImage(light_image=img, dark_image=img, size=(80, 80))
            
            # 替换占位符
            img_label = ctk.CTkLabel(item_frame, image=ctk_image, text="", cursor="hand2")
            img_label.image = ctk_image  # 保持引用
            img_label.pack(side="left", padx=5)
            img_label.bind("<Button-1>", lambda e, fp=file_path: self.open_file_with_default_app(fp))
            
            # 销毁占位符
            placeholder.destroy()
        except Exception as e:
            # 如果无法加载图片，更新占位符文本
            placeholder.configure(text="[图片]", font=ctk.CTkFont(size=9))
        
    def get_file_detailed_info(self, file_path: str) -> dict:
        """获取文件的详细信息"""
        info = {'details': ''}
        try:
            if not os.path.exists(file_path):
                return info
            
            file_stat = os.stat(file_path)
            file_size = format_file_size(file_stat.st_size)
            
            # 获取文件创建和修改时间
            created_time = datetime.datetime.fromtimestamp(file_stat.st_ctime).strftime("%Y-%m-%d %H:%M:%S")
            modified_time = datetime.datetime.fromtimestamp(file_stat.st_mtime).strftime("%Y-%m-%d %H:%M:%S")
            
            # 获取文件扩展名
            file_ext = Path(file_path).suffix.upper()
            if file_ext:
                file_ext = file_ext[1:]  # 去掉点号
            
            details_parts = []
            details_parts.append(f"大小: {file_size}")
            details_parts.append(f"格式: {file_ext if file_ext else '未知'}")
            
            # 如果是图片，尝试获取分辨率
            if self.scan_mode == "image":
                try:
                    with Image.open(file_path) as img:
                        width, height = img.size
                        details_parts.append(f"分辨率: {width}×{height}")
                        if hasattr(img, 'format'):
                            details_parts.append(f"格式: {img.format}")
                except Exception:
                    pass
            
            # 如果是视频，尝试获取视频信息
            elif self.scan_mode == "video":
                try:
                    import imageio
                    try:
                        reader = imageio.get_reader(file_path, 'ffmpeg')
                    except:
                        reader = imageio.get_reader(file_path)
                    
                    fps = 0
                    frame_count = 0
                    
                    try:
                        meta_data = reader.get_meta_data()
                        fps = meta_data.get('fps', 0)
                        if fps:
                            details_parts.append(f"帧率: {fps:.2f} fps")
                    except:
                        pass
                    
                    try:
                        frame_count = reader.count_frames()
                    except:
                        # 如果无法获取帧数，尝试其他方法
                        try:
                            frame_count = 0
                            while True:
                                try:
                                    reader.get_data(frame_count)
                                    frame_count += 1
                                    if frame_count > 10000:  # 限制最大尝试次数
                                        break
                                except:
                                    break
                        except:
                            pass
                    
                    if fps and frame_count:
                        duration = frame_count / fps
                        minutes = int(duration // 60)
                        seconds = int(duration % 60)
                        details_parts.append(f"时长: {minutes}:{seconds:02d}")
                    
                    reader.close()
                except Exception:
                    pass
            
            details_parts.append(f"创建: {created_time}")
            details_parts.append(f"修改: {modified_time}")
            
            info['details'] = " | ".join(details_parts)
            
        except Exception as e:
            info['details'] = f"获取信息失败: {str(e)}"
        
        return info
    
    def open_file_with_default_app(self, file_path: str):
        """使用系统默认应用打开文件"""
        try:
            if not os.path.exists(file_path):
                self.show_message("错误", f"文件不存在: {file_path}")
                return
            
            system = platform.system()
            if system == "Windows":
                os.startfile(file_path)
            elif system == "Darwin":  # macOS
                subprocess.run(["open", file_path])
            else:  # Linux
                subprocess.run(["xdg-open", file_path])
        except Exception as e:
            self.show_message("错误", f"无法打开文件: {str(e)}")
    
    def open_file_location(self, file_path: str):
        """在文件资源管理器中打开文件所在位置并选中文件"""
        try:
            if not os.path.exists(file_path):
                self.show_message("错误", f"文件不存在: {file_path}")
                return
            
            system = platform.system()
            if system == "Windows":
                # Windows: 使用 explorer /select 打开文件夹并选中文件
                subprocess.run(["explorer", "/select,", os.path.normpath(file_path)])
            elif system == "Darwin":  # macOS
                # macOS: 使用 open -R 打开文件夹并选中文件
                subprocess.run(["open", "-R", file_path])
            else:  # Linux
                # Linux: 打开文件夹，如果支持则选中文件
                folder_path = os.path.dirname(file_path)
                # 尝试使用 nautilus (GNOME) 或 dolphin (KDE) 打开并选中
                try:
                    subprocess.run(["nautilus", "--select", file_path], check=True)
                except (subprocess.CalledProcessError, FileNotFoundError):
                    try:
                        subprocess.run(["dolphin", "--select", file_path], check=True)
                    except (subprocess.CalledProcessError, FileNotFoundError):
                        # 如果都不支持，至少打开文件夹
                        subprocess.run(["xdg-open", folder_path])
        except Exception as e:
            self.show_message("错误", f"无法打开文件位置: {str(e)}")
    
    def open_folder_location(self, folder_path: str):
        """在文件资源管理器中打开文件夹位置"""
        try:
            if not os.path.exists(folder_path):
                self.show_message("错误", f"文件夹不存在: {folder_path}")
                return
            
            system = platform.system()
            if system == "Windows":
                # Windows: 直接打开文件夹
                os.startfile(folder_path)
            elif system == "Darwin":  # macOS
                # macOS: 使用 open 打开文件夹
                subprocess.run(["open", folder_path])
            else:  # Linux
                # Linux: 使用 xdg-open 打开文件夹
                subprocess.run(["xdg-open", folder_path])
        except Exception as e:
            self.show_message("错误", f"无法打开文件夹位置: {str(e)}")
    
    def toggle_file_selection(self, file_path: str, var: ctk.BooleanVar):
        """切换文件选择状态"""
        if var.get():
            self.selected_files.add(file_path)
        else:
            self.selected_files.discard(file_path)
        self.update_selected_count()
        
    def select_all_duplicates(self):
        """全选所有文件或文件夹（根据扫描模式）"""
        if self.scan_mode == "empty_folder":
            # 空文件夹模式：全选所有空文件夹
            self.selected_files = set(self.empty_folders)
        else:
            # 图片/视频/文件模式：全选所有文件（包括代表文件）
            for representative, duplicates in self.duplicate_groups.items():
                # 选中代表文件
                self.selected_files.add(representative)
                # 选中所有重复文件
                for dup_file in duplicates:
                    self.selected_files.add(dup_file)
        self.update_file_checkboxes()
        self.update_selected_count()
        
    def deselect_all_duplicates(self):
        """全不选"""
        self.selected_files.clear()
        self.update_file_checkboxes()
        self.update_selected_count()
    
    def select_group_files(self, representative: str, duplicates: list):
        """选中本组的所有文件（包括代表文件）"""
        # 选中代表文件
        self.selected_files.add(representative)
        # 选中所有重复文件
        for dup_file in duplicates:
            self.selected_files.add(dup_file)
        self.update_file_checkboxes()
        self.update_selected_count()
    
    def deselect_group_files(self, representative: str, duplicates: list):
        """取消选中本组的所有文件"""
        # 取消选中代表文件
        self.selected_files.discard(representative)
        # 取消选中所有重复文件
        for dup_file in duplicates:
            self.selected_files.discard(dup_file)
        self.update_file_checkboxes()
        self.update_selected_count()
        
    def update_file_checkboxes(self):
        """更新所有复选框状态（支持文件和文件夹）"""
        def update_recursive(widget):
            if isinstance(widget, ctk.CTkCheckBox):
                # 检查文件路径（用于图片/视频）
                file_path = getattr(widget, '_file_path', None)
                # 检查文件夹路径（用于空文件夹）
                folder_path = getattr(widget, '_folder_path', None)
                var = getattr(widget, '_var', None)
                
                # 处理文件路径
                if file_path and var:
                    if file_path in self.selected_files:
                        var.set(True)
                    else:
                        var.set(False)
                # 处理文件夹路径
                elif folder_path and var:
                    if folder_path in self.selected_files:
                        var.set(True)
                    else:
                        var.set(False)
            else:
                for child in widget.winfo_children():
                    update_recursive(child)
        
        for widget in self.duplicates_scroll_frame.winfo_children():
            update_recursive(widget)
        
    def update_selected_count(self):
        """更新选中计数（优化：延迟计算大小，避免频繁计算）"""
        count = len(self.selected_files)
        if self.scan_mode == "empty_folder":
            # 空文件夹模式：只显示数量（无需计算）
            self.selected_count_label.configure(
                text=f"已选择: {count} 个文件夹"
            )
        else:
            # 图片/视频/文件模式：显示数量，大小计算延迟（使用after延迟计算，避免阻塞UI）
            self.selected_count_label.configure(
                text=f"已选择: {count} 个文件 (计算中...)"
            )
            # 延迟计算大小，避免在选择操作时阻塞UI
            self.after(100, lambda: self._update_selected_size(count))
    
    def _update_selected_size(self, count: int):
        """更新选中文件的大小（延迟计算）"""
        try:
            # 只在文件数量不超过100时计算大小，否则只显示数量
            if count <= 100:
                total_size = 0
                for file_path in self.selected_files:
                    if os.path.exists(file_path):
                        try:
                            total_size += get_file_size(file_path)
                        except:
                            pass
                self.selected_count_label.configure(
                    text=f"已选择: {count} 个文件 ({format_file_size(total_size)})"
                )
            else:
                # 数量太多时，不计算大小，只显示数量（避免计算过久）
                self.selected_count_label.configure(
                    text=f"已选择: {count} 个文件"
                )
        except Exception as e:
            # 如果计算失败，至少显示数量
            self.selected_count_label.configure(
                text=f"已选择: {count} 个文件"
            )
    
    def auto_select_duplicates(self):
        """自动选中所有重复文件（除了保留的第一个文件）"""
        # 清空之前的选择，确保只选中重复文件
        self.selected_files.clear()
        
        # 将所有重复文件添加到选中列表（不包括代表文件）
        for representative, duplicates in self.duplicate_groups.items():
            for dup_file in duplicates:
                # 确保代表文件不在选中列表中
                if dup_file != representative:
                    self.selected_files.add(dup_file)
        
        # 更新复选框状态
        self.update_file_checkboxes()
        
        # 更新选中计数
        self.update_selected_count()
        
    def delete_selected_files(self):
        """删除选中的文件或文件夹"""
        # 只检查是否有选中项，不进行任何计算
        if not self.selected_files:
            self.show_message("提示", "请先选择要删除的项目！")
            return
        
        # 根据扫描模式确定删除类型
        if self.scan_mode == "empty_folder":
            # 删除空文件夹
            self.delete_selected_folders()
        else:
            # 删除文件（图片/视频/重复文件）
            self.delete_selected_file_items()
    
    def delete_selected_file_items(self):
        """删除选中的文件"""
        # 在确认对话框中才计算数量和大小（优化性能）
        count = len(self.selected_files)
        # 计算总大小（只在确认时计算一次）
        total_size = 0
        for file_path in self.selected_files:
            if os.path.exists(file_path):
                try:
                    total_size += get_file_size(file_path)
                except:
                    pass
        
        size_text = format_file_size(total_size)
        
        # 确认对话框
        if not self.show_confirm("确认删除", 
                                f"确定要删除 {count} 个文件（共 {size_text}）吗？\n此操作不可恢复！"):
            return
        
        # 删除文件
        deleted_count = 0
        failed_files = []
        deleted_files = set()
        deleted_file_list = []
        
        for file_path in list(self.selected_files):
            if safe_delete_file(file_path):
                deleted_count += 1
                deleted_files.add(file_path)
                deleted_file_list.append(file_path)
                self.selected_files.discard(file_path)
            else:
                failed_files.append(file_path)
        
        # 记录删除日志
        if deleted_file_list or failed_files:
            self.log_delete(deleted_file_list, failed_files)
        
        # 从重复组中移除已删除的文件
        self.update_duplicate_groups_after_deletion(deleted_files)
        
        # 更新UI
        self.update_status(f"已删除 {deleted_count} 个文件")
        if failed_files:
            self.show_message("警告", f"删除失败 {len(failed_files)} 个文件")
        
        # 刷新显示
        self.refresh_display()
    
    def update_duplicate_groups_after_deletion(self, deleted_files: set):
        """删除文件后更新重复组（移除已删除的文件，如果组只剩一个文件则删除整个组）
        
        Returns:
            bool: 如果返回True，表示有组被完全删除
        """
        group_removed = False
        for representative, duplicates in list(self.duplicate_groups.items()):
            # 如果代表文件被删除，需要重新选择代表文件
            if representative in deleted_files:
                # 从重复列表中移除已删除的文件
                remaining = [dup for dup in duplicates if dup not in deleted_files]
                if remaining:
                    # 选择第一个剩余文件作为新的代表文件
                    new_representative = remaining[0]
                    remaining_duplicates = remaining[1:]
                    # 移除旧组，添加新组
                    del self.duplicate_groups[representative]
                    if remaining_duplicates:  # 如果还有重复文件，保留组
                        self.duplicate_groups[new_representative] = remaining_duplicates
                        # 更新组引用
                        if representative in self.group_item_widgets:
                            self.group_item_widgets[new_representative] = self.group_item_widgets[representative]
                            del self.group_item_widgets[representative]
                else:
                    # 没有剩余文件，删除整个组
                    del self.duplicate_groups[representative]
                    group_removed = True
            else:
                # 代表文件未删除，只移除重复列表中已删除的文件
                remaining_duplicates = [dup for dup in duplicates if dup not in deleted_files]
                if remaining_duplicates:
                    self.duplicate_groups[representative] = remaining_duplicates
                else:
                    # 如果没有重复文件了，删除整个组（只剩代表文件一个）
                    del self.duplicate_groups[representative]
                    group_removed = True
        return group_removed
    
    def delete_single_file(self, file_path: str, is_representative: bool = False):
        """删除单个文件（直接删除，显示透明提示）"""
        try:
            # 获取文件信息
            file_name = os.path.basename(file_path)
            if not os.path.exists(file_path):
                self.show_toast("文件不存在", duration=1000)
                return
            
            # 直接删除文件（无需确认）
            if safe_delete_file(file_path):
                # 从选中列表中移除
                self.selected_files.discard(file_path)
                
                # 记录删除日志
                self.log_delete([file_path], [])
                
                # 更新重复组
                deleted_files = {file_path}
                group_removed = self.update_duplicate_groups_after_deletion(deleted_files)
                
                # 优雅地更新UI（只移除被删除的文件项）
                self.remove_file_item_from_ui(file_path, group_removed)
                
                # 更新选中计数
                self.update_selected_count()
                
                # 显示透明提示
                self.show_toast(f"已删除: {file_name}", duration=1000)
            else:
                self.show_toast("删除失败", duration=1500)
        except Exception as e:
            import traceback
            print(f"删除文件失败: {e}\n{traceback.format_exc()}")
            self.show_toast("删除失败", duration=1500)
    
    def remove_file_item_from_ui(self, file_path: str, group_removed: bool = False):
        """优雅地移除文件项UI（不重新加载整个列表）"""
        try:
            # 移除文件项
            if file_path in self.file_item_widgets:
                widget_info = self.file_item_widgets[file_path]
                item_frame = widget_info.get('item_frame')
                group_frame = widget_info.get('group_frame')
                
                if item_frame:
                    item_frame.destroy()
                del self.file_item_widgets[file_path]
                
                # 如果组被删除，移除整个组
                if group_removed and group_frame:
                    # 找到对应的代表文件
                    for rep, gf in self.group_item_widgets.items():
                        if gf == group_frame:
                            if group_frame:
                                group_frame.destroy()
                            del self.group_item_widgets[rep]
                            # 清理组内所有文件的引用
                            for path in list(self.file_item_widgets.keys()):
                                if self.file_item_widgets[path].get('group_frame') == group_frame:
                                    del self.file_item_widgets[path]
                            break
                else:
                    # 更新组标题（文件数量变化）
                    if group_frame:
                        # 找到对应的代表文件
                        for rep, gf in self.group_item_widgets.items():
                            if gf == group_frame and rep in self.duplicate_groups:
                                duplicates = self.duplicate_groups[rep]
                                total_files = len(duplicates) + 1
                                # 找到组标题标签并更新
                                for widget in group_frame.winfo_children():
                                    if isinstance(widget, ctk.CTkFrame):
                                        for child in widget.winfo_children():
                                            if isinstance(child, ctk.CTkLabel) and "重复组" in child.cget("text"):
                                                # 计算组索引
                                                group_idx = list(self.duplicate_groups.keys()).index(rep) + 1
                                                child.configure(text=f"重复组 {group_idx} ({total_files} 个文件)")
                                                break
                                break
        except Exception as e:
            print(f"更新UI失败: {e}")
            # 如果更新失败，回退到重新加载
            self.refresh_display()
    
    def show_toast(self, message: str, duration: int = 1000):
        """显示透明提示窗口（Toast通知）"""
        try:
            # 创建透明窗口
            toast = ctk.CTkToplevel(self)
            toast.title("")
            toast.overrideredirect(True)  # 无边框
            toast.attributes('-alpha', 0.85)  # 半透明
            
            # 设置窗口大小和位置
            toast.update_idletasks()
            width = 300
            height = 60
            x = self.winfo_x() + (self.winfo_width() // 2) - (width // 2)
            y = self.winfo_y() + 100
            toast.geometry(f"{width}x{height}+{x}+{y}")
            
            # 创建内容
            content_frame = ctk.CTkFrame(toast, fg_color=SURFACE, corner_radius=12,
                                        border_width=1, border_color=SURFACE_HOVER)
            content_frame.pack(fill="both", expand=True, padx=5, pady=5)
            
            label = ctk.CTkLabel(content_frame, text=message, 
                               font=ctk.CTkFont(size=14, weight="bold"),
                               text_color="#F0F1F5")
            label.pack(pady=15)
            
            # 自动关闭
            toast.after(duration, toast.destroy)
        except Exception as e:
            print(f"显示提示失败: {e}")
    
    def delete_selected_folders(self):
        """删除选中的空文件夹"""
        # 在确认对话框中才计算数量（优化性能）
        count = len(self.selected_files)
        
        # 确认对话框
        if not self.show_confirm("确认删除", 
                                f"确定要删除 {count} 个空文件夹吗？\n此操作不可恢复！"):
            return
        
        detector = EmptyFolderDetector()
        deleted_count = 0
        failed_folders = []
        deleted_folder_list = []
        
        for folder_path in list(self.selected_files):
            if detector.delete_empty_folder(folder_path):
                deleted_count += 1
                deleted_folder_list.append(folder_path)
                self.selected_files.discard(folder_path)
                # 从空文件夹列表中移除
                if folder_path in self.empty_folders:
                    self.empty_folders.remove(folder_path)
            else:
                failed_folders.append(folder_path)
        
        # 记录删除日志
        if deleted_folder_list or failed_folders:
            self.log_delete_folders(deleted_folder_list, failed_folders)
        
        # 更新UI
        self.update_status(f"已删除 {deleted_count} 个空文件夹")
        if failed_folders:
            self.show_message("警告", f"删除失败 {len(failed_folders)} 个文件夹")
        
        # 刷新显示
        self.refresh_empty_folders_display()
    
    def refresh_empty_folders_display(self):
        """刷新空文件夹显示（删除后调用）"""
        # 完全清空当前显示
        try:
            for widget in list(self.duplicates_scroll_frame.winfo_children()):
                try:
                    widget.destroy()
                except:
                    pass
            self.duplicates_scroll_frame.update()
        except Exception as e:
            print(f"清空显示失败: {e}")
        
        self.stats_text.delete("1.0", "end")
        self.selected_files.clear()
        
        # 重置显示状态
        self.displayed_items = 0
        
        # 销毁"加载更多"按钮
        if self.load_more_btn:
            try:
                self.load_more_btn.destroy()
            except:
                pass
            self.load_more_btn = None
        
        # 重新显示结果
        if self.empty_folders:
            self.display_empty_folders()
        else:
            self.update_status("所有空文件夹已清理完毕")
            self.stats_text.insert("1.0", "所有空文件夹已清理完毕！\n没有发现更多空文件夹。")
        
        # 更新选中计数
        self.update_selected_count()
    
    def log_delete_folders(self, deleted_folders: list, failed_folders: list):
        """记录文件夹删除操作到日志"""
        timestamp = datetime.datetime.now().strftime("%Y-%m-%d %H:%M:%S")
        
        log_entry = f"""
{'='*60}
删除时间: {timestamp}
删除文件夹数: {len(deleted_folders)}
"""
        
        if deleted_folders:
            log_entry += "\n已删除文件夹:\n"
            for folder_path in deleted_folders:
                log_entry += f"  - {folder_path}\n"
        
        if failed_folders:
            log_entry += f"\n删除失败 ({len(failed_folders)} 个):\n"
            for folder_path in failed_folders:
                log_entry += f"  - {folder_path}\n"
        
        log_entry += f"{'='*60}\n\n"
        
        # 添加到日志显示区域
        self.log_text.insert("end", log_entry)
        self.log_text.see("end")
        
        # 保存到日志文件
        try:
            with open(LOG_FILE, 'a', encoding='utf-8') as f:
                f.write(log_entry)
        except Exception as e:
            print(f"保存日志失败: {e}")
        
    def refresh_display(self):
        """刷新显示（删除后调用）"""
        # 如果是空文件夹扫描，使用专门的刷新方法
        if self.scan_mode == "empty_folder":
            self.refresh_empty_folders_display()
            return
        
        # 清空当前显示
        for widget in self.duplicates_scroll_frame.winfo_children():
            widget.destroy()
        self.stats_text.delete("1.0", "end")
        self.selected_files.clear()
        
        # 重新显示结果
        if self.duplicate_groups:
            self.display_results()
            # 自动选中剩余的重复文件
            self.auto_select_duplicates()
        else:
            if self.scan_mode == "image":
                file_type = "图片"
            elif self.scan_mode == "video":
                file_type = "视频"
            else:  # file
                file_type = "文件"
            self.update_status(f"所有重复{file_type}已清理完毕")
            self.stats_text.insert("1.0", f"所有重复{file_type}已清理完毕！\n没有发现更多重复文件。")
        
        # 更新选中计数
        self.update_selected_count()
        
    def log_scan_result(self, scan_type: str, directory: str, total_files: int, duplicates: dict):
        """记录扫描结果到日志"""
        timestamp = datetime.datetime.now().strftime("%Y-%m-%d %H:%M:%S")
        if scan_type == "image":
            file_type = "图片"
        elif scan_type == "video":
            file_type = "视频"
        else:  # file
            file_type = "文件"
        
        total_groups = len(duplicates)
        total_duplicates = sum(len(dups) for dups in duplicates.values())
        total_size = 0
        
        for representative, dup_list in duplicates.items():
            for dup_file in dup_list:
                total_size += get_file_size(dup_file)
        
        log_entry = f"""
{'='*60}
扫描时间: {timestamp}
扫描类型: {file_type}
扫描目录: {directory}
总文件数: {total_files}
重复组数: {total_groups}
重复文件数: {total_duplicates}
可释放空间: {format_file_size(total_size)}
"""
        
        if duplicates:
            log_entry += "\n重复文件详情:\n"
            for idx, (representative, dup_list) in enumerate(duplicates.items(), 1):
                log_entry += f"\n组 {idx}:\n"
                log_entry += f"  保留: {os.path.basename(representative)}\n"
                log_entry += f"  重复文件 ({len(dup_list)} 个):\n"
                for dup_file in dup_list:
                    size = get_file_size(dup_file)
                    log_entry += f"    - {os.path.basename(dup_file)} ({format_file_size(size)})\n"
        else:
            log_entry += "\n未发现重复文件\n"
        
        log_entry += f"{'='*60}\n\n"
        
        # 添加到日志显示区域
        self.log_text.insert("end", log_entry)
        self.log_text.see("end")
        
        # 保存到日志文件
        try:
            with open(LOG_FILE, 'a', encoding='utf-8') as f:
                f.write(log_entry)
        except Exception as e:
            print(f"保存日志失败: {e}")
    
    def log_error(self, scan_type: str, directory: str, error_msg: str):
        """记录错误到日志"""
        timestamp = datetime.datetime.now().strftime("%Y-%m-%d %H:%M:%S")
        if scan_type == "image":
            file_type = "图片"
        elif scan_type == "video":
            file_type = "视频"
        elif scan_type == "file":
            file_type = "文件"
        else:
            file_type = "空文件夹"
        
        log_entry = f"""
{'='*60}
错误时间: {timestamp}
扫描类型: {file_type}
扫描目录: {directory}
错误信息: {error_msg}
{'='*60}

"""
        
        # 添加到日志显示区域
        self.log_text.insert("end", log_entry)
        self.log_text.see("end")
        
        # 保存到日志文件
        try:
            with open(LOG_FILE, 'a', encoding='utf-8') as f:
                f.write(log_entry)
        except Exception as e:
            print(f"保存日志失败: {e}")
    
    def log_delete(self, deleted_files: list, failed_files: list):
        """记录删除操作到日志"""
        timestamp = datetime.datetime.now().strftime("%Y-%m-%d %H:%M:%S")
        
        log_entry = f"""
{'='*60}
删除时间: {timestamp}
删除文件数: {len(deleted_files)}
"""
        
        if deleted_files:
            log_entry += "\n已删除文件:\n"
            for file_path in deleted_files:
                size = get_file_size(file_path) if os.path.exists(file_path) else 0
                log_entry += f"  - {os.path.basename(file_path)} ({format_file_size(size)})\n"
        
        if failed_files:
            log_entry += f"\n删除失败 ({len(failed_files)} 个):\n"
            for file_path in failed_files:
                log_entry += f"  - {os.path.basename(file_path)}\n"
        
        log_entry += f"{'='*60}\n\n"
        
        # 添加到日志显示区域
        self.log_text.insert("end", log_entry)
        self.log_text.see("end")
        
        # 保存到日志文件
        try:
            with open(LOG_FILE, 'a', encoding='utf-8') as f:
                f.write(log_entry)
        except Exception as e:
            print(f"保存日志失败: {e}")
    
    def clear_log(self):
        """清空日志"""
        self.log_text.delete("1.0", "end")
        self.log_text.insert("1.0", "日志已清空\n")
    
    def save_log(self):
        """保存日志到文件"""
        try:
            log_content = self.log_text.get("1.0", "end")
            # 使用初始目录为当前目录，并在主窗口居中显示文件对话框
            save_path = filedialog.asksaveasfilename(
                title="保存日志",
                defaultextension=".txt",
                filetypes=[("文本文件", "*.txt"), ("所有文件", "*.*")],
                initialdir=os.getcwd()
            )
            if save_path:
                with open(save_path, 'w', encoding='utf-8') as f:
                    f.write(log_content)
                self.show_message("成功", f"日志已保存到: {save_path}")
        except Exception as e:
            self.show_message("错误", f"保存日志失败: {str(e)}")
    
    def refresh_log(self):
        """刷新日志（从文件加载）"""
        self.load_log()
    
    def load_log(self):
        """从文件加载日志"""
        try:
            if os.path.exists(LOG_FILE):
                with open(LOG_FILE, 'r', encoding='utf-8') as f:
                    log_content = f.read()
                    self.log_text.delete("1.0", "end")
                    self.log_text.insert("1.0", log_content)
                    self.log_text.see("end")
        except Exception as e:
            self.log_text.insert("1.0", f"加载日志失败: {str(e)}\n")
    
    def center_dialog(self, dialog, width: int, height: int):
        """使对话框在主窗口居中"""
        self.update_idletasks()
        # 获取主窗口位置
        main_x = self.winfo_x()
        main_y = self.winfo_y()
        main_width = self.winfo_width()
        main_height = self.winfo_height()
        
        # 计算对话框位置（主窗口中心）
        dialog_x = main_x + (main_width - width) // 2
        dialog_y = main_y + (main_height - height) // 2
        
        # 确保对话框不超出屏幕
        screen_width = self.winfo_screenwidth()
        screen_height = self.winfo_screenheight()
        
        if dialog_x < 0:
            dialog_x = 0
        if dialog_y < 0:
            dialog_y = 0
        if dialog_x + width > screen_width:
            dialog_x = screen_width - width
        if dialog_y + height > screen_height:
            dialog_y = screen_height - height
        
        dialog.geometry(f"{width}x{height}+{dialog_x}+{dialog_y}")
    
    def show_message(self, title: str, message: str):
        """显示消息对话框"""
        dialog = ctk.CTkToplevel(self)
        dialog.title(title)
        dialog.geometry("400x200")
        dialog.transient(self)
        dialog.grab_set()
        
        # 居中显示
        self.center_dialog(dialog, 400, 200)
        
        # 内容卡片
        card = ctk.CTkFrame(dialog, fg_color=SURFACE, corner_radius=14)
        card.pack(fill="both", expand=True, padx=14, pady=12)
        
        label = ctk.CTkLabel(card, text=message, font=ctk.CTkFont(size=12), wraplength=330)
        label.pack(pady=(20, 10), padx=16)
        
        btn = ctk.CTkButton(card, text="确定", command=dialog.destroy, width=96,
                            fg_color=PRIMARY_BG, hover_color=PRIMARY_HOVER,
                            text_color=PRIMARY_TEXT, border_width=0)
        btn.pack(pady=(0, 16))
        dialog.after(50, dialog.focus_force)
        
    def show_confirm(self, title: str, message: str) -> bool:
        """显示确认对话框"""
        result = [False]
        
        try:
            dialog = ctk.CTkToplevel(self)
            dialog.title(title)
            dialog.geometry("400x200")
            dialog.transient(self)
            dialog.grab_set()
            dialog.resizable(False, False)
            
            # 居中显示
            self.center_dialog(dialog, 400, 200)
            
            # 内容卡片
            card = ctk.CTkFrame(dialog, fg_color=SURFACE, corner_radius=14)
            card.pack(fill="both", expand=True, padx=14, pady=12)
            
            label = ctk.CTkLabel(card, text=message, font=ctk.CTkFont(size=12), wraplength=330)
            label.pack(pady=(20, 10), padx=16)
            
            btn_frame = ctk.CTkFrame(card, fg_color="transparent", corner_radius=0, border_width=0)
            btn_frame.pack(pady=(0, 16))
            
            def confirm():
                result[0] = True
                dialog.destroy()
            
            def cancel():
                result[0] = False
                dialog.destroy()
            
            # 确定按钮（危险色轻提示）
            confirm_btn = ctk.CTkButton(btn_frame, text="确定", command=confirm, width=96,
                                       fg_color=DANGER_BG, hover_color=DANGER_HOVER,
                                       text_color=DANGER_TEXT, border_color=DANGER_BORDER,
                                       font=ctk.CTkFont(size=12, weight="bold"))
            confirm_btn.pack(side="left", padx=(0, 10))
            
            # 取消按钮
            cancel_btn = ctk.CTkButton(btn_frame, text="取消", command=cancel, width=96,
                                     font=ctk.CTkFont(size=12))
            cancel_btn.pack(side="left", padx=0)
            
            # 绑定回车键和ESC键
            dialog.bind('<Return>', lambda e: confirm())
            dialog.bind('<Escape>', lambda e: cancel())
            dialog.focus_set()
            
            # 等待对话框关闭
            dialog.wait_window()
        except Exception as e:
            print(f"显示确认对话框失败: {e}")
            import traceback
            traceback.print_exc()
            # 如果对话框创建失败，返回False（安全起见）
            return False
        
        return result[0]


def main():
    """主函数"""
    app = DuplicateRemoverApp()
    
    # 如果配置中有上次选择的目录，自动填充
    if app.selected_directory and os.path.isdir(app.selected_directory):
        app.dir_entry.insert(0, app.selected_directory)
    
    app.mainloop()


if __name__ == "__main__":
    main()

