// `Bytes`：任意字节序，可以含 NUL（ROADMAP 2.3 / §10 第 1 条）。
//
// 运行期表示和 `Text` **一模一样**：8 字节长度 + 字节 + 结尾 NUL。差别只在语义 ——
// `Text` 保证是合法 UTF-8，`Bytes` 什么都不保证。为什么不复用 `Text` 的类型 id：
// 那样 `fs_read` 和 `fs_read_bytes` 的结果在类型层就分不开了，而「这个文件是不是
// 文本」正是 2.3 要让人看见的东西。
//
// 和 `Stream` 分开文件而不是塞进 text.cpp：`Text` 的每一次读都必须按长度，
// 这里每一个函数同理，但两组原语的**理由**不同（一个是 UTF-8 码点，一个是裸字节），
// 放一起容易有人顺手用错。

#include "bytes.h"

#include "hash.h"
#include "memory.h"
#include "test_report.h"
#include "trap.h"

#include <cstring>
#include <limits>
#include <string>

namespace {

[[noreturn]] void fail(const char *message) noexcept {
  (void)message;
  thesis_trap("运行时内部错误", nullptr, 0, nullptr);
}

template <class F> auto boundary(F f) noexcept -> decltype(f()) {
  try {
    return f();
  } catch (...) {
    fail("bytes operation failed");
  }
}

uint64_t bytesSize(const void *payload) {
  return static_cast<uint64_t>(thesis_bytes_length(payload)) + 9;
}

uint64_t bytesViewSize(const void *) {
  return sizeof(ThesisBytesViewPayload);
}

void bytesViewVisit(const void *payload, ThesisVisitFn visit, void *context) {
  const auto *view = static_cast<const ThesisBytesViewPayload *>(payload);
  if (view->owner) visit(view->owner, context);
}

}  // namespace

extern const ThesisHeapTypeInfo thesis_bytes_heap_type{0, bytesSize, nullptr, nullptr};
extern const ThesisHeapTypeInfo thesis_bytes_view_heap_type{0, bytesViewSize, bytesViewVisit,
                                                            nullptr};

extern "C" const char *thesis_bytes_data(const void *bytes) noexcept {
  if (!bytes) fail("null Bytes");
  const auto *header = static_cast<const ThesisHeader *>(bytes) - 1;
  if (header->type_index == THESIS_HEAP_BYTESVIEW)
    return static_cast<const ThesisBytesViewPayload *>(bytes)->data;
  return static_cast<const char *>(bytes) + sizeof(int64_t);
}

extern "C" int64_t thesis_bytes_length(const void *bytes) noexcept {
  if (!bytes || *static_cast<const int64_t *>(bytes) < 0) fail("invalid Bytes length");
  return *static_cast<const int64_t *>(bytes);
}

extern "C" void *thesis_bytes_from_raw(const char *data, int64_t length) noexcept {
  if (length < 0 || (!data && length)) fail("invalid Bytes byte range");
  auto *payload = static_cast<int64_t *>(thesis_alloc(
      THESIS_HEAP_BYTES, static_cast<uint64_t>(length) + 9));
  *payload = length;
  auto *out = reinterpret_cast<char *>(payload + 1);
  if (length) std::memcpy(out, data, static_cast<size_t>(length));
  // 结尾照样补一个 NUL：调试器和 `%s` 能用，而且对读路径零影响 —— 读一律按长度。
  out[length] = '\0';
  return payload;
}

extern "C" void *thesis_bytes_view(const char *data, int64_t length, void *owner) noexcept {
  if (length < 0 || (!data && length)) fail("invalid Bytes view range");
  auto *view = static_cast<ThesisBytesViewPayload *>(
      thesis_alloc(THESIS_HEAP_BYTESVIEW, sizeof(ThesisBytesViewPayload)));
  view->length = length;
  view->data = data;
  view->owner = owner;
  if (owner) thesis_retain(owner);
  return view;
}

extern "C" void *thesis_bytes_from_list(const void *list) noexcept {
  if (list == nullptr) return nullptr;
  // `List<Int>` 的运行期形状：`{ i64 长度, i64 保留, 元素[i64] … }`，
  // 元素区从偏移 16 开始（见 emit_ownership.cpp 的 `listData`）。
  const auto *header = static_cast<const char *>(list);
  const int64_t count = *reinterpret_cast<const int64_t *>(header);
  if (count < 0 || count > (1 << 24)) return nullptr;
  const auto *items = reinterpret_cast<const int64_t *>(header + 16);
  std::string bytes(static_cast<size_t>(count), '\0');
  for (int64_t i = 0; i < count; ++i) {
    const int64_t value = items[i];
    if (value < 0 || value > 255) return nullptr;
    bytes[static_cast<size_t>(i)] = static_cast<char>(static_cast<unsigned char>(value));
  }
  return thesis_bytes_from_raw(bytes.data(), count);
}

int64_t thesis_bytes_equal(const void *a, const void *b) noexcept {
  const int64_t na = thesis_bytes_length(a);
  const int64_t nb = thesis_bytes_length(b);
  if (na != nb) return 0;
  // 逐字节比。这里绝不可以用 `strcmp`：`Bytes` 的核心用途就是装 NUL。
  return std::memcmp(thesis_bytes_data(a), thesis_bytes_data(b), static_cast<size_t>(na)) == 0;
}

extern "C" uint64_t thesis_bytes_hash(const void *bytes) noexcept {
  return thesis_runtime::hash::bytes(thesis_bytes_data(bytes),
                                     static_cast<size_t>(thesis_bytes_length(bytes)));
}

extern "C" void thesis_format_bytes(void *sink, const void *bytes) noexcept {
  boundary([&] {
    if (!bytes) fail("null Bytes formatting value");
    const auto *data = thesis_bytes_data(bytes);
    const int64_t length = thesis_bytes_length(bytes);
    // 十六进制，逐字节稳定（标准②要求三平台输出完全相同）。
    // 为什么不用 `thesis_format_quoted_bytes`：那是给**文本**的转义，会把
    // 可打印字节原样写出来。`Bytes` 不是文本，把 `0x41` 打成 `A` 会让人误读
    // 「这是一个字符串」。
    std::string out = "b\"";
    static const char kHex[] = "0123456789abcdef";
    for (int64_t i = 0; i < length; ++i) {
      const auto byte = static_cast<unsigned char>(data[i]);
      out.push_back('\\');
      out.push_back('x');
      out.push_back(kHex[byte >> 4]);
      out.push_back(kHex[byte & 0x0f]);
    }
    out.push_back('"');
    thesis_format_raw(sink, out.c_str());
  });
}

extern "C" int64_t thesis_bytes_at(const void *bytes, int64_t index) noexcept {
  if (!bytes) fail("null Bytes");
  const int64_t length = thesis_bytes_length(bytes);
  if (index < 0 || index >= length) return -1;
  return static_cast<unsigned char>(thesis_bytes_data(bytes)[index]);
}

extern "C" void *thesis_bytes_slice(const void *bytes, int64_t begin, int64_t end) noexcept {
  return boundary([&]() -> void * {
    if (!bytes) fail("null Bytes");
    const int64_t length = thesis_bytes_length(bytes);
    if (begin < 0) begin = 0;
    if (end < 0) end = 0;
    if (begin > length) begin = length;
    if (end > length) end = length;
    if (end < begin) end = begin;
    return thesis_bytes_from_raw(thesis_bytes_data(bytes) + begin, end - begin);
  });
}
