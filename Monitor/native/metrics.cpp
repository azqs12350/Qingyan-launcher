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
    L"GPU_Mem_Used_MB,GPU_Mem_Total_MB";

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

bool endsWith(const std::wstring& text, const wchar_t* suffix) {
  size_t n = wcslen(suffix);
  return text.size() >= n && text.compare(text.size() - n, n, suffix) == 0;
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

void Collector::initialize() {
  // GPU 探测只负责「认硬件 + 打开计数器」，判定留到统一预热之后
  probeGpu();

  // 磁盘 / GPU 的速率计数器都要两帧才有值：一起采一次，等 300ms 再采第二次
  if (openDiskQuery()) {
    PdhCollectQueryData((PDH_HQUERY)diskQuery_);
  }
  if (gpuQuery_) PdhCollectQueryData((PDH_HQUERY)gpuQuery_);
  Sleep(300);
  readDisk();  // 首次磁盘采样（内部再采一次，300ms 间隔的速率值有效）
  if (gpuQuery_) {
    PdhCollectQueryData((PDH_HQUERY)gpuQuery_);
    evaluateGpuState();
  }

  // CPU 差值预热（旧版 Get-CpuPercent 调一次建立基线）
  readCpu();
  readMemory();
}

bool Collector::openDiskQuery() {
  PDH_HQUERY query = nullptr;
  if (PdhOpenQueryW(nullptr, 0, &query) != ERROR_SUCCESS) return false;

  PDH_HCOUNTER pct = nullptr;
  PDH_HCOUNTER read = nullptr;
  PDH_HCOUNTER write = nullptr;
  bool ok = PdhAddEnglishCounterW(query, L"\\PhysicalDisk(_Total)\\% Disk Time", 0, &pct) ==
                ERROR_SUCCESS &&
            PdhAddEnglishCounterW(query, L"\\PhysicalDisk(_Total)\\Disk Read Bytes/sec", 0, &read) ==
                ERROR_SUCCESS &&
            PdhAddEnglishCounterW(query, L"\\PhysicalDisk(_Total)\\Disk Write Bytes/sec", 0,
                                  &write) == ERROR_SUCCESS;
  if (!ok) {
    PdhCloseQuery(query);
    return false;
  }
  diskQuery_ = query;
  diskPct_ = pct;
  diskRead_ = read;
  diskWrite_ = write;
  return true;
}

bool Collector::openGpuQuery() {
  PDH_HQUERY query = nullptr;
  if (PdhOpenQueryW(nullptr, 0, &query) != ERROR_SUCCESS) return false;

  PDH_HCOUNTER engine = nullptr;
  PDH_HCOUNTER memory = nullptr;
  bool ok = PdhAddEnglishCounterW(query, L"\\GPU Engine(*)\\Utilization Percentage", 0, &engine) ==
            ERROR_SUCCESS;
  // 显存计数器缺失不影响利用率显示
  bool hasMemory =
      PdhAddEnglishCounterW(query, L"\\GPU Adapter Memory(*)\\Dedicated Usage", 0, &memory) ==
      ERROR_SUCCESS;
  if (!ok) {
    PdhCloseQuery(query);
    return false;
  }
  gpuQuery_ = query;
  gpuEngine_ = engine;
  gpuAdapterMem_ = hasMemory ? memory : nullptr;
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

  // 打开计数器并先采一帧；能不能读由 evaluateGpuState 在两帧之后判定
  if (!gpuQuery_ && !openGpuQuery()) {
    metrics_.gpuState = GpuReadFail;
    metrics_.gpuMsg = L"不可用（驱动已装，无计数器数据）";
    return;
  }
  metrics_.gpuTotalBytes = total;
  // 先按「读不到」处理，等两帧之后的 evaluateGpuState 判定；窗口创建在 initialize 之后，
  // 所以用户看不到这个中间态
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

// \GPU Engine(*)\Utilization Percentage 的实例名以 _engtype_3D 结尾；
// 一次采集后即使数值尚未成形，实例本身也已经列出，因此可以只看名字。
bool Collector::gpuInstancesPresent() {
  if (!gpuEngine_) return false;

  DWORD size = 0;
  DWORD count = 0;
  PDH_STATUS status = PdhGetFormattedCounterArrayW((PDH_HCOUNTER)gpuEngine_, PDH_FMT_DOUBLE, &size,
                                                   &count, nullptr);
  if (status != (PDH_STATUS)PDH_MORE_DATA && status != (PDH_STATUS)ERROR_SUCCESS) return false;
  if (size == 0 || count == 0) return false;

  std::vector<BYTE> buffer(size);
  PDH_FMT_COUNTERVALUE_ITEM_W* items = (PDH_FMT_COUNTERVALUE_ITEM_W*)buffer.data();
  status = PdhGetFormattedCounterArrayW((PDH_HCOUNTER)gpuEngine_, PDH_FMT_DOUBLE, &size, &count,
                                        items);
  if (status != (PDH_STATUS)ERROR_SUCCESS) return false;

  for (DWORD i = 0; i < count; i++) {
    const std::wstring name = items[i].szName ? items[i].szName : L"";
    if (endsWith(name, L"_engtype_3D")) return true;
  }
  return false;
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

  PDH_FMT_COUNTERVALUE pct = {};
  PDH_FMT_COUNTERVALUE read = {};
  PDH_FMT_COUNTERVALUE write = {};
  bool ok = PdhGetFormattedCounterValue((PDH_HCOUNTER)diskPct_, PDH_FMT_DOUBLE, nullptr, &pct) ==
                ERROR_SUCCESS &&
            PdhGetFormattedCounterValue((PDH_HCOUNTER)diskRead_, PDH_FMT_DOUBLE, nullptr, &read) ==
                ERROR_SUCCESS &&
            PdhGetFormattedCounterValue((PDH_HCOUNTER)diskWrite_, PDH_FMT_DOUBLE, nullptr,
                                        &write) == ERROR_SUCCESS;

  // 取不到计数器才算故障；首帧速率值无效是 PDH 的正常现象，只是这一轮先空着
  if (!ok) {
    metrics_.hasDisk = false;
    logError(L"disk", L"读取 PhysicalDisk(_Total) 计数器失败");
    return;
  }
  if (pct.CStatus != PDH_CSTATUS_VALID_DATA) {
    metrics_.hasDisk = false;
    return;
  }

  double percent = pct.doubleValue;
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
    if (row.Type == IF_TYPE_SOFTWARE_LOOPBACK) continue;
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

// 返回 -1 表示计数器不可读；0 是合法值（GPU 空闲）
double Collector::readGpuUtil() {
  if (!gpuEngine_) return -1.0;

  DWORD size = 0;
  DWORD count = 0;
  PDH_STATUS status = PdhGetFormattedCounterArrayW((PDH_HCOUNTER)gpuEngine_, PDH_FMT_DOUBLE, &size,
                                                   &count, nullptr);
  if (status != (PDH_STATUS)PDH_MORE_DATA && status != (PDH_STATUS)ERROR_SUCCESS) return -1.0;
  if (size == 0 || count == 0) return -1.0;

  std::vector<BYTE> buffer(size);
  PDH_FMT_COUNTERVALUE_ITEM_W* items = (PDH_FMT_COUNTERVALUE_ITEM_W*)buffer.data();
  status = PdhGetFormattedCounterArrayW((PDH_HCOUNTER)gpuEngine_, PDH_FMT_DOUBLE, &size, &count,
                                        items);
  if (status != ERROR_SUCCESS) return -1.0;

  // 同一物理引擎下按进程拆分，先按 (luid, eng) 求和，再取各引擎最大值
  std::vector<std::wstring> keys;
  std::vector<double> sums;
  bool any = false;
  for (DWORD i = 0; i < count; i++) {
    if (items[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA) continue;
    const std::wstring name = items[i].szName ? items[i].szName : L"";
    if (!endsWith(name, L"_engtype_3D")) continue;

    std::wstring key = name;
    size_t luid = key.find(L"luid_");
    if (luid != std::wstring::npos) {
      size_t tail = key.rfind(L"_engtype_3D");
      if (tail != std::wstring::npos && tail > luid) key = key.substr(luid, tail - luid);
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

bool Collector::readGpuMem(double* usedMB) {
  *usedMB = 0.0;
  if (!gpuAdapterMem_) return false;

  DWORD size = 0;
  DWORD count = 0;
  PDH_STATUS status = PdhGetFormattedCounterArrayW((PDH_HCOUNTER)gpuAdapterMem_, PDH_FMT_DOUBLE,
                                                   &size, &count, nullptr);
  if (status != (PDH_STATUS)PDH_MORE_DATA && status != (PDH_STATUS)ERROR_SUCCESS) return false;
  if (size == 0 || count == 0) return false;

  std::vector<BYTE> buffer(size);
  PDH_FMT_COUNTERVALUE_ITEM_W* items = (PDH_FMT_COUNTERVALUE_ITEM_W*)buffer.data();
  status = PdhGetFormattedCounterArrayW((PDH_HCOUNTER)gpuAdapterMem_, PDH_FMT_DOUBLE, &size, &count,
                                        items);
  if (status != ERROR_SUCCESS) return false;

  double best = 0.0;
  for (DWORD i = 0; i < count; i++) {
    if (items[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA) continue;
    if (items[i].FmtValue.doubleValue > best) best = items[i].FmtValue.doubleValue;
  }
  if (best <= 0.0) return false;
  *usedMB = best / kMB;
  return true;
}

void Collector::sample(int tick, bool skipDisk, bool skipGpu) {
  readCpu();
  readMemory();

  if (!skipDisk) {
    readDisk();
  }

  readNetwork();

  // GPU 探测失败后每 5 秒重试一次：GPU 从空闲被唤醒、驱动重启后计数器实例会重新出现
  if (metrics_.gpuState == GpuReadFail && tick > 0 && (tick % 5) == 2) {
    if (!gpuQuery_) {
      probeGpu();
      if (gpuQuery_) evaluateGpuState();
    } else {
      PdhCollectQueryData((PDH_HQUERY)gpuQuery_);
      evaluateGpuState();
    }
  }

  if (!skipGpu && metrics_.gpuState == GpuOk) {
    if (gpuQuery_) PdhCollectQueryData((PDH_HQUERY)gpuQuery_);
    double util = readGpuUtil();
    if (util >= 0.0) {
      metrics_.gpuUtil = util;
      metrics_.hasGpuUtil = true;
    } else {
      metrics_.hasGpuUtil = false;
      logError(L"gpu", L"GPU 引擎计数器暂时读不到有效数据");
    }
    double used = 0.0;
    if (readGpuMem(&used)) {
      metrics_.gpuMemUsedMB = used;
      metrics_.hasGpuMem = true;
    } else {
      metrics_.hasGpuMem = false;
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
  line += L"\r\n";

  // 新建文件时先写表头（带 BOM），与旧版一致
  bool needHeader = true;
  WIN32_FILE_ATTRIBUTE_DATA attrs = {};
  if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &attrs)) {
    needHeader = attrs.nFileSizeHigh == 0 && attrs.nFileSizeLow == 0;
  }

  if (needHeader) {
    if (!appendUtf8(path, std::wstring(kCsvHeader) + L"\r\n", true)) {
      if (err) *err = L"无法创建日志文件 " + path;
      return false;
    }
  }
  if (!appendUtf8(path, line, false)) {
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
