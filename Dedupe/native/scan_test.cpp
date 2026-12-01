// 离屏自测：不起界面，直接跑扫描引擎，用来验证 pHash / MD5 / 视频取帧 / 空文件夹逻辑。
#include <windows.h>
#include <objbase.h>

#include <atomic>
#include <cstdio>
#include <string>

#include "dedupe.h"
#include "util.h"

int main(int argc, char** argv) {
  SetConsoleOutputCP(CP_UTF8);
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  // 命令行参数走系统 ANSI 代码页，这里按 CP_ACP 转宽字符；app 内部从 JSON 收到的是 UTF-8
  auto fromArg = [](const char* text) {
    int length = MultiByteToWideChar(CP_ACP, 0, text, -1, nullptr, 0);
    std::vector<wchar_t> buffer(length ? length : 1);
    MultiByteToWideChar(CP_ACP, 0, text, -1, buffer.data(), length);
    return std::wstring(buffer.data());
  };
  std::wstring dir = argc > 1 ? fromArg(argv[1])
                              : L"E:\\综合软件C++\\Dedupe\\build\\testdata";
  std::string mode = argc > 2 ? argv[2] : "image";

  std::wstring workDir = qy::toWide(argc > 3 ? argv[3] : "E:\\综合软件C++\\Dedupe\\build\\testcfg");
  dd::ConfigStore config(workDir);
  config.load();
  dd::Engine engine(workDir, &config);

  qy::Json args = qy::Json::object();
  args.set("mode", mode);
  qy::Json dirs = qy::Json::array();
  dirs.push(qy::toUtf8(dir));
  args.set("dirs", dirs);
  args.set("recursive", true);
  args.set("threshold", argc > 4 ? atoi(argv[4]) : 8);

  std::atomic<bool> cancel{false};
  qy::Json result = engine.scan(
      args,
      [](const dd::ScanProgress& progress) {
        std::printf("[%3.0f%%] %s\n", progress.value * 100, progress.message.c_str());
      },
      &cancel);

  std::printf("%s\n", result.dump(2).c_str());
  CoUninitialize();
  return 0;
}
