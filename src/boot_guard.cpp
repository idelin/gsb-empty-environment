#include "gsb/boot_guard.hpp"

#include <algorithm>
#include <exception>
#include <cstring>
#include <new>
#include <string>
#include <utility>
#include <vector>

namespace gsb::boot_guard {

namespace {

constexpr std::uint64_t kAutoSpiBase = 0xffffffffffffffffULL;
constexpr std::size_t kKmHeaderSize = 32;
constexpr std::size_t kBpmHeaderSize = 32;
constexpr std::size_t kElementHeaderSize = 8;
constexpr std::size_t kIbssFixedPayloadSize = 56;
constexpr std::size_t kSegmentWireSize = 12;
constexpr std::uint32_t kMaxKeyLength = 16U * 1024U;
constexpr std::uint32_t kMaxSignatureLength = 8U * 1024U;

std::uint16_t load_le16(const std::uint8_t* pointer) noexcept {
    return static_cast<std::uint16_t>(static_cast<std::uint16_t>(pointer[0]) |
                                      (static_cast<std::uint16_t>(pointer[1]) << 8));
}

std::uint32_t load_le24(const std::uint8_t* pointer) noexcept {
    return static_cast<std::uint32_t>(pointer[0]) |
           (static_cast<std::uint32_t>(pointer[1]) << 8) |
           (static_cast<std::uint32_t>(pointer[2]) << 16);
}

std::uint32_t load_le32(const std::uint8_t* pointer) noexcept {
    return static_cast<std::uint32_t>(pointer[0]) |
           (static_cast<std::uint32_t>(pointer[1]) << 8) |
           (static_cast<std::uint32_t>(pointer[2]) << 16) |
           (static_cast<std::uint32_t>(pointer[3]) << 24);
}

std::uint64_t load_le64(const std::uint8_t* pointer) noexcept {
    std::uint64_t value = 0;
    for (std::size_t index = 0; index < 8; ++index) {
        value |= static_cast<std::uint64_t>(pointer[index]) << (8U * index);
    }
    return value;
}

bool signature_equal(const std::uint8_t* data, const char signature[8]) noexcept {
    return std::memcmp(data, signature, 8) == 0;
}

class ByteReader {
public:
    ByteReader(const std::uint8_t* data, std::size_t size) noexcept
        : data_(data), size_(size), position_(0) {}

    std::size_t position() const noexcept { return position_; }
    std::size_t remaining() const noexcept { return size_ - position_; }

    bool seek_position(std::size_t position) noexcept {
        if (position > size_) {
            return false;
        }
        position_ = position;
        return true;
    }

    bool read_u8(std::uint8_t& value) noexcept {
        const std::uint8_t* bytes = nullptr;
        if (!read_bytes(1, bytes)) {
            return false;
        }
        value = bytes[0];
        return true;
    }

    bool read_u16_le(std::uint16_t& value) noexcept {
        const std::uint8_t* bytes = nullptr;
        if (!read_bytes(2, bytes)) {
            return false;
        }
        value = load_le16(bytes);
        return true;
    }

    bool read_u32_le(std::uint32_t& value) noexcept {
        const std::uint8_t* bytes = nullptr;
        if (!read_bytes(4, bytes)) {
            return false;
        }
        value = load_le32(bytes);
        return true;
    }

    bool read_bytes(std::size_t length, const std::uint8_t*& output) noexcept {
        if (length > remaining()) {
            return false;
        }
        output = data_ + position_;
        position_ += length;
        return true;
    }

private:
    const std::uint8_t* data_;
    std::size_t size_;
    std::size_t position_;
};

bool read_length_prefixed_bytes(ByteReader& reader,
                                std::uint32_t maximum_length,
                                std::vector<std::uint8_t>& output) {
    std::uint32_t length = 0;
    if (!reader.read_u32_le(length) || length > maximum_length) {
        return false;
    }
    const std::uint8_t* bytes = nullptr;
    if (!reader.read_bytes(static_cast<std::size_t>(length), bytes)) {
        return false;
    }
    output.assign(bytes, bytes + length);
    return true;
}

struct Interval {
    std::uint64_t start;
    std::uint64_t end;
    std::uint8_t type;
};

class ImageVerifier {
public:
    ImageVerifier(const std::uint8_t* image,
                  std::size_t image_size,
                  const VerifyOptions& options)
        : image_(image), image_size_(image_size), options_(options) {}

    VerificationReport run() {
        if (!image_ || image_size_ == 0) {
            return fail_report(ErrorCode::ImageNull, "SPI image is empty");
        }
        if (image_size_ > static_cast<std::size_t>(kFourGiB)) {
            return fail_report(ErrorCode::ImageTooLarge, "SPI image exceeds 4 GiB");
        }
        if (image_size_ < 0x40U) {
            return fail_report(ErrorCode::ImageTooSmall,
                               "SPI image is too small for the fixed FIT pointer area");
        }

        spi_base_ = options_.spi_base;
        if (spi_base_ == kAutoSpiBase) {
            spi_base_ = kFourGiB - static_cast<std::uint64_t>(image_size_);
        }
        if (spi_base_ > kFourGiB ||
            spi_base_ + static_cast<std::uint64_t>(image_size_) > kFourGiB) {
            return fail_report(ErrorCode::SpiMappingInvalid,
                                "SPI mapping does not fit below 4 GiB");
        }
        if (options_.verify_signatures && options_.pss_verify == nullptr) {
            return fail_report(ErrorCode::PssCallbackMissing,
                               "RSA-PSS verification callback is required");
        }

        if (!locate_and_parse_fit()) {
            return report_;
        }
        if (!validate_fit_ranges_and_entries()) {
            return report_;
        }
        if (!verify_key_manifest()) {
            return report_;
        }
        if (!verify_boot_policy_manifest()) {
            return report_;
        }

        report_.valid = true;
        report_.error = ErrorCode::Ok;
        return report_;
    }

private:
    VerificationReport fail_report(ErrorCode code, std::string message) {
        report_.valid = false;
        report_.error = code;
        report_.issues.push_back(Issue{code, std::move(message)});
        return report_;
    }

    bool fail(ErrorCode code, std::string message) {
        fail_report(code, std::move(message));
        return false;
    }

    bool map_physical(std::uint64_t physical_address,
                      std::uint64_t length,
                      std::size_t& image_offset) const {
        if (physical_address < spi_base_) {
            return false;
        }
        const std::uint64_t end = physical_address + length;
        if (end < physical_address) {
            return false;
        }
        const std::uint64_t mapped_end =
            spi_base_ + static_cast<std::uint64_t>(image_size_);
        if (end > mapped_end) {
            return false;
        }
        image_offset = static_cast<std::size_t>(physical_address - spi_base_);
        return true;
    }

    bool locate_and_parse_fit() {
        const std::size_t pointer_offset = image_size_ - 0x40U;
        const std::uint32_t fit_physical = load_le32(image_ + pointer_offset);
        if (fit_physical == 0) {
            return fail(ErrorCode::FitPointerOutOfRange, "FIT pointer at 0xFFFFFFC0 is zero");
        }

        std::size_t fit_offset = 0;
        if (!map_physical(fit_physical, kFitEntrySize, fit_offset)) {
            return fail(ErrorCode::FitPointerOutOfRange,
                        "FIT pointer 0x" + std::to_string(fit_physical) + " is outside SPI mapping");
        }

        if (fit_offset + kFitEntrySize > image_size_) {
            return fail(ErrorCode::FitTruncated, "FIT header is truncated");
        }
        if (!signature_equal(image_ + fit_offset, kFitSignature)) {
            return fail(ErrorCode::FitSignatureInvalid, "FIT signature is not '_FIT_   '");
        }

        unsigned int checksum_sum = 0;
        for (std::size_t index = 0; index < kFitEntrySize; ++index) {
            checksum_sum += image_[fit_offset + index];
        }
        if ((checksum_sum & 0xffU) != 0) {
            return fail(ErrorCode::FitChecksumInvalid, "FIT header byte checksum is not zero");
        }

        const std::uint32_t entry_count = load_le24(image_ + fit_offset + 8);
        if (entry_count == 0) {
            return fail(ErrorCode::FitEntryCountInvalid, "FIT header reports zero entries");
        }
        const std::uint64_t table_bytes = static_cast<std::uint64_t>(entry_count) * kFitEntrySize;
        if (table_bytes > static_cast<std::uint64_t>(image_size_ - fit_offset)) {
            return fail(ErrorCode::FitEntryCountInvalid, "FIT table extends beyond SPI image");
        }

        report_.fit_entries.reserve(static_cast<std::size_t>(entry_count));
        for (std::uint32_t index = 0; index < entry_count; ++index) {
            const std::size_t entry_offset = fit_offset + static_cast<std::size_t>(index) * kFitEntrySize;
            const std::uint8_t* entry_bytes = image_ + entry_offset;

            FitEntry entry;
            entry.physical_address = load_le64(entry_bytes);
            entry.size_units = load_le24(entry_bytes + 8);
            entry.component_size = static_cast<std::uint64_t>(entry.size_units) * kFitEntrySize;
            entry.version = load_le16(entry_bytes + 12);
            entry.type_byte = entry_bytes[14];
            entry.type = static_cast<std::uint8_t>(entry.type_byte & 0x7fU);
            entry.checksum_valid_flag = (entry.type_byte & 0x80U) != 0;
            entry.checksum = entry_bytes[15];
            entry.image_offset = entry_offset;
            report_.fit_entries.push_back(entry);

            if (entry.checksum_valid_flag) {
                unsigned int entry_sum = 0;
                for (std::size_t byte_index = 0; byte_index < kFitEntrySize; ++byte_index) {
                    entry_sum += image_[entry_offset + byte_index];
                }
                if ((entry_sum & 0xffU) != 0) {
                    return fail(ErrorCode::FitEntryChecksumInvalid,
                                "FIT entry " + std::to_string(index) + " checksum is invalid");
                }
            }
        }
        return true;
    }

    bool validate_fit_ranges_and_entries() {
        std::vector<Interval> intervals;
        intervals.reserve(report_.fit_entries.size());

        bool has_startup_acm = false;
        bool has_key_manifest = false;
        bool has_boot_policy = false;

        for (std::size_t index = 0; index < report_.fit_entries.size(); ++index) {
            FitEntry& entry = report_.fit_entries[index];
            if (entry.type == static_cast<std::uint8_t>(FitType::Header)) {
                continue;
            }

            if (entry.physical_address >= kFourGiB) {
                return fail(ErrorCode::FitAddressOutOfRange,
                            "FIT entry " + std::to_string(index) +
                                " address is not below 4 GiB");
            }
            if ((entry.physical_address & (kFitEntrySize - 1U)) != 0) {
                return fail(ErrorCode::FitAddressOutOfRange,
                            "FIT entry " + std::to_string(index) +
                                " address is not 16-byte aligned");
            }
            if (entry.size_units == 0) {
                return fail(ErrorCode::FitSizeInvalid,
                            "FIT entry " + std::to_string(index) + " has zero size");
            }

            const std::uint64_t end = entry.physical_address + entry.component_size;
            if (end < entry.physical_address || end > kFourGiB) {
                return fail(ErrorCode::FitAddressOutOfRange,
                            "FIT entry " + std::to_string(index) + " extent crosses 4 GiB");
            }

            if (!map_physical(entry.physical_address, entry.component_size,
                              entry.component_offset)) {
                return fail(ErrorCode::FitAddressOutOfRange,
                            "FIT entry " + std::to_string(index) +
                                " component is outside the mapped SPI image");
            }

            intervals.push_back(Interval{entry.physical_address, end, entry.type});
            if (entry.type == static_cast<std::uint8_t>(FitType::StartupAcm)) {
                has_startup_acm = true;
            } else if (entry.type == static_cast<std::uint8_t>(FitType::KeyManifest)) {
                has_key_manifest = true;
            } else if (entry.type == static_cast<std::uint8_t>(FitType::BootPolicyManifest)) {
                has_boot_policy = true;
            }
        }

        for (std::size_t left = 0; left < intervals.size(); ++left) {
            for (std::size_t right = left + 1; right < intervals.size(); ++right) {
                const Interval& a = intervals[left];
                const Interval& b = intervals[right];
                if (a.start < b.end && b.start < a.end) {
                    return fail(ErrorCode::FitEntryOverlap,
                                 "FIT type 0x" + hex_byte(a.type) + " and type 0x" +
                                     hex_byte(b.type) + " components overlap");
                }
            }
        }

        if (options_.require_startup_acm && !has_startup_acm) {
            return fail(ErrorCode::FitTypeMissing, "FIT has no Type 0x07 Startup ACM entry");
        }
        if (!has_key_manifest) {
            return fail(ErrorCode::FitTypeMissing, "FIT has no Type 0x0B Key Manifest entry");
        }
        if (!has_boot_policy) {
            return fail(ErrorCode::FitTypeMissing, "FIT has no Type 0x0C Boot Policy Manifest entry");
        }
        return true;
    }

    const FitEntry* find_first_entry(std::uint8_t type) const {
        for (const FitEntry& entry : report_.fit_entries) {
            if (entry.type == type && entry.type != static_cast<std::uint8_t>(FitType::Header)) {
                return &entry;
            }
        }
        return nullptr;
    }

    bool verify_key_manifest() {
        const FitEntry* entry =
            find_first_entry(static_cast<std::uint8_t>(FitType::KeyManifest));
        if (entry == nullptr) {
            return fail(ErrorCode::FitTypeMissing, "Key Manifest FIT entry disappeared");
        }

        std::string parse_error;
        const ErrorCode parse_code = parse_key_manifest(
            image_ + entry->component_offset,
            static_cast<std::size_t>(entry->component_size),
            report_.key_manifest, parse_error);
        if (parse_code != ErrorCode::Ok) {
            return fail(parse_code, "Key Manifest parse failed: " + parse_error);
        }

        if (report_.key_manifest.svn < options_.km_svn_floor) {
            return fail(ErrorCode::KmSvnRollback,
                        "KMSVN " + std::to_string(report_.key_manifest.svn) +
                            " is below fuse baseline " + std::to_string(options_.km_svn_floor));
        }

        if (options_.verify_signatures) {
            const bool verified = invoke_pss(
                report_.key_manifest.signing_public_key,
                report_.key_manifest.raw,
                report_.key_manifest.signed_size,
                report_.key_manifest.signature);
            if (!verified) {
                return fail(ErrorCode::KmPssVerificationFailed,
                            "Key Manifest RSA-PSS signature verification failed");
            }
            report_.km_signature_verified = true;
        }
        return true;
    }

    bool verify_boot_policy_manifest() {
        const FitEntry* entry =
            find_first_entry(static_cast<std::uint8_t>(FitType::BootPolicyManifest));
        if (entry == nullptr) {
            return fail(ErrorCode::FitTypeMissing, "Boot Policy Manifest FIT entry disappeared");
        }

        std::string parse_error;
        const ErrorCode parse_code = parse_boot_policy_manifest(
            image_ + entry->component_offset,
            static_cast<std::size_t>(entry->component_size),
            report_.boot_policy, parse_error);
        if (parse_code != ErrorCode::Ok) {
            return fail(parse_code, "Boot Policy Manifest parse failed: " + parse_error);
        }

        const BootPolicyManifestInfo& bpm = report_.boot_policy;
        if (bpm.svn < options_.bpm_svn_floor) {
            return fail(ErrorCode::BpmSvnRollback,
                        "BPMSVN " + std::to_string(bpm.svn) +
                            " is below fuse baseline " + std::to_string(options_.bpm_svn_floor));
        }

        if ((bpm.policy_flags & kPolicyVerifiedBoot) == 0) {
            return fail(ErrorCode::BpmVerifiedBootDisabled,
                        "IBBS Verified Boot policy bit is not enabled");
        }
        if ((bpm.policy_flags & kPolicyMeasuredBoot) == 0) {
            return fail(ErrorCode::BpmMeasuredBootDisabled,
                        "IBBS Measured Boot policy bit is not enabled");
        }
        if (bpm.error_action != kPolicyActionEnforceShutdown) {
            return fail(ErrorCode::BpmErrorActionInvalid,
                        "IBBS error action is not ENFORCE_SHUTDOWN");
        }

        if (!validate_ibb_segments()) {
            return false;
        }

        const Sha256Digest bpm_key_hash = Sha256::hash(bpm.signing_public_key);
        bool authorized = false;
        for (const Sha256Digest& authorized_hash : report_.key_manifest.authorized_key_hashes) {
            if (constant_time_equal(authorized_hash, bpm_key_hash)) {
                authorized = true;
                break;
            }
        }
        if (!authorized) {
            return fail(ErrorCode::BpmKeyNotAuthorized,
                        "BPM public key SHA-256 is absent from KM authorized key hash list");
        }

        if (options_.verify_signatures) {
            const bool verified = invoke_pss(
                bpm.signing_public_key, bpm.raw, bpm.signed_size, bpm.signature);
            if (!verified) {
                return fail(ErrorCode::BpmPssVerificationFailed,
                            "Boot Policy Manifest RSA-PSS signature verification failed");
            }
            report_.bpm_signature_verified = true;
        }

        return verify_ibb_digest();
    }

    bool validate_ibb_segments() {
        std::vector<IbbSegment>& segments = report_.boot_policy.segments;
        if (segments.empty()) {
            return fail(ErrorCode::IbbSegmentCountInvalid, "IBBS contains no IBB segments");
        }

        for (std::size_t index = 0; index < segments.size(); ++index) {
            IbbSegment& segment = segments[index];
            segment.end = static_cast<std::uint64_t>(segment.base) + segment.length;

            if (segment.length == 0) {
                return fail(ErrorCode::IbbSegmentRangeInvalid,
                            "IBB segment " + std::to_string(index) + " has zero length");
            }
            if (segment.end > kFourGiB) {
                return fail(ErrorCode::IbbSegmentWrap,
                            "IBB segment " + std::to_string(index) + " wraps past 4 GiB");
            }

            std::size_t offset = 0;
            if (!map_physical(segment.base, segment.length, offset)) {
                return fail(ErrorCode::IbbSegmentRangeInvalid,
                            "IBB segment " + std::to_string(index) +
                                " is outside the mapped SPI image");
            }
        }

        for (std::size_t left = 0; left < segments.size(); ++left) {
            for (std::size_t right = left + 1; right < segments.size(); ++right) {
                const IbbSegment& a = segments[left];
                const IbbSegment& b = segments[right];
                if (a.base < b.end && b.base < a.end) {
                    return fail(ErrorCode::IbbSegmentOverlap,
                                "IBB segments " + std::to_string(left) + " and " +
                                    std::to_string(right) + " overlap");
                }
            }
        }

        std::vector<const IbbSegment*> ibb_segments;
        for (const IbbSegment& segment : segments) {
            if (!segment.is_obb()) {
                ibb_segments.push_back(&segment);
            }
        }
        if (ibb_segments.empty()) {
            return fail(ErrorCode::IbbNoVerifiedSegments, "No IBB segment has OBB flag clear");
        }

        std::sort(ibb_segments.begin(), ibb_segments.end(),
                  [](const IbbSegment* left, const IbbSegment* right) {
                      if (left->base != right->base) {
                          return left->base < right->base;
                      }
                      return left->length < right->length;
                  });

        for (std::size_t index = 1; index < ibb_segments.size(); ++index) {
            const IbbSegment& previous = *ibb_segments[index - 1];
            const IbbSegment& current = *ibb_segments[index];
            if (current.base != previous.end) {
                return fail(ErrorCode::IbbUncoveredGap,
                            "Uncovered code gap between IBB segments: 0x" +
                                hex_u32(previous.end) + " to 0x" + hex_u32(current.base));
            }
        }

        const std::uint64_t window_start = options_.reset_vector;
        const std::uint64_t window_end = window_start + kResetVectorWindowSize;
        if (window_end < window_start || window_end > kFourGiB) {
            return fail(ErrorCode::ResetVectorNotCovered, "Configured reset vector window is invalid");
        }
        if (ibb_segments.front()->base > window_start ||
            ibb_segments.back()->end < window_end) {
            return fail(ErrorCode::ResetVectorNotCovered,
                        "IBB segments do not cover reset vector 0x" + hex_u32(options_.reset_vector));
        }
        return true;
    }

    bool verify_ibb_digest() {
        Sha256 hasher;
        for (const IbbSegment& segment : report_.boot_policy.segments) {
            if (segment.is_obb()) {
                continue;
            }
            std::size_t offset = 0;
            if (!map_physical(segment.base, segment.length, offset)) {
                return fail(ErrorCode::IbbSegmentRangeInvalid,
                            "IBB segment became unmapped during digest calculation");
            }
            hasher.update(image_ + offset, static_cast<std::size_t>(segment.length));
        }

        report_.calculated_ibb_digest = hasher.final_digest();
        if (!constant_time_equal(report_.boot_policy.declared_ibb_digest,
                                report_.calculated_ibb_digest)) {
            return fail(ErrorCode::IbbDigestMismatch,
                        "Recomputed IBB SHA-256 does not match IBBS digest");
        }
        return true;
    }

    bool invoke_pss(const std::vector<std::uint8_t>& public_key,
                    const std::vector<std::uint8_t>& signed_message,
                    std::size_t signed_size,
                    const std::vector<std::uint8_t>& signature) {
        if (options_.pss_verify == nullptr) {
            return fail(ErrorCode::PssCallbackMissing, "RSA-PSS verification callback is missing");
        }
        if (public_key.empty() || signature.empty() || signed_size == 0 ||
            signed_size > signed_message.size()) {
            return false;
        }

        bool callback_result = false;
        try {
            callback_result = options_.pss_verify(
                public_key.data(), public_key.size(),
                signed_message.data(), signed_size,
                signature.data(), signature.size(),
                options_.pss_user_data);
        } catch (...) {
            callback_result = false;
        }
        return callback_result;
    }

    static std::string hex_byte(std::uint8_t value) {
        static const char digits[] = "0123456789abcdef";
        return std::string{digits[(value >> 4) & 0x0fU], digits[value & 0x0fU]};
    }

    static std::string hex_u32(std::uint64_t value) {
        static const char digits[] = "0123456789abcdef";
        std::string result(8, '0');
        for (std::size_t index = 0; index < 8; ++index) {
            const unsigned int shift = static_cast<unsigned int>((7U - index) * 4U);
            result[index] = digits[(value >> shift) & 0x0fU];
        }
        return result;
    }

    const std::uint8_t* image_;
    std::size_t image_size_;
    const VerifyOptions& options_;
    std::uint64_t spi_base_ = 0;
    VerificationReport report_;
};

}  // namespace

const char* error_code_name(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::Ok: return "Ok";
        case ErrorCode::ImageNull: return "ImageNull";
        case ErrorCode::ImageTooSmall: return "ImageTooSmall";
        case ErrorCode::ImageTooLarge: return "ImageTooLarge";
        case ErrorCode::SpiMappingInvalid: return "SpiMappingInvalid";
        case ErrorCode::PssCallbackMissing: return "PssCallbackMissing";
        case ErrorCode::FitPointerOutOfRange: return "FitPointerOutOfRange";
        case ErrorCode::FitTruncated: return "FitTruncated";
        case ErrorCode::FitSignatureInvalid: return "FitSignatureInvalid";
        case ErrorCode::FitChecksumInvalid: return "FitChecksumInvalid";
        case ErrorCode::FitEntryCountInvalid: return "FitEntryCountInvalid";
        case ErrorCode::FitEntryTruncated: return "FitEntryTruncated";
        case ErrorCode::FitEntryChecksumInvalid: return "FitEntryChecksumInvalid";
        case ErrorCode::FitAddressOutOfRange: return "FitAddressOutOfRange";
        case ErrorCode::FitSizeInvalid: return "FitSizeInvalid";
        case ErrorCode::FitEntryOverlap: return "FitEntryOverlap";
        case ErrorCode::FitTypeMissing: return "FitTypeMissing";
        case ErrorCode::KmTruncated: return "KmTruncated";
        case ErrorCode::KmSignatureInvalid: return "KmSignatureInvalid";
        case ErrorCode::KmFormatUnsupported: return "KmFormatUnsupported";
        case ErrorCode::KmTypeInvalid: return "KmTypeInvalid";
        case ErrorCode::KmHashListInvalid: return "KmHashListInvalid";
        case ErrorCode::KmSignatureBlockInvalid: return "KmSignatureBlockInvalid";
        case ErrorCode::KmTotalSizeMismatch: return "KmTotalSizeMismatch";
        case ErrorCode::KmSvnRollback: return "KmSvnRollback";
        case ErrorCode::KmPssVerificationFailed: return "KmPssVerificationFailed";
        case ErrorCode::BpmTruncated: return "BpmTruncated";
        case ErrorCode::BpmSignatureInvalid: return "BpmSignatureInvalid";
        case ErrorCode::BpmFormatUnsupported: return "BpmFormatUnsupported";
        case ErrorCode::BpmTypeInvalid: return "BpmTypeInvalid";
        case ErrorCode::BpmElementInvalid: return "BpmElementInvalid";
        case ErrorCode::BpmTotalSizeMismatch: return "BpmTotalSizeMismatch";
        case ErrorCode::BpmSvnRollback: return "BpmSvnRollback";
        case ErrorCode::BpmVerifiedBootDisabled: return "BpmVerifiedBootDisabled";
        case ErrorCode::BpmMeasuredBootDisabled: return "BpmMeasuredBootDisabled";
        case ErrorCode::BpmErrorActionInvalid: return "BpmErrorActionInvalid";
        case ErrorCode::BpmKeyNotAuthorized: return "BpmKeyNotAuthorized";
        case ErrorCode::BpmPssVerificationFailed: return "BpmPssVerificationFailed";
        case ErrorCode::IbbSegmentCountInvalid: return "IbbSegmentCountInvalid";
        case ErrorCode::IbbSegmentRecordSizeInvalid: return "IbbSegmentRecordSizeInvalid";
        case ErrorCode::IbbSegmentRangeInvalid: return "IbbSegmentRangeInvalid";
        case ErrorCode::IbbSegmentWrap: return "IbbSegmentWrap";
        case ErrorCode::IbbSegmentOverlap: return "IbbSegmentOverlap";
        case ErrorCode::IbbNoVerifiedSegments: return "IbbNoVerifiedSegments";
        case ErrorCode::ResetVectorNotCovered: return "ResetVectorNotCovered";
        case ErrorCode::IbbUncoveredGap: return "IbbUncoveredGap";
        case ErrorCode::IbbDigestMismatch: return "IbbDigestMismatch";
        case ErrorCode::InternalError: return "InternalError";
    }
    return "Unknown";
}

ErrorCode parse_key_manifest(const std::uint8_t* data,
                             std::size_t size,
                             KeyManifestInfo& manifest,
                             std::string& error_message) {
    manifest = KeyManifestInfo{};
    if (data == nullptr || size < kKmHeaderSize) {
        error_message = "buffer is shorter than KM header";
        return ErrorCode::KmTruncated;
    }
    if (!signature_equal(data, kKeyManifestSignature)) {
        error_message = "bad __KEYM__ signature";
        return ErrorCode::KmSignatureInvalid;
    }

    std::memcpy(manifest.magic.data(), data, 8);
    manifest.format_major = data[8];
    manifest.format_minor = data[9];
    manifest.manifest_type = load_le16(data + 10);
    manifest.svn = load_le32(data + 12);
    manifest.id = load_le32(data + 16);
    manifest.total_size = load_le32(data + 20);
    const std::uint32_t hash_count = load_le32(data + 24);
    const std::uint32_t hash_size = load_le32(data + 28);

    if (manifest.format_major != 1 || manifest.format_minor != 0) {
        error_message = "unsupported KM format version";
        return ErrorCode::KmFormatUnsupported;
    }
    if (manifest.manifest_type != static_cast<std::uint16_t>(FitType::KeyManifest)) {
        error_message = "KM type field is not 0x000B";
        return ErrorCode::KmTypeInvalid;
    }
    if (hash_size != Sha256Digest{}.size() || hash_count == 0) {
        error_message = "KM key hash list must contain SHA-256 entries";
        return ErrorCode::KmHashListInvalid;
    }
    const std::uint64_t hash_table_bytes =
        static_cast<std::uint64_t>(hash_count) * Sha256Digest{}.size();
    if (hash_table_bytes > static_cast<std::uint64_t>(size - kKmHeaderSize)) {
        error_message = "KM key hash list exceeds buffer";
        return ErrorCode::KmHashListInvalid;
    }

    ByteReader reader(data, size);
    if (!reader.seek_position(kKmHeaderSize)) {
        error_message = "cannot seek past KM header";
        return ErrorCode::KmTruncated;
    }

    manifest.authorized_key_hashes.reserve(hash_count);
    for (std::uint32_t index = 0; index < hash_count; ++index) {
        const std::uint8_t* digest_bytes = nullptr;
        if (!reader.read_bytes(Sha256Digest{}.size(), digest_bytes)) {
            error_message = "truncated KM key hash";
            return ErrorCode::KmHashListInvalid;
        }
        Sha256Digest digest{};
        std::copy(digest_bytes, digest_bytes + digest.size(), digest.data());
        manifest.authorized_key_hashes.push_back(digest);
    }

    manifest.signed_size = reader.position();
    if (!read_length_prefixed_bytes(reader, kMaxKeyLength,
                                    manifest.signing_public_key)) {
        error_message = "invalid KM public key length";
        return ErrorCode::KmSignatureBlockInvalid;
    }
    if (!read_length_prefixed_bytes(reader, kMaxSignatureLength,
                                    manifest.signature)) {
        error_message = "invalid KM signature length";
        return ErrorCode::KmSignatureBlockInvalid;
    }

    const std::size_t used_size = reader.position();
    if (manifest.total_size == 0 || manifest.total_size != used_size ||
        manifest.total_size > size) {
        error_message = "KM total size does not match parsed structure";
        return ErrorCode::KmTotalSizeMismatch;
    }

    manifest.raw_size = used_size;
    manifest.raw.assign(data, data + used_size);
    return ErrorCode::Ok;
}

ErrorCode parse_boot_policy_manifest(const std::uint8_t* data,
                                     std::size_t size,
                                     BootPolicyManifestInfo& manifest,
                                     std::string& error_message) {
    manifest = BootPolicyManifestInfo{};
    if (data == nullptr || size < kBpmHeaderSize) {
        error_message = "buffer is shorter than BPM header";
        return ErrorCode::BpmTruncated;
    }
    if (!signature_equal(data, kBootPolicySignature)) {
        error_message = "bad __ACBP__ signature";
        return ErrorCode::BpmSignatureInvalid;
    }
    if (std::memcmp(data + 8, kBpmHeaderTag, 4) != 0) {
        error_message = "missing BPMH element tag";
        return ErrorCode::BpmElementInvalid;
    }

    std::memcpy(manifest.magic.data(), data, 8);
    manifest.format_major = data[12];
    manifest.format_minor = data[13];
    manifest.manifest_type = load_le16(data + 14);
    manifest.svn = load_le32(data + 16);
    manifest.id = load_le32(data + 20);
    manifest.total_size = load_le32(data + 24);

    if (manifest.format_major != 1 || manifest.format_minor != 0) {
        error_message = "unsupported BPM format version";
        return ErrorCode::BpmFormatUnsupported;
    }
    if (manifest.manifest_type != static_cast<std::uint16_t>(FitType::BootPolicyManifest)) {
        error_message = "BPM type field is not 0x000C";
        return ErrorCode::BpmTypeInvalid;
    }

    ByteReader reader(data, size);
    if (!reader.seek_position(kBpmHeaderSize)) {
        error_message = "cannot seek past BPMH header";
        return ErrorCode::BpmTruncated;
    }

    const std::uint8_t* ibbs_tag = nullptr;
    std::uint32_t ibbs_payload_length = 0;
    if (!reader.read_bytes(kElementHeaderSize - 4U, ibbs_tag) ||
        std::memcmp(ibbs_tag, kIbssTag, 4) != 0 ||
        !reader.read_u32_le(ibbs_payload_length)) {
        error_message = "missing or malformed IBBS element";
        return ErrorCode::BpmElementInvalid;
    }

    const std::size_t ibbs_payload_start = reader.position();
    if (ibbs_payload_length < kIbssFixedPayloadSize ||
        static_cast<std::uint64_t>(ibbs_payload_length) > reader.remaining()) {
        error_message = "IBBS payload length is invalid";
        return ErrorCode::BpmElementInvalid;
    }

    ByteReader ibbs_reader(data + ibbs_payload_start, ibbs_payload_length);
    std::uint32_t ibbs_version = 0;
    std::uint32_t segment_count = 0;
    std::uint32_t segment_record_size = 0;
    if (!ibbs_reader.read_u32_le(ibbs_version) ||
        !ibbs_reader.read_u32_le(manifest.policy_flags) ||
        !ibbs_reader.read_u32_le(manifest.error_action) ||
        !ibbs_reader.read_u32_le(manifest.hash_algorithm)) {
        error_message = "truncated IBBS fixed fields";
        return ErrorCode::BpmElementInvalid;
    }
    if (ibbs_version != 1 || manifest.hash_algorithm != kHashAlgorithmSha256) {
        error_message = "unsupported IBBS version or hash algorithm";
        return ErrorCode::BpmElementInvalid;
    }

    const std::uint8_t* digest_bytes = nullptr;
    if (!ibbs_reader.read_bytes(Sha256Digest{}.size(), digest_bytes)) {
        error_message = "truncated IBBS digest";
        return ErrorCode::BpmElementInvalid;
    }
    std::copy(digest_bytes, digest_bytes + manifest.declared_ibb_digest.size(),
              manifest.declared_ibb_digest.data());

    if (!ibbs_reader.read_u32_le(segment_count) ||
        !ibbs_reader.read_u32_le(segment_record_size)) {
        error_message = "missing IBB segment count or record size";
        return ErrorCode::BpmElementInvalid;
    }
    if (segment_record_size != kSegmentWireSize || segment_count == 0) {
        error_message = "unsupported IBB segment record layout";
        return ErrorCode::IbbSegmentRecordSizeInvalid;
    }

    const std::size_t segment_bytes =
        static_cast<std::size_t>(segment_count) * kSegmentWireSize;
    if (segment_bytes > ibbs_payload_length - kIbssFixedPayloadSize) {
        error_message = "IBB segment table extends beyond IBBS payload";
        return ErrorCode::IbbSegmentCountInvalid;
    }

    manifest.segments.reserve(segment_count);
    for (std::uint32_t index = 0; index < segment_count; ++index) {
        IbbSegment segment;
        if (!ibbs_reader.read_u32_le(segment.base) ||
            !ibbs_reader.read_u32_le(segment.length) ||
            !ibbs_reader.read_u32_le(segment.flags)) {
            error_message = "truncated IBB segment";
            return ErrorCode::IbbSegmentRangeInvalid;
        }
        segment.end = static_cast<std::uint64_t>(segment.base) + segment.length;
        manifest.segments.push_back(segment);
    }
    if (ibbs_reader.remaining() != 0) {
        error_message = "IBBS payload has trailing bytes";
        return ErrorCode::BpmElementInvalid;
    }

    const std::size_t pmsg_offset = ibbs_payload_start + ibbs_payload_length;
    if (pmsg_offset + kElementHeaderSize > size) {
        error_message = "PMSG element header is truncated";
        return ErrorCode::BpmElementInvalid;
    }

    ByteReader pmsg_header_reader(data + pmsg_offset, size - pmsg_offset);
    const std::uint8_t* pmsg_tag = nullptr;
    std::uint32_t pmsg_payload_length = 0;
    if (!pmsg_header_reader.read_bytes(4, pmsg_tag) ||
        std::memcmp(pmsg_tag, kPmsgTag, 4) != 0 ||
        !pmsg_header_reader.read_u32_le(pmsg_payload_length)) {
        error_message = "missing or malformed PMSG element";
        return ErrorCode::BpmElementInvalid;
    }

    const std::size_t pmsg_payload_start = pmsg_offset + kElementHeaderSize;
    if (pmsg_payload_length > pmsg_header_reader.remaining() ||
        pmsg_payload_start + pmsg_payload_length > size) {
        error_message = "PMSG payload length is invalid";
        return ErrorCode::BpmElementInvalid;
    }

    ByteReader pmsg_reader(data + pmsg_payload_start, pmsg_payload_length);
    if (!read_length_prefixed_bytes(pmsg_reader, kMaxKeyLength,
                                    manifest.signing_public_key) ||
        !read_length_prefixed_bytes(pmsg_reader, kMaxSignatureLength,
                                    manifest.signature)) {
        error_message = "invalid PMSG key or signature block";
        return ErrorCode::BpmElementInvalid;
    }
    if (pmsg_reader.remaining() != 0) {
        error_message = "PMSG payload has trailing bytes";
        return ErrorCode::BpmElementInvalid;
    }

    const std::size_t total_end = pmsg_payload_start + pmsg_payload_length;
    if (manifest.total_size == 0 || manifest.total_size != total_end ||
        manifest.total_size > size) {
        error_message = "BPM total size does not match parsed elements";
        return ErrorCode::BpmTotalSizeMismatch;
    }

    manifest.signed_size = pmsg_offset;
    manifest.raw_size = total_end;
    manifest.raw.assign(data, data + total_end);
    return ErrorCode::Ok;
}

VerificationReport verify_boot_guard_image(const std::uint8_t* image,
                                           std::size_t image_size,
                                           const VerifyOptions& options) {
    ImageVerifier verifier(image, image_size, options);
    try {
        return verifier.run();
    } catch (const std::exception& exception) {
        VerificationReport report;
        report.valid = false;
        report.error = ErrorCode::InternalError;
        report.issues.push_back(Issue{
            ErrorCode::InternalError,
            std::string("verifier exception: ") + exception.what()});
        return report;
    }
}

}  // namespace gsb::boot_guard
