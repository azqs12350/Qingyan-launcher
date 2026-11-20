"""
统一扩展名定义模块
所有检测器从此处导入扩展名集合，避免各文件硬编码不一致
"""

# —— 图片扩展名（完整覆盖常见格式）——
IMAGE_EXTENSIONS = {
    '.jpg', '.jpeg', '.jpe', '.jfif', '.pjpeg', '.pjp',
    '.png', '.apng',
    '.bmp', '.dib',
    '.gif',
    '.webp',
    '.tiff', '.tif',
    '.ico', '.icon',
    '.svg', '.ai', '.eps',         # 矢量图
    '.heic', '.heif', '.hif',      # Apple HEIC
    '.raw', '.cr2', '.nef', '.orf', '.sr2', '.arw', '.dng', '.rw2', '.raf',  # 相机 RAW
    '.psd', '.psb',                # Photoshop
    '.tga', '.pcx', '.ppm', '.pgm', '.pbm',
    '.exr', '.hdr',                # HDR
}

# —— 视频扩展名（完整覆盖常见格式）——
VIDEO_EXTENSIONS = {
    '.mp4', '.mpv', '.m4v',
    '.avi',
    '.mov', '.qt',
    '.mkv', '.mk3d', '.webm',
    '.flv', '.f4v',
    '.wmv', '.asf',
    '.3gp', '.3g2',
    '.mpg', '.mpeg', '.mpe', '.m2t', '.m2ts', '.mts', '.ts',
    '.rm', '.rmvb', '.vob', '.divx', '.ogv', '.dat',
}

# —— 快捷常量：PIL/imagehash 能处理的图片（排除矢量图/RAW/PSD 等 PIL 不支持的）——
PIL_SUPPORTED_IMAGE_EXTENSIONS = {
    '.jpg', '.jpeg', '.jpe', '.jfif', '.pjpeg', '.pjp',
    '.png', '.apng',
    '.bmp', '.dib',
    '.gif',
    '.webp',
    '.tiff', '.tif',
    '.ico', '.tga', '.pcx', '.ppm', '.pgm', '.pbm',
}


def normalize_extensions(exts):
    """把任意形式的扩展名列表/集合归一化为以点开头的小写集合"""
    if exts is None:
        return None
    return {ext.lower() if ext.startswith('.') else '.' + ext.lower() for ext in exts}
