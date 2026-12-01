/* ============================================================================
 *  系统优化 · 执行引擎（原生 C++ 版）
 *  对应 Python 版 optimizer.py：同样的模块清单、同样的注册表/服务/命令行动作
 * ==========================================================================*/
#pragma once

#include <windows.h>
#include <string>
#include <vector>

namespace eng {

enum Level { LV_INFO = 0, LV_OK = 1, LV_WARN = 2, LV_FAIL = 3 };
typedef void (*LogFn)(int level, const wchar_t *msg);
void SetLogger(LogFn fn);

bool IsAdmin();

struct Params {
    std::wstring drive = L"D";
    int initMb = 4096;
    int maxMb = 8192;
    std::wstring migrateTarget = L"D:\\用户文件夹";
    std::vector<int> bloatSelection;      /* BLOAT 下标，空 = 一个都不卸 */
};

struct ModuleDef {
    const wchar_t *title;
    const wchar_t *desc;
    bool adminOnly;
    bool configurable;
    bool defaultOn;
};

extern const ModuleDef MODULES[];
enum { MODULE_COUNT = 13 };

enum {
    MOD_EXPLORER = 0,
    MOD_TASKBAR,
    MOD_TASKBAR_COMBINED,
    MOD_PRIVACY,
    MOD_PERFORMANCE,
    MOD_NO_REBOOT,
    MOD_FIREWALL,
    MOD_PAGEFILE,
    MOD_DEFENDER,
    MOD_UNINSTALL,
    MOD_RESTART_EXPLORER,
    MOD_MIGRATE,
    MOD_HIDE_EXT
};

struct BloatItem {
    const wchar_t *name;
    const wchar_t *appx;      /* Appx 包名正则片段 */
    const wchar_t *winget;    /* winget ID，nullptr 表示无 */
};

extern const BloatItem BLOAT[];
enum { BLOAT_COUNT = 20 };

/* 执行一个模块，成功返回 true；所有过程通过 logger 汇报 */
bool RunModule(int index, const Params &params);

} /* namespace eng */
