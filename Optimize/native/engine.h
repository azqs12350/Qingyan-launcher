/* ============================================================================
 *  系统优化 · 执行引擎（原生 C++ 版）
 *  每一条优化是一个独立开关项（ItemDef），可以单独开启 / 关闭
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

/* 需要单独弹危险确认框的项 */
enum ConfirmKind {
    CFM_NONE = 0,
    CFM_MIGRATE,
    CFM_UNINSTALL,
    CFM_FIREWALL,
    CFM_DEFENDER
};

struct ItemDef {
    const wchar_t *group;     /* 分组标题（group 为 nullptr 表示不在列表显示，仅保留给右侧按钮调用） */
    const wchar_t *title;     /* 功能名称（中性名词，不带「关闭/禁用」等动词） */
    const wchar_t *desc;      /* 开 / 关分别代表什么 */
    bool invert;              /* true：开关显示「功能本身」——开 = 功能启用，关 = 执行优化把它关掉 */
    int confirm;              /* ConfirmKind：执行优化动作前是否需要危险确认 */
    bool adminOnly;
    bool needExplorerRestart; /* 该项开关生效是否需要重启资源管理器（用于日志提示） */
    bool configurable;        /* 右侧带「配置」按钮（预装应用清单） */
};

extern const ItemDef ITEMS[];

/* 顺序即执行顺序：所有写注册表的项都排在「重启资源管理器」之前 */
enum {
    IT_EXPLORER_THISPC = 0,
    IT_EXPLORER_HIDDEN,
    IT_EXPLORER_LINK,

    IT_TASKBAR_SEARCH,
    IT_TASKBAR_WIDGETS_DA,
    IT_TASKBAR_WIDGETS,
    IT_TASKBAR_CHAT,
    IT_TASKBAR_VIEW,
    IT_TASKBAR_COPILOT_BTN,
    IT_TASKBAR_START_TRACK,
    IT_TASKBAR_START_RECENT,
    IT_TASKBAR_FEEDS,
    IT_TASKBAR_COPILOT_POLICY,
    IT_TASKBAR_COMBINE,

    IT_PRIVACY_ADID,
    IT_PRIVACY_ACTIVITY,
    IT_PRIVACY_DIAG,
    IT_PRIVACY_INPUT,
    IT_PRIVACY_SUGGEST,
    IT_PRIVACY_LOCKSCREEN,
    IT_PRIVACY_SILENT_APPS,
    IT_PRIVACY_SYNC_NOTIFY,
    IT_PRIVACY_BING,
    IT_PRIVACY_CLOUD,
    IT_PRIVACY_LOCATION,

    IT_PERF_POWER_PLAN,
    IT_PERF_HIBERNATE,
    IT_PERF_DIAGTRACK,
    IT_PERF_DMAPUSH,
    IT_PERF_UWP_BG,
    IT_PERF_GAMEBAR,
    IT_PERF_GAMEDVR,
    IT_PERF_ONEDRIVE,
    IT_PERF_ANIMATION,
    IT_PERF_MENU_DELAY,

    IT_SYS_NO_REBOOT,
    IT_SYS_FIREWALL,
    IT_SYS_DEFENDER,

    IT_MEM_PAGEFILE,
    IT_MEM_MIGRATE,

    IT_APPS_UNINSTALL,
    IT_APPS_HIDE_EXT,

    IT_LAST_RESTART_EXPLORER,

    IT_COUNT
};

struct BloatItem {
    const wchar_t *name;
    const wchar_t *appx;      /* Appx 包名正则片段 */
    const wchar_t *winget;    /* winget ID，nullptr 表示无 */
};

extern const BloatItem BLOAT[];
enum { BLOAT_COUNT = 20 };

/* 执行一个优化项（修改到优化状态），成功返回 true；所有过程通过 logger 汇报 */
bool RunItem(int index, const Params &params);

/* 开关式接口：
   - RunItemEnable：首次开启前自动把要改的注册表值备份到 HKCU\Software\QingYan\Optimize\Backup\<项>，
     再把该项改到优化状态并记录「已开启」标记；失败自动回滚备份
   - RunItemDisable：从备份还原修改前的状态并清除标记
   - IsItemApplied：查询某项当前是否处于已开启状态（用于重启窗口后恢复开关显示） */
bool RunItemEnable(int index, const Params &params);
bool RunItemDisable(int index, const Params &params);
bool IsItemApplied(int index);

/* 读取系统当前真实状态：该项现在是否处于「已优化」状态（用于启动时显示开关位置） */
bool DetectItemState(int index);

/* 当前系统上该项是否适用（服务未安装、Win11 固定合并按钮等不适用项不在列表显示） */
bool IsItemAvailable(int index);

} /* namespace eng */