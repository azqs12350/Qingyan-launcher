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

  // 功耗（瓦）：CPU 封装功耗走 RAPL 实测；整机在无电池实测时 = CPU 实测 + 显卡估算 + 平台基准
  bool hasCpuPower = false;
  double cpuPowerW = 0.0;
  bool hasPower = false;
  bool powerMeasured = false;  // true：整机实测（电池放电功率）；false：估算值
  double powerTotalW = 0.0;
};

const wchar_t* gpuStateName(GpuState state);

// 采集器：初始化时探测 GPU 能力并建立计数器基线，之后每次 sample 只做增量读取。
class Collector {
 public:
  explicit Collector(const std::wstring& logDir);
  ~Collector();

  // begin 只做「探测 + 打开计数器 + 采一帧」，不阻塞（窗口先出来）；
  // finishPriming 由窗口在 350ms 后调用，补齐需要两帧才能成立的速率/利用率。
  void begin();
  void finishPriming();

  // 睡眠/唤醒后重置：盘与 GPU 查询重开，差值基线清零，避免跨睡眠的均值
  void onResume();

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
  // 功耗：RAPL（Energy Meter）读 CPU 封装功耗；Power Meter 读电池放电功率（仅笔记本用电池时为正）
  bool openPowerQueries();
  void closePowerQueries();
  void probePlatform();
  void readPower();
  double estimateGpuPowerW() const;
  // 取一次数组计数器：缓冲区复用，实例数变化时才扩容，避免每帧重复分配
  bool fetchItems(void* counter, std::vector<BYTE>& buf, void** items, DWORD* count);
  // 清理 30 天前的 perf_*.txt；启动与跨天各跑一次
  void purgeOldLogs();
  // 追加一条记录：一次打开完成「按需写表头 + 正文」，不再先 stat 再二次开文件
  bool appendRecord(const std::wstring& path, const std::wstring& header,
                    const std::wstring& line);

  std::wstring logDir_;
  Metrics metrics_;
  std::wstring purgeDay_;

  // CPU 差值基线
  ULONGLONG prevCpuTotal_ = 0;
  ULONGLONG prevCpuIdle_ = 0;
  bool cpuPrimed_ = false;

  // 磁盘 / GPU 计数器查询
  void* diskQuery_ = nullptr;  // PDH_HQUERY
  void* diskPct_ = nullptr;    // 备用：% Disk Time
  void* diskIdle_ = nullptr;   // 主用：% Idle Time（多队列 SSD 上不会超过 100）
  void* diskRead_ = nullptr;
  void* diskWrite_ = nullptr;

  void* gpuQuery_ = nullptr;
  void* gpuEngine_ = nullptr;
  void* gpuAdapterMem_ = nullptr;
  void* gpuAdapterLimit_ = nullptr;
  int gpuFailCount_ = 0;

  // PDH 数组缓冲区（复用，避免每帧 std::vector 分配）
  std::vector<BYTE> gpuEngineBuf_;
  std::vector<BYTE> gpuMemBuf_;
  std::vector<BYTE> gpuLimitBuf_;

  // 网络差值基线
  unsigned long long prevRx_ = 0;
  unsigned long long prevTx_ = 0;
  bool netPrimed_ = false;
  LARGE_INTEGER prevNetQpc_ = {};

  // 功耗：Energy Meter（RAPL 分域功耗）/ Power Meter（电池放电功率）
  void* energyQuery_ = nullptr;  // PDH_HQUERY
  void* energyPower_ = nullptr;  // \Energy Meter(*)\Power，单位 mW
  void* meterQuery_ = nullptr;
  void* meterPower_ = nullptr;   // \Power Meter(*)\Power，单位 mW
  std::vector<BYTE> energyBuf_;
  std::vector<BYTE> meterBuf_;
  double platformBaseW_ = 35.0;  // 主板/内存/硬盘/风扇/电源损耗等非 CPU/GPU 部分的估算基准
  double gpuTdpW_ = 0.0;         // 显卡整卡功耗上限（按型号查表，用于估算 GPU 功耗）
  double gpuIdleW_ = 10.0;       // 显卡空载近似功耗
  bool gpuIntegrated_ = false;

  std::map<std::wstring, ULONGLONG> errLoggedAt_;
};

// 与旧版 .NET "N1"/"N0"/"N2" 一致的千分位格式化；grouping=false 时输出纯数字（CSV 用）
std::wstring formatNum(double value, int decimals, bool grouping = true);
std::wstring formatRate(double bps);

}  // namespace mon
