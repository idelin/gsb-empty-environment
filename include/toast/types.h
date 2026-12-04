#ifndef TOAST_TYPES_H
#define TOAST_TYPES_H

#include <cstdint>
#include <cstddef>
#include <stdexcept>
#include <string>
#include <vector>

namespace toast {

using Bytes = std::vector<std::uint8_t>;

// PostgreSQL-compatible TOAST accounting defaults (see src/include/access/toast.h
// in the PostgreSQL sources: TOAST_TUPLE_THRESHOLD / TOAST_TUPLE_TARGET = 2000,
// TOAST_MAX_CHUNK_SIZE = 1996).
constexpr std::uint32_t kDefaultTupleThreshold = 2000u;
constexpr std::uint32_t kDefaultTupleTarget = 2000u;
constexpr std::uint32_t kDefaultMaxChunkSize = 1996u;
constexpr std::uint32_t kToastPointerWireSize = 18u;
constexpr double kDefaultMinCompressionGain = 0.25;
constexpr std::uint32_t kDefaultToastRelId = 1u;

// Column-level storage strategies, mirroring PostgreSQL attstorage values.
enum class StorageStrategy : std::uint8_t {
    Plain = 0,     // No compression, no out-of-line storage.
    Extended = 1,  // Compress first, then externalize if still too large.
    External = 2,  // Out-of-line only; compression forbidden (fast substring).
    Main = 3       // Compression allowed; externalization only as last resort.
};

// Compression algorithm identifier carried by every TOAST pointer / envelope.
enum class CompressionAlgo : std::uint8_t {
    None = 0,  // Raw, uncompressed payload.
    Pglz = 1   // Self-contained LZ77/PGLZ-family compressor.
};

// Physical representation of an encoded column inside a tuple image.
enum class ColumnKind : std::uint8_t {
    InlineRaw = 0,          // Raw bytes stored inline in the tuple.
    InlineCompressed = 1,   // Compressed envelope stored inline.
    External = 2            // Compact 18-byte TOAST pointer in the tuple.
};

// Outcome of a row scheduling pass.
enum class EncodeStatus : std::uint8_t {
    Ok = 0,                  // Row is at or below TOAST_TUPLE_TARGET.
    ResidualOversized = 1,   // No reducible column left; PLAIN payloads dominate.
    InvalidInput = 2
};

enum class ErrorCode {
    InvalidArgument,
    CorruptData,
    OutOfRange,
    NotSupported,
    Internal
};

class ToastError : public std::runtime_error {
public:
    ToastError(ErrorCode code, const std::string& message)
        : std::runtime_error(message), code_(code) {}

    ErrorCode code() const noexcept { return code_; }

private:
    ErrorCode code_;
};

// Configuration knobs for the scheduler and the chunk table. All sizes are in
// bytes and are measured on the stored attribute representation.
struct ToastConfig {
    std::uint32_t tupleThreshold = kDefaultTupleThreshold;
    std::uint32_t tupleTarget = kDefaultTupleTarget;
    std::uint32_t maxChunkSize = kDefaultMaxChunkSize;
    double minCompressionGain = kDefaultMinCompressionGain;
    std::uint32_t toastRelId = kDefaultToastRelId;

    void validate() const {
        if (tupleThreshold == 0u) {
            throw ToastError(ErrorCode::InvalidArgument,
                             "ToastConfig: tupleThreshold must be positive");
        }
        if (tupleTarget == 0u) {
            throw ToastError(ErrorCode::InvalidArgument,
                             "ToastConfig: tupleTarget must be positive");
        }
        if (maxChunkSize == 0u) {
            throw ToastError(ErrorCode::InvalidArgument,
                             "ToastConfig: maxChunkSize must be positive");
        }
        if (minCompressionGain < 0.0 || minCompressionGain > 1.0) {
            throw ToastError(ErrorCode::InvalidArgument,
                             "ToastConfig: minCompressionGain must be in [0,1]");
        }
    }
};

// Non-owning byte view (C++17 has no std::span).
class ByteView {
public:
    ByteView() : data_(nullptr), size_(0) {}
    ByteView(const std::uint8_t* data, std::size_t size) : data_(data), size_(size) {}
    ByteView(const Bytes& bytes) : data_(bytes.data()), size_(bytes.size()) {}
    ByteView(const std::string& text)
        : data_(reinterpret_cast<const std::uint8_t*>(text.data())),
          size_(text.size()) {}

    const std::uint8_t* data() const noexcept { return data_; }
    std::size_t size() const noexcept { return size_; }
    bool empty() const noexcept { return size_ == 0; }

    const std::uint8_t& operator[](std::size_t index) const { return data_[index]; }

private:
    const std::uint8_t* data_;
    std::size_t size_;
};

inline void putU32Le(std::uint8_t* out, std::uint32_t value) noexcept {
    out[0] = static_cast<std::uint8_t>(value & 0xFFu);
    out[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    out[2] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
    out[3] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
}

inline std::uint32_t getU32Le(const std::uint8_t* in) noexcept {
    return static_cast<std::uint32_t>(in[0]) |
           (static_cast<std::uint32_t>(in[1]) << 8) |
           (static_cast<std::uint32_t>(in[2]) << 16) |
           (static_cast<std::uint32_t>(in[3]) << 24);
}

inline std::uint32_t checkedU32(std::size_t value) {
    if (value > static_cast<std::size_t>(UINT32_MAX)) {
        throw ToastError(ErrorCode::InvalidArgument,
                         "TOAST value exceeds the 32-bit size limit");
    }
    return static_cast<std::uint32_t>(value);
}

inline const char* toString(StorageStrategy strategy) noexcept {
    switch (strategy) {
        case StorageStrategy::Plain: return "PLAIN";
        case StorageStrategy::Extended: return "EXTENDED";
        case StorageStrategy::External: return "EXTERNAL";
        case StorageStrategy::Main: return "MAIN";
    }
    return "UNKNOWN";
}

inline const char* toString(CompressionAlgo algo) noexcept {
    switch (algo) {
        case CompressionAlgo::None: return "none";
        case CompressionAlgo::Pglz: return "pglz";
    }
    return "unknown";
}

}  // namespace toast

#endif  // TOAST_TYPES_H
