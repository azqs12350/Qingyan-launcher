"""
空文件夹检测模块
检测完全为空的文件夹（包括检查隐藏文件）
"""
import os
from pathlib import Path
from typing import List, Set


class EmptyFolderDetector:
    """空文件夹检测器"""
    
    def __init__(self):
        """初始化检测器"""
        pass
    
    def is_folder_empty(self, folder_path: str, include_hidden: bool = True) -> bool:
        """
        检查文件夹是否为空
        
        Args:
            folder_path: 文件夹路径
            include_hidden: 是否检查隐藏文件（默认True，必须检查）
            
        Returns:
            True如果文件夹为空（包括没有隐藏文件），False otherwise
        """
        try:
            if not os.path.isdir(folder_path):
                return False
            
            # 获取文件夹中的所有条目（包括隐藏文件）
            items = os.listdir(folder_path)
            
            # 如果include_hidden为True，需要检查所有文件（包括隐藏的）
            if include_hidden:
                # 使用os.scandir获取所有条目，包括隐藏文件
                with os.scandir(folder_path) as entries:
                    for entry in entries:
                        # 检查是否有任何文件或文件夹（包括隐藏的）
                        return False
                return True
            else:
                # 只检查可见文件
                return len(items) == 0
                
        except PermissionError:
            # 如果没有权限访问，认为不是空文件夹
            return False
        except Exception as e:
            print(f"检查文件夹失败 {folder_path}: {e}")
            return False
    
    def scan_empty_folders(self, directory: str, recursive: bool = True, 
                          progress_callback=None) -> List[str]:
        """
        扫描空文件夹
        
        Args:
            directory: 要扫描的目录
            recursive: 是否递归扫描子目录
            progress_callback: 进度回调函数 callback(current, total, current_path)
            
        Returns:
            空文件夹路径列表
        """
        empty_folders = []
        scanned_folders = set()
        
        def scan_recursive(current_dir: str):
            """递归扫描文件夹"""
            try:
                if current_dir in scanned_folders:
                    return
                scanned_folders.add(current_dir)
                
                # 获取所有子目录
                subdirs = []
                try:
                    with os.scandir(current_dir) as entries:
                        for entry in entries:
                            if entry.is_dir(follow_symlinks=False):
                                subdirs.append(entry.path)
                except PermissionError:
                    return
                except Exception as e:
                    print(f"扫描目录失败 {current_dir}: {e}")
                    return
                
                # 如果递归扫描，先扫描子目录
                if recursive:
                    for subdir in subdirs:
                        scan_recursive(subdir)
                
                # 检查当前目录是否为空
                if progress_callback:
                    progress_callback(len(scanned_folders), len(scanned_folders), current_dir)
                
                if self.is_folder_empty(current_dir, include_hidden=True):
                    empty_folders.append(current_dir)
                    
            except Exception as e:
                print(f"处理目录失败 {current_dir}: {e}")
        
        # 开始扫描
        scan_recursive(directory)
        
        # 按路径排序
        empty_folders.sort()
        
        return empty_folders
    
    def delete_empty_folder(self, folder_path: str) -> bool:
        """
        删除空文件夹
        
        Args:
            folder_path: 要删除的文件夹路径
            
        Returns:
            True if successful, False otherwise
        """
        try:
            if not os.path.exists(folder_path):
                return False
            
            # 再次确认文件夹为空（安全措施）
            if not self.is_folder_empty(folder_path, include_hidden=True):
                return False
            
            # 删除文件夹
            os.rmdir(folder_path)
            return True
        except Exception as e:
            print(f"删除文件夹失败 {folder_path}: {e}")
            return False

