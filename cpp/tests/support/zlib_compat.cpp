// zlib 的 crc32 / adler32 最小实现（4.1 验收①的替代库）。
//
// 为什么是自己写的：本机 Windows + MSVC 环境里**没有** zlib（`.llvm` 的预编译包
// 不带它，也没有 vcpkg / conan 缓存）。按 ROADMAP 4.1 的原文，验收①要求
// 「用它包一个真实的库并通过那个库自己的测试向量」；换不了真 zlib 时，
// 用**同算法的最小实现 + zlib 官方文档的标准测试向量**来验证 FFI 边界本身：
// 求出同样的向量，说明跨界的取值、指针、返回都正确；换真 zlib 只差链接参数。
//
// 签名用 64 位（`unsigned long long` 返回值 / `unsigned long long` 长度）和
// thesis 的 `Int`(i64) 对齐。真 zlib 的 `uLong` 在 Windows 上是 32 位，直接按
// 64 位调用会在返回时截断——这正是「换真 zlib 时只差一个 ABI 适配层」的地方，
// 写进验收记录。
//
// 算法：
//   crc32   = CRC-32/ISO-HDLC（反射，多项式 0xEDB88320，初值 0xFFFFFFFF，结果异或）
//   adler32 = Adler-32（模 65521，初值 1）
#include <array>
#include <cstdint>

namespace {

/// CRC-32 查表。C++11 的函数局部 static 初始化是线程安全的。
const std::array<std::uint32_t, 256> &crcTable() {
  static const std::array<std::uint32_t, 256> table = [] {
    std::array<std::uint32_t, 256> t{};
    for (std::uint32_t i = 0; i < 256; ++i) {
      std::uint32_t c = i;
      for (int k = 0; k < 8; ++k) c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
      t[i] = c;
    }
    return t;
  }();
  return table;
}

}  // namespace

extern "C" unsigned long long thesis_zlib_crc32(unsigned long long crc,
                                                const unsigned char *buf,
                                                unsigned long long length) {
  std::uint32_t c = static_cast<std::uint32_t>(crc) ^ 0xFFFFFFFFu;
  const auto &table = crcTable();
  for (unsigned long long i = 0; i < length; ++i) c = table[(c ^ buf[i]) & 0xFFu] ^ (c >> 8);
  return static_cast<unsigned long long>(c ^ 0xFFFFFFFFu);
}

extern "C" unsigned long long thesis_zlib_adler32(unsigned long long adler,
                                                  const unsigned char *buf,
                                                  unsigned long long length) {
  // 每 5552 字节取一次模，避免 b 溢出（zlib 的 NMAX）。
  constexpr unsigned long long kNmax = 5552;
  std::uint32_t a = static_cast<std::uint32_t>(adler) & 0xFFFFu;
  std::uint32_t b = (static_cast<std::uint32_t>(adler) >> 16) & 0xFFFFu;
  unsigned long long i = 0;
  while (i < length) {
    const unsigned long long stop = (length - i > kNmax) ? i + kNmax : length;
    for (; i < stop; ++i) {
      a += buf[i];
      b += a;
    }
    a %= 65521u;
    b %= 65521u;
  }
  return (static_cast<unsigned long long>(b) << 16) | a;
}