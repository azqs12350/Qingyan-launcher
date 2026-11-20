"""共享运行时自检：校验解释器版本与各工具的关键导入。

用法： runtime\\python\\python.exe runtime\\check_imports.py
返回码 0 表示全部通过，1 表示有缺失（缺失项会打印出来）。
"""

import importlib
import sys

# 3.11.x 是运行时基线：PyQt5 / faiss-cpu 等二进制轮子都只针对这个版本构建
REQUIRED_PYTHON = (3, 11)

# 每个工具的关键导入模块，新增 Python 工具时在这里追加一组即可
TOOL_MODULES = {
    'Clicker': ['PyQt5.QtWidgets', 'pynput'],
    'Dedupe': [
        'tkinter',
        'customtkinter',
        'PIL',
        'numpy',
        'cv2',
        'faiss',
        'imagehash',
        'scipy',
        'skimage',
        'imageio',
        'rich',
        'tifffile',
        'watchdog',
    ],
    'MemClean': ['PyQt5.QtWidgets', 'PyQt5.QtNetwork'],
    'Optimize': ['customtkinter', 'tkinter'],
    'video': ['yt_dlp', 'playwright', 'win32crypt', 'Cryptodome'],
}


def main():
    version = '%d.%d.%d' % sys.version_info[:3]
    if sys.version_info[:2] != REQUIRED_PYTHON:
        print('ERROR: Python %s, need %d.%d.x' % (version, REQUIRED_PYTHON[0], REQUIRED_PYTHON[1]))
        return 1

    print('Python %s at %s' % (version, sys.executable))

    failures = 0
    for tool, modules in TOOL_MODULES.items():
        missing = []
        for module in modules:
            try:
                importlib.import_module(module)
            except Exception as exc:  # 缺失或加载失败都要在修复时暴露出来
                missing.append('%s (%s: %s)' % (module, type(exc).__name__, exc))
        if missing:
            failures += 1
            print('[%s] MISSING: %s' % (tool, '; '.join(missing)))
        else:
            print('[%s] ok' % tool)

    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
