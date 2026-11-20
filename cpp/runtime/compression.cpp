#include "compression.h"
#include "bytes.h"
#include "sched.h"

#include <zlib.h>
#include <zstd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <limits>
#include <stdexcept>
#include <vector>

namespace thesis::compression {
namespace {
std::atomic<int64_t> live{0};
constexpr uint64_t kMaximumBytes = 256 * 1024 * 1024;
struct CodecFailure { Error error; };
}

struct Stream::Impl {
  Codec codec;
  Direction direction;
  uint64_t maximum, produced = 0;
  bool ended = false, failed = false, finishing = false;
  z_stream gzip{};
  gz_header gzipHeader{};
  ZSTD_CCtx *encoder = nullptr;
  ZSTD_DCtx *decoder = nullptr;
  bool initialized = false;

  Impl(Codec c, Direction d, int level, uint64_t limit, uint64_t window)
      : codec(c), direction(d), maximum(limit) {
    if (limit > kMaximumBytes || window < 1024 || window > kMaximumBytes)
      throw CodecFailure{Error::OutputLimit};
    if (c == Codec::Gzip) {
      if (d == Direction::Compress && (level < 0 || level > 9))
        throw CodecFailure{Error::InvalidLevel};
      const int result = d == Direction::Compress
          ? deflateInit2(&gzip, level, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY)
          : inflateInit2(&gzip, 15 + 16);
      if (result != Z_OK) throw CodecFailure{Error::OutOfMemory};
      initialized = true;
      if (d == Direction::Compress) {
        gzipHeader.os = 255; // Stable across Windows/POSIX; mtime remains zero.
        if (deflateSetHeader(&gzip, &gzipHeader) != Z_OK) {
          deflateEnd(&gzip);
          initialized = false;
          throw CodecFailure{Error::InvalidState};
        }
      }
    } else if (d == Direction::Compress) {
      if (level < 1 || level > 22) throw CodecFailure{Error::InvalidLevel};
      encoder = ZSTD_createCCtx();
      if (!encoder) throw CodecFailure{Error::OutOfMemory};
      if (ZSTD_isError(ZSTD_CCtx_setParameter(encoder, ZSTD_c_compressionLevel, level))) {
        ZSTD_freeCCtx(encoder);
        encoder = nullptr;
        throw CodecFailure{Error::InvalidLevel};
      }
    } else {
      decoder = ZSTD_createDCtx();
      if (!decoder) throw CodecFailure{Error::OutOfMemory};
      unsigned log = 0;
      for (auto n = window; n > 1; n >>= 1) ++log;
      if (ZSTD_isError(ZSTD_DCtx_setParameter(decoder, ZSTD_d_windowLogMax,
                                             static_cast<int>(log)))) {
        ZSTD_freeDCtx(decoder);
        decoder = nullptr;
        throw CodecFailure{Error::OutputLimit};
      }
    }
    live.fetch_add(1, std::memory_order_relaxed);
  }
  ~Impl() {
    if (initialized) {
      if (direction == Direction::Compress) deflateEnd(&gzip);
      else inflateEnd(&gzip);
    }
    ZSTD_freeCCtx(encoder);
    ZSTD_freeDCtx(decoder);
    live.fetch_sub(1, std::memory_order_relaxed);
  }
  Step failure(Error error, size_t consumed = 0) noexcept {
    failed = true;
    return {consumed, 0, Status::Failed, error};
  }
};

Stream::Stream(Codec codec, Direction direction, int level, uint64_t maxOutput,
               uint64_t maxWindow)
    : impl_(std::make_unique<Impl>(codec, direction, level, maxOutput, maxWindow)) {}
Stream::~Stream() = default;
Stream::Stream(Stream &&) noexcept = default;
Stream &Stream::operator=(Stream &&) noexcept = default;

Step Stream::process(const void *input, size_t inputSize, void *output,
                     size_t outputCapacity, bool finish) noexcept {
  if (!impl_) return {0, 0, Status::Failed, Error::InvalidState};
  auto &s = *impl_;
  if (s.failed) return s.failure(Error::InvalidState);
  if ((inputSize && !input) || !output || outputCapacity == 0 ||
      inputSize > std::numeric_limits<unsigned>::max() ||
      outputCapacity > std::numeric_limits<unsigned>::max())
    return s.failure(Error::InvalidState);
  if (s.ended) {
    if (inputSize) return s.failure(Error::TrailingData);
    return {0, 0, Status::Finished, Error::InvalidData};
  }
  if (s.finishing && !finish) return s.failure(Error::InvalidState);
  s.finishing = finish;
  Step step;
  bool incomplete = false;
  if (s.codec == Codec::Gzip) {
    s.gzip.next_in = reinterpret_cast<Bytef *>(const_cast<void *>(input));
    s.gzip.avail_in = static_cast<unsigned>(inputSize);
    s.gzip.next_out = static_cast<Bytef *>(output);
    s.gzip.avail_out = static_cast<unsigned>(outputCapacity);
    const int result = s.direction == Direction::Compress
        ? deflate(&s.gzip, finish ? Z_FINISH : Z_NO_FLUSH)
        : inflate(&s.gzip, Z_NO_FLUSH);
    step.consumed = inputSize - s.gzip.avail_in;
    step.produced = outputCapacity - s.gzip.avail_out;
    if (result == Z_MEM_ERROR) return s.failure(Error::OutOfMemory, step.consumed);
    if (result != Z_OK && result != Z_STREAM_END && result != Z_BUF_ERROR)
      return s.failure(Error::InvalidData, step.consumed);
    s.ended = result == Z_STREAM_END;
    incomplete = s.direction == Direction::Decompress && !s.ended &&
        finish && step.consumed == inputSize && step.produced < outputCapacity;
  } else {
    ZSTD_inBuffer in{input, inputSize, 0};
    ZSTD_outBuffer out{output, outputCapacity, 0};
    const auto result = s.direction == Direction::Compress
        ? ZSTD_compressStream2(s.encoder, &out, &in, finish ? ZSTD_e_end : ZSTD_e_continue)
        : ZSTD_decompressStream(s.decoder, &out, &in);
    step.consumed = in.pos;
    step.produced = out.pos;
    if (ZSTD_isError(result)) return s.failure(Error::InvalidData, step.consumed);
    s.ended = result == 0 && (s.direction == Direction::Decompress || finish);
    incomplete = s.direction == Direction::Decompress && !s.ended &&
        finish && in.pos == inputSize && out.pos < outputCapacity;
  }
  if (step.produced > s.maximum - s.produced)
    return s.failure(Error::OutputLimit, step.consumed);
  s.produced += step.produced;
  if (s.ended && step.consumed != inputSize)
    return s.failure(Error::TrailingData, step.consumed);
  if (incomplete) return s.failure(Error::Truncated, step.consumed);
  step.status = s.ended ? Status::Finished : Status::More;
  return step;
}

int64_t liveStreams() noexcept { return live.load(std::memory_order_relaxed); }

namespace {
void *valueOperation(const void *input, int64_t parameter, int64_t *error,
                     Codec codec, Direction direction) noexcept {
  if (error) *error = -1;
  auto fail = [&](Error code) -> void * {
    if (error) *error = static_cast<int64_t>(code);
    return nullptr;
  };
  if (!input) return fail(Error::InvalidData);
  const auto length = thesis_bytes_length(input);
  if (length < 0 || static_cast<uint64_t>(length) > kMaximumBytes)
    return fail(Error::OutputLimit);
  if (parameter < 0 || (direction == Direction::Compress && parameter > 22))
    return fail(direction == Direction::Compress ? Error::InvalidLevel : Error::OutputLimit);
  try {
    const auto budget = direction == Direction::Compress ? kMaximumBytes
        : static_cast<uint64_t>(parameter);
    Stream stream(codec, direction, direction == Direction::Compress
                      ? static_cast<int>(parameter) : 0, budget);
    std::array<unsigned char, 64 * 1024> buffer{};
    std::vector<char> output;
    size_t consumed = 0;
    const auto *bytes = thesis_bytes_data(input);
    for (;;) {
      const size_t chunk = std::min(buffer.size(), static_cast<size_t>(length) - consumed);
      const bool finish = consumed + chunk == static_cast<size_t>(length);
      const Step step = stream.process(bytes + consumed, chunk, buffer.data(), buffer.size(), finish);
      if (step.status == Status::Failed) return fail(step.error);
      consumed += step.consumed;
      output.insert(output.end(), buffer.begin(), buffer.begin() + step.produced);
      // A frame can end at a chunk boundary before all caller input is consumed.
      if (step.status == Status::Finished) {
        if (consumed != static_cast<size_t>(length)) return fail(Error::TrailingData);
        return thesis_bytes_from_raw(output.data(), static_cast<int64_t>(output.size()));
      }
      if (!step.consumed && !step.produced) return fail(Error::InvalidData);
      thesis_safepoint(); // No-op outside a scheduler task.
    }
  } catch (const CodecFailure &failure) { return fail(failure.error); }
  catch (const std::bad_alloc &) { return fail(Error::OutOfMemory); }
  catch (...) { return fail(Error::InvalidState); }
}
}
} // namespace thesis::compression

extern "C" void *thesis_gzip_compress_raw(const void *input, int64_t level, int64_t *error) noexcept {
  return thesis::compression::valueOperation(input, level, error, thesis::compression::Codec::Gzip,
                                              thesis::compression::Direction::Compress);
}
extern "C" void *thesis_gzip_decompress_raw(const void *input, int64_t maximum, int64_t *error) noexcept {
  return thesis::compression::valueOperation(input, maximum, error, thesis::compression::Codec::Gzip,
                                              thesis::compression::Direction::Decompress);
}
extern "C" void *thesis_zstd_compress_raw(const void *input, int64_t level, int64_t *error) noexcept {
  return thesis::compression::valueOperation(input, level, error, thesis::compression::Codec::Zstd,
                                              thesis::compression::Direction::Compress);
}
extern "C" void *thesis_zstd_decompress_raw(const void *input, int64_t maximum, int64_t *error) noexcept {
  return thesis::compression::valueOperation(input, maximum, error, thesis::compression::Codec::Zstd,
                                              thesis::compression::Direction::Decompress);
}
