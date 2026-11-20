"""
内存清理主程序入口

参数化启动，供启动器 / 托盘 / 计划任务复用：
  (无参数) 或 --ui   打开完整界面（已在运行时只唤起已有窗口）
  --clean            静默清理一次，不创建任何窗口
  --report <文件>    配合 --clean，把本次结果额外写一份 JSON 给调用方

静默清理不弹窗、不打断用户；结果始终写入 data/last-result.json，
界面与托盘下次读取时即可看到最近一次结果。
"""

import sys
import traceback

MODE_UI = 'ui'
MODE_CLEAN = 'clean'


def parse_args(argv):
    mode = MODE_UI
    report = None
    depth = None
    index = 0
    while index < len(argv):
        arg = argv[index]
        if arg == '--clean':
            mode = MODE_CLEAN
        elif arg == '--ui':
            mode = MODE_UI
        elif arg == '--depth' and index + 1 < len(argv):
            value = argv[index + 1].strip().lower()
            depth = 'deep' if value == 'deep' else 'light'
            index += 1
        elif arg == '--report' and index + 1 < len(argv):
            report = argv[index + 1]
            index += 1
        index += 1
    return mode, report, depth


def run_headless_clean(report_path, depth=None):
    import memory_cleaner
    import store

    # 未显式指定时跟随界面里保存的清理力度
    if depth is None:
        depth = store.load_config()['depth']
    result = memory_cleaner.run_cleanup(depth=depth)
    result = store.save_result(result, 'silent')
    if report_path:
        store.write_report(report_path, result)
    return 0


def main():
    mode, report_path, depth = parse_args(sys.argv[1:])

    if mode == MODE_CLEAN:
        try:
            sys.exit(run_headless_clean(report_path, depth))
        except Exception:
            # 静默模式下不弹窗，错误写 stderr，由调用方按退出码/缺失报告判断
            traceback.print_exc()
            sys.exit(1)

    from gui import run_ui

    run_ui()


if __name__ == '__main__':
    main()
