#include "tcg_attestation/attestation_verifier.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <type_traits>

namespace tcg_attestation {
namespace {

constexpr size_t kSha1Size = 20U;
constexpr size_t kSha256Size = 32U;
constexpr size_t kSha384Size = 48U;
constexpr size_t kLegacyDigestSize = 20U;
constexpr size_t kSpecIdFixedPayloadSize = 28U;
constexpr size_t kAlgorithmEntrySize = 4U;
constexpr size_t kPcrCount = 8U;

class ByteReader {
public:
    ByteReader(const uint8_t* data, size_t size)
        : data_(data), size_(size), position_(0U), valid_(data != nullptr || size == 0U) {}

    template <typename T>
    bool read_little_endian(T& value) {
        static_assert(std::is_unsigned<T>::value, "unsigned integer required");
        if (!valid_ || remaining() < sizeof(T)) {
            valid_ = false;
            return false;
        }
        T result = 0U;
        for (size_t index = 0U; index < sizeof(T); ++index) {
            const size_t shift = index * 8U;
            result |= static_cast<T>(static_cast<T>(data_[position_ + index]) << shift);
        }
        value = result;
        position_ += sizeof(T);
        return true;
    }

    bool read_bytes(uint8_t* destination, size_t count) {
        if (!valid_ || remaining() < count) {
            valid_ = false;
            return false;
        }
        if (count != 0U) {
            std::memcpy(destination, data_ + position_, count);
        }
        position_ += count;
        return true;
    }

    bool skip(size_t count) {
        if (!valid_ || remaining() < count) {
            valid_ = false;
            return false;
        }
        position_ += count;
        return true;
    }

    size_t position() const noexcept {
        return position_;
    }

    size_t remaining() const noexcept {
        return size_ - position_;
    }

private:
    const uint8_t* data_;
    size_t size_;
    size_t position_;
    bool valid_;
};

struct AlgorithmEntry {
    uint16_t algorithm_id = 0U;
    uint16_t digest_size = 0U;
};

struct DigestValue {
    uint16_t algorithm_id = 0U;
    Bytes digest;
};

struct Event2Record {
    uint32_t pcr_index = 0U;
    uint32_t event_type = 0U;
    std::vector<DigestValue> digests;
    Bytes event;
};

bool add_would_wrap(size_t left, size_t right) {
    return left > std::numeric_limits<size_t>::max() - right;
}

bool expected_algorithm_digest_size(uint16_t algorithm_id, uint16_t digest_size) {
    if (algorithm_id == TPM_ALG_SHA1) {
        return digest_size == kSha1Size;
    }
    if (algorithm_id == TPM_ALG_SHA256) {
        return digest_size == kSha256Size;
    }
    if (algorithm_id == TPM_ALG_SHA384) {
        return digest_size == kSha384Size;
    }
    return false;
}

bool is_supported_algorithm(uint16_t algorithm_id) {
    return algorithm_id == TPM_ALG_SHA1 ||
           algorithm_id == TPM_ALG_SHA256 ||
           algorithm_id == TPM_ALG_SHA384;
}

bool find_sha256_digest(const std::vector<DigestValue>& digests, Sha256Digest& result) {
    for (const DigestValue& value : digests) {
        if (value.algorithm_id == TPM_ALG_SHA256 && value.digest.size() == kSha256Size) {
            std::memcpy(result.data(), value.digest.data(), result.size());
            return true;
        }
    }
    return false;
}

const AlgorithmEntry* find_algorithm(
    const std::vector<AlgorithmEntry>& algorithms,
    uint16_t algorithm_id
) {
    for (const AlgorithmEntry& entry : algorithms) {
        if (entry.algorithm_id == algorithm_id) {
            return &entry;
        }
    }
    return nullptr;
}

VerificationResult make_error(
    VerificationStatus status,
    const char* message,
    size_t event_index,
    size_t offset,
    uint32_t pcr_index = 0U
) {
    return VerificationResult{status, event_index, offset, pcr_index, message};
}

bool parse_spec_id_event(
    ByteReader& reader,
    size_t input_size,
    std::vector<AlgorithmEntry>& algorithms,
    VerificationResult& error
) {
    const size_t record_start = reader.position();
    uint32_t pcr_index = 0U;
    uint32_t event_type = 0U;
    uint8_t legacy_digest[kLegacyDigestSize] = {};
    uint32_t event_size = 0U;

    if (!reader.read_little_endian(pcr_index) ||
        !reader.read_little_endian(event_type) ||
        !reader.read_bytes(legacy_digest, sizeof(legacy_digest)) ||
        !reader.read_little_endian(event_size)) {
        error = make_error(VerificationStatus::MalformedSpecId, "truncated TCG_PCR_EVENT header", 0U, reader.position());
        return false;
    }

    if (pcr_index != 0U || event_type != EV_NO_ACTION) {
        error = make_error(VerificationStatus::MalformedSpecId, "first record must be PCR 0 EV_NO_ACTION", 0U, record_start);
        return false;
    }
    if (!std::all_of(std::begin(legacy_digest), std::end(legacy_digest), [](uint8_t value) { return value == 0U; })) {
        error = make_error(VerificationStatus::MalformedSpecId, "legacy Spec ID digest must be zero", 0U, record_start + 8U);
        return false;
    }
    if (event_size < kSpecIdFixedPayloadSize + sizeof(uint32_t) ||
        add_would_wrap(reader.position(), event_size) ||
        reader.position() + event_size > input_size) {
        error = make_error(VerificationStatus::MalformedSpecId, "Spec ID EventSize is out of bounds", 0U, record_start);
        return false;
    }

    const size_t payload_start = reader.position();
    static const uint8_t expected_signature[16] = {
        'S', 'p', 'e', 'c', ' ', 'I', 'D', ' ',
        'E', 'v', 'e', 'n', 't', '0', '3', '\0'
    };
    uint8_t signature[sizeof(expected_signature)] = {};
    uint8_t spec_version_major = 0U;
    uint8_t spec_version_minor = 0U;
    uint8_t uintn_size = 0U;
    uint8_t platform_class = 0U;
    uint8_t spec_errata = 0U;
    uint16_t reserved = 0U;
    uint16_t number_of_algorithms = 0U;

    if (!reader.read_bytes(signature, sizeof(signature)) ||
        !reader.read_little_endian(spec_version_major) ||
        !reader.read_little_endian(spec_version_minor) ||
        !reader.read_little_endian(uintn_size) ||
        !reader.read_little_endian(platform_class) ||
        !reader.read_little_endian(spec_errata) ||
        !reader.read_little_endian(reserved) ||
        !reader.read_little_endian(number_of_algorithms)) {
        error = make_error(VerificationStatus::MalformedSpecId, "truncated fixed Spec ID payload", 0U, reader.position());
        return false;
    }

    if (!std::equal(std::begin(expected_signature), std::end(expected_signature), std::begin(signature)) ||
        spec_version_major != 2U || spec_version_minor != 0U || uintn_size != 2U) {
        error = make_error(VerificationStatus::MalformedSpecId, "invalid Spec ID signature, version, or uintnSize", 0U, payload_start);
        return false;
    }

    if (number_of_algorithms == 0U ||
        add_would_wrap(static_cast<size_t>(number_of_algorithms), kAlgorithmEntrySize)) {
        error = make_error(VerificationStatus::MalformedSpecId, "algorithm table is out of bounds", 0U, reader.position());
        return false;
    }
    const size_t table_bytes = static_cast<size_t>(number_of_algorithms) * kAlgorithmEntrySize;
    if (table_bytes > event_size - kSpecIdFixedPayloadSize) {
        error = make_error(VerificationStatus::MalformedSpecId, "algorithm table is out of bounds", 0U, reader.position());
        return false;
    }

    algorithms.clear();
    algorithms.reserve(number_of_algorithms);
    for (uint16_t index = 0U; index < number_of_algorithms; ++index) {
        uint16_t algorithm_id = 0U;
        uint16_t digest_size = 0U;
        const size_t entry_offset = reader.position();
        if (!reader.read_little_endian(algorithm_id) || !reader.read_little_endian(digest_size)) {
            error = make_error(VerificationStatus::MalformedSpecId, "truncated algorithm entry", 0U, entry_offset);
            return false;
        }
        if (find_algorithm(algorithms, algorithm_id) != nullptr) {
            error = make_error(VerificationStatus::DuplicateAlgorithm, "duplicate algorithm identifier", 0U, entry_offset);
            return false;
        }
        if (!is_supported_algorithm(algorithm_id)) {
            error = make_error(VerificationStatus::UnsupportedAlgorithm, "unsupported algorithm identifier", 0U, entry_offset);
            return false;
        }
        if (!expected_algorithm_digest_size(algorithm_id, digest_size)) {
            error = make_error(VerificationStatus::InvalidDigestSize, "algorithm digest size does not match its specification", 0U, entry_offset);
            return false;
        }
        algorithms.push_back(AlgorithmEntry{algorithm_id, digest_size});
    }

    if (find_algorithm(algorithms, TPM_ALG_SHA256) == nullptr) {
        error = make_error(VerificationStatus::MalformedSpecId, "Spec ID must declare TPM_ALG_SHA256", 0U, payload_start);
        return false;
    }

    uint32_t vendor_info_size = 0U;
    const size_t vendor_size_offset = reader.position();
    if (!reader.read_little_endian(vendor_info_size)) {
        error = make_error(VerificationStatus::VendorInfoOverflow, "missing vendorInfoSize", 0U, vendor_size_offset);
        return false;
    }

    const size_t vendor_start = reader.position();
    const size_t payload_end = payload_start + event_size;
    if (add_would_wrap(vendor_start - payload_start, static_cast<size_t>(vendor_info_size)) ||
        vendor_start + static_cast<size_t>(vendor_info_size) != payload_end) {
        error = make_error(VerificationStatus::VendorInfoOverflow, "vendorInfoSize escapes Spec ID EventSize", 0U, vendor_size_offset);
        return false;
    }
    if (!reader.skip(static_cast<size_t>(vendor_info_size))) {
        error = make_error(VerificationStatus::VendorInfoOverflow, "truncated vendor information", 0U, vendor_start);
        return false;
    }
    return true;
}

bool parse_event2(
    ByteReader& reader,
    size_t input_size,
    const std::vector<AlgorithmEntry>& algorithms,
    size_t event_index,
    Event2Record& record,
    VerificationResult& error
) {
    const size_t record_start = reader.position();
    uint32_t digest_count = 0U;
    if (!reader.read_little_endian(record.pcr_index) ||
        !reader.read_little_endian(record.event_type) ||
        !reader.read_little_endian(digest_count)) {
        error = make_error(VerificationStatus::EventLogTruncated, "truncated TCG_PCR_EVENT2 prefix", event_index, reader.position());
        return false;
    }
    if (digest_count != algorithms.size()) {
        error = make_error(VerificationStatus::AlgorithmSetMismatch, "digest count differs from Spec ID algorithm set", event_index, record_start, record.pcr_index);
        return false;
    }

    record.digests.clear();
    record.digests.reserve(digest_count);
    for (uint32_t index = 0U; index < digest_count; ++index) {
        uint16_t algorithm_id = 0U;
        const size_t digest_offset = reader.position();
        if (!reader.read_little_endian(algorithm_id)) {
            error = make_error(VerificationStatus::EventLogTruncated, "truncated digest algorithm identifier", event_index, digest_offset, record.pcr_index);
            return false;
        }
        const AlgorithmEntry* entry = find_algorithm(algorithms, algorithm_id);
        if (entry == nullptr) {
            error = make_error(VerificationStatus::AlgorithmSetMismatch, "digest uses undeclared algorithm", event_index, digest_offset, record.pcr_index);
            return false;
        }
        for (const DigestValue& existing : record.digests) {
            if (existing.algorithm_id == algorithm_id) {
                error = make_error(VerificationStatus::AlgorithmSetMismatch, "duplicate digest algorithm in event", event_index, digest_offset, record.pcr_index);
                return false;
            }
        }
        Bytes digest(entry->digest_size, 0U);
        if (!reader.read_bytes(digest.data(), digest.size())) {
            error = make_error(VerificationStatus::EventLogTruncated, "truncated event digest", event_index, digest_offset, record.pcr_index);
            return false;
        }
        record.digests.push_back(DigestValue{algorithm_id, std::move(digest)});
    }

    uint32_t event_size = 0U;
    const size_t event_size_offset = reader.position();
    if (!reader.read_little_endian(event_size)) {
        error = make_error(VerificationStatus::EventLogTruncated, "missing EventSize", event_index, event_size_offset, record.pcr_index);
        return false;
    }
    if (add_would_wrap(reader.position(), static_cast<size_t>(event_size)) ||
        reader.position() + static_cast<size_t>(event_size) > input_size) {
        error = make_error(VerificationStatus::EventLogTruncated, "event EventSize escapes the event log", event_index, event_size_offset, record.pcr_index);
        return false;
    }
    record.event.assign(static_cast<size_t>(event_size), 0U);
    if (!reader.read_bytes(record.event.data(), record.event.size())) {
        error = make_error(VerificationStatus::EventLogTruncated, "truncated event payload", event_index, reader.position(), record.pcr_index);
        return false;
    }
    return true;
}

bool is_uefi_image_event(uint32_t pcr_index, uint32_t event_type) {
    return (pcr_index == 2U || pcr_index == 4U) &&
           (event_type == EV_EFI_BOOT_SERVICES_DRIVER ||
            event_type == EV_EFI_BOOT_SERVICES_APPLICATION);
}

bool trusted_digest_contains(
    const TrustedDigestList& trusted_digests,
    const Sha256Digest& digest
) {
    return std::find(trusted_digests.begin(), trusted_digests.end(), digest) != trusted_digests.end();
}

VerificationResult validate_separator(
    const Event2Record& record,
    size_t event_index,
    size_t record_offset
) {
    static const uint8_t expected_payload[4] = {0U, 0U, 0U, 0U};
    if (record.event.size() != sizeof(expected_payload) ||
        !std::equal(std::begin(expected_payload), std::end(expected_payload), record.event.begin())) {
        return make_error(
            VerificationStatus::InvalidSeparatorPayload,
            "separator event must contain four zero bytes",
            event_index,
            record_offset,
            record.pcr_index
        );
    }
    const Sha256Digest expected_digest = sha256(record.event);
    Sha256Digest actual_digest{};
    if (!find_sha256_digest(record.digests, actual_digest) || actual_digest != expected_digest) {
        return make_error(
            VerificationStatus::SeparatorDigestMismatch,
            "separator digest does not match SHA-256 of event payload",
            event_index,
            record_offset,
            record.pcr_index
        );
    }
    return make_error(VerificationStatus::Success, "success", event_index, record_offset, record.pcr_index);
}

VerificationResult validate_uefi_image(
    const Event2Record& record,
    const TrustedDigestList& trusted_digests,
    bool separator_seen,
    size_t event_index,
    size_t record_offset
) {
    ByteReader reader(record.event.data(), record.event.size());
    uint32_t image_location = 0U;
    uint32_t image_length = 0U;
    uint64_t image_link_time_address = 0U;
    uint32_t device_path_length = 0U;
    if (!reader.read_little_endian(image_location) ||
        !reader.read_little_endian(image_length) ||
        !reader.read_little_endian(image_link_time_address) ||
        !reader.read_little_endian(device_path_length)) {
        return make_error(VerificationStatus::MalformedUefiImage, "truncated UEFI_IMAGE_LOAD_EVENT header", event_index, record_offset, record.pcr_index);
    }
    if (image_length == 0U) {
        return make_error(VerificationStatus::MalformedUefiImage, "UEFI image length must be non-zero", event_index, record_offset, record.pcr_index);
    }
    if (add_would_wrap(32U, static_cast<size_t>(device_path_length)) ||
        32U + static_cast<size_t>(device_path_length) > record.event.size()) {
        return make_error(VerificationStatus::MalformedUefiImage, "UEFI device path escapes EventSize", event_index, record_offset, record.pcr_index);
    }
    if (separator_seen) {
        return make_error(VerificationStatus::PostSeparatorDriverLoad, "UEFI driver/application loaded after PCR separator", event_index, record_offset, record.pcr_index);
    }
    Sha256Digest digest{};
    if (!find_sha256_digest(record.digests, digest) || !trusted_digest_contains(trusted_digests, digest)) {
        return make_error(VerificationStatus::UntrustedEfiDriverDigest, "UEFI image digest is absent from trusted whitelist", event_index, record_offset, record.pcr_index);
    }
    (void)image_location;
    return make_error(VerificationStatus::Success, "success", event_index, record_offset, record.pcr_index);
}

void extend_pcr(PcrSnapshot& pcrs, uint32_t pcr_index, const Sha256Digest& event_digest) {
    Bytes input;
    input.reserve(kSha256Size * 2U);
    input.insert(input.end(), pcrs[pcr_index].begin(), pcrs[pcr_index].end());
    input.insert(input.end(), event_digest.begin(), event_digest.end());
    pcrs[pcr_index] = sha256(input);
}

}  // namespace

VerificationResult verify_pfp2_event_log(
    const uint8_t* event_log,
    size_t event_log_size,
    const PcrSnapshot& hardware_pcrs,
    const TrustedDigestList& trusted_efi_digests
) {
    if (event_log == nullptr && event_log_size != 0U) {
        return make_error(VerificationStatus::InvalidArgument, "event log pointer is null", 0U, 0U);
    }

    ByteReader reader(event_log, event_log_size);
    std::vector<AlgorithmEntry> algorithms;
    VerificationResult error = make_error(VerificationStatus::Success, "success", 0U, 0U);
    if (!parse_spec_id_event(reader, event_log_size, algorithms, error)) {
        return error;
    }

    PcrSnapshot replayed_pcrs{};
    bool separator_seen[kPcrCount] = {};
    size_t event_index = 1U;

    while (reader.remaining() != 0U) {
        const size_t record_offset = reader.position();
        Event2Record record;
        if (reader.remaining() < 12U) {
            return make_error(
                VerificationStatus::EventLogTailSmuggling,
                "event log contains an incomplete hidden record",
                event_index,
                record_offset
            );
        }
        if (!parse_event2(reader, event_log_size, algorithms, event_index, record, error)) {
            return error;
        }

        if (record.pcr_index < kPcrCount && record.event_type == EV_SEPARATOR) {
            if (separator_seen[record.pcr_index]) {
                return make_error(
                    VerificationStatus::DuplicateSeparator,
                    "PCR contains more than one EV_SEPARATOR",
                    event_index,
                    record_offset,
                    record.pcr_index
                );
            }
            separator_seen[record.pcr_index] = true;
            const VerificationResult separator_result = validate_separator(record, event_index, record_offset);
            if (!separator_result.ok()) {
                return separator_result;
            }
        }

        if (is_uefi_image_event(record.pcr_index, record.event_type)) {
            const bool already_separated = record.pcr_index < kPcrCount && separator_seen[record.pcr_index];
            const VerificationResult image_result = validate_uefi_image(
                record,
                trusted_efi_digests,
                already_separated,
                event_index,
                record_offset
            );
            if (!image_result.ok()) {
                return image_result;
            }
        }

        if (record.pcr_index < kPcrCount && record.event_type != EV_NO_ACTION) {
            Sha256Digest event_digest{};
            if (!find_sha256_digest(record.digests, event_digest)) {
                return make_error(
                    VerificationStatus::MalformedEventLog,
                    "event lacks TPM_ALG_SHA256 digest",
                    event_index,
                    record_offset,
                    record.pcr_index
                );
            }
            extend_pcr(replayed_pcrs, record.pcr_index, event_digest);
        }
        ++event_index;
    }

    if (reader.remaining() != 0U) {
        return make_error(
            VerificationStatus::EventLogTailSmuggling,
            "event log contains unparsed trailing bytes",
            event_index,
            reader.position()
        );
    }

    for (uint32_t pcr_index = 0U; pcr_index < kPcrCount; ++pcr_index) {
        if (!separator_seen[pcr_index]) {
            return make_error(
                VerificationStatus::MissingSeparator,
                "PCR does not contain an EV_SEPARATOR",
                event_index,
                reader.position(),
                pcr_index
            );
        }
    }

    for (uint32_t pcr_index = 0U; pcr_index < kPcrCount; ++pcr_index) {
        if (replayed_pcrs[pcr_index] != hardware_pcrs[pcr_index]) {
            return make_error(
                VerificationStatus::PcrReplayMismatch,
                "replayed PCR value does not match hardware snapshot",
                event_index,
                reader.position(),
                pcr_index
            );
        }
    }

    return make_error(VerificationStatus::Success, "success", event_index, reader.position());
}

VerificationResult verify_pfp2_event_log(
    const Bytes& event_log,
    const PcrSnapshot& hardware_pcrs,
    const TrustedDigestList& trusted_efi_digests
) {
    return verify_pfp2_event_log(event_log.data(), event_log.size(), hardware_pcrs, trusted_efi_digests);
}

const char* status_to_string(VerificationStatus status) noexcept {
    switch (status) {
        case VerificationStatus::Success:
            return "SUCCESS";
        case VerificationStatus::InvalidArgument:
            return "INVALID_ARGUMENT";
        case VerificationStatus::MalformedSpecId:
            return "MALFORMED_SPEC_ID";
        case VerificationStatus::UnsupportedAlgorithm:
            return "UNSUPPORTED_ALGORITHM";
        case VerificationStatus::DuplicateAlgorithm:
            return "DUPLICATE_ALGORITHM";
        case VerificationStatus::InvalidDigestSize:
            return "INVALID_DIGEST_SIZE";
        case VerificationStatus::VendorInfoOverflow:
            return "VENDOR_INFO_OVERFLOW";
        case VerificationStatus::MalformedEventLog:
            return "MALFORMED_EVENT_LOG";
        case VerificationStatus::AlgorithmSetMismatch:
            return "ALGORITHM_SET_MISMATCH";
        case VerificationStatus::EventLogTruncated:
            return "EVENTLOG_TRUNCATED";
        case VerificationStatus::EventLogTailSmuggling:
            return "EVENTLOG_TAIL_SMUGGLING";
        case VerificationStatus::PcrReplayMismatch:
            return "PCR_REPLAY_MISMATCH";
        case VerificationStatus::MissingSeparator:
            return "MISSING_SEPARATOR";
        case VerificationStatus::DuplicateSeparator:
            return "DUPLICATE_SEPARATOR";
        case VerificationStatus::InvalidSeparatorPayload:
            return "INVALID_SEPARATOR_PAYLOAD";
        case VerificationStatus::SeparatorDigestMismatch:
            return "SEPARATOR_DIGEST_MISMATCH";
        case VerificationStatus::MalformedUefiImage:
            return "MALFORMED_UEFI_IMAGE";
        case VerificationStatus::PostSeparatorDriverLoad:
            return "POST_SEPARATOR_DRIVER_LOAD";
        case VerificationStatus::UntrustedEfiDriverDigest:
            return "UNTRUSTED_EFI_DRIVER_DIGEST";
    }
    return "UNKNOWN_VERIFICATION_STATUS";
}

}  // namespace tcg_attestation
