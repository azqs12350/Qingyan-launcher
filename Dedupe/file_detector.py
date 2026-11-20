"""
通用重复文件检测器（基于MD5哈希）
支持所有文件类型的重复检测（排除图片和视频，支持多线程）
"""
import os
import hashlib
from pathlib import Path
from typing import List, Dict, Callable
from collections import defaultdict
from concurrent.futures import ThreadPoolExecutor, as_completed
import multiprocessing

from extensions import IMAGE_EXTENSIONS, VIDEO_EXTENSIONS, normalize_extensions


class FileDuplicateDetector:
    """基于MD5哈希的重复文件检测器（排除图片和视频）"""
    
    def __init__(self, image_extensions: set = None, video_extensions: set = None):
        """
        初始化检测器
        
        Args:
            image_extensions: 图片扩展名集合（用于排除），如果为None则使用 IMAGE_EXTENSIONS
            video_extensions: 视频扩展名集合（用于排除），如果为None则使用 VIDEO_EXTENSIONS
        """
        self.chunk_size = 8192  # 8KB chunks for reading large files
        self.IMAGE_EXTENSIONS = normalize_extensions(image_extensions) if image_extensions is not None else IMAGE_EXTENSIONS
        self.VIDEO_EXTENSIONS = normalize_extensions(video_extensions) if video_extensions is not None else VIDEO_EXTENSIONS
    
    def is_image_or_video(self, file_path: str) -> bool:
        """检查文件是否为图片或视频"""
        ext = Path(file_path).suffix.lower()
        return ext in self.IMAGE_EXTENSIONS or ext in self.VIDEO_EXTENSIONS
    
    def calculate_md5(self, file_path: str) -> str:
        """
        计算文件的MD5哈希值
        
        Args:
            file_path: 文件路径
            
        Returns:
            MD5哈希值（hex字符串）
        """
        md5_hash = hashlib.md5()
        try:
            with open(file_path, 'rb') as f:
                # 分块读取，避免大文件占用过多内存
                while chunk := f.read(self.chunk_size):
                    md5_hash.update(chunk)
            return md5_hash.hexdigest()
        except Exception as e:
            print(f"计算MD5失败 {file_path}: {e}")
            return ""
    
    def find_duplicates(self, directories, recursive: bool = True,
                       progress_callback: Callable[[int, int, str], None] = None,
                       max_workers: int = None) -> Dict[str, List[str]]:
        """
        查找重复文件（支持多文件夹）
        
        Args:
            directories: 要扫描的目录（单个字符串或目录列表）
            recursive: 是否递归扫描子目录
            progress_callback: 进度回调函数 (current, total, current_path)
            max_workers: 最大线程数
            
        Returns:
            字典，键为MD5哈希值，值为文件路径列表
        """
        # 支持单个目录或多个目录
        if isinstance(directories, str):
            directories = [directories]
        
        # 第一步：收集所有文件（排除图片和视频）
        all_files = []
        for directory in directories:
            if recursive:
                for root, dirs, files in os.walk(directory):
                    for file in files:
                        file_path = os.path.join(root, file)
                        if os.path.isfile(file_path) and not self.is_image_or_video(file_path):
                            all_files.append(file_path)
            else:
                for item in os.listdir(directory):
                    file_path = os.path.join(directory, item)
                    if os.path.isfile(file_path) and not self.is_image_or_video(file_path):
                        all_files.append(file_path)
        
        total_files = len(all_files)
        if total_files == 0:
            return {}
        
        # 第二步：按文件大小分组（优化：先按大小筛选，减少MD5计算）
        size_groups = defaultdict(list)
        for idx, file_path in enumerate(all_files):
            try:
                file_size = os.path.getsize(file_path)
                size_groups[file_size].append(file_path)
            except Exception:
                continue
            
            if progress_callback:
                progress_callback(idx + 1, total_files, file_path)
        
        # 第三步：只对大小相同的文件计算MD5（多线程优化）
        # 自动检测线程数
        if max_workers is None:
            cpu_count = multiprocessing.cpu_count()
            max_workers = min(cpu_count * 2, 16)  # 最多16个线程
        
        md5_groups = defaultdict(list)
        calculated = 0
        
        # 收集需要计算MD5的文件
        files_to_hash = []
        for file_size, files in size_groups.items():
            if len(files) > 1:  # 只有大小相同的多个文件才需要计算MD5
                files_to_hash.extend(files)
        
        def compute_file_md5(file_path):
            return file_path, self.calculate_md5(file_path)
        
        # 多线程计算MD5
        with ThreadPoolExecutor(max_workers=max_workers) as executor:
            future_to_path = {executor.submit(compute_file_md5, file_path): file_path 
                             for file_path in files_to_hash}
            
            for future in as_completed(future_to_path):
                calculated += 1
                if progress_callback:
                    progress_callback(calculated, total_files, future_to_path[future])
                
                try:
                    file_path, md5_hash = future.result()
                    if md5_hash:
                        md5_groups[md5_hash].append(file_path)
                except Exception as e:
                    print(f"计算MD5失败 {future_to_path[future]}: {e}")
        
        # 第四步：过滤出真正的重复文件（MD5相同且数量>1）
        duplicates = {}
        for md5_hash, file_list in md5_groups.items():
            if len(file_list) > 1:
                # 按文件路径排序，第一个作为代表文件
                file_list.sort()
                duplicates[md5_hash] = file_list
        
        return duplicates
    
    def get_duplicate_groups(self, directories, recursive: bool = True,
                             progress_callback: Callable[[int, int, str], None] = None,
                             max_workers: int = None) -> Dict[str, List[str]]:
        """
        获取重复文件组（格式与图片/视频检测器一致，支持多文件夹）
        
        Args:
            directories: 要扫描的目录（单个字符串或目录列表）
            recursive: 是否递归扫描子目录
            progress_callback: 进度回调函数
            max_workers: 最大线程数
            
        Returns:
            字典，键为代表文件路径，值为重复文件列表
        """
        # 支持单个目录或多个目录
        if isinstance(directories, str):
            directories = [directories]
        
        md5_groups = self.find_duplicates(directories, recursive, progress_callback, max_workers)
        
        # 转换为标准格式：{representative: [duplicates]}
        duplicate_groups = {}
        for md5_hash, file_list in md5_groups.items():
            representative = file_list[0]  # 第一个文件作为代表
            duplicates = file_list[1:]  # 其余为重复文件
            duplicate_groups[representative] = duplicates
        
        return duplicate_groups

