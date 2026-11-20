#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

namespace thesis::compression {
/// Supported, explicitly selected wire formats.
enum class Codec { Gzip, Zstd };
/// Incremental operation direction.
enum class Direction { Compress, Decompress };
/// Stable language-level error order; providers' numeric errors stay private.
enum class Error : int64_t {
  InvalidData, OutputLimit, InvalidLevel, OutOfMemory, InvalidState, Truncated, TrailingData
};
/// Outcome of one bounded streaming step.
enum class Status { More, Finished, Failed };
/// Counts describe only this operation, not the accumulated stream.
struct Step {
  size_t consumed = 0, produced = 0;
  Status status = Status::More;
  Error error = Error::InvalidData;
};
/// One owned codec context per active stream; input is borrowed during process.
/// A failed stream must be discarded. finish=true promises no later input.
class Stream {
 public:
  Stream(Codec codec, Direction direction, int level, uint64_t maxOutput,
         uint64_t maxWindow = 64 * 1024 * 1024);
  ~Stream();
  Stream(Stream &&) noexcept;
  Stream &operator=(Stream &&) noexcept;
  Stream(const Stream &) = delete;
  Stream &operator=(const Stream &) = delete;
  /// Consume input and produce no more than outputCapacity bytes.
  Step process(const void *input, size_t inputSize, void *output,
               size_t outputCapacity, bool finish) noexcept;
 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
/// Number of currently owned native codec contexts, for resource assertions.
int64_t liveStreams() noexcept;
} // namespace thesis::compression

extern "C" {
/// Each success returns one owned Bytes reference; failure returns null + error.
void *thesis_gzip_compress_raw(const void *input, int64_t level, int64_t *error) noexcept;
void *thesis_gzip_decompress_raw(const void *input, int64_t maxOutput, int64_t *error) noexcept;
void *thesis_zstd_compress_raw(const void *input, int64_t level, int64_t *error) noexcept;
void *thesis_zstd_decompress_raw(const void *input, int64_t maxOutput, int64_t *error) noexcept;
}
