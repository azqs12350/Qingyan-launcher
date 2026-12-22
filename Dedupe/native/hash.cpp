#include "hash.h"

#define _USE_MATH_DEFINES
#include <bcrypt.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wincodec.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace dd {

namespace {

const int kHashSize = 8;    // pHash 输出 8×8
const int kSampleSize = 32; // DCT 输入 32×32

/* ------------------------------------------------------------------ MD5 */

struct Md5State {
  uint32_t a = 0x67452301;
  uint32_t b = 0xefcdab89;
  uint32_t c = 0x98badcfe;
  uint32_t d = 0x10325476;
  uint64_t total = 0;
  unsigned char buffer[64] = {0};
  size_t fill = 0;
};

uint32_t rotl(uint32_t value, int bits) { return (value << bits) | (value >> (32 - bits)); }

void md5Block(Md5State& state, const unsigned char* block) {
  static const uint32_t kTable[64] = {
      0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613,
      0xfd469501, 0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193,
      0xa679438e, 0x49b40821, 0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d,
      0x02441453, 0xd8a1e681, 0xe7d3fbc8, 0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed,
      0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a, 0xfffa3942, 0x8771f681, 0x6d9d6122,
      0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70, 0x289b7ec6, 0xeaa127fa,
      0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665, 0xf4292244,
      0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
      0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb,
      0xeb86d391};
  static const int kShift[64] = {7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
                                 5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20,
                                 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
                                 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};

  uint32_t words[16];
  for (int i = 0; i < 16; ++i) {
    words[i] = static_cast<uint32_t>(block[i * 4]) | (static_cast<uint32_t>(block[i * 4 + 1]) << 8) |
               (static_cast<uint32_t>(block[i * 4 + 2]) << 16) |
               (static_cast<uint32_t>(block[i * 4 + 3]) << 24);
  }

  uint32_t a = state.a;
  uint32_t b = state.b;
  uint32_t c = state.c;
  uint32_t d = state.d;

  for (int i = 0; i < 64; ++i) {
    uint32_t f;
    int g;
    if (i < 16) {
      f = (b & c) | (~b & d);
      g = i;
    } else if (i < 32) {
      f = (d & b) | (~d & c);
      g = (5 * i + 1) % 16;
    } else if (i < 48) {
      f = b ^ c ^ d;
      g = (3 * i + 5) % 16;
    } else {
      f = c ^ (b | ~d);
      g = (7 * i) % 16;
    }
    uint32_t temp = d;
    d = c;
    c = b;
    b = b + rotl(a + f + kTable[i] + words[g], kShift[i]);
    a = temp;
  }

  state.a += a;
  state.b += b;
  state.c += c;
  state.d += d;
}

void md5Update(Md5State& state, const unsigned char* data, size_t length) {
  state.total += length;
  while (length > 0) {
    size_t space = 64 - state.fill;
    size_t take = length < space ? length : space;
    std::memcpy(state.buffer + state.fill, data, take);
    state.fill += take;
    data += take;
    length -= take;
    if (state.fill == 64) {
      md5Block(state, state.buffer);
      state.fill = 0;
    }
  }
}

std::string md5Finish(Md5State& state) {
  uint64_t bits = state.total * 8;
  unsigned char pad = 0x80;
  md5Update(state, &pad, 1);
  unsigned char zero = 0;
  while (state.fill != 56) md5Update(state, &zero, 1);
  unsigned char tail[8];
  for (int i = 0; i < 8; ++i) tail[i] = static_cast<unsigned char>(bits >> (8 * i));
  md5Update(state, tail, 8);

  // MD5 摘要按小端字节序转十六进制
  char out[33] = {0};
  unsigned char bytes[16];
  uint32_t words[4] = {state.a, state.b, state.c, state.d};
  for (int i = 0; i < 4; ++i) {
    bytes[i * 4] = static_cast<unsigned char>(words[i]);
    bytes[i * 4 + 1] = static_cast<unsigned char>(words[i] >> 8);
    bytes[i * 4 + 2] = static_cast<unsigned char>(words[i] >> 16);
    bytes[i * 4 + 3] = static_cast<unsigned char>(words[i] >> 24);
  }
  for (int i = 0; i < 16; ++i) {
    std::snprintf(out + i * 2, 3, "%02x", bytes[i]);
  }
  return std::string(out, 32);
}

// BCrypt 的 MD5 是系统优化实现（有硬件加速版本），比自写循环快一个量级；
// 老系统上没有 BCrypt 的 MD5 provider 时自动退回自写实现，摘要结果完全一致。
class Md5Digest {
 public:
  Md5Digest() {
    if (BCryptOpenAlgorithmProvider(&algorithm_, BCRYPT_MD5_ALGORITHM, nullptr, 0) == 0) {
      if (BCryptCreateHash(algorithm_, &hash_, nullptr, 0, nullptr, 0, 0) == 0) {
        native_ = true;
      } else {
        BCryptCloseAlgorithmProvider(algorithm_, 0);
        algorithm_ = nullptr;
      }
    }
  }

  ~Md5Digest() {
    if (hash_) BCryptDestroyHash(hash_);
    if (algorithm_) BCryptCloseAlgorithmProvider(algorithm_, 0);
  }

  Md5Digest(const Md5Digest&) = delete;
  Md5Digest& operator=(const Md5Digest&) = delete;

  void update(const void* data, size_t length) {
    if (length == 0) return;
    if (native_) {
      // BCrypt 的入参不是 const，但接口约定只读，这里的 const_cast 是安全的
      BCryptHashData(hash_, static_cast<PUCHAR>(const_cast<void*>(data)),
                     static_cast<ULONG>(length), 0);
      return;
    }
    md5Update(state_, static_cast<const unsigned char*>(data), length);
  }

  std::string hex() {
    if (!native_) return md5Finish(state_);
    unsigned char digest[16] = {0};
    if (BCryptFinishHash(hash_, digest, sizeof(digest), 0) != 0) return std::string();
    BCryptDestroyHash(hash_);
    hash_ = nullptr;
    char out[33] = {0};
    for (int i = 0; i < 16; ++i) std::snprintf(out + i * 2, 3, "%02x", digest[i]);
    return std::string(out, 32);
  }

 private:
  BCRYPT_ALG_HANDLE algorithm_ = nullptr;
  BCRYPT_HASH_HANDLE hash_ = nullptr;
  bool native_ = false;
  Md5State state_;
};

/* --------------------------------------------------------------- 灰度/DCT */

// DCT-II（scipy.fftpack.dct 的默认归一化），只取左上角 8×8 低频块
void dctLowFreq(const unsigned char gray[kSampleSize * kSampleSize], double out[kHashSize][kHashSize]) {
  static double cosTable[kHashSize][kSampleSize];
  static std::once_flag once;
  std::call_once(once, []() {
    for (int k = 0; k < kHashSize; ++k) {
      for (int n = 0; n < kSampleSize; ++n) {
        cosTable[k][n] = std::cos(M_PI * k * (2 * n + 1) / (2.0 * kSampleSize));
      }
    }
  });

  double rows[kHashSize][kSampleSize];
  for (int n = 0; n < kSampleSize; ++n) {
    for (int k = 0; k < kHashSize; ++k) {
      double sum = 0;
      for (int i = 0; i < kSampleSize; ++i) sum += gray[i * kSampleSize + n] * cosTable[k][i];
      rows[k][n] = 2.0 * sum;
    }
  }

  for (int k = 0; k < kHashSize; ++k) {
    for (int l = 0; l < kHashSize; ++l) {
      double sum = 0;
      for (int n = 0; n < kSampleSize; ++n) sum += rows[k][n] * cosTable[l][n];
      out[k][l] = 2.0 * sum;
    }
  }
}

uint64_t hashFromGray(const unsigned char gray[kSampleSize * kSampleSize]) {
  double low[kHashSize][kHashSize];
  dctLowFreq(gray, low);

  // 直流分量 low[0][0] 是整幅图的平均亮度，量级远大于其余 63 个交流系数。
  // 把它一起算中位数会把门槛整体抬高、让 bit 分布偏向 0，所以只用交流系数求中位数，
  // 并输出 63 位有效指纹（第 64 位恒为 0，不影响汉明距离）。
  const int kCoefficients = kHashSize * kHashSize - 1;
  double values[kCoefficients];
  for (int i = 1; i < kHashSize * kHashSize; ++i) {
    values[i - 1] = low[i / kHashSize][i % kHashSize];
  }
  std::sort(values, values + kCoefficients);
  double median = values[kCoefficients / 2];

  uint64_t hash = 0;
  for (int i = 1; i < kHashSize * kHashSize; ++i) {
    if (low[i / kHashSize][i % kHashSize] > median) hash |= (uint64_t(1) << (i - 1));
  }
  return hash;
}

/* --------------------------------------------------------------------- WIC */

IWICImagingFactory* wicFactory() {
  static IWICImagingFactory* factory = nullptr;
  static std::mutex mutex;
  std::lock_guard<std::mutex> lock(mutex);
  if (!factory) {
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                     IID_IWICImagingFactory, reinterpret_cast<void**>(&factory));
  }
  return factory;
}

// 一帧解码 → 32×32 灰度。失败返回 false（矢量图、缺编解码器等）。
bool decodeFrameGray(IWICImagingFactory* factory, IWICBitmapFrameDecode* frame,
                     unsigned char gray[kSampleSize * kSampleSize], ImageMeta* meta) {
  UINT width = 0;
  UINT height = 0;
  frame->GetSize(&width, &height);
  if (!width || !height) return false;
  if (meta) {
    meta->width = static_cast<int>(width);
    meta->height = static_cast<int>(height);
  }

  IWICFormatConverter* converter = nullptr;
  IWICBitmapScaler* scaler = nullptr;
  bool ok = false;
  do {
    if (FAILED(factory->CreateFormatConverter(&converter)) || !converter) break;
    if (FAILED(converter->Initialize(frame, GUID_WICPixelFormat24bppBGR, WICBitmapDitherTypeNone,
                                     nullptr, 0, WICBitmapPaletteTypeCustom))) {
      break;
    }
    if (FAILED(factory->CreateBitmapScaler(&scaler)) || !scaler) break;
    if (FAILED(scaler->Initialize(converter, kSampleSize, kSampleSize,
                                  WICBitmapInterpolationModeFant))) {
      break;
    }

    unsigned char pixels[kSampleSize * kSampleSize * 3];
    if (FAILED(scaler->CopyPixels(nullptr, kSampleSize * 3, sizeof(pixels), pixels))) break;

    for (int i = 0; i < kSampleSize * kSampleSize; ++i) {
      const unsigned char* bgr = pixels + i * 3;
      gray[i] = static_cast<unsigned char>(0.114 * bgr[0] + 0.587 * bgr[1] + 0.299 * bgr[2]);
    }
    ok = true;
  } while (false);

  if (scaler) scaler->Release();
  if (converter) converter->Release();
  return ok;
}

/* --------------------------------------------------------------------- MF */

void ensureMediaFoundation() {
  static std::once_flag once;
  std::call_once(once, []() { MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET); });
}

bool readFrameGray(IMFSourceReader* reader, UINT32 width, UINT32 height, int stride,
                   unsigned char gray[kSampleSize * kSampleSize]) {
  IMFSample* sample = nullptr;
  DWORD flags = 0;
  for (int attempt = 0; attempt < 120; ++attempt) {
    DWORD index = 0;
    LONGLONG stamp = 0;
    sample = nullptr;
    HRESULT hr = reader->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), 0,
                                    &index, &flags, &stamp, &sample);
    if (FAILED(hr)) return false;
    if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
      if (sample) sample->Release();
      return false;
    }
    if (sample) break;
  }
  if (!sample) return false;

  IMFMediaBuffer* buffer = nullptr;
  bool ok = false;
  if (SUCCEEDED(sample->ConvertToContiguousBuffer(&buffer)) && buffer) {
    BYTE* data = nullptr;
    DWORD maxLength = 0;
    DWORD length = 0;
    if (SUCCEEDED(buffer->Lock(&data, &maxLength, &length)) && data) {
      int absoluteStride = stride < 0 ? -stride : stride;
      if (absoluteStride < static_cast<int>(width) * 4) absoluteStride = static_cast<int>(width) * 4;

      // 截断/畸形样本可能给不出完整一帧，越界读像素会直接崩，先做长度校验
      if (width == 0 || height == 0 ||
          static_cast<size_t>(length) < static_cast<size_t>(absoluteStride) * height) {
        buffer->Unlock();
        buffer->Release();
        sample->Release();
        return false;
      }

      // 32×32 区域做盒式平均，RGB32 在内存里是 B,G,R,A
      for (int oy = 0; oy < kSampleSize; ++oy) {
        for (int ox = 0; ox < kSampleSize; ++ox) {
          int x0 = static_cast<int>(ox * width / kSampleSize);
          int x1 = std::max(x0 + 1, static_cast<int>((ox + 1) * width / kSampleSize));
          int y0 = static_cast<int>(oy * height / kSampleSize);
          int y1 = std::max(y0 + 1, static_cast<int>((oy + 1) * height / kSampleSize));
          double sum = 0;
          int count = 0;
          for (int y = y0; y < y1 && y < static_cast<int>(height); ++y) {
            const BYTE* row = data + (stride < 0 ? (static_cast<int>(height) - 1 - y) * absoluteStride
                                                 : y * absoluteStride);
            for (int x = x0; x < x1 && x < static_cast<int>(width); ++x) {
              const BYTE* pixel = row + x * 4;
              sum += 0.114 * pixel[0] + 0.587 * pixel[1] + 0.299 * pixel[2];
              ++count;
            }
          }
          gray[oy * kSampleSize + ox] =
              static_cast<unsigned char>(count ? sum / count : 0);
        }
      }
      ok = true;
      buffer->Unlock();
    }
    buffer->Release();
  }
  sample->Release();
  return ok;
}

/* ------------------------------------------------------------------ 文件读 */

// 与 engine.cpp 的 withLongPath 同一规则：绝对路径加 \\?\ 前缀，越过 MAX_PATH
std::wstring longForm(const std::wstring& raw) {
  if (raw.empty()) return raw;
  if (raw.size() >= 4 && raw.compare(0, 4, L"\\\\?\\") == 0) return raw;
  std::wstring path = raw;
  for (auto& c : path) {
    if (c == L'/') c = L'\\';
  }
  while (path.size() > 3 && path.back() == L'\\') path.pop_back();
  if (path.size() >= 2 && path[1] == L':') return L"\\\\?\\" + path;
  if (path.size() >= 2 && path[0] == L'\\' && path[1] == L'\\') {
    return L"\\\\?\\UNC\\" + path.substr(2);
  }
  return L"\\\\?\\" + path;
}

bool openReadFile(const std::wstring& path, HANDLE* file) {
  *file = CreateFileW(longForm(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                      nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
  return *file != INVALID_HANDLE_VALUE;
}

}  // namespace

int hamming64(uint64_t a, uint64_t b) {
#ifdef _MSC_VER
  return static_cast<int>(__popcnt64(a ^ b));
#else
  return __builtin_popcountll(a ^ b);
#endif
}

bool imageFrameHashes(const std::wstring& path, int maxFrames, std::vector<uint64_t>* hashes,
                      ImageMeta* meta, int* frameCount) {
  IWICImagingFactory* factory = wicFactory();
  if (!factory) return false;

  IWICBitmapDecoder* decoder = nullptr;
  if (FAILED(factory->CreateDecoderFromFilename(longForm(path).c_str(), nullptr, GENERIC_READ,
                                                WICDecodeMetadataCacheOnDemand, &decoder)) ||
      !decoder) {
    return false;
  }

  UINT count = 1;
  decoder->GetFrameCount(&count);
  if (count == 0) count = 1;
  if (frameCount) *frameCount = static_cast<int>(count);

  // 静态图只解一帧；动图/多页图取首帧、中间帧、末帧三帧，覆盖帧序列变化
  std::vector<UINT> picks;
  if (maxFrames <= 1 || count <= 1) {
    picks.push_back(0);
  } else {
    picks.push_back(0);
    if (count > 2) picks.push_back(count / 2);
    if (count > 1) picks.push_back(count - 1);
    std::sort(picks.begin(), picks.end());
    picks.erase(std::unique(picks.begin(), picks.end()), picks.end());
  }

  bool ok = false;
  unsigned char gray[kSampleSize * kSampleSize];
  for (UINT pick : picks) {
    IWICBitmapFrameDecode* frame = nullptr;
    if (FAILED(decoder->GetFrame(pick, &frame)) || !frame) continue;
    if (decodeFrameGray(factory, frame, gray, hashes->empty() ? meta : nullptr) && hashes) {
      hashes->push_back(hashFromGray(gray));
      ok = true;
    }
    frame->Release();
  }

  decoder->Release();
  return ok;
}

bool imagePhash(const std::wstring& path, uint64_t* hash, ImageMeta* meta, int* frameCount) {
  std::vector<uint64_t> hashes;
  if (!imageFrameHashes(path, 1, &hashes, meta, frameCount) || hashes.empty()) return false;
  if (hash) *hash = hashes.front();
  return true;
}

bool videoFrameHashes(const std::wstring& path, int frames, std::vector<uint64_t>* hashes,
                      VideoInfo* info) {
  if (frames <= 0) frames = 5;
  ensureMediaFoundation();

  IMFSourceReader* reader = nullptr;
  // 允许 Source Reader 用视频处理做色彩转换，否则 H.264 这类编码无法直接输出 RGB32
  IMFAttributes* attributes = nullptr;
  MFCreateAttributes(&attributes, 1);
  if (attributes) {
    // 注意：只能开基础视频处理，ADVANCED 需要 D3D 管理器，设了会直接 E_INVALIDARG
    attributes->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
  }
  bool created = SUCCEEDED(MFCreateSourceReaderFromURL(path.c_str(), attributes, &reader)) && reader;
  // 超长路径的 URL 形式常常打不开，退回 \\?\ 形式再试一次
  if (!created && path.size() > 255) {
    created = SUCCEEDED(MFCreateSourceReaderFromURL(longForm(path).c_str(), attributes, &reader)) &&
              reader;
  }
  if (attributes) attributes->Release();
  if (!created) {
    if (reader) reader->Release();
    return false;
  }

  bool ok = false;
  IMFMediaType* type = nullptr;
  IMFMediaType* current = nullptr;

  do {
    reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
    reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), TRUE);

    if (FAILED(MFCreateMediaType(&type)) || !type) break;
    type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
    if (FAILED(reader->SetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM),
                                           nullptr, type))) {
      break;
    }
    if (FAILED(reader->GetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM),
                                           &current)) ||
        !current) {
      break;
    }

    UINT32 width = 0;
    UINT32 height = 0;
    if (FAILED(MFGetAttributeSize(current, MF_MT_FRAME_SIZE, &width, &height)) || !width || !height) {
      break;
    }
    UINT32 strideValue = width * 4;
    strideValue = MFGetAttributeUINT32(current, MF_MT_DEFAULT_STRIDE, strideValue);
    int stride = static_cast<int>(strideValue);

    UINT32 rateNum = 0;
    UINT32 rateDen = 0;
    double fps = 0;
    if (SUCCEEDED(MFGetAttributeRatio(current, MF_MT_FRAME_RATE, &rateNum, &rateDen)) && rateDen) {
      fps = static_cast<double>(rateNum) / rateDen;
    }

    PROPVARIANT duration;
    PropVariantInit(&duration);
    double seconds = 0;
    if (SUCCEEDED(reader->GetPresentationAttribute(static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE),
                                                    MF_PD_DURATION, &duration)) &&
        duration.vt == VT_UI8) {
      seconds = static_cast<double>(duration.uhVal.QuadPart) / 10000000.0;
    }
    PropVariantClear(&duration);

    if (info) {
      info->width = static_cast<int>(width);
      info->height = static_cast<int>(height);
      info->duration = seconds;
      info->fps = fps;
    }

    // 短视频多取几帧（几秒的片子里 5 帧可能全落在同一个静止镜头上），
    // 长视频补到 7 帧，避免两小时的内容只靠开头几帧定生死
    int pickCount = frames;
    if (seconds > 0.5) {
      if (seconds <= 60) {
        pickCount = std::max(pickCount, 8);
      } else if (seconds >= 1800) {
        pickCount = std::max(pickCount, 7);
      }
      pickCount = std::min(pickCount, 10);
    }

    std::vector<unsigned char> gray(kSampleSize * kSampleSize);
    for (int i = 0; i < pickCount; ++i) {
      if (seconds > 0.05) {
        PROPVARIANT position;
        PropVariantInit(&position);
        position.vt = VT_I8;
        double ratio = static_cast<double>(i + 1) / (pickCount + 1);
        position.hVal.QuadPart = static_cast<LONGLONG>(seconds * 10000000.0 * ratio);
        reader->SetCurrentPosition(GUID_NULL, position);
        PropVariantClear(&position);
      }
      if (!readFrameGray(reader, width, height, stride, gray.data())) continue;
      hashes->push_back(hashFromGray(gray.data()));
    }

    ok = !hashes->empty();
  } while (false);

  if (current) current->Release();
  if (type) type->Release();
  reader->Release();
  return ok;
}

std::string md5File(const std::wstring& path) {
  HANDLE file = INVALID_HANDLE_VALUE;
  if (!openReadFile(path, &file)) return std::string();

  Md5Digest digest;
  thread_local std::vector<unsigned char> chunk;
  if (chunk.empty()) chunk.resize(1024 * 1024);

  DWORD read = 0;
  bool healthy = true;
  while (true) {
    if (!ReadFile(file, chunk.data(), static_cast<DWORD>(chunk.size()), &read, nullptr)) {
      // 读到文件末尾时 ReadFile 也会返回 FALSE（ERROR_HANDLE_EOF），那是正常结束
      if (GetLastError() != ERROR_HANDLE_EOF) healthy = false;
      break;
    }
    if (read == 0) break;
    digest.update(chunk.data(), read);
  }
  CloseHandle(file);
  // 中途读失败时不能把“部分数据”的摘要当成文件指纹，否则会误判成重复
  if (!healthy) return std::string();
  return digest.hex();
}

std::string sampleDigest(const std::wstring& path, uint64_t size) {
  HANDLE file = INVALID_HANDLE_VALUE;
  if (!openReadFile(path, &file)) return std::string();

  const uint64_t kPiece = 16 * 1024;
  Md5Digest digest;
  thread_local std::vector<unsigned char> buffer;
  if (buffer.empty()) buffer.resize(static_cast<size_t>(kPiece));

  bool healthy = true;
  if (size <= kPiece * 3) {
    // 小文件整份读完，采样就等于全量，不必再走 MD5
    uint64_t remaining = size;
    while (remaining > 0) {
      DWORD want = static_cast<DWORD>(std::min<uint64_t>(remaining, buffer.size()));
      DWORD read = 0;
      if (!ReadFile(file, buffer.data(), want, &read, nullptr) || read == 0) {
        healthy = false;
        break;
      }
      digest.update(buffer.data(), read);
      remaining -= read;
    }
  } else {
    const uint64_t offsets[3] = {0, size / 2 - kPiece / 2, size - kPiece};
    for (int i = 0; i < 3 && healthy; ++i) {
      LARGE_INTEGER position;
      position.QuadPart = static_cast<LONGLONG>(offsets[i]);
      if (!SetFilePointerEx(file, position, nullptr, FILE_BEGIN)) {
        healthy = false;
        break;
      }
      DWORD read = 0;
      if (!ReadFile(file, buffer.data(), static_cast<DWORD>(kPiece), &read, nullptr) ||
          read != static_cast<DWORD>(kPiece)) {
        healthy = false;
        break;
      }
      digest.update(buffer.data(), read);
    }
  }
  CloseHandle(file);
  if (!healthy) return std::string();
  return digest.hex();
}

}  // namespace dd
