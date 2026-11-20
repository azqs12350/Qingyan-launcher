"""
图片去重检测核心模块
使用感知哈希算法检测重复图片（支持多线程）
"""
import os
import hashlib
from pathlib import Path
from typing import List, Dict, Tuple, Set
from collections import defaultdict
from concurrent.futures import ThreadPoolExecutor, as_completed
import multiprocessing

import imagehash
from PIL import Image
import numpy as np

from extensions import PIL_SUPPORTED_IMAGE_EXTENSIONS, normalize_extensions


class DuplicateDetector:
    """图片去重检测器"""
    
    def __init__(self, hash_size: int = 8, hashfunc: str = 'phash', image_extensions: set = None):
        """
        初始化检测器
        
        Args:
            hash_size: 哈希大小，越大越精确但越慢
            hashfunc: 哈希算法 ('phash', 'dhash', 'whash', 'average_hash')
            image_extensions: 图片扩展名集合，如果为None则使用 PIL_SUPPORTED_IMAGE_EXTENSIONS
        """
        self.hash_size = hash_size
        self.hashfunc = hashfunc
        self.image_extensions = normalize_extensions(image_extensions) if image_extensions is not None else PIL_SUPPORTED_IMAGE_EXTENSIONS
        
    def get_image_hash(self, image_path: str) -> str:
        """
        获取图片的感知哈希值
        
        Args:
            image_path: 图片路径
            
        Returns:
            哈希值字符串，失败返回None
        """
        try:
            # 检查文件扩展名，某些格式PIL不支持（如SVG、AI、EPS等矢量图）
            ext = Path(image_path).suffix.lower()
            unsupported_formats = {'.svg', '.ai', '.eps'}  # PIL不支持的矢量图格式
            if ext in unsupported_formats:
                # 静默跳过，不打印错误
                return None
            
            with Image.open(image_path) as img:
                # 转换为RGB模式（处理RGBA等格式）
                if img.mode != 'RGB':
                    img = img.convert('RGB')
                
                # 根据算法选择哈希方法
                if self.hashfunc == 'phash':
                    hash_value = imagehash.phash(img, hash_size=self.hash_size)
                elif self.hashfunc == 'dhash':
                    hash_value = imagehash.dhash(img, hash_size=self.hash_size)
                elif self.hashfunc == 'whash':
                    hash_value = imagehash.whash(img, hash_size=self.hash_size)
                else:  # average_hash
                    hash_value = imagehash.average_hash(img, hash_size=self.hash_size)
                
                return str(hash_value)
        except Exception as e:
            # 只对非预期错误打印信息，已知不支持的格式静默跳过
            if 'cannot identify image file' not in str(e).lower():
                print(f"处理图片失败 {image_path}: {e}")
            return None
    
    def get_file_hash(self, file_path: str) -> str:
        """
        获取文件的MD5哈希值（用于完全相同的文件）
        
        Args:
            file_path: 文件路径
            
        Returns:
            MD5哈希值
        """
        hash_md5 = hashlib.md5()
        try:
            with open(file_path, "rb") as f:
                for chunk in iter(lambda: f.read(4096), b""):
                    hash_md5.update(chunk)
            return hash_md5.hexdigest()
        except Exception as e:
            print(f"计算文件MD5失败 {file_path}: {e}")
            return None
    
    def is_image_file(self, file_path: str) -> bool:
        """检查文件是否为图片格式"""
        return Path(file_path).suffix.lower() in self.image_extensions
    
    def scan_directory(self, directory: str, recursive: bool = True) -> List[str]:
        """
        扫描目录获取所有图片文件
        
        Args:
            directory: 目录路径
            recursive: 是否递归扫描子目录
            
        Returns:
            图片文件路径列表
        """
        image_files = []
        path = Path(directory)
        
        if not path.exists():
            return image_files
        
        if recursive:
            pattern = "**/*"
        else:
            pattern = "*"
        
        for file_path in path.glob(pattern):
            if file_path.is_file() and self.is_image_file(str(file_path)):
                image_files.append(str(file_path.resolve()))
        
        return sorted(image_files)
    
    def find_duplicates(self, image_files: List[str], 
                       similarity_threshold: int = 0,
                       progress_callback=None) -> Dict[str, List[str]]:
        """
        查找重复图片
        
        Args:
            image_files: 图片文件列表
            similarity_threshold: 相似度阈值（0-64），0表示完全相同
            progress_callback: 进度回调函数 callback(current, total)
            
        Returns:
            字典，key为代表性图片路径，value为重复图片列表
        """
        total = len(image_files)
        hash_groups = defaultdict(list)
        exact_duplicates = defaultdict(list)
        
        # 第一遍：使用MD5查找完全相同的文件
        for idx, img_path in enumerate(image_files):
            if progress_callback:
                progress_callback(idx, total)
            
            file_hash = self.get_file_hash(img_path)
            if file_hash:
                exact_duplicates[file_hash].append(img_path)
        
        # 第二遍：使用感知哈希查找相似图片
        for idx, img_path in enumerate(image_files):
            if progress_callback:
                progress_callback(idx, total)
            
            img_hash = self.get_image_hash(img_path)
            if img_hash:
                hash_groups[img_hash].append(img_path)
        
        # 合并结果
        duplicates = {}
        
        # 处理完全相同的文件
        for file_hash, files in exact_duplicates.items():
            if len(files) > 1:
                # 选择第一个文件作为代表
                representative = files[0]
                duplicates[representative] = files[1:]
        
        # 处理感知哈希相似的图片
        for img_hash, files in hash_groups.items():
            if len(files) > 1:
                # 检查是否已存在（避免重复）
                for file in files:
                    if file not in duplicates:
                        # 选择第一个文件作为代表
                        representative = file
                        duplicates[representative] = [f for f in files if f != representative]
                        break
        
        # 如果设置了相似度阈值，进一步过滤
        if similarity_threshold > 0:
            filtered_duplicates = {}
            for rep, dup_list in duplicates.items():
                rep_hash = self.get_image_hash(rep)
                if rep_hash:
                    similar_files = [rep]
                    for dup_file in dup_list:
                        dup_hash = self.get_image_hash(dup_file)
                        if dup_hash:
                            # 计算汉明距离
                            hamming_distance = imagehash.hex_to_hash(rep_hash) - imagehash.hex_to_hash(dup_hash)
                            if hamming_distance <= similarity_threshold:
                                similar_files.append(dup_file)
                    
                    if len(similar_files) > 1:
                        filtered_duplicates[rep] = similar_files[1:]
            
            duplicates = filtered_duplicates
        
        return duplicates
    
    def find_duplicates_by_similarity(self, image_files: List[str],
                                     similarity_threshold: int = 5,
                                     progress_callback=None,
                                     max_workers: int = None) -> Dict[str, List[Tuple[str, int]]]:
        """
        根据相似度阈值查找重复图片（多线程优化版本）
        
        Args:
            image_files: 图片文件列表
            similarity_threshold: 汉明距离阈值（0-64），越小越相似
            progress_callback: 进度回调函数
            max_workers: 最大线程数，None表示自动检测
            
        Returns:
            字典，key为图片路径，value为[(相似图片路径, 汉明距离), ...]
        """
        total = len(image_files)
        if total == 0:
            return {}
        
        # 自动检测线程数（根据CPU核心数）
        if max_workers is None:
            cpu_count = multiprocessing.cpu_count()
            # 对于I/O密集型任务（图片读取），可以使用更多线程
            max_workers = min(cpu_count * 2, 16)  # 最多16个线程
        
        hash_map = {}  # 文件路径 -> 哈希值
        duplicates = defaultdict(list)
        
        # 第一阶段：多线程计算所有图片的哈希值
        def compute_hash(img_path):
            return img_path, self.get_image_hash(img_path)
        
        completed = 0
        with ThreadPoolExecutor(max_workers=max_workers) as executor:
            future_to_path = {executor.submit(compute_hash, img_path): img_path 
                             for img_path in image_files}
            
            for future in as_completed(future_to_path):
                completed += 1
                if progress_callback:
                    # 第一阶段：计算哈希（占总进度的一半）
                    progress_callback(completed, total * 2, f"正在计算图片哈希: {completed}/{total} 个文件")
                
                try:
                    img_path, img_hash = future.result()
                    if img_hash:
                        hash_map[img_path] = img_hash
                except Exception as e:
                    print(f"计算哈希失败 {future_to_path[future]}: {e}")
        
        # 第二阶段：多线程比较图片对
        files_list = list(hash_map.keys())
        if len(files_list) < 2:
            return {}
        
        def compare_pair(args):
            i, j, files_list, hash_map, threshold = args
            file1 = files_list[i]
            file2 = files_list[j]
            hash1_str = hash_map[file1]
            hash2_str = hash_map[file2]
            
            try:
                hash1 = imagehash.hex_to_hash(hash1_str)
                hash2 = imagehash.hex_to_hash(hash2_str)
                hamming_distance = hash1 - hash2
                
                if hamming_distance <= threshold:
                    return (file1, file2, hamming_distance)
            except Exception as e:
                print(f"比较失败 {file1} vs {file2}: {e}")
            return None
        
        # 生成所有需要比较的图片对
        comparison_tasks = []
        for i in range(len(files_list)):
            for j in range(i + 1, len(files_list)):
                comparison_tasks.append((i, j, files_list, hash_map, similarity_threshold))
        
        completed = 0
        total_comparisons = len(comparison_tasks)
        with ThreadPoolExecutor(max_workers=max_workers) as executor:
            future_to_task = {executor.submit(compare_pair, task): task 
                             for task in comparison_tasks}
            
            for future in as_completed(future_to_task):
                completed += 1
                if progress_callback:
                    # 进度计算：哈希阶段已完成(files_list)，比较阶段已完成(completed)
                    # 总进度 = 文件数(哈希) + 比较对数
                    # 显示时使用文件数作为总数，避免混淆
                    progress_value = len(files_list) + int((completed / total_comparisons) * len(files_list)) if total_comparisons > 0 else len(files_list)
                    progress_callback(progress_value, len(files_list) * 2, 
                                    f"正在比较图片: {completed}/{total_comparisons} 对 (共 {len(files_list)} 个文件)")
                
                try:
                    result = future.result()
                    if result:
                        file1, file2, hamming_distance = result
                        # 两个文件互相标记为重复
                        duplicates[file1].append((file2, hamming_distance))
                        duplicates[file2].append((file1, hamming_distance))
                except Exception as e:
                    print(f"比较任务失败: {e}")
        
        # 转换为更友好的格式：以组为单位
        processed = set()
        duplicate_groups = {}
        
        for file_path, similar_list in duplicates.items():
            if file_path in processed:
                continue
            
            # 找到所有相关的文件
            group = {file_path}
            for similar_file, _ in similar_list:
                group.add(similar_file)
            
            # 选择最小的文件路径作为代表（通常是最早创建的）
            representative = min(group, key=lambda x: os.path.getctime(x) if os.path.exists(x) else float('inf'))
            group.remove(representative)
            
            duplicate_groups[representative] = sorted(list(group))
            processed.update(group)
            processed.add(representative)
        
        return duplicate_groups
    
    def scan_and_find_duplicates(self, directories, recursive: bool = True,
                                 similarity_threshold: int = 5,
                                 progress_callback=None,
                                 max_workers: int = None) -> Dict[str, List[str]]:
        """
        扫描目录并查找重复图片（完整流程，支持多线程和多文件夹）
        
        Args:
            directories: 要扫描的目录（单个字符串或目录列表）
            recursive: 是否递归扫描子目录
            similarity_threshold: 相似度阈值（0-64），越小越相似
            progress_callback: 进度回调函数 callback(current, total, message)
            max_workers: 最大线程数，None表示自动检测
            
        Returns:
            字典，key为代表图片路径，value为重复图片列表
        """
        # 支持单个目录或多个目录
        if isinstance(directories, str):
            directories = [directories]
        
        # 扫描图片文件
        if progress_callback:
            progress_callback(0, 100, f"正在扫描 {len(directories)} 个文件夹...")
        
        image_files = []
        for directory in directories:
            files = self.scan_directory(directory, recursive=recursive)
            image_files.extend(files)
        
        if not image_files:
            return {}
        
        if progress_callback:
            # 显示找到的文件数和预计比较对数
            total_files = len(image_files)
            estimated_comparisons = total_files * (total_files - 1) // 2 if total_files > 1 else 0
            progress_callback(0, total_files * 2, f"找到 {total_files} 个图片文件（含子文件夹），预计需要比较 {estimated_comparisons} 对图片，正在分析...")
        
        # 查找重复（使用多线程）
        duplicates = self.find_duplicates_by_similarity(
            image_files,
            similarity_threshold=similarity_threshold,
            progress_callback=progress_callback,
            max_workers=max_workers
        )
        
        return duplicates

