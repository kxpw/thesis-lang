// 内容哈希：目录树遍历、清单字节、SHA-256。
//
// 从 `package.cpp` 搬出来的（那个文件超出 1000 行预算）。这一块是自洽的：
// 树上每个文件的字节去掉行尾差异后拼成清单，再算 sha256。
// `stripHashPrefix` 留在原文件 —— 它被 manifest 和 lock 的解析共同使用。
#include "package.h"

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <string>

#include "thesis/codes.h"
#include "thesis/error.h"

namespace thesis {

namespace fs = std::filesystem;

namespace {

bool excludedTopLevel(const std::string &name) {
  return name == ".git" || name == ".thesis" || name == "build" || name == "node_modules";
}

bool excludedFile(const std::string &name) { return name == "thesis.lock"; }

bool looksBinary(const std::string &bytes) { return bytes.find('\0') != std::string::npos; }

/// CRLF / 单独的 CR → LF。只对文本做（设计稿 §3.2 第 3 条）。
std::string normalizeLineEndings(const std::string &bytes) {
  std::string out;
  out.reserve(bytes.size());
  for (size_t i = 0; i < bytes.size(); ++i) {
    if (bytes[i] == '\r') {
      out.push_back('\n');
      if (i + 1 < bytes.size() && bytes[i + 1] == '\n') ++i;
      continue;
    }
    out.push_back(bytes[i]);
  }
  return out;
}

void walkTree(const fs::path &root, const fs::path &dir, std::vector<HashEntry> &out, size_t depth) {
  if (depth >= 64 || out.size() >= 20000)
    throw ThesisError("包目录超过限制（深度 64，文件数 20000）");
  std::error_code ec;
  std::vector<fs::directory_entry> entries;
  for (const fs::directory_entry &e : fs::directory_iterator(dir, ec)) {
    if (ec) break;
    entries.push_back(e);
  }
  if (ec) throw ThesisError("读不了目录 " + dir.string() + ": " + ec.message());
  std::sort(entries.begin(), entries.end(), [](const fs::directory_entry &a, const fs::directory_entry &b) {
    return a.path().filename().string() < b.path().filename().string();
  });
  for (const fs::directory_entry &e : entries) {
    const std::string name = e.path().filename().string();
    std::error_code inner;
    const bool isDir = fs::is_directory(e.path(), inner);
    if (depth == 0 && isDir && excludedTopLevel(name)) continue;
    if (isDir) {
      walkTree(root, e.path(), out, depth + 1);
      continue;
    }
    if (!fs::is_regular_file(e.path(), inner)) continue;  // 符号链接、设备文件：不是包的源码
    if (excludedFile(name)) continue;
    HashEntry entry;
    entry.path = fs::relative(e.path(), root, inner).generic_string();
    if (inner) throw ThesisError("无法计算相对路径: " + e.path().string());
    std::ifstream in(e.path(), std::ios::binary);
    if (!in) throw ThesisError("读不了文件: " + e.path().string());
    entry.bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    if (in.bad()) throw ThesisError("读文件失败: " + e.path().string());
    entry.text = !looksBinary(entry.bytes);
    out.push_back(std::move(entry));
  }
}

}  // namespace

std::vector<HashEntry> readTreeEntries(const fs::path &root) {
  std::error_code ec;
  if (!fs::is_directory(root, ec)) throw ThesisError("不是目录: " + root.string());
  std::vector<HashEntry> out;
  walkTree(root, root, out, 0);
  std::sort(out.begin(), out.end(), [](const HashEntry &a, const HashEntry &b) { return a.path < b.path; });
  return out;
}

std::string manifestBytes(std::vector<HashEntry> entries) {
  // 排序是**哈希口径的一部分**，不是优化：目录枚举顺序在 NTFS / ext4 / APFS 上
  // 各不相同，不排序的话同一个包在三个平台上是三个哈希（设计稿 §2.1）。
  std::sort(entries.begin(), entries.end(),
            [](const HashEntry &a, const HashEntry &b) { return a.path < b.path; });
  std::string out;
  for (const HashEntry &entry : entries) {
    const std::string body = entry.text ? normalizeLineEndings(entry.bytes) : entry.bytes;
    out += entry.path;
    out.push_back('\0');
    // 大小进 MANIFEST 是为了让拼接是单射：只拼内容时 `a`+`b` 和 `ab` 可能撞成同一串
    // （设计稿 §3.3）。
    out += std::to_string(body.size());
    out.push_back('\0');
    out += body;
    out.push_back('\0');
  }
  return out;
}

namespace {

/// SHA-256（FIPS 180-4）。自己写而不是引一个依赖：整个项目只在这一处需要摘要，
/// 而 LLVM 那边的 `llvm::SHA256` 需要 target 组件、MSVC 上没有，引 crypto 库
/// 又给构建加一个外部依赖。60 行、有测试向量、没有平台分支。
constexpr uint32_t kK[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u,
    0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu,
    0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu,
    0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau, 0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu,
    0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
    0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u, 0x19a4c116u,
    0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u,
    0xc67178f2u};

inline uint32_t rotr(uint32_t x, uint32_t n) { return (x >> n) | (x << (32 - n)); }

void sha256Block(const unsigned char *block, uint32_t *h) {
  uint32_t w[64];
  for (size_t i = 0; i < 16; ++i) {
    w[i] = (uint32_t(block[i * 4]) << 24) | (uint32_t(block[i * 4 + 1]) << 16) |
           (uint32_t(block[i * 4 + 2]) << 8) | uint32_t(block[i * 4 + 3]);
  }
  for (size_t i = 16; i < 64; ++i) {
    const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
    const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }
  uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], k = h[7];
  for (size_t i = 0; i < 64; ++i) {
    const uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
    const uint32_t ch = (e & f) ^ (~e & g);
    const uint32_t temp1 = k + s1 + ch + kK[i] + w[i];
    const uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
    const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
    const uint32_t temp2 = s0 + maj;
    k = g;
    g = f;
    f = e;
    e = d + temp1;
    d = c;
    c = b;
    b = a;
    a = temp1 + temp2;
  }
  h[0] += a;
  h[1] += b;
  h[2] += c;
  h[3] += d;
  h[4] += e;
  h[5] += f;
  h[6] += g;
  h[7] += k;
}

}  // namespace

std::string sha256Hex(const std::string &bytes) {
  uint32_t h[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                   0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
  const size_t full = bytes.size() / 64 * 64;
  for (size_t i = 0; i < full; i += 64) sha256Block(reinterpret_cast<const unsigned char *>(bytes.data() + i), h);

  std::string tail = bytes.substr(full);
  const uint64_t bits = static_cast<uint64_t>(bytes.size()) * 8;
  tail.push_back(char(0x80));
  while (tail.size() % 64 != 56) tail.push_back(char(0));
  for (int shift = 56; shift >= 0; shift -= 8) tail.push_back(char((bits >> shift) & 0xff));
  for (size_t i = 0; i < tail.size(); i += 64)
    sha256Block(reinterpret_cast<const unsigned char *>(tail.data() + i), h);

  static const char *const digits = "0123456789abcdef";
  std::string out;
  out.reserve(64);
  for (uint32_t word : h) {
    for (int shift = 28; shift >= 0; shift -= 4) out.push_back(digits[(word >> shift) & 0xf]);
  }
  return out;
}

std::string contentHash(const std::vector<HashEntry> &entries) { return "sha256:" + sha256Hex(manifestBytes(entries)); }

std::string contentHashOfTree(const fs::path &root) { return contentHash(readTreeEntries(root)); }

}  // namespace thesis
