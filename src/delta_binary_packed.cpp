#include "delta_binary_packed.hpp"

#include <climits>
#include <cstring>
#include <new>

namespace delta_packed {
namespace {

using size_t = std::size_t;

template <typename T>
using UnsignedOf = std::make_unsigned_t<T>;

// Reinterpret a two's-complement bit pattern without relying on
// implementation-defined signed integer conversion.
template <typename T>
UnsignedOf<T> ToUnsignedBits(T value) noexcept {
    UnsignedOf<T> bits;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

template <typename T>
T ToSignedBits(UnsignedOf<T> bits) noexcept {
    T value;
    std::memcpy(&value, &bits, sizeof(bits));
    return value;
}

// Unsigned ZigZag: maps 0,-1,1,-2,2,... to 0,1,2,3,4,...
template <typename T>
UnsignedOf<T> ZigZagEncode(T value) noexcept {
    using U = UnsignedOf<T>;
    constexpr unsigned kShift = sizeof(U) * CHAR_BIT - 1U;
    const U bits = ToUnsignedBits<T>(value);
    // Canonical (v << 1) ^ (v >> 63) without implementation-defined signed
    // shifts: the sign bit is expanded to a full mask (0 or all-ones), so
    // negatives produce odd codes (-1 -> 1, INT64_MIN -> max unsigned).
    const U sign_mask = U{} - (bits >> kShift);
    return (bits << 1U) ^ sign_mask;
}

template <typename U>
void AppendUleb128(std::vector<std::uint8_t>& out, U value) {
    while (value >= 0x80U) {
        out.push_back(static_cast<std::uint8_t>((value & 0x7FU) | 0x80U));
        value >>= 7U;
    }
    out.push_back(static_cast<std::uint8_t>(value));
}

class UlebReader {
public:
    UlebReader(const std::uint8_t* data, size_t size) noexcept
        : ptr_(data), end_(data + size) {}

    DeltaError Read(std::uint64_t& value) noexcept {
        value = 0;
        unsigned shift = 0;
        for (unsigned index = 0;; ++index) {
            if (ptr_ == end_) {
                return DeltaError::kTruncatedStream;
            }
            const std::uint8_t byte = *ptr_++;
            if (index == 10U) {
                return DeltaError::kMalformedUleb128;
            }
            if (index == 9U) {
                if ((byte & 0x7FU) > 0x01U) {
                    return DeltaError::kMalformedUleb128;
                }
                value |=
                    static_cast<std::uint64_t>(byte & 0x01U) << 63U;
                return (byte & 0x80U) == 0U
                           ? DeltaError::kOk
                           : DeltaError::kMalformedUleb128;
            }
            value |= static_cast<std::uint64_t>(byte & 0x7FU) << shift;
            if ((byte & 0x80U) == 0U) {
                return DeltaError::kOk;
            }
            shift += 7U;
        }
    }

    bool Empty() const noexcept { return ptr_ == end_; }
    const std::uint8_t* Ptr() const noexcept { return ptr_; }
    size_t Remaining() const noexcept {
        return static_cast<size_t>(end_ - ptr_);
    }
    DeltaError Skip(size_t count) noexcept {
        if (count > static_cast<size_t>(end_ - ptr_)) {
            return DeltaError::kTruncatedStream;
        }
        ptr_ += count;
        return DeltaError::kOk;
    }

private:
    const std::uint8_t* ptr_;
    const std::uint8_t* const end_;
};

DeltaError ReadSizeUleb(UlebReader& reader, size_t& value) {
    std::uint64_t raw;
    const DeltaError error = reader.Read(raw);
    if (error != DeltaError::kOk) {
        return error;
    }
    if (raw > static_cast<std::uint64_t>(static_cast<std::size_t>(-1))) {
        return DeltaError::kValueOutOfRange;
    }
    value = static_cast<size_t>(raw);
    return DeltaError::kOk;
}

template <typename T>
DeltaError ReadZigZag(UlebReader& reader, T& value) {
    using U = UnsignedOf<T>;
    std::uint64_t raw;
    const DeltaError error = reader.Read(raw);
    if (error != DeltaError::kOk) {
        return error;
    }
    if (raw > static_cast<std::uint64_t>(static_cast<U>(~U{}))) {
        return DeltaError::kValueOutOfRange;
    }
    // ZigZag decoding runs on the full-width varint value; taking the low N
    // bits yields the two's-complement representation of the target type.
    const std::uint64_t decoded =
        (raw >> 1U) ^ (std::uint64_t{} - (raw & std::uint64_t{1}));
    const U restored = static_cast<U>(decoded);
    value = ToSignedBits<T>(restored);
    return DeltaError::kOk;
}

DeltaError ValidateGeometry(std::uint32_t block_size,
                            std::uint32_t miniblocks_per_block,
                            std::uint32_t& values_per_miniblock) {
    if (block_size == 0U || (block_size % 128U) != 0U ||
        block_size > kMaxBlockSize) {
        return DeltaError::kBlockSizeOutOfRange;
    }
    if (miniblocks_per_block == 0U ||
        (block_size % miniblocks_per_block) != 0U) {
        return DeltaError::kInvalidArgument;
    }
    const std::uint32_t per_miniblock = block_size / miniblocks_per_block;
    if ((per_miniblock % 8U) != 0U) {
        return DeltaError::kInvalidArgument;
    }
    values_per_miniblock = per_miniblock;
    return DeltaError::kOk;
}

// LSB-first compact bit packer used by Parquet miniblocks.
template <typename U>
class BitPackWriter {
public:
    explicit BitPackWriter(std::vector<std::uint8_t>& sink) noexcept
        : sink_(sink) {}

    void Write(U value, unsigned bit_width) {
        if (bit_width == 0U) {
            return;
        }
        U pending = value & LowMask(bit_width);
        unsigned pending_bits = bit_width;
        while (pending_bits > 0U) {
            FlushFullBytes();
            const unsigned capacity =
                sizeof(U) * CHAR_BIT - used_bits_ - 1U;
            const unsigned take =
                pending_bits < capacity ? pending_bits : capacity;
            accumulator_ |= static_cast<U>(pending & Mask(take))
                            << used_bits_;
            used_bits_ += take;
            pending = static_cast<U>(pending >> take);
            pending_bits -= take;
            FlushFullBytes();
        }
    }

    // Miniblocks always occupy a whole number of bytes; pad unused tail bits.
    void AlignToByte() {
        if (used_bits_ > 0U) {
            sink_.push_back(static_cast<std::uint8_t>(accumulator_));
            accumulator_ = 0;
            used_bits_ = 0;
        }
    }

private:
    // Mask of the low `bits` bits that never shifts by the full type width.
    static U LowMask(unsigned bits) noexcept {
        if (bits == 0U) {
            return U{};
        }
        return static_cast<U>(~U{} >> (sizeof(U) * CHAR_BIT - bits));
    }

    static U Mask(unsigned bits) noexcept {
        return LowMask(bits);
    }

    void FlushFullBytes() {
        while (used_bits_ >= CHAR_BIT) {
            sink_.push_back(static_cast<std::uint8_t>(accumulator_));
            accumulator_ >>= CHAR_BIT;
            used_bits_ -= CHAR_BIT;
        }
    }

    std::vector<std::uint8_t>& sink_;
    U accumulator_ = 0;
    unsigned used_bits_ = 0;
};

template <typename U>
class BitPackReader {
public:
    BitPackReader(const std::uint8_t* data, size_t size) noexcept
        : ptr_(data), end_(data + size) {}

    DeltaError Read(unsigned bit_width, U& value) noexcept {
        if (bit_width == 0U) {
            value = 0;
            return DeltaError::kOk;
        }
        value = 0;
        unsigned needed = bit_width;
        unsigned output_shift = 0;
        while (needed > 0U) {
            if (used_bits_ == 0U) {
                if (ptr_ == end_) {
                    return DeltaError::kTruncatedStream;
                }
                accumulator_ = *ptr_++;
                used_bits_ = CHAR_BIT;
            }
            const unsigned take = needed < used_bits_ ? needed : used_bits_;
            const U chunk = static_cast<U>(accumulator_ & ByteMask(take));
            value |= static_cast<U>(chunk << output_shift);
            accumulator_ >>= take;
            used_bits_ -= take;
            needed -= take;
            output_shift += take;
        }
        return DeltaError::kOk;
    }

private:
    static U ByteMask(unsigned bits) noexcept {
        if (bits == sizeof(U) * CHAR_BIT) {
            return static_cast<U>(~U{});
        }
        return static_cast<U>((U{1} << bits) - U{1});
    }

    const std::uint8_t* ptr_;
    const std::uint8_t* const end_;
    U accumulator_ = 0;
    unsigned used_bits_ = 0;
};

template <typename U>
unsigned RequiredBits(U value) noexcept {
    unsigned bits = 0;
    while (value != 0U) {
        value >>= 1U;
        ++bits;
    }
    return bits;
}

// Signed ordering through two's-complement bit patterns: flipping the sign
// bit turns the signed total order into an unsigned monotone ordering.
template <typename T>
bool SignedLess(UnsignedOf<T> lhs, UnsignedOf<T> rhs) noexcept {
    using U = UnsignedOf<T>;
    constexpr U sign_bit = U{1} << (sizeof(U) * CHAR_BIT - 1U);
    return (lhs ^ sign_bit) < (rhs ^ sign_bit);
}

}  // namespace

const char* ErrorName(DeltaError error) noexcept {
    switch (error) {
        case DeltaError::kOk:
            return "Ok";
        case DeltaError::kInvalidArgument:
            return "InvalidArgument";
        case DeltaError::kTruncatedStream:
            return "TruncatedStream";
        case DeltaError::kMalformedUleb128:
            return "MalformedUleb128";
        case DeltaError::kValueOutOfRange:
            return "ValueOutOfRange";
        case DeltaError::kBitWidthOutOfRange:
            return "BitWidthOutOfRange";
        case DeltaError::kBlockSizeOutOfRange:
            return "BlockSizeOutOfRange";
        case DeltaError::kUnexpectedTrailingData:
            return "UnexpectedTrailingData";
        case DeltaError::kOutOfMemory:
            return "OutOfMemory";
    }
    return "Unknown";
}

template <typename T>
DeltaError Encode(const std::vector<T>& values,
                  std::vector<std::uint8_t>& out,
                  std::uint32_t block_size,
                  std::uint32_t miniblocks_per_block) {
    using U = UnsignedOf<T>;
    std::uint32_t per_miniblock;
    DeltaError error =
        ValidateGeometry(block_size, miniblocks_per_block, per_miniblock);
    if (error != DeltaError::kOk) {
        return error;
    }

    try {
        AppendUleb128(out, block_size);
        AppendUleb128(out, miniblocks_per_block);
        AppendUleb128(out, static_cast<std::uint64_t>(values.size()));
        if (values.empty()) {
            return DeltaError::kOk;
        }

        AppendUleb128(out, ZigZagEncode<T>(values.front()));

        const size_t total_deltas = values.size() - size_t{1};
        size_t delta_index = 0;
        U previous = ToUnsignedBits<T>(values.front());

        while (delta_index < total_deltas) {
            const size_t remaining = total_deltas - delta_index;
            const size_t block_deltas =
                remaining < block_size
                    ? remaining
                    : static_cast<size_t>(block_size);

            std::vector<U> deltas(block_deltas);
            for (size_t i = 0; i < block_deltas; ++i) {
                const U current =
                    ToUnsignedBits<T>(values[delta_index + i + size_t{1}]);
                // Unsigned subtraction wraps modulo 2^N with no UB and models
                // the two's-complement delta exactly.
                deltas[i] = current - previous;
                previous = current;
            }

            U min_delta = deltas.front();
            for (size_t i = 1; i < block_deltas; ++i) {
                if (SignedLess<T>(deltas[i], min_delta)) {
                    min_delta = deltas[i];
                }
            }
            const T min_delta_signed = ToSignedBits<T>(min_delta);
            AppendUleb128(out, ZigZagEncode<T>(min_delta_signed));

            const size_t full_miniblocks = block_deltas / per_miniblock;
            const size_t partial = block_deltas % per_miniblock;
            const size_t miniblock_count =
                full_miniblocks + (partial != 0U ? size_t{1} : size_t{0});

            std::vector<unsigned> widths(miniblock_count, 0U);
            std::vector<U> offsets(block_deltas);
            for (size_t i = 0; i < block_deltas; ++i) {
                offsets[i] = deltas[i] - min_delta;
            }
            for (size_t mini = 0; mini < miniblock_count; ++mini) {
                const size_t begin = mini * per_miniblock;
                const size_t end = begin + per_miniblock <= block_deltas
                                       ? begin + per_miniblock
                                       : block_deltas;
                unsigned width = 0;
                for (size_t i = begin; i < end; ++i) {
                    const unsigned needed = RequiredBits<U>(offsets[i]);
                    if (needed > width) {
                        width = needed;
                    }
                }
                widths[mini] = width;
            }

            for (unsigned width : widths) {
                out.push_back(static_cast<std::uint8_t>(width));
            }

            BitPackWriter<U> writer(out);
            for (size_t mini = 0; mini < miniblock_count; ++mini) {
                const size_t begin = mini * per_miniblock;
                const size_t valid =
                    begin + per_miniblock <= block_deltas
                        ? per_miniblock
                        : block_deltas - begin;
                for (size_t i = 0; i < valid; ++i) {
                    writer.Write(offsets[begin + i], widths[mini]);
                }
                // Pad the final miniblock to a multiple of eight values with
                // zero offsets, per the Parquet spec.
                for (size_t i = valid; i < per_miniblock; ++i) {
                    writer.Write(0, widths[mini]);
                }
                writer.AlignToByte();
            }

            delta_index += block_deltas;
        }
        return DeltaError::kOk;
    } catch (const std::bad_alloc&) {
        return DeltaError::kOutOfMemory;
    }
}

template <typename T>
DeltaError Decode(const std::uint8_t* data, std::size_t size,
                  std::vector<T>& out) {
    using U = UnsignedOf<T>;
    if (data == nullptr) {
        return DeltaError::kInvalidArgument;
    }

    UlebReader reader(data, size);
    std::uint64_t block_size_raw;
    std::uint64_t miniblocks_raw;
    DeltaError header_error = reader.Read(block_size_raw);
    if (header_error != DeltaError::kOk) {
        return header_error;
    }
    header_error = reader.Read(miniblocks_raw);
    if (header_error != DeltaError::kOk) {
        return header_error;
    }
    if (block_size_raw > kMaxBlockSize) {
        return DeltaError::kBlockSizeOutOfRange;
    }
    if (miniblocks_raw > kMaxBlockSize) {
        return DeltaError::kInvalidArgument;
    }

    std::uint32_t per_miniblock;
    const DeltaError geometry_error = ValidateGeometry(
        static_cast<std::uint32_t>(block_size_raw),
        static_cast<std::uint32_t>(miniblocks_raw), per_miniblock);
    if (geometry_error != DeltaError::kOk) {
        return geometry_error;
    }

    size_t total_values;
    DeltaError error = ReadSizeUleb(reader, total_values);
    if (error != DeltaError::kOk) {
        return error;
    }

    try {
        out.clear();
        if (total_values == 0U) {
            return reader.Empty() ? DeltaError::kOk
                                  : DeltaError::kUnexpectedTrailingData;
        }

        out.reserve(total_values);
        T first_value;
        error = ReadZigZag<T>(reader, first_value);
        if (error != DeltaError::kOk) {
            return error;
        }
        out.push_back(first_value);

        size_t produced = 1;
        while (produced < total_values) {
            T min_delta_signed;
            error = ReadZigZag<T>(reader, min_delta_signed);
            if (error != DeltaError::kOk) {
                return error;
            }
            const U min_delta = ToUnsignedBits<T>(min_delta_signed);

            const size_t remaining_deltas = total_values - produced;
            const size_t block_deltas =
                remaining_deltas < block_size_raw
                    ? remaining_deltas
                    : static_cast<size_t>(block_size_raw);
            const size_t full_miniblocks = block_deltas / per_miniblock;
            const size_t partial = block_deltas % per_miniblock;
            const size_t miniblock_count =
                full_miniblocks + (partial != 0U ? size_t{1} : size_t{0});

            if (reader.Remaining() < miniblock_count) {
                return DeltaError::kTruncatedStream;
            }
            std::vector<unsigned> widths(miniblock_count);
            for (size_t mini = 0; mini < miniblock_count; ++mini) {
                const std::uint8_t width = reader.Ptr()[mini];
                if (width > sizeof(U) * CHAR_BIT) {
                    return DeltaError::kBitWidthOutOfRange;
                }
                widths[mini] = width;
            }

            error = reader.Skip(miniblock_count);
            if (error != DeltaError::kOk) {
                return error;
            }
            U previous = ToUnsignedBits<T>(out.back());

            for (size_t mini = 0; mini < miniblock_count; ++mini) {
                const unsigned width = widths[mini];
                const size_t mini_bytes =
                    static_cast<size_t>(width) * per_miniblock / CHAR_BIT;
                if (mini_bytes > reader.Remaining()) {
                    return DeltaError::kTruncatedStream;
                }
                BitPackReader<U> bits(reader.Ptr(), mini_bytes);
                const size_t begin = mini * per_miniblock;
                const size_t valid =
                    begin + per_miniblock <= block_deltas
                        ? per_miniblock
                        : block_deltas - begin;
                for (size_t i = 0; i < per_miniblock; ++i) {
                    U offset;
                    error = bits.Read(width, offset);
                    if (error != DeltaError::kOk) {
                        return error;
                    }
                    if (i < valid) {
                        const U delta = offset + min_delta;
                        previous = previous + delta;
                        out.push_back(ToSignedBits<T>(previous));
                        ++produced;
                    }
                }
                error = reader.Skip(mini_bytes);
                if (error != DeltaError::kOk) {
                    return error;
                }
            }
        }

        if (!reader.Empty()) {
            return DeltaError::kUnexpectedTrailingData;
        }
        return DeltaError::kOk;
    } catch (const std::bad_alloc&) {
        return DeltaError::kOutOfMemory;
    }
}

template DeltaError Encode<std::int32_t>(const std::vector<std::int32_t>&,
                                        std::vector<std::uint8_t>&,
                                        std::uint32_t, std::uint32_t);
template DeltaError Encode<std::int64_t>(const std::vector<std::int64_t>&,
                                        std::vector<std::uint8_t>&,
                                        std::uint32_t, std::uint32_t);
template DeltaError Decode<std::int32_t>(const std::uint8_t*, std::size_t,
                                        std::vector<std::int32_t>&);
template DeltaError Decode<std::int64_t>(const std::uint8_t*, std::size_t,
                                        std::vector<std::int64_t>&);

}  // namespace delta_packed
