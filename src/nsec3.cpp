#include "dnssec/nsec3.hpp"

namespace dnssec {
namespace {

constexpr std::uint8_t kOptOutMask = 0x01U;
constexpr std::uint8_t kReservedFlagMask = static_cast<std::uint8_t>(~kOptOutMask);

}  // namespace

Result<Nsec3Rdata> Nsec3Rdata::parse(const std::vector<std::uint8_t>& data) {
    return parse(data.data(), data.size());
}

Result<Nsec3Rdata> Nsec3Rdata::parse(const std::uint8_t* data, std::size_t length) {
    if (data == nullptr || length == 0) {
        return Result<Nsec3Rdata>::failure(ErrorCode::kEmptyInput);
    }

    std::size_t offset = 0;
    auto need = [&](std::size_t count) -> bool {
        return offset + count <= length;
    };

    if (!need(4)) {
        return Result<Nsec3Rdata>::failure(ErrorCode::kTruncatedInput);
    }

    Nsec3Rdata rdata;
    rdata.hash_algorithm_ = data[offset++];
    if (rdata.hash_algorithm_ != 1U) {
        return Result<Nsec3Rdata>::failure(ErrorCode::kHashAlgorithmUnsupported);
    }

    rdata.flags_ = data[offset++];
    if ((rdata.flags_ & kReservedFlagMask) != 0U) {
        return Result<Nsec3Rdata>::failure(ErrorCode::kReservedFlagsSet);
    }

    rdata.iterations_ = static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(data[offset]) << 8U) |
        static_cast<std::uint16_t>(data[offset + 1]));
    offset += 2;
    if (rdata.iterations_ > kMaxIterations) {
        return Result<Nsec3Rdata>::failure(ErrorCode::kIterationsTooHigh);
    }

    if (!need(1)) {
        return Result<Nsec3Rdata>::failure(ErrorCode::kTruncatedInput);
    }
    const std::size_t salt_length = data[offset++];
    if (!need(salt_length)) {
        return Result<Nsec3Rdata>::failure(ErrorCode::kTruncatedInput);
    }
    rdata.salt_.assign(data + offset, data + offset + salt_length);
    offset += salt_length;

    if (!need(1)) {
        return Result<Nsec3Rdata>::failure(ErrorCode::kTruncatedInput);
    }
    const std::size_t hash_length = data[offset++];
    if (hash_length != kSha1Length) {
        return Result<Nsec3Rdata>::failure(ErrorCode::kHashLengthInvalid);
    }
    if (!need(kSha1Length)) {
        return Result<Nsec3Rdata>::failure(ErrorCode::kTruncatedInput);
    }
    for (std::size_t i = 0; i < kSha1Length; ++i) {
        rdata.next_hashed_[i] = data[offset + i];
    }
    offset += kSha1Length;

    // Type Bit Maps (RFC 4034 section 4.1.2).  Window blocks must appear in
    // strictly ascending order with no duplicates.
    bool saw_window = false;
    std::uint8_t previous_window = 0;
    while (offset < length) {
        if (offset + 2 > length) {
            return Result<Nsec3Rdata>::failure(ErrorCode::kTruncatedInput);
        }
        const std::uint8_t window = data[offset];
        const std::size_t bitmap_length = data[offset + 1];
        offset += 2;

        if (bitmap_length == 0 || bitmap_length > 32) {
            return Result<Nsec3Rdata>::failure(ErrorCode::kBitmapLengthInvalid);
        }
        if (offset + bitmap_length > length) {
            return Result<Nsec3Rdata>::failure(ErrorCode::kTruncatedInput);
        }
        if (saw_window && window <= previous_window) {
            return Result<Nsec3Rdata>::failure(
                window == previous_window ? ErrorCode::kBitmapWindowDuplicate
                                          : ErrorCode::kBitmapWindowOutOfOrder);
        }

        const std::uint8_t last_octet = data[offset + bitmap_length - 1];
        if (last_octet == 0U) {
            return Result<Nsec3Rdata>::failure(ErrorCode::kBitmapTrailingZero);
        }

        for (std::size_t i = 0; i < bitmap_length; ++i) {
            const std::uint8_t octet = data[offset + i];
            for (unsigned bit = 0; bit < 8U; ++bit) {
                if ((octet & static_cast<std::uint8_t>(0x80U >> bit)) != 0U) {
                    const auto rtype = static_cast<std::uint16_t>(
                        static_cast<unsigned>(window) * 256U +
                        static_cast<unsigned>(i) * 8U + bit);
                    rdata.types_.insert(rtype);
                }
            }
        }

        previous_window = window;
        saw_window = true;
        offset += bitmap_length;
    }

    return Result<Nsec3Rdata>::success(std::move(rdata));
}

}  // namespace dnssec
