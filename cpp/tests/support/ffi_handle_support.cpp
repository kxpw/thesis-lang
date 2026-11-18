// ForeignHandle 垂直切片的 C 侧最小库（specs/foreign-handle-design.md）。
//
// 三个函数刚好覆盖句柄的一生：创建（返回 malloc 指针）、使用（读内容）、
// 释放（free）。句柄在 thesis 侧是一个不可解引用的 `void*`，所以这里把它
// 当 `const char*` 用——ABI 上两者都是指针，语义由这个库和调用约定定义。
//
// 不参与引用计数：thesis 运行时不认识这块内存，释放只有一个入口
// `thesis_fh_free`，由调用方显式传回。

#include <cstdint>
#include <cstdlib>
#include <cstring>

extern "C" {

/// `fh_new(ffi, s) -> ForeignHandle`：把 thesis 的 `Text` 复制一份到 C 堆。
/// 返回 nullptr 表示分配失败（本切片不定义 NULL 的 observable 语义，见设计稿 §5）。
void *thesis_fh_new(const char *s) {
  const char *text = s == nullptr ? "" : s;
  const size_t n = std::strlen(text);
  auto *copy = static_cast<char *>(std::malloc(n + 1));
  if (copy == nullptr) return nullptr;
  std::memcpy(copy, text, n + 1);
  return copy;
}

/// `fh_len(ffi, h) -> Int`：句柄指向的字节数。
int64_t thesis_fh_len(void *h) {
  if (h == nullptr) return -1;
  return static_cast<int64_t>(std::strlen(static_cast<const char *>(h)));
}

/// `fh_char(ffi, h, i) -> Int`：第 i 个字节（越界返回 -1）。用来证明句柄
/// 确实指向原来的内容，而不只是一个非空地址。
int64_t thesis_fh_char(void *h, int64_t i) {
  if (h == nullptr || i < 0) return -1;
  const char *text = static_cast<const char *>(h);
  const int64_t n = static_cast<int64_t>(std::strlen(text));
  if (i >= n) return -1;
  return static_cast<unsigned char>(text[i]);
}

/// `fh_free(ffi, h) -> Unit`：释放句柄。重复释放是 C 侧的未定义行为；
/// 本切片只覆盖「创建 → 使用 → 释放」这一条正确路径。
void thesis_fh_free(void *h) { std::free(h); }

/// `fh_identity(ffi, h) -> Int`：把句柄地址原样回传成一个整数。
///
/// 只给测试用：它证明同一个句柄在两次 extern 调用之间还是同一个指针
/// （thesis 侧不能比较句柄，所以这个观察必须在 C 侧做）。
int64_t thesis_fh_identity(void *h) { return static_cast<int64_t>(reinterpret_cast<intptr_t>(h)); }

}  // extern "C"
