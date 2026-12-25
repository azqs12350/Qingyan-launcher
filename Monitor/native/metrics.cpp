// 指标采集：CPU / 内存走 kernel32，磁盘 / GPU 走 PDH（性能计数器），网络走 IP Helper。
// 对应旧版 Monitor.ps1 里的 Get-CimInstance 分支，但单次采样从约 300ms 降到毫秒级。
// winsock2 / ws2ipdef 必须在 windows.h 之前，netioapi.h 的 MIB_IF_ROW2 才可见。
#include <winsock2.h>
#include <ws2tcpip.h>

#include "monitor.h"

#include <pdh.h>
#include <pdhmsg.h>

#include <iphlpapi.h>
#include <netioapi.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace mon {

namespace {

const double kMB = 1048576.0;
const wchar_t* kGpuClassKey =
    L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}";

const wchar_t* kCsvHeader =
    L"Timestamp,CPU_Percent,Memory_Used_MB,Memory_Total_MB,Memory_Percent,Disk_Active_Percent,"
    L"Disk_Read_MBps,Disk_Write_MBps,Net_Down_KBps,Net_Up_KBps,GPU_Status,GPU_Util_Percent,"
    L"GPU_Mem_Used_MB,GPU_Mem_Total_MB,CPU_Power_W,Total_Power_W,Power_Mode";

unsigned long long fileTimeToU64(const FILETIME& ft) {
  ULARGE_INTEGER li;
  li.LowPart = ft.dwLowDateTime;
  li.HighPart = ft.dwHighDateTime;
  return li.QuadPart;
}

std::wstring toLower(std::wstring text) {
  for (auto& ch : text) ch = (wchar_t)towlower(ch);
  return text;
}

std::string toUtf8(const std::wstring& text) {
  if (text.empty()) return std::string();
  int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), nullptr, 0, nullptr,
                                 nullptr);
  std::string out((size_t)size, '\0');
  WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), out.data(), size, nullptr, nullptr);
  return out;
}

std::wstring stampNow(const wchar_t* pattern) {
  SYSTEMTIME st;
  GetLocalTime(&st);
  wchar_t buf[64];
  swprintf(buf, 64, pattern, st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
  return std::wstring(buf);
}

// 追加写 UTF-8 文本；文件为空时先写 BOM，与旧版 Set-Content -Encoding UTF8 的结果一致。
bool appendUtf8(const std::wstring& path, const std::wstring& text, bool leadingBom) {
  std::string bytes = toUtf8(text);
  // FILE_APPEND_DATA：每次写入都追加到文件末尾
  HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA | GENERIC_READ,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return false;

  LARGE_INTEGER size = {};
  bool empty = !GetFileSizeEx(file, &size) || size.QuadPart == 0;
  bool ok = true;
  if (empty && leadingBom) {
    const char bom[3] = {(char)0xEF, (char)0xBB, (char)0xBF};
    DWORD written = 0;
    ok = WriteFile(file, bom, 3, &written, nullptr) && written == 3;
  }
  if (ok) {
    DWORD written = 0;
    ok = WriteFile(file, bytes.data(), (DWORD)bytes.size(), &written, nullptr) &&
         written == (DWORD)bytes.size();
  }
  CloseHandle(file);
  return ok;
}

// GPU 计数器实例名形如 pid_1234_luid_0x0000_0x0000_phys_0_eng_0_engtype_3D，
// 适配器内存 / 上限形如 luid_0x0000_0x0000_phys_0。截到 luid 开头即适配器键。
std::wstring adapterKey(const std::wstring& name) {
  size_t luid = name.find(L"luid_");
  if (luid == std::wstring::npos) return name;
  size_t tail = name.find(L"_eng_", luid);
  if (tail == std::wstring::npos) return name.substr(luid);
  return name.substr(luid, tail - luid);
}

// 显卡整卡功耗（TBP/TGP，瓦）速查表：只用于估算 GPU 那一段功耗，键名是型号里的小写片段。
// 顺序上「带后缀的型号」必须排在「无后缀型号」前面（6600 xt 在 6600 前）。
struct GpuTdpEntry {
  const wchar_t* key;
  double tdpW;
};

const GpuTdpEntry kGpuTdpTable[] = {
    // AMD RX 9000 / 7000 / 6000 系
    {L"9070 xt", 304}, {L"9070", 220}, {L"9060 xt", 160},
    {L"7900 xtx", 355}, {L"7900 xt", 315}, {L"7900 gre", 260}, {L"7800 xt", 263},
    {L"7700 xt", 245}, {L"7600 xt", 165}, {L"7600", 165},
    {L"6950 xt", 335}, {L"6900 xt", 300}, {L"6800 xt", 300}, {L"6800", 250},
    {L"6750 xt", 250}, {L"6750 gre", 230}, {L"6700 xt", 230}, {L"6700", 170},
    {L"6650 xt", 180}, {L"6600 xt", 160}, {L"6600", 132}, {L"6500 xt", 107}, {L"6400", 53},
    // NVIDIA RTX 50 / 40 / 30 / 20 / 16 / 10 系
    {L"5090", 575}, {L"5080", 360}, {L"5070 ti", 300}, {L"5070", 250}, {L"5060 ti", 180}, {L"5060", 145},
    {L"4090", 450}, {L"4080", 320}, {L"4070 ti", 285}, {L"4070", 200}, {L"4060 ti", 160}, {L"4060", 115},
    {L"3090", 350}, {L"3080", 320}, {L"3070", 220}, {L"3060 ti", 200}, {L"3060", 170}, {L"3050", 130},
    {L"2080", 250}, {L"2070", 185}, {L"2060", 160}, {L"1660", 120}, {L"1060", 120},
    // Intel Arc
    {L"arc a770", 225}, {L"arc a750", 225}, {L"arc a380", 75},
};

// 按型号查整卡功耗；查不到时区分核显与未知独显（integrated 标记是否核显）
double lookupGpuTdp(const std::wstring& lower, bool* integrated) {
  *integrated = false;
  for (const GpuTdpEntry& entry : kGpuTdpTable) {
    if (lower.find(entry.key) != std::wstring::npos) return entry.tdpW;
  }
  // 核显：Intel 非 Arc 显卡（UHD / Iris Xe）或 AMD APU 核显（Radeon(TM) Graphics、Radeon 780M）
  bool intelNonArc = lower.find(L"intel") != std::wstring::npos &&
                     lower.find(L"arc") == std::wstring::npos;
  bool radeonIgr = lower.find(L"radeon") != std::wstring::npos &&
                   lower.find(L" rx") == std::wstring::npos;
  if (intelNonArc || radeonIgr) {
    *integrated = true;
    return 15.0;
  }
  // 表里没收录的独显：按常见中端卡给一个中性默认值
  return 120.0;
}

}  // namespace

const wchar_t* gpuStateName(GpuState state) {
  switch (state) {
    case GpuOk:
      return L"ok";
    case GpuNoDriver:
      return L"nodriver";
    case GpuReadFail:
      return L"readfail";
    default:
      return L"init";
  }
}

std::wstring formatNum(double value, int decimals, bool grouping) {
  if (decimals < 0) decimals = 0;
  if (decimals > 6) decimals = 6;
  if (std::fabs(value) < 0.5 * std::pow(10.0, -decimals)) value = 0.0;  // 不显示 -0.0

  wchar_t raw[80];
  swprintf(raw, 80, L"%.*f", decimals, value);
  if (!grouping) return std::wstring(raw);

  std::wstring text(raw);
  size_t dot = text.find(L'.');
  std::wstring integer = dot == std::wstring::npos ? text : text.substr(0, dot);
  std::wstring fraction = dot == std::wstring::npos ? L"" : text.substr(dot);

  bool negative = !integer.empty() && integer[0] == L'-';
  std::wstring digits = negative ? integer.substr(1) : integer;

  std::wstring grouped;
  int count = 0;
  for (size_t i = digits.size(); i-- > 0;) {
    grouped.push_back(digits[i]);
    if (++count == 3 && i > 0) {
      grouped.push_back(L',');
      count = 0;
    }
  }
  std::wstring result;
  if (negative) result.push_back(L'-');
  for (size_t i = grouped.size(); i-- > 0;) result.push_back(grouped[i]);
  return result + fraction;
}

std::wstring formatRate(double bps) {
  if (bps >= kMB) return formatNum(bps / kMB, 2) + L" MB/s";
  if (bps >= 1024.0) return formatNum(bps / 1024.0, 1) + L" KB/s";
  return formatNum(bps, 0) + L" B/s";
}

Collector::Collector(const std::wstring& logDir) : logDir_(logDir) {
  metrics_.gpuState = GpuInit;
}

Collector::~Collector() {
  if (diskQuery_) PdhCloseQuery((PDH_HQUERY)diskQuery_);
  if (gpuQuery_) PdhCloseQuery((PDH_HQUERY)gpuQuery_);
}

// 追加一条记录：只打开文件一次，空文件时补 BOM + 表头，然后写正文。
// 不长期持有句柄：日志文件随时可以被分析脚本或用户移动/删除/归档。
bool Collector::appendRecord(const std::wstring& path, const std::wstring& header,
                             const std::wstring& line) {
  HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA | GENERIC_READ,
                            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                            OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return false;

  LARGE_INTEGER size = {};
  bool empty = !GetFileSizeEx(file, &size) || size.QuadPart == 0;
  DWORD written = 0;
  bool ok = true;
  if (empty) {
    const char bom[3] = {(char)0xEF, (char)0xBB, (char)0xBF};
    ok = WriteFile(file, bom, 3, &written, nullptr) && written == 3;
    if (ok) {
      std::string text = toUtf8(header + L"\r\n");
      ok = WriteFile(file, text.data(), (DWORD)text.size(), &written, nullptr) &&
           written == (DWORD)text.size();
    }
  }
  if (ok) {
    std::string text = toUtf8(line);
    ok = WriteFile(file, text.data(), (DWORD)text.size(), &written, nullptr) &&
         written == (DWORD)text.size();
  }
  CloseHandle(file);
  return ok;
}

// 只保留 30 天内的 perf_*.txt；按每 10 秒一行算，一天约 8600 行，不清理会无限长
void Collector::purgeOldLogs() {
  const ULONGLONG kKeep = 30ULL * 24ULL * 3600ULL * 10000000ULL;
  WIN32_FIND_DATAW fd = {};
  HANDLE find = FindFirstFileW((logDir_ + L"\\perf_*.txt").c_str(), &fd);
  if (find == INVALID_HANDLE_VALUE) return;

  FILETIME nowFt = {};
  GetSystemTimeAsFileTime(&nowFt);
  ULARGE_INTEGER now;
  now.LowPart = nowFt.dwLowDateTime;
  now.HighPart = nowFt.dwHighDateTime;

  do {
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
    ULARGE_INTEGER written;
    written.LowPart = fd.ftLastWriteTime.dwLowDateTime;
    written.HighPart = fd.ftLastWriteTime.dwHighDateTime;
    if (now.QuadPart > written.QuadPart && now.QuadPart - written.QuadPart > kKeep) {
      DeleteFileW((logDir_ + L"\\" + fd.cFileName).c_str());
    }
  } while (FindNextFileW(find, &fd));
  FindClose(find);
}

// 只做不阻塞的部分：GPU 探测、打开计数器、采第一帧、建立 CPU 基线。
void Collector::begin() {
  purgeOldLogs();
  probePlatform();
  probeGpu();

  if (openDiskQuery()) {
    PdhCollectQueryData((PDH_HQUERY)diskQuery_);
  }
  if (gpuQuery_) PdhCollectQueryData((PDH_HQUERY)gpuQuery_);
  openPowerQueries();  // 只建基线，功耗值下一拍才有

  readCpu();
  readMemory();
}

// 350ms 后补齐第二帧：磁盘速率、GPU 利用率/显存在两帧之后才成立。
void Collector::finishPriming() {
  readDisk();  // 内部再采一次，与首帧间隔 ≥350ms，速率值有效
  if (gpuQuery_) {
    PdhCollectQueryData((PDH_HQUERY)gpuQuery_);
    evaluateGpuState();
  }
  readPower();  // 与 begin 的基线间隔 ≥350ms，RAPL 功耗已可读
  readCpu();
}

// 睡眠/唤醒：PDH 计数器与差值基线都跨越了睡眠间隔，醒来第一拍会算出跨睡眠的均值，
// 所以全部丢弃重建，宁可先显示一拍「—」
void Collector::onResume() {
  prevCpuTotal_ = 0;
  prevCpuIdle_ = 0;
  cpuPrimed_ = false;

  prevRx_ = 0;
  prevTx_ = 0;
  netPrimed_ = false;
  prevNetQpc_ = LARGE_INTEGER{};

  if (diskQuery_) {
    PdhCloseQuery((PDH_HQUERY)diskQuery_);
    diskQuery_ = nullptr;
    diskPct_ = nullptr;
    diskIdle_ = nullptr;
    diskRead_ = nullptr;
    diskWrite_ = nullptr;
  }
  if (openDiskQuery()) {
    PdhCollectQueryData((PDH_HQUERY)diskQuery_);  // 只建基线
  }
  metrics_.hasDisk = false;

  if (gpuQuery_) {
    PdhCloseQuery((PDH_HQUERY)gpuQuery_);
    gpuQuery_ = nullptr;
    gpuEngine_ = nullptr;
    gpuAdapterMem_ = nullptr;
    gpuAdapterLimit_ = nullptr;
  }
  gpuFailCount_ = 0;
  metrics_.hasGpuUtil = false;
  metrics_.hasGpuMem = false;
  if (metrics_.gpuState != GpuNoDriver) {
    // 下一次 GPU 采样会重新 probeGpu（state 非 NoDriver 即走探测分支）
    metrics_.gpuState = GpuInit;
    metrics_.gpuMsg = L"恢复中…";
  }

  metrics_.hasCpu = false;
  metrics_.hasNet = false;

  // 功耗：RAPL/电池计数器跨睡眠同样失效，重开并等下一拍重建读数
  closePowerQueries();
  metrics_.hasPower = false;
  metrics_.powerMeasured = false;
  metrics_.hasCpuPower = false;
  openPowerQueries();

  readCpu();  // 建立新的差值基线
  readMemory();
  readNetwork();
}

bool Collector::fetchItems(void* counter, std::vector<BYTE>& buf, void** items, DWORD* count) {
  if (!counter) return false;

  DWORD size = 0;
  DWORD n = 0;
  PDH_STATUS status =
      PdhGetFormattedCounterArrayW((PDH_HCOUNTER)counter, PDH_FMT_DOUBLE, &size, &n, nullptr);
  if (status != (PDH_STATUS)PDH_MORE_DATA && status != (PDH_STATUS)ERROR_SUCCESS) return false;
  if (size == 0 || n == 0) return false;

  // 缓冲区复用；实例数增长时只扩容不重建
  if (buf.size() < size) buf.resize(size);
  DWORD capacity = (DWORD)buf.size();
  n = 0;
  status = PdhGetFormattedCounterArrayW((PDH_HCOUNTER)counter, PDH_FMT_DOUBLE, &capacity, &n,
                                        (PDH_FMT_COUNTERVALUE_ITEM_W*)buf.data());
  // 两轮之间实例数暴涨时 PDH 会回 PDH_MORE_DATA，交给下一拍再取
  if (status != (PDH_STATUS)ERROR_SUCCESS) return false;

  *items = buf.data();
  *count = n;
  return true;
}

bool Collector::openDiskQuery() {
  PDH_HQUERY query = nullptr;
  if (PdhOpenQueryW(nullptr, 0, &query) != ERROR_SUCCESS) return false;

  PDH_HCOUNTER pct = nullptr;
  PDH_HCOUNTER idle = nullptr;
  PDH_HCOUNTER read = nullptr;
  PDH_HCOUNTER write = nullptr;
  bool ok = PdhAddEnglishCounterW(query, L"\\PhysicalDisk(_Total)\\% Idle Time", 0, &idle) ==
                ERROR_SUCCESS &&
            PdhAddEnglishCounterW(query, L"\\PhysicalDisk(_Total)\\Disk Read Bytes/sec", 0, &read) ==
                ERROR_SUCCESS &&
            PdhAddEnglishCounterW(query, L"\\PhysicalDisk(_Total)\\Disk Write Bytes/sec", 0,
                                  &write) == ERROR_SUCCESS;
  if (!ok) {
    PdhCloseQuery(query);
    return false;
  }
  // 备用计数器：% Idle Time 缺失时才退回 % Disk Time
  bool hasPct =
      PdhAddEnglishCounterW(query, L"\\PhysicalDisk(_Total)\\% Disk Time", 0, &pct) == ERROR_SUCCESS;

  diskQuery_ = query;
  diskPct_ = hasPct ? pct : nullptr;
  diskIdle_ = idle;
  diskRead_ = read;
  diskWrite_ = write;
  return true;
}

bool Collector::openGpuQuery() {
  PDH_HQUERY query = nullptr;
  if (PdhOpenQueryW(nullptr, 0, &query) != ERROR_SUCCESS) return false;

  PDH_HCOUNTER engine = nullptr;
  PDH_HCOUNTER memory = nullptr;
  PDH_HCOUNTER limit = nullptr;
  bool ok = PdhAddEnglishCounterW(query, L"\\GPU Engine(*)\\Utilization Percentage", 0, &engine) ==
            ERROR_SUCCESS;
  // 显存计数器缺失不影响利用率显示
  bool hasMemory =
      PdhAddEnglishCounterW(query, L"\\GPU Adapter Memory(*)\\Dedicated Usage", 0, &memory) ==
      ERROR_SUCCESS;
  // Dedicated Limit 用来把「已用显存」和「总量」按 luid 配对，多显卡时才不会张冠李戴
  bool hasLimit =
      PdhAddEnglishCounterW(query, L"\\GPU Adapter Memory(*)\\Dedicated Limit", 0, &limit) ==
      ERROR_SUCCESS;
  if (!ok) {
    PdhCloseQuery(query);
    return false;
  }
  gpuQuery_ = query;
  gpuEngine_ = engine;
  gpuAdapterMem_ = hasMemory ? memory : nullptr;
  gpuAdapterLimit_ = hasLimit ? limit : nullptr;
  return true;
}

bool Collector::readDisplayAdapters(std::vector<std::wstring>& names, double* totalBytes) {
  names.clear();
  if (totalBytes) *totalBytes = 0.0;

  HKEY classKey = nullptr;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kGpuClassKey, 0, KEY_READ | KEY_WOW64_64KEY, &classKey) !=
      ERROR_SUCCESS) {
    return false;
  }

  // 只认同名子键 0000..0015（旧版就是扫这个范围）
  for (int i = 0; i <= 15; i++) {
    wchar_t sub[16];
    swprintf(sub, 16, L"%04d", i);
    HKEY key = nullptr;
    if (RegOpenKeyExW(classKey, sub, 0, KEY_READ | KEY_WOW64_64KEY, &key) != ERROR_SUCCESS) continue;

    wchar_t desc[512];
    DWORD descSize = sizeof(desc);
    DWORD type = 0;
    if (RegQueryValueExW(key, L"DriverDesc", nullptr, &type, (LPBYTE)desc, &descSize) ==
            ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ) && descSize > sizeof(wchar_t)) {
      names.emplace_back(desc);
    }

    if (totalBytes) {
      BYTE data[16] = {};
      DWORD size = sizeof(data);
      DWORD memType = 0;
      if (RegQueryValueExW(key, L"HardwareInformation.qwMemorySize", nullptr, &memType, data,
                           &size) == ERROR_SUCCESS) {
        double value = 0.0;
        if (memType == REG_QWORD && size >= 8) {
          value = (double)*(unsigned long long*)data;
        } else if (memType == REG_DWORD && size >= 4) {
          value = (double)*(DWORD*)data;
        } else if (memType == REG_BINARY && size >= 8) {
          value = (double)*(unsigned long long*)data;
        }
        if (value > *totalBytes) *totalBytes = value;
      }
    }
    RegCloseKey(key);
  }
  RegCloseKey(classKey);
  return true;
}

void Collector::probeGpu() {
  std::vector<std::wstring> names;
  double total = 0.0;
  if (!readDisplayAdapters(names, &total)) {
    metrics_.gpuState = GpuNoDriver;
    metrics_.gpuMsg = L"不可用（GPU 信息读取失败）";
    return;
  }

  // 排除 Microsoft 基本显示适配器、远程/虚拟显示适配器，只认真实物理显卡
  static const wchar_t* skip[] = {L"microsoft basic", L"todesk",  L"virtual",
                                  L"remote",          L"mirror",  L"parsec",
                                  L"rdp"};
  std::vector<std::wstring> real;
  for (const auto& name : names) {
    std::wstring lower = toLower(name);
    bool excluded = false;
    for (const auto* keyword : skip) {
      if (lower.find(keyword) != std::wstring::npos) {
        excluded = true;
        break;
      }
    }
    if (!excluded) real.push_back(name);
  }
  if (real.empty()) {
    metrics_.gpuState = GpuNoDriver;
    metrics_.gpuMsg = L"不可用（未检测到显卡驱动）";
    return;
  }

  // 估算整机功耗用：多卡时取功耗上限最高的一张（独显优先于核显），按型号查整卡功耗
  gpuTdpW_ = 0.0;
  gpuIntegrated_ = true;
  for (const auto& name : real) {
    bool integrated = false;
    double tdp = lookupGpuTdp(toLower(name), &integrated);
    if (tdp > gpuTdpW_) {
      gpuTdpW_ = tdp;
      gpuIntegrated_ = integrated;
    }
  }
  gpuIdleW_ = gpuIntegrated_ ? 1.0 : 10.0;

  // 打开计数器并先采一帧；能不能读由 evaluateGpuState 在两帧之后判定
  if (!gpuQuery_ && !openGpuQuery()) {
    metrics_.gpuState = GpuReadFail;
    metrics_.gpuMsg = L"不可用（驱动已装，无计数器数据）";
    return;
  }
  metrics_.gpuTotalBytes = total;
  // 先按「读不到」处理，等两帧之后的 evaluateGpuState 判定
  metrics_.gpuState = GpuReadFail;
  metrics_.gpuMsg = L"不可用（驱动已装，无计数器数据）";
  PdhCollectQueryData((PDH_HQUERY)gpuQuery_);
}

// 判定 GPU 是否真的可用：实例表里有 3D 引擎才算数，与旧版 probe 口径一致
void Collector::evaluateGpuState() {
  if (!gpuEngine_) return;
  if (gpuInstancesPresent()) {
    metrics_.gpuState = GpuOk;
    metrics_.gpuMsg.clear();
  } else {
    metrics_.gpuState = GpuReadFail;
    metrics_.gpuMsg = L"不可用（驱动已装，无计数器数据）";
  }
}

// 判定 GPU 计数器是否真的有数据：实例表里出现任意引擎即算数（旧版只认 3D，
// 没装 3D 引擎的机器会误判成 readfail）
bool Collector::gpuInstancesPresent() {
  void* raw = nullptr;
  DWORD count = 0;
  if (!fetchItems(gpuEngine_, gpuEngineBuf_, &raw, &count)) return false;
  return count > 0;
}

void Collector::readCpu() {
  FILETIME idleFt, kernelFt, userFt;
  if (!GetSystemTimes(&idleFt, &kernelFt, &userFt)) {
    metrics_.hasCpu = false;
    logError(L"cpu", L"GetSystemTimes 调用失败");
    return;
  }

  unsigned long long idle = fileTimeToU64(idleFt);
  unsigned long long total = fileTimeToU64(kernelFt) + fileTimeToU64(userFt);

  if (cpuPrimed_ && total > prevCpuTotal_) {
    double dTotal = (double)(total - prevCpuTotal_);
    double dIdle = (double)(idle - prevCpuIdle_);
    if (dTotal > 0.0) {
      double busy = (dTotal - dIdle) / dTotal * 100.0;
      if (busy < 0.0) busy = 0.0;
      if (busy > 100.0) busy = 100.0;
      metrics_.cpu = busy;
      metrics_.hasCpu = true;
    }
  } else if (!cpuPrimed_) {
    metrics_.hasCpu = false;
  }

  prevCpuTotal_ = total;
  prevCpuIdle_ = idle;
  cpuPrimed_ = true;
}

void Collector::readMemory() {
  MEMORYSTATUSEX status = {};
  status.dwLength = sizeof(status);
  if (!GlobalMemoryStatusEx(&status) || status.ullTotalPhys == 0) {
    metrics_.hasMem = false;
    logError(L"memory", L"GlobalMemoryStatusEx 读取失败");
    return;
  }
  double totalMB = (double)status.ullTotalPhys / kMB;
  double freeMB = (double)status.ullAvailPhys / kMB;
  metrics_.memTotalMB = totalMB;
  metrics_.memUsedMB = totalMB - freeMB;
  metrics_.memPct = (totalMB - freeMB) / totalMB * 100.0;
  metrics_.hasMem = true;
}

void Collector::readDisk(bool collect) {
  if (!diskQuery_) {
    metrics_.hasDisk = false;
    logError(L"disk", L"无法打开 PhysicalDisk(_Total) 性能计数器");
    return;
  }
  if (collect) PdhCollectQueryData((PDH_HQUERY)diskQuery_);

  PDH_FMT_COUNTERVALUE idle = {};
  PDH_FMT_COUNTERVALUE pct = {};
  PDH_FMT_COUNTERVALUE read = {};
  PDH_FMT_COUNTERVALUE write = {};
  bool idleOk = diskIdle_ && PdhGetFormattedCounterValue((PDH_HCOUNTER)diskIdle_, PDH_FMT_DOUBLE,
                                                         nullptr, &idle) == ERROR_SUCCESS;

  bool ok = PdhGetFormattedCounterValue((PDH_HCOUNTER)diskRead_, PDH_FMT_DOUBLE, nullptr, &read) ==
                ERROR_SUCCESS &&
            PdhGetFormattedCounterValue((PDH_HCOUNTER)diskWrite_, PDH_FMT_DOUBLE, nullptr,
                                        &write) == ERROR_SUCCESS;

  // 取不到计数器才算故障；首帧速率值无效是 PDH 的正常现象，只是这一轮先空着
  if (!ok) {
    metrics_.hasDisk = false;
    logError(L"disk", L"读取 PhysicalDisk(_Total) 计数器失败");
    return;
  }

  // 用「100 − 空闲」算占用：% Disk Time 在多队列 SSD 上会超过 100，旧版钳成 100 是假满。
  double percent = 0.0;
  bool hasPercent = false;
  if (idleOk && idle.CStatus == PDH_CSTATUS_VALID_DATA) {
    percent = 100.0 - idle.doubleValue;
    hasPercent = true;
  } else if (diskPct_ &&
             PdhGetFormattedCounterValue((PDH_HCOUNTER)diskPct_, PDH_FMT_DOUBLE, nullptr, &pct) ==
                 ERROR_SUCCESS &&
             pct.CStatus == PDH_CSTATUS_VALID_DATA) {
    percent = pct.doubleValue;
    hasPercent = true;
  }
  if (!hasPercent) {
    metrics_.hasDisk = false;
    return;
  }

  if (percent < 0.0) percent = 0.0;
  if (percent > 100.0) percent = 100.0;
  metrics_.diskPct = percent;
  metrics_.diskReadMB = read.CStatus == PDH_CSTATUS_VALID_DATA ? read.doubleValue / kMB : 0.0;
  metrics_.diskWriteMB = write.CStatus == PDH_CSTATUS_VALID_DATA ? write.doubleValue / kMB : 0.0;
  metrics_.hasDisk = true;
}

void Collector::readNetwork() {
  PMIB_IF_TABLE2 table = nullptr;
  if (GetIfTable2(&table) != NO_ERROR || !table) {
    metrics_.hasNet = false;
    logError(L"network", L"GetIfTable2 枚举网卡失败");
    return;
  }

  unsigned long long rx = 0;
  unsigned long long tx = 0;
  for (ULONG i = 0; i < table->NumEntries; i++) {
    const MIB_IF_ROW2& row = table->Table[i];
    if (row.OperStatus != IfOperStatusUp) continue;
    // 只算物理网卡：ZeroTier / VPN / Hyper-V vSwitch / Teredo 都是虚拟接口，
    // 算进来会和物理网卡重复计一遍流量
    if (!row.InterfaceAndOperStatusFlags.HardwareInterface) continue;
    if (row.Type == IF_TYPE_SOFTWARE_LOOPBACK || row.Type == IF_TYPE_TUNNEL) continue;
    rx += row.InOctets;
    tx += row.OutOctets;
  }
  FreeMibTable(table);

  LARGE_INTEGER now = {};
  QueryPerformanceCounter(&now);
  LARGE_INTEGER freq = {};
  QueryPerformanceFrequency(&freq);

  if (netPrimed_ && freq.QuadPart > 0) {
    double dt = (double)(now.QuadPart - prevNetQpc_.QuadPart) / (double)freq.QuadPart;
    if (dt > 0.2) {
      double down = (double)((long long)rx - (long long)prevRx_) / dt;
      double up = (double)((long long)tx - (long long)prevTx_) / dt;
      if (down < 0.0) down = 0.0;
      if (up < 0.0) up = 0.0;
      metrics_.netDownBps = down;
      metrics_.netUpBps = up;
      metrics_.hasNet = true;
    }
  }

  prevRx_ = rx;
  prevTx_ = tx;
  prevNetQpc_ = now;
  netPrimed_ = true;
}

// 平台基准：有电池（笔记本/掌机）时主板等固定开销更低；台式机按主板+内存+硬盘+风扇+电源损耗估
void Collector::probePlatform() {
  SYSTEM_POWER_STATUS sps = {};
  bool hasBattery = GetSystemPowerStatus(&sps) &&
                    sps.BatteryFlag != 128 && sps.BatteryFlag != 255;  // 128=无电池
  platformBaseW_ = hasBattery ? 12.0 : 35.0;
}

// 打开功耗计数器。Energy Meter 是 RAPL 分域功耗（Intel 平台基本都有，AMD 不一定）；
// Power Meter 只有带电池的设备才有实例，给出的是电池放电功率（=整机实测功耗）。
bool Collector::openPowerQueries() {
  if (!energyQuery_) {
    PDH_HQUERY query = nullptr;
    PDH_HCOUNTER power = nullptr;
    if (PdhOpenQueryW(nullptr, 0, &query) == ERROR_SUCCESS) {
      if (PdhAddEnglishCounterW(query, L"\\Energy Meter(*)\\Power", 0, &power) == ERROR_SUCCESS) {
        PdhCollectQueryData(query);  // 建基线
        energyQuery_ = query;
        energyPower_ = power;
      } else {
        PdhCloseQuery(query);
      }
    }
  }
  if (!meterQuery_) {
    PDH_HQUERY query = nullptr;
    PDH_HCOUNTER power = nullptr;
    if (PdhOpenQueryW(nullptr, 0, &query) == ERROR_SUCCESS) {
      if (PdhAddEnglishCounterW(query, L"\\Power Meter(*)\\Power", 0, &power) == ERROR_SUCCESS) {
        PdhCollectQueryData(query);  // 建基线
        meterQuery_ = query;
        meterPower_ = power;
      } else {
        PdhCloseQuery(query);
      }
    }
  }
  return energyQuery_ != nullptr || meterQuery_ != nullptr;
}

void Collector::closePowerQueries() {
  if (energyQuery_) {
    PdhCloseQuery((PDH_HQUERY)energyQuery_);
    energyQuery_ = nullptr;
    energyPower_ = nullptr;
  }
  if (meterQuery_) {
    PdhCloseQuery((PDH_HQUERY)meterQuery_);
    meterQuery_ = nullptr;
    meterPower_ = nullptr;
  }
}

// 显卡估算功耗：空载功耗 + 剩余上限 × GPU 利用率（按整卡 TDP 线性近似）
double Collector::estimateGpuPowerW() const {
  if (metrics_.gpuState != GpuOk || !metrics_.hasGpuUtil || gpuTdpW_ <= 0.0) return 0.0;
  double util = metrics_.gpuUtil;
  if (util < 0.0) util = 0.0;
  if (util > 100.0) util = 100.0;
  double idle = gpuIdleW_;
  if (idle > gpuTdpW_) idle = gpuTdpW_;
  return idle + (gpuTdpW_ - idle) * util / 100.0;
}

// 每拍调用：先读 RAPL 的 CPU 封装功耗（实测），再尝试电池放电功率（整机实测）；
// 整机实测拿不到时用「CPU 实测 + 显卡估算 + 平台基准」估算整机功耗，界面用 ≈ 标示。
void Collector::readPower() {
  if (energyPower_) {
    PdhCollectQueryData((PDH_HQUERY)energyQuery_);
    void* raw = nullptr;
    DWORD count = 0;
    if (fetchItems(energyPower_, energyBuf_, &raw, &count)) {
      PDH_FMT_COUNTERVALUE_ITEM_W* items = (PDH_FMT_COUNTERVALUE_ITEM_W*)raw;
      double pkgW = 0.0;
      bool found = false;
      for (DWORD i = 0; i < count; i++) {
        if (items[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA) continue;
        const std::wstring name = toLower(items[i].szName ? items[i].szName : L"");
        // 只要 CPU 封装域（rapl_package0_pkg）；pp0 是核内、dram 是内存域，_total 在台式机上恒为 0
        if (name.find(L"_pkg") == std::wstring::npos) continue;
        double mw = items[i].FmtValue.doubleValue;
        if (mw < 0.0) continue;
        pkgW += mw / 1000.0;
        found = true;
      }
      metrics_.hasCpuPower = found;
      if (found) metrics_.cpuPowerW = pkgW;
    }
  }

  double measuredW = 0.0;
  if (meterPower_) {
    PdhCollectQueryData((PDH_HQUERY)meterQuery_);
    void* raw = nullptr;
    DWORD count = 0;
    if (fetchItems(meterPower_, meterBuf_, &raw, &count)) {
      PDH_FMT_COUNTERVALUE_ITEM_W* items = (PDH_FMT_COUNTERVALUE_ITEM_W*)raw;
      for (DWORD i = 0; i < count; i++) {
        if (items[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA) continue;
        double mw = items[i].FmtValue.doubleValue;
        if (mw > 1000.0) measuredW += mw / 1000.0;  // 接电源时电池不放电，读数为 0/极小值
      }
    }
  }

  if (measuredW > 1.0) {
    metrics_.powerTotalW = measuredW;
    metrics_.powerMeasured = true;
    metrics_.hasPower = true;
  } else if (metrics_.hasCpuPower) {
    metrics_.powerTotalW = metrics_.cpuPowerW + estimateGpuPowerW() + platformBaseW_;
    metrics_.powerMeasured = false;
    metrics_.hasPower = true;
  } else {
    metrics_.hasPower = false;
    metrics_.powerMeasured = false;
  }
}

// 返回 -1 表示计数器不可读；0 是合法值（GPU 空闲）
double Collector::readGpuUtil() {
  if (!gpuEngine_) return -1.0;

  void* raw = nullptr;
  DWORD count = 0;
  if (!fetchItems(gpuEngine_, gpuEngineBuf_, &raw, &count)) return -1.0;

  PDH_FMT_COUNTERVALUE_ITEM_W* items = (PDH_FMT_COUNTERVALUE_ITEM_W*)raw;
  // 同一物理引擎下按进程拆分，先按 (luid, eng) 求和，再取各引擎最大值。
  // 不再只认 _engtype_3D：解码/编码（video codec）、copy、compute 满载时 GPU 也是忙的，
  // 否则看视频、剪映导出、跑 GPU 计算都会显示接近 0%。
  std::vector<std::wstring> keys;
  std::vector<double> sums;
  bool any = false;
  for (DWORD i = 0; i < count; i++) {
    if (items[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA) continue;
    const std::wstring name = items[i].szName ? items[i].szName : L"";

    std::wstring key = name;
    size_t luid = name.find(L"luid_");
    size_t type = name.rfind(L"_engtype_");
    if (luid != std::wstring::npos && type != std::wstring::npos && type > luid) {
      key = name.substr(luid, type - luid);
    }

    double value = items[i].FmtValue.doubleValue;
    bool merged = false;
    for (size_t k = 0; k < keys.size(); k++) {
      if (keys[k] == key) {
        sums[k] += value;
        merged = true;
        break;
      }
    }
    if (!merged) {
      keys.push_back(key);
      sums.push_back(value);
    }
    any = true;
  }
  if (!any) return -1.0;

  double maxValue = 0.0;
  for (double value : sums) {
    if (value > maxValue) maxValue = value;
  }
  if (maxValue > 100.0) maxValue = 100.0;
  return maxValue;
}

// 读显存：返回 true 表示这次读取成功（0 MB 也是合法值，不再当失败），
// 有 Dedicated Limit 时按 luid 与总量配对，显示的那块卡和它的总量一定同源。
bool Collector::readGpuMem(double* usedMB) {
  *usedMB = 0.0;
  if (!gpuAdapterMem_) return false;

  void* raw = nullptr;
  DWORD count = 0;
  if (!fetchItems(gpuAdapterMem_, gpuMemBuf_, &raw, &count)) return false;

  void* limitRaw = nullptr;
  DWORD limitCount = 0;
  bool hasLimit = fetchItems(gpuAdapterLimit_, gpuLimitBuf_, &limitRaw, &limitCount);

  struct Entry {
    std::wstring key;
    double used;
    double limit;
  };
  std::vector<Entry> entries;

  PDH_FMT_COUNTERVALUE_ITEM_W* items = (PDH_FMT_COUNTERVALUE_ITEM_W*)raw;
  bool anyValid = false;
  for (DWORD i = 0; i < count; i++) {
    if (items[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA) continue;
    anyValid = true;
    Entry entry;
    entry.key = adapterKey(items[i].szName ? items[i].szName : L"");
    entry.used = items[i].FmtValue.doubleValue;
    entry.limit = 0.0;
    entries.push_back(entry);
  }
  if (!anyValid) return false;

  if (hasLimit) {
    PDH_FMT_COUNTERVALUE_ITEM_W* limits = (PDH_FMT_COUNTERVALUE_ITEM_W*)limitRaw;
    for (DWORD i = 0; i < limitCount; i++) {
      if (limits[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA) continue;
      std::wstring key = adapterKey(limits[i].szName ? limits[i].szName : L"");
      for (auto& entry : entries) {
        if (entry.key == key) {
          entry.limit = limits[i].FmtValue.doubleValue;
          break;
        }
      }
    }
  }

  // 有上限就按上限选那块最大的卡（与注册表里取最大显存的口径一致），否则退回已用最大
  size_t bestIndex = 0;
  double bestScore = -1.0;
  for (size_t i = 0; i < entries.size(); i++) {
    double score = entries[i].limit > 0.0 ? entries[i].limit : entries[i].used;
    if (score > bestScore) {
      bestScore = score;
      bestIndex = i;
    }
  }

  *usedMB = entries[bestIndex].used / kMB;
  if (entries[bestIndex].limit > 0.0) metrics_.gpuTotalBytes = entries[bestIndex].limit;
  return true;
}

void Collector::sample(int tick, bool skipDisk, bool skipGpu) {
  readCpu();
  readMemory();

  // 功耗计数器打开失败（RAPL 服务晚启动等）时每 30 秒重试；正常时每拍都读，1 秒一采很轻
  if (!energyQuery_ && !meterQuery_ && tick > 0 && (tick % 30) == 0) openPowerQueries();
  readPower();

  if (!skipDisk) {
    // 打开失败时每 30 秒重试一次：驱动/服务晚启动、计数器被重置后能自己恢复
    if (!diskQuery_) {
      if (tick > 0 && (tick % 30) == 0 && openDiskQuery()) {
        PdhCollectQueryData((PDH_HQUERY)diskQuery_);  // 只建基线，速率下一拍才有
        metrics_.hasDisk = false;
      } else {
        metrics_.hasDisk = false;
      }
    } else {
      readDisk();
    }
  }

  readNetwork();

  // GPU 每 5 秒一拍：探测、判定、读值合并到同一次采集，不再一次 tick 采两遍
  if (!skipGpu && metrics_.gpuState != GpuNoDriver) {
    if (!gpuQuery_) {
      probeGpu();  // 内部会采一帧
    } else {
      PdhCollectQueryData((PDH_HQUERY)gpuQuery_);
    }

    bool wasOk = metrics_.gpuState == GpuOk;
    if (!wasOk) evaluateGpuState();

    if (metrics_.gpuState == GpuOk) {
      if (!wasOk) {
        // 刚恢复：这一帧只当基线，下一拍再读，避免闪一次「—」和一条假故障
        metrics_.hasGpuUtil = false;
        metrics_.hasGpuMem = false;
        gpuFailCount_ = 0;
        return;
      }
      double util = readGpuUtil();
      if (util >= 0.0) {
        metrics_.gpuUtil = util;
        metrics_.hasGpuUtil = true;
        gpuFailCount_ = 0;
      } else {
        // 单拍失效只记一笔，保留上一次的读数，避免界面每 5 秒闪一下「—」；
        // 连续 3 拍都读不到才退回失败态，走复查路径，别永远卡在「ok + —」
        gpuFailCount_++;
        if (gpuFailCount_ >= 3) {
          gpuFailCount_ = 0;
          metrics_.gpuState = GpuReadFail;
          metrics_.gpuMsg = L"不可用（计数器连续读取失败，复查中）";
          metrics_.hasGpuUtil = false;
          metrics_.hasGpuMem = false;
        }
        logError(L"gpu", L"GPU 引擎计数器暂时读不到有效数据");
      }

      if (metrics_.gpuState == GpuOk) {
        double used = 0.0;
        if (readGpuMem(&used)) {
          metrics_.gpuMemUsedMB = used;
          metrics_.hasGpuMem = true;
        } else {
          metrics_.hasGpuMem = false;
        }
      }
    }
  }
}

bool Collector::writeRow(std::wstring* err) {
  std::wstring day = stampNow(L"%04d-%02d-%02d");
  std::wstring path = logDir_ + L"\\perf_" + day + L".txt";
  std::wstring time = stampNow(L"%04d-%02d-%02d %02d:%02d:%02d");

  std::wstring netDown, netUp;
  if (metrics_.hasNet) {
    netDown = formatNum(metrics_.netDownBps / 1024.0, 1, false);
    netUp = formatNum(metrics_.netUpBps / 1024.0, 1, false);
  }
  std::wstring gpuTotalMB;
  if (metrics_.gpuTotalBytes > 0) gpuTotalMB = formatNum(metrics_.gpuTotalBytes / kMB, 0, false);

  std::wstring line = time;
  line += L"," + (metrics_.hasCpu ? formatNum(metrics_.cpu, 1, false) : std::wstring());
  line += L"," + (metrics_.hasMem ? formatNum(metrics_.memUsedMB, 1, false) : std::wstring());
  line += L"," + (metrics_.hasMem ? formatNum(metrics_.memTotalMB, 1, false) : std::wstring());
  line += L"," + (metrics_.hasMem ? formatNum(metrics_.memPct, 1, false) : std::wstring());
  line += L"," + (metrics_.hasDisk ? formatNum(metrics_.diskPct, 0, false) : std::wstring());
  line += L"," + (metrics_.hasDisk ? formatNum(metrics_.diskReadMB, 2, false) : std::wstring());
  line += L"," + (metrics_.hasDisk ? formatNum(metrics_.diskWriteMB, 2, false) : std::wstring());
  line += L"," + netDown;
  line += L"," + netUp;
  line += L"," + std::wstring(gpuStateName(metrics_.gpuState));
  line += L"," + (metrics_.hasGpuUtil ? formatNum(metrics_.gpuUtil, 1, false) : std::wstring());
  line += L"," + (metrics_.hasGpuMem ? formatNum(metrics_.gpuMemUsedMB, 0, false) : std::wstring());
  line += L"," + gpuTotalMB;
  line += L"," + (metrics_.hasCpuPower ? formatNum(metrics_.cpuPowerW, 1, false) : std::wstring());
  line += L"," + (metrics_.hasPower ? formatNum(metrics_.powerTotalW, 1, false) : std::wstring());
  line += L"," + (metrics_.hasPower ? std::wstring(metrics_.powerMeasured ? L"measured" : L"estimated")
                                     : std::wstring());
  line += L"\r\n";

  // 跨天时补一次 30 天清理：常驻进程可能几周不重启，只在启动时清理等于没清
  if (purgeDay_ != day) {
    purgeDay_ = day;
    purgeOldLogs();
  }

  if (!appendRecord(path, kCsvHeader, line)) {
    if (err) *err = L"无法写入 " + path;
    return false;
  }
  return true;
}

void Collector::logError(const std::wstring& source, const std::wstring& message) {
  ULONGLONG now = GetTickCount64();
  auto it = errLoggedAt_.find(source);
  if (it != errLoggedAt_.end() && now - it->second < 300000ULL) return;
  errLoggedAt_[source] = now;

  std::wstring line = stampNow(L"%04d-%02d-%02d %02d:%02d:%02d") + L"  [" + source + L"] " +
                      message + L"\r\n";
  appendUtf8(logDir_ + L"\\error.log", line, false);
}

}  // namespace mon
