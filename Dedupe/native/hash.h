// 感知哈希 / 文件摘要 / 视频取帧：全部走系统自带组件（WIC + Media Foundation），
// 不引入 OpenCV、ffmpeg、Pillow 之类的外部依赖。
#pragma once

#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace dd {

struct ImageMeta {
  int width = 0;
  int height = 0;
};

struct VideoInfo {
  int width = 0;
  int height = 0;
  double duration = 0;  // 秒
  double fps = 0;
};

int hamming64(uint64_t a, uint64_t b);

// 图片感知哈希（pHash：WIC 解码 → 32×32 灰度 → DCT → 64 位）。
// 解码失败（矢量图 / 相机 RAW / 无对应编解码器）返回 false。
bool imagePhash(const std::wstring& path, uint64_t* hash, ImageMeta* meta, int* frameCount);

// 视频：按时间轴均匀取 frames 帧做 pHash，返回每帧的 64 位指纹。
bool videoFrameHashes(const std::wstring& path, int frames, std::vector<uint64_t>* hashes,
                      VideoInfo* info);

// 文件 MD5（小写十六进制），失败返回空串。
std::string md5File(const std::wstring& path);

}  // namespace dd
