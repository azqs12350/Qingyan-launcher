"""
视频去重检测核心模块
使用关键帧提取和感知哈希检测重复视频（支持多线程）
"""
import os
from pathlib import Path
from typing import List, Dict, Tuple
from collections import defaultdict
from concurrent.futures import ThreadPoolExecutor, as_completed
import multiprocessing

import imagehash
from PIL import Image
import imageio
import numpy as np

from extensions import VIDEO_EXTENSIONS, normalize_extensions


class VideoDuplicateDetector:
    """视频去重检测器"""
    
    def __init__(self, hash_size: int = 8, frames_per_video: int = 5, video_extensions: set = None):
        """
        初始化检测器
        
        Args:
            hash_size: 哈希大小，越大越精确但越慢
            frames_per_video: 每个视频提取的帧数
            video_extensions: 视频扩展名集合，如果为None则使用 VIDEO_EXTENSIONS
        """
        self.hash_size = hash_size
        self.frames_per_video = frames_per_video
        self.video_extensions = normalize_extensions(video_extensions) if video_extensions is not None else VIDEO_EXTENSIONS
        
    def is_video_file(self, file_path: str) -> bool:
        """检查文件是否为视频格式"""
        return Path(file_path).suffix.lower() in self.video_extensions
    
    def extract_frames(self, video_path: str, num_frames: int = None) -> List[Image.Image]:
        """
        从视频中提取关键帧
        
        Args:
            video_path: 视频路径
            num_frames: 要提取的帧数，如果为None则使用默认值
            
        Returns:
            提取的帧列表（PIL Image对象）
        """
        if num_frames is None:
            num_frames = self.frames_per_video
        
        frames = []
        try:
            # 使用imageio读取视频（需要imageio-ffmpeg插件）
            try:
                reader = imageio.get_reader(video_path, 'ffmpeg')
            except Exception:
                # 如果ffmpeg不可用，尝试默认读取器
                reader = imageio.get_reader(video_path)
            
            # 获取总帧数
            try:
                total_frames = reader.count_frames()
            except Exception:
                # 如果无法获取帧数，尝试读取直到失败
                total_frames = 0
                try:
                    while True:
                        reader.get_data(total_frames)
                        total_frames += 1
                        if total_frames > 1000:  # 限制最大尝试次数
                            break
                except Exception:
                    pass
            
            if total_frames == 0:
                reader.close()
                return frames
            
            # 计算采样间隔
            if total_frames <= num_frames:
                # 如果视频帧数少于需要的帧数，提取所有帧
                frame_indices = list(range(total_frames))
            else:
                # 均匀采样
                step = total_frames // (num_frames + 1)
                frame_indices = [step * (i + 1) for i in range(num_frames)]
            
            # 提取帧
            for idx in frame_indices:
                try:
                    if idx >= total_frames:
                        break
                    frame_data = reader.get_data(idx)
                    # 转换为PIL Image
                    frame = Image.fromarray(frame_data)
                    # 转换为RGB（处理RGBA等格式）
                    if frame.mode != 'RGB':
                        frame = frame.convert('RGB')
                    frames.append(frame)
                except Exception as e:
                    print(f"提取帧失败 {video_path} 帧 {idx}: {e}")
                    continue
            
            reader.close()
        except Exception as e:
            print(f"读取视频失败 {video_path}: {e}")
            import traceback
            traceback.print_exc()
        
        return frames
    
    def get_video_hash(self, video_path: str) -> List[str]:
        """
        获取视频的感知哈希值（基于关键帧）
        
        Args:
            video_path: 视频路径
            
        Returns:
            哈希值列表（每个帧一个哈希值），失败返回空列表
        """
        frames = self.extract_frames(video_path)
        hashes = []
        
        for frame in frames:
            try:
                # 使用感知哈希
                hash_value = imagehash.phash(frame, hash_size=self.hash_size)
                hashes.append(str(hash_value))
            except Exception as e:
                print(f"计算哈希失败 {video_path}: {e}")
                continue
        
        return hashes
    
    def scan_directory(self, directory: str, recursive: bool = True) -> List[str]:
        """
        扫描目录获取所有视频文件
        
        Args:
            directory: 目录路径
            recursive: 是否递归扫描子目录
            
        Returns:
            视频文件路径列表
        """
        video_files = []
        path = Path(directory)
        
        if not path.exists():
            return video_files
        
        if recursive:
            pattern = "**/*"
        else:
            pattern = "*"
        
        for file_path in path.glob(pattern):
            if file_path.is_file() and self.is_video_file(str(file_path)):
                video_files.append(str(file_path.resolve()))
        
        return sorted(video_files)
    
    def calculate_similarity(self, hash_list1: List[str], hash_list2: List[str]) -> float:
        """
        计算两个视频的相似度
        
        Args:
            hash_list1: 第一个视频的哈希列表
            hash_list2: 第二个视频的哈希列表
            
        Returns:
            相似度分数（0-1，1表示完全相同）
        """
        if not hash_list1 or not hash_list2:
            return 0.0
        
        # 计算所有帧对之间的最小汉明距离
        min_distances = []
        for h1 in hash_list1:
            hash1 = imagehash.hex_to_hash(h1)
            min_dist = float('inf')
            for h2 in hash_list2:
                hash2 = imagehash.hex_to_hash(h2)
                hamming_dist = hash1 - hash2
                min_dist = min(min_dist, hamming_dist)
            min_distances.append(min_dist)
        
        # 计算平均相似度（汉明距离越小越相似）
        max_hash_dist = self.hash_size * self.hash_size * 2  # 最大可能的汉明距离
        avg_similarity = 1.0 - (sum(min_distances) / len(min_distances)) / max_hash_dist
        
        return max(0.0, min(1.0, avg_similarity))
    
    def find_duplicates(self, video_files: List[str],
                       similarity_threshold: float = 0.8,
                       progress_callback=None,
                       max_workers: int = None) -> Dict[str, List[Tuple[str, float]]]:
        """
        查找重复视频（多线程优化版本）
        
        Args:
            video_files: 视频文件列表
            similarity_threshold: 相似度阈值（0-1），0.8表示80%相似
            progress_callback: 进度回调函数 callback(current, total, message)
            max_workers: 最大线程数，None表示自动检测
            
        Returns:
            字典，key为代表性视频路径，value为[(相似视频路径, 相似度), ...]
        """
        total = len(video_files)
        if total == 0:
            return {}
        
        # 自动检测线程数
        if max_workers is None:
            cpu_count = multiprocessing.cpu_count()
            # 视频处理是CPU和I/O密集型，使用适中数量的线程
            max_workers = min(cpu_count, 8)  # 最多8个线程（视频处理较慢）
        
        video_hashes = {}  # 文件路径 -> 哈希列表
        duplicates = defaultdict(list)
        
        # 第一阶段：多线程计算所有视频的哈希值
        def compute_video_hash(video_path):
            return video_path, self.get_video_hash(video_path)
        
        completed = 0
        with ThreadPoolExecutor(max_workers=max_workers) as executor:
            future_to_path = {executor.submit(compute_video_hash, video_path): video_path 
                             for video_path in video_files}
            
            for future in as_completed(future_to_path):
                completed += 1
                if progress_callback:
                    video_name = os.path.basename(future_to_path[future])
                    progress_callback(completed * 2, total * 2, 
                                    f"正在分析视频: {video_name} ({completed}/{total})")
                
                try:
                    video_path, hashes = future.result()
                    if hashes:
                        video_hashes[video_path] = hashes
                except Exception as e:
                    print(f"计算视频哈希失败 {future_to_path[future]}: {e}")
        
        # 第二阶段：多线程比较视频对
        files_list = list(video_hashes.keys())
        if len(files_list) < 2:
            return {}
        
        def compare_video_pair(args):
            i, j, files_list, video_hashes, threshold = args
            file1 = files_list[i]
            file2 = files_list[j]
            hash_list1 = video_hashes[file1]
            hash_list2 = video_hashes[file2]
            
            try:
                similarity = self.calculate_similarity(hash_list1, hash_list2)
                if similarity >= threshold:
                    return (file1, file2, similarity)
            except Exception as e:
                print(f"比较失败 {file1} vs {file2}: {e}")
            return None
        
        # 生成所有需要比较的视频对
        comparison_tasks = []
        for i in range(len(files_list)):
            for j in range(i + 1, len(files_list)):
                comparison_tasks.append((i, j, files_list, video_hashes, similarity_threshold))
        
        completed = 0
        total_comparisons = len(comparison_tasks)
        with ThreadPoolExecutor(max_workers=max_workers) as executor:
            future_to_task = {executor.submit(compare_video_pair, task): task 
                             for task in comparison_tasks}
            
            for future in as_completed(future_to_task):
                completed += 1
                if progress_callback:
                    current = len(files_list) + completed
                    progress_callback(current, total * 2, 
                                    f"正在比较视频: {completed}/{total_comparisons}")
                
                try:
                    result = future.result()
                    if result:
                        file1, file2, similarity = result
                        # 两个文件互相标记为重复
                        duplicates[file1].append((file2, similarity))
                        duplicates[file2].append((file1, similarity))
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
            
            # 为每个重复文件添加相似度信息
            duplicate_list = []
            for dup_file in group:
                # 找到对应的相似度
                similarity = 0.0
                for sim_file, sim_score in similar_list:
                    if sim_file == dup_file:
                        similarity = sim_score
                        break
                duplicate_list.append((dup_file, similarity))
            
            # 按相似度排序
            duplicate_list.sort(key=lambda x: x[1], reverse=True)
            duplicate_groups[representative] = [f[0] for f in duplicate_list]  # 只保留文件路径
            
            processed.update(group)
            processed.add(representative)
        
        return duplicate_groups
    
    def scan_and_find_duplicates(self, directories, recursive: bool = True,
                                 similarity_threshold: float = 0.7,
                                 progress_callback=None,
                                 max_workers: int = None) -> Dict[str, List[str]]:
        """
        扫描目录并查找重复视频（完整流程，支持多线程和多文件夹）
        
        Args:
            directories: 要扫描的目录（单个字符串或目录列表）
            recursive: 是否递归扫描子目录
            similarity_threshold: 相似度阈值（0-1），越大越相似
            progress_callback: 进度回调函数 callback(current, total, message)
            max_workers: 最大线程数，None表示自动检测
            
        Returns:
            字典，key为代表视频路径，value为重复视频列表
        """
        # 支持单个目录或多个目录
        if isinstance(directories, str):
            directories = [directories]
        
        # 扫描视频文件
        if progress_callback:
            progress_callback(0, 100, f"正在扫描 {len(directories)} 个文件夹...")
        
        video_files = []
        for directory in directories:
            files = self.scan_directory(directory, recursive=recursive)
            video_files.extend(files)
        
        if not video_files:
            return {}
        
        if progress_callback:
            progress_callback(0, len(video_files) * 2, f"找到 {len(video_files)} 个视频文件，正在分析...")
        
        # 查找重复（使用多线程）
        duplicates = self.find_duplicates(
            video_files,
            similarity_threshold=similarity_threshold,
            progress_callback=progress_callback,
            max_workers=max_workers
        )
        
        return duplicates

