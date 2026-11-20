"""
系统优化主程序入口

参数化启动：
  (无参数) 或 --ui          打开完整界面
  --run <id1,id2,...>       静默执行指定模块，退出码=失败数
  --list                    列出所有模块 id 与标题
"""

import json
import sys


def parse_args(argv):
    mode = 'ui'
    ids = []
    i = 0
    while i < len(argv):
        a = argv[i]
        if a == '--ui':
            mode = 'ui'
        elif a == '--run' and i + 1 < len(argv):
            mode = 'run'
            ids = [x.strip() for x in argv[i + 1].split(',') if x.strip()]
            i += 1
        elif a == '--list':
            mode = 'list'
        i += 1
    return mode, ids


def cmd_list():
    import optimizer
    out = []
    for m in optimizer.MODULE_DEFS:
        out.append({'id': m['id'], 'title': m['title'],
                    'admin_required': m.get('admin_required', False),
                    'desc': m['desc']})
    print(json.dumps(out, ensure_ascii=False, indent=2))
    return 0


def cmd_run(ids):
    import optimizer
    failures = 0

    def cb(level, msg):
        prefix = {'info': '  ', 'ok': '✔ ', 'warn': '⚠ ', 'fail': '✗ '}.get(level, '  ')
        print(f'{prefix}{msg}', flush=True)

    logger = optimizer.Logger(callback=cb)
    logger.info(f'静默执行: {ids}')
    results = optimizer.run_modules(ids, logger)
    failures = sum(1 for v in results.values() if not v)
    logger.info(f'完成: {len(results) - failures}/{len(results)} 成功')
    return 1 if failures else 0


def main():
    mode, ids = parse_args(sys.argv[1:])

    if mode == 'list':
        sys.exit(cmd_list())

    if mode == 'run':
        sys.exit(cmd_run(ids))

    # UI
    from gui import run_ui
    run_ui()


if __name__ == '__main__':
    main()
