// 官方 Windows 预编译 LLVM 包不带 zlib / zstd,LLVMSupport.lib 的 Compression.cpp
// 仍引用它们的 C 符号。这里给一个会大声失败的替身。
#include <cstddef>
#include <cstdio>
#include <cstdlib>

static void called(const char *who) {
  fputs("COMPRESSION STUB CALLED: ", stderr);
  fputs(who, stderr);
  fputc('\n', stderr);
  fflush(stderr);
  abort();
}

extern "C" {
unsigned long compressBound(unsigned long n) { called("compressBound"); return n; }
int compress2(unsigned char *, unsigned long *, const unsigned char *, unsigned long, int) {
  called("compress2"); return -1;
}
int uncompress(unsigned char *, unsigned long *, const unsigned char *, unsigned long) {
  called("uncompress"); return -1;
}
unsigned long crc32(unsigned long crc, const unsigned char *buf, unsigned long long len) {
  static unsigned long table[256];
  static bool ready = false;
  if (!ready) {
    for (unsigned long n = 0; n < 256; ++n) {
      unsigned long c = n;
      for (int k = 0; k < 8; ++k) c = (c & 1) ? (0xEDB88320UL ^ (c >> 1)) : (c >> 1);
      table[n] = c;
    }
    ready = true;
  }
  unsigned long c = crc ^ 0xFFFFFFFFUL;
  for (unsigned long long i = 0; i < len; ++i) c = table[(c ^ buf[i]) & 0xFFUL] ^ (c >> 8);
  return c ^ 0xFFFFFFFFUL;
}
void *ZSTD_createCCtx(void) { called("ZSTD_createCCtx"); return nullptr; }
size_t ZSTD_CCtx_setParameter(void *, int, int) { called("ZSTD_CCtx_setParameter"); return 0; }
unsigned ZSTD_isError(size_t) { called("ZSTD_isError"); return 0; }
size_t ZSTD_compressBound(size_t n) { called("ZSTD_compressBound"); return n; }
size_t ZSTD_compress2(void *, void *, size_t, const void *, size_t) { called("ZSTD_compress2"); return 0; }
size_t ZSTD_freeCCtx(void *) { called("ZSTD_freeCCtx"); return 0; }
size_t ZSTD_decompress(void *, size_t, const void *, size_t) { called("ZSTD_decompress"); return 0; }
const char *ZSTD_getErrorName(size_t) { called("ZSTD_getErrorName"); return ""; }
}
