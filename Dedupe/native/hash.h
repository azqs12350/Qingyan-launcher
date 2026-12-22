// 感知哈希 / 文件摘要 / 视频取帧：全部走系统自带组件（WIC + Media Foundation + BCrypt），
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

// 图片感知哈希（pHash：WIC 解码 → 32×32 灰度 → 8×8 DCT → 63 位）。
// 只取第一帧；解码失败（矢量图 / 相机 RAW / 无对应编解码器）返回 false。
bool imagePhash(const std::wstring& path, uint64_t* hash, ImageMeta* meta, int* frameCount);

// 多帧图片（GIF / 多页 TIFF / ICO）按帧取 pHash：最多取 maxFrames 帧（首帧、中间帧、末帧）。
// 静态图退化为 1 帧。用于避免「首帧相同、后续帧不同」的动图被误判成重复。
bool imageFrameHashes(const std::wstring& path, int maxFrames, std::vector<uint64_t>* hashes,
                      ImageMeta* meta, int* frameCount);

// 视频：按时间轴均匀取 frames 帧做 pHash，返回每帧的 64 位指纹。
bool videoFrameHashes(const std::wstring& path, int frames, std::vector<uint64_t>* hashes,
                      VideoInfo* info);

// 文件 MD5（小写十六进制），失败返回空串。内部走 BCrypt，不可用时退回自写实现。
std::string md5File(const std::wstring& path);

// 采样摘要：小文件整份读完，大文件取「头部 + 中间 + 尾部」各 16KB 做 MD5。
// 用于在全量 MD5 之前快速排除同尺寸但内容不同的文件。
std::string sampleDigest(const std::wstring& path, uint64_t size);

}  // namespace dd
