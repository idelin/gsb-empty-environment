#include "bitlocker/bitlocker.hpp"

#include "internal.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>

namespace bitlocker {

const std::array<std::uint8_t, kSignatureSize> kFveSignature = {
    '-', 'F', 'V', 'E', '-', 'F', 'S', '-'};

const char* statusName(Status status) {
    switch (status) {
        case Status::Ok: return "Ok";
        case Status::InvalidArgument: return "InvalidArgument";
        case Status::MediaTooShort: return "MediaTooShort";
        case Status::InvalidMagic: return "InvalidMagic";
        case Status::InvalidVersion: return "InvalidVersion";
        case Status::InvalidHeaderSize: return "InvalidHeaderSize";
        case Status::SizeBelowHeader: return "SizeBelowHeader";
        case Status::LayoutOverflow: return "LayoutOverflow";
        case Status::CopyOverlap: return "CopyOverlap";
        case Status::TruncatedDatumHeader: return "TruncatedDatumHeader";
        case Status::DatumSizeBelowHeader: return "DatumSizeBelowHeader";
        case Status::DatumOutOfBounds: return "DatumOutOfBounds";
        case Status::NestingTooDeep: return "NestingTooDeep";
        case Status::TrailingBytes: return "TrailingBytes";
        case Status::MalformedDatumValue: return "MalformedDatumValue";
        case Status::UnsupportedEntryType: return "UnsupportedEntryType";
        case Status::UnsupportedValueType: return "UnsupportedValueType";
        case Status::UnknownAlgorithm: return "UnknownAlgorithm";
        case Status::ClearKeyRejected: return "ClearKeyRejected";
        case Status::AlgorithmDowngrade: return "AlgorithmDowngrade";
        case Status::ValidationBlockMissing: return "ValidationBlockMissing";
        case Status::ValidationDigestMismatch: return "ValidationDigestMismatch";
        case Status::NoValidReplica: return "NoValidReplica";
        case Status::GenerationRollback: return "GenerationRollback";
        case Status::GenerationConflict: return "GenerationConflict";
        case Status::WatermarkError: return "WatermarkError";
        case Status::ProtectionNotFound: return "ProtectionNotFound";
        case Status::MultipleProtectors: return "MultipleProtectors";
        case Status::MissingStretchKey: return "MissingStretchKey";
        case Status::WeakStretchIterations: return "WeakStretchIterations";
        case Status::CryptoCallbackMissing: return "CryptoCallbackMissing";
        case Status::CryptoOperationFailed: return "CryptoOperationFailed";
        case Status::AuthenticationFailed: return "AuthenticationFailed";
        case Status::InvalidWrappedKeyLength: return "InvalidWrappedKeyLength";
        case Status::NonceReuse: return "NonceReuse";
        case Status::InternalError: return "InternalError";
    }
    return "UnknownStatus";
}

bool constantTimeEqual(const std::uint8_t* left,
                      const std::uint8_t* right,
                      std::size_t length) {
    if (left == nullptr || right == nullptr) {
        return false;
    }
    volatile std::uint8_t difference = 0;
    for (std::size_t i = 0; i < length; ++i) {
        difference = static_cast<std::uint8_t>(difference ^ left[i] ^ right[i]);
    }
    return difference == 0;
}

std::vector<std::uint8_t> encodeUtf16Le(std::string_view text) {
    std::vector<std::uint8_t> output;
    output.reserve(text.size() * 2);

    auto appendUtf16 = [&output](std::uint32_t codepoint) {
        output.push_back(static_cast<std::uint8_t>(codepoint & 0xFFU));
        output.push_back(static_cast<std::uint8_t>((codepoint >> 8) & 0xFFU));
    };

    std::size_t index = 0;
    while (index < text.size()) {
        const unsigned char first = static_cast<unsigned char>(text[index]);
        std::uint32_t codepoint = 0;
        std::size_t length = 1;

        if (first < 0x80U) {
            codepoint = first;
        } else if ((first & 0xE0U) == 0xC0U && index + 1 < text.size()) {
            codepoint = first & 0x1FU;
            length = 2;
        } else if ((first & 0xF0U) == 0xE0U && index + 2 < text.size()) {
            codepoint = first & 0x0FU;
            length = 3;
        } else if ((first & 0xF8U) == 0xF0U && index + 3 < text.size()) {
            codepoint = first & 0x07U;
            length = 4;
        } else {
            appendUtf16(0xFFFDU);
            ++index;
            continue;
        }

        for (std::size_t i = 1; i < length; ++i) {
            const unsigned char continuation =
                static_cast<unsigned char>(text[index + i]);
            if ((continuation & 0xC0U) != 0x80U) {
                codepoint = 0xFFFDU;
                length = 1;
                break;
            }
            codepoint = (codepoint << 6) | (continuation & 0x3FU);
        }

        if (codepoint > 0x10FFFFU ||
            (codepoint >= 0xD800U && codepoint <= 0xDFFFU)) {
            appendUtf16(0xFFFDU);
        } else if (codepoint <= 0xFFFFU) {
            appendUtf16(codepoint);
        } else {
            codepoint -= 0x10000U;
            const std::uint32_t high = 0xD800U + (codepoint >> 10);
            const std::uint32_t low = 0xDC00U + (codepoint & 0x3FFU);
            appendUtf16(high);
            appendUtf16(low);
        }
        index += length;
    }

    return output;
}

Status deriveStretchKek(ByteView secret,
                        ByteView salt,
                        std::uint32_t iterations,
                        std::uint32_t minimum_iterations,
                        const Sha256Callback& sha256,
                        std::array<std::uint8_t, kSha256Size>& kek) {
    if (!sha256) {
        return Status::CryptoCallbackMissing;
    }
    if (iterations < minimum_iterations) {
        return Status::WeakStretchIterations;
    }

    std::array<std::uint8_t, kSha256Size> secret_hash{};
    if (!sha256(secret, secret_hash)) {
        return Status::CryptoOperationFailed;
    }

    std::array<std::uint8_t, kSha256Size> password_hash{};
    if (!sha256(ByteView(secret_hash.data(), secret_hash.size()),
                password_hash)) {
        return Status::CryptoOperationFailed;
    }

    std::array<std::uint8_t, kSha256Size> state{};
    for (std::uint32_t iteration = 0; iteration < iterations; ++iteration) {
        std::vector<std::uint8_t> block;
        block.reserve(state.size() + password_hash.size() + salt.size +
                      sizeof(std::uint64_t));
        block.insert(block.end(), state.begin(), state.end());
        block.insert(block.end(), password_hash.begin(), password_hash.end());
        block.insert(block.end(), salt.data, salt.data + salt.size);
        const std::size_t counter_offset = block.size();
        block.resize(block.size() + sizeof(std::uint64_t));
        detail::writeLe64(block.data() + counter_offset,
                         static_cast<std::uint64_t>(iteration));

        std::array<std::uint8_t, kSha256Size> next{};
        if (!sha256(ByteView(block.data(), block.size()), next)) {
            return Status::CryptoOperationFailed;
        }
        state = next;
    }

    kek = state;
    return Status::Ok;
}

BitlockerMetadata::BitlockerMetadata(CryptoHost crypto)
    : crypto_(std::move(crypto)) {}

Status BitlockerMetadata::parseInfoHeader(ByteView media,
                                         FveInfoHeader& header,
                                         std::string* error) const {
    if (media.size < kFveInfoHeaderSize || media.data == nullptr) {
        return detail::fail(Status::MediaTooShort, error,
                            "FVE information header requires 64 bytes");
    }

    if (!constantTimeEqual(media.data + detail::kInfoSignatureOffset,
                           kFveSignature.data(), kSignatureSize)) {
        return detail::fail(Status::InvalidMagic, error,
                             "invalid -FVE-FS- signature");
    }

    FveInfoHeader parsed{};
    std::copy(media.data + detail::kInfoSignatureOffset,
              media.data + detail::kInfoSignatureOffset + kSignatureSize,
              parsed.signature.begin());
    std::copy(media.data + detail::kInfoGuidOffset,
              media.data + detail::kInfoGuidOffset + kGuidSize,
              parsed.volume_guid.begin());
    parsed.next_nonce_counter =
        detail::readLe32(media.data + detail::kInfoNextNonceOffset);
    for (std::size_t i = 0; i < parsed.metadata_offsets.size(); ++i) {
        parsed.metadata_offsets[i] = detail::readLe64(
            media.data + detail::kInfoMetaOffsetsOffset + i * sizeof(std::uint64_t));
    }

    header = parsed;
    return Status::Ok;
}

Status BitlockerMetadata::parseMetadataHeader(ByteView replica,
                                               MetadataHeader& header,
                                               std::string* error) const {
    if (replica.data == nullptr || replica.size < kMetadataHeaderSize) {
        return detail::fail(Status::MediaTooShort, error,
                            "FVE metadata header requires 48 bytes");
    }

    const std::uint8_t* bytes = replica.data;
    MetadataHeader parsed{};
    parsed.size = detail::readLe32(bytes + detail::kMetaSizeOffset);
    parsed.version = detail::readLe32(bytes + detail::kMetaVersionOffset);
    parsed.header_size =
        detail::readLe32(bytes + detail::kMetaHeaderSizeOffset);
    parsed.copy_size = detail::readLe32(bytes + detail::kMetaCopySizeOffset);
    parsed.fvek_algorithm =
        detail::readLe32(bytes + detail::kMetaAlgorithmOffset);
    parsed.generation =
        detail::readLe32(bytes + detail::kMetaGenerationOffset);
    parsed.flags = detail::readLe32(bytes + detail::kMetaFlagsOffset);

    if (parsed.version != 1U && parsed.version != 2U) {
        return detail::fail(Status::InvalidVersion, error,
                             "metadata version must be 1 or 2");
    }
    if (parsed.header_size < kMetadataHeaderSize) {
        return detail::fail(Status::InvalidHeaderSize, error,
                             "metadata header size is smaller than 48");
    }
    if (parsed.size < parsed.header_size) {
        return detail::fail(Status::SizeBelowHeader, error,
                             "metadata Size is smaller than HeaderSize");
    }
    if (parsed.size > replica.size) {
        return detail::fail(Status::LayoutOverflow, error,
                             "metadata Size exceeds available replica bytes");
    }
    if (parsed.copy_size < parsed.header_size) {
        return detail::fail(Status::InvalidHeaderSize, error,
                             "CopySize is smaller than HeaderSize");
    }
    if (parsed.copy_size > replica.size) {
        return detail::fail(Status::LayoutOverflow, error,
                             "CopySize exceeds available replica bytes");
    }

    header = parsed;
    return Status::Ok;
}

Status BitlockerMetadata::validateLayout(
    ByteView media,
    const FveInfoHeader& info,
    const std::array<MetadataHeader, 3>& headers,
    std::string* error) const {
    struct Interval {
        std::uint64_t start;
        std::uint64_t end;
        std::size_t index;
    };

    std::array<Interval, 3> intervals{};
    for (std::size_t i = 0; i < 3; ++i) {
        const std::uint64_t offset = info.metadata_offsets[i];
        const MetadataHeader& header = headers[i];

        if (offset < kFveInfoHeaderSize) {
            return detail::fail(Status::CopyOverlap, error,
                                "metadata copy overlaps the FVE information header");
        }
        if (header.size < header.header_size) {
            return detail::fail(Status::SizeBelowHeader, error,
                                "metadata Size is smaller than HeaderSize");
        }
        if (header.copy_size < header.size) {
            return detail::fail(Status::LayoutOverflow, error,
                                "CopySize is smaller than metadata Size");
        }
        const std::uint64_t end = offset + static_cast<std::uint64_t>(header.copy_size);
        if (end < offset || end > media.size) {
            return detail::fail(Status::LayoutOverflow, error,
                                "metadata copy extends outside the media");
        }
        intervals[i] = {offset, end, i};
    }

    for (std::size_t i = 0; i < intervals.size(); ++i) {
        for (std::size_t j = i + 1; j < intervals.size(); ++j) {
            const Interval& left = intervals[i];
            const Interval& right = intervals[j];
            if (left.start < right.end && right.start < left.end) {
                return detail::fail(Status::CopyOverlap, error,
                                     "metadata replicas overlap");
            }
        }
    }

    return Status::Ok;
}

}  // namespace bitlocker
