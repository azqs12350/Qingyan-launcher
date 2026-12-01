// 监控器的数据类型与采集接口：不再依赖 PowerShell / WMI，全部走 Win32 + PDH。
#pragma once

#include <windows.h>

#include <map>
#include <string>
#include <vector>

namespace mon {

enum GpuState { GpuInit = 0, GpuOk, GpuNoDriver, GpuReadFail };

struct Metrics {
  bool hasCpu = false;
  double cpu = 0.0;

  bool hasMem = false;
  double memUsedMB = 0.0;
  double memTotalMB = 0.0;
  double memPct = 0.0;

  bool hasDisk = false;
  double diskPct = 0.0;
  double diskReadMB = 0.0;
  double diskWriteMB = 0.0;

  bool hasNet = false;
  double netDownBps = 0.0;
  double netUpBps = 0.0;

  bool hasGpuUtil = false;
  double gpuUtil = 0.0;
  bool hasGpuMem = false;
  double gpuMemUsedMB = 0.0;

  GpuState gpuState = GpuInit;
  double gpuTotalBytes = 0.0;
  std::wstring gpuMsg = L"检测中…";
};

const wchar_t* gpuStateName(GpuState state);

// 采集器：初始化时探测 GPU 能力并建立计数器基线，之后每次 sample 只做增量读取。
class Collector {
 public:
  explicit Collector(const std::wstring& logDir);
  ~Collector();

  void initialize();
  // tick 从 1 开始；skipDisk / skipGpu 与旧版一致（磁盘每 5 秒、GPU 错开 5 秒）
  void sample(int tick, bool skipDisk, bool skipGpu);

  const Metrics& metrics() const { return metrics_; }

  // 追加一行 CSV；失败时 err 返回中文原因
  bool writeRow(std::wstring* err);
  // 采集异常限频写 error.log（同一来源 5 分钟内只记一次）
  void logError(const std::wstring& source, const std::wstring& message);

 private:
  bool openDiskQuery();
  bool openGpuQuery();
  void probeGpu();
  void evaluateGpuState();
  bool gpuInstancesPresent();
  bool readDisplayAdapters(std::vector<std::wstring>& names, double* totalBytes);
  double readGpuUtil();
  bool readGpuMem(double* usedMB);
  void readCpu();
  void readMemory();
  void readDisk(bool collect = true);
  void readNetwork();

  std::wstring logDir_;
  Metrics metrics_;

  // CPU 差值基线
  ULONGLONG prevCpuTotal_ = 0;
  ULONGLONG prevCpuIdle_ = 0;
  bool cpuPrimed_ = false;

  // 磁盘 / GPU 计数器查询
  void* diskQuery_ = nullptr;  // PDH_HQUERY
  void* diskPct_ = nullptr;    // PDH_HCOUNTER
  void* diskRead_ = nullptr;
  void* diskWrite_ = nullptr;

  void* gpuQuery_ = nullptr;
  void* gpuEngine_ = nullptr;
  void* gpuAdapterMem_ = nullptr;

  // 网络差值基线
  unsigned long long prevRx_ = 0;
  unsigned long long prevTx_ = 0;
  bool netPrimed_ = false;
  LARGE_INTEGER prevNetQpc_ = {};

  std::map<std::wstring, ULONGLONG> errLoggedAt_;
};

// 与旧版 .NET "N1"/"N0"/"N2" 一致的千分位格式化；grouping=false 时输出纯数字（CSV 用）
std::wstring formatNum(double value, int decimals, bool grouping = true);
std::wstring formatRate(double bps);

}  // namespace mon
