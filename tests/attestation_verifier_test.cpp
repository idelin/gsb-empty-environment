#include "tcg_attestation/attestation_verifier.h"

#include <cstring>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

using tcg_attestation::Bytes;
using tcg_attestation::EV_EFI_BOOT_SERVICES_DRIVER;
using tcg_attestation::EV_EFI_BOOT_SERVICES_APPLICATION;
using tcg_attestation::EV_NO_ACTION;
using tcg_attestation::EV_SEPARATOR;
using tcg_attestation::PcrSnapshot;
using tcg_attestation::Sha256Digest;
using tcg_attestation::TPM_ALG_SHA1;
using tcg_attestation::TPM_ALG_SHA256;
using tcg_attestation::TPM_ALG_SHA384;
using tcg_attestation::TrustedDigestList;
using tcg_attestation::VerificationStatus;
using tcg_attestation::sha256;
using tcg_attestation::status_to_string;
using tcg_attestation::verify_pfp2_event_log;

namespace {

int g_failed_checks = 0;

void append_u8(Bytes& bytes, uint8_t value) {
    bytes.push_back(value);
}

void append_u16(Bytes& bytes, uint16_t value) {
    bytes.push_back(static_cast<uint8_t>(value & 0xffU));
    bytes.push_back(static_cast<uint8_t>((value >> 8U) & 0xffU));
}

void append_u32(Bytes& bytes, uint32_t value) {
    bytes.push_back(static_cast<uint8_t>(value & 0xffU));
    bytes.push_back(static_cast<uint8_t>((value >> 8U) & 0xffU));
    bytes.push_back(static_cast<uint8_t>((value >> 16U) & 0xffU));
    bytes.push_back(static_cast<uint8_t>((value >> 24U) & 0xffU));
}

void append_u64(Bytes& bytes, uint64_t value) {
    for (int shift = 0; shift < 64; shift += 8) {
        bytes.push_back(static_cast<uint8_t>((value >> shift) & 0xffU));
    }
}

void append_bytes(Bytes& bytes, const void* data, size_t size) {
    const auto* source = static_cast<const uint8_t*>(data);
    bytes.insert(bytes.end(), source, source + size);
}

Sha256Digest digest_from_seed(uint8_t seed) {
    return sha256(Bytes(32U, seed));
}

Bytes separator_payload(uint32_t value = 0U) {
    Bytes payload(4U, 0U);
    payload[0] = static_cast<uint8_t>(value & 0xffU);
    payload[1] = static_cast<uint8_t>((value >> 8U) & 0xffU);
    payload[2] = static_cast<uint8_t>((value >> 16U) & 0xffU);
    payload[3] = static_cast<uint8_t>((value >> 24U) & 0xffU);
    return payload;
}

Bytes image_event(uint32_t device_path_length = 8U) {
    Bytes event;
    append_u32(event, 0x100000U);
    append_u32(event, 0x2000U);
    append_u64(event, 0x200000U);
    append_u32(event, device_path_length);
    event.resize(32U, 0U);
    event.resize(32U + device_path_length, 0x7aU);
    return event;
}

Bytes spec_id(
    const std::vector<std::pair<uint16_t, uint16_t>>& algorithms = {{TPM_ALG_SHA256, 32U}},
    const Bytes& vendor_info = {}
) {
    Bytes payload;
    const char signature[16] = "Spec ID Event03";
    append_bytes(payload, signature, sizeof(signature));
    append_u8(payload, 2U);
    append_u8(payload, 0U);
    append_u8(payload, 2U);
    append_u8(payload, 0U);
    append_u8(payload, 0U);
    append_u16(payload, 0U);
    append_u16(payload, static_cast<uint16_t>(algorithms.size()));
    for (const auto& algorithm : algorithms) {
        append_u16(payload, algorithm.first);
        append_u16(payload, algorithm.second);
    }
    append_u32(payload, static_cast<uint32_t>(vendor_info.size()));
    append_bytes(payload, vendor_info.data(), vendor_info.size());

    Bytes record;
    append_u32(record, 0U);
    append_u32(record, EV_NO_ACTION);
    record.resize(record.size() + 20U, 0U);
    append_u32(record, static_cast<uint32_t>(payload.size()));
    append_bytes(record, payload.data(), payload.size());
    return record;
}

void append_event2(
    Bytes& log,
    uint32_t pcr_index,
    uint32_t event_type,
    const std::vector<std::pair<uint16_t, Bytes>>& digests,
    const Bytes& event
) {
    append_u32(log, pcr_index);
    append_u32(log, event_type);
    append_u32(log, static_cast<uint32_t>(digests.size()));
    for (const auto& digest_entry : digests) {
        append_u16(log, digest_entry.first);
        append_bytes(log, digest_entry.second.data(), digest_entry.second.size());
    }
    append_u32(log, static_cast<uint32_t>(event.size()));
    append_bytes(log, event.data(), event.size());
}

void append_event2(
    Bytes& log,
    uint32_t pcr_index,
    uint32_t event_type,
    const std::vector<std::pair<uint16_t, Sha256Digest>>& digests,
    const Bytes& event
) {
    std::vector<std::pair<uint16_t, Bytes>> byte_digests;
    byte_digests.reserve(digests.size());
    for (const auto& entry : digests) {
        Bytes digest(entry.second.begin(), entry.second.end());
        byte_digests.emplace_back(entry.first, std::move(digest));
    }
    append_event2(log, pcr_index, event_type, byte_digests, event);
}

struct TestLog {
    Bytes log;
    Sha256Digest driver_digest = digest_from_seed(1U);
};

Bytes make_digest_bytes(uint16_t algorithm_id, uint8_t seed) {
    if (algorithm_id == TPM_ALG_SHA1) {
        return Bytes(20U, seed);
    }
    if (algorithm_id == TPM_ALG_SHA384) {
        return Bytes(48U, seed);
    }
    Bytes digest(32U, seed);
    return digest;
}

TestLog make_valid_log() {
    TestLog result;
    result.log = spec_id();
    append_event2(
        result.log,
        2U,
        EV_EFI_BOOT_SERVICES_DRIVER,
        {{TPM_ALG_SHA256, result.driver_digest}},
        image_event()
    );
    append_event2(
        result.log,
        4U,
        EV_EFI_BOOT_SERVICES_APPLICATION,
        {{TPM_ALG_SHA256, result.driver_digest}},
        image_event()
    );

    const Bytes zero_separator = separator_payload(0U);
    const Sha256Digest separator_digest = sha256(zero_separator);
    for (uint32_t pcr_index = 0U; pcr_index < 8U; ++pcr_index) {
        append_event2(
            result.log,
            pcr_index,
            EV_SEPARATOR,
            {{TPM_ALG_SHA256, separator_digest}},
            zero_separator
        );
    }

    append_event2(
        result.log,
        1U,
        EV_NO_ACTION,
        {{TPM_ALG_SHA256, digest_from_seed(2U)}},
        Bytes{1U, 2U, 3U}
    );
    return result;
}

PcrSnapshot expected_valid_pcrs(const TestLog& test_log) {
    PcrSnapshot pcrs{};
    Bytes driver_extension;
    driver_extension.insert(driver_extension.end(), pcrs[2].begin(), pcrs[2].end());
    driver_extension.insert(driver_extension.end(), test_log.driver_digest.begin(), test_log.driver_digest.end());
    pcrs[2] = sha256(driver_extension);

    Bytes application_extension;
    application_extension.insert(application_extension.end(), pcrs[4].begin(), pcrs[4].end());
    application_extension.insert(application_extension.end(), test_log.driver_digest.begin(), test_log.driver_digest.end());
    pcrs[4] = sha256(application_extension);

    const Sha256Digest separator_digest = sha256(separator_payload(0U));
    for (uint32_t pcr_index = 0U; pcr_index < 8U; ++pcr_index) {
        Bytes separator_extension;
        separator_extension.insert(separator_extension.end(), pcrs[pcr_index].begin(), pcrs[pcr_index].end());
        separator_extension.insert(separator_extension.end(), separator_digest.begin(), separator_digest.end());
        pcrs[pcr_index] = sha256(separator_extension);
    }
    return pcrs;
}

void check_status(
    const std::string& name,
    const Bytes& log,
    const PcrSnapshot& pcrs,
    const TrustedDigestList& trusted,
    VerificationStatus expected
) {
    const auto result = verify_pfp2_event_log(log, pcrs, trusted);
    if (result.status != expected) {
        ++g_failed_checks;
        std::cerr << name << ": expected " << status_to_string(expected)
                  << ", got " << status_to_string(result.status)
                  << " (" << result.message << ")\n";
    }
}

void check_true(const std::string& name, bool condition) {
    if (!condition) {
        ++g_failed_checks;
        std::cerr << name << ": condition was false\n";
    }
}

}  // namespace

int main() {
    const TestLog valid = make_valid_log();
    const PcrSnapshot valid_pcrs = expected_valid_pcrs(valid);
    const TrustedDigestList trusted{valid.driver_digest};
    const size_t image_record_size = 12U + 2U + 32U + 4U + image_event().size();
    const size_t pre_separator_offset = spec_id().size() + (2U * image_record_size);
    check_status("valid complete PFP 2.0 log", valid.log, valid_pcrs, trusted, VerificationStatus::Success);

    TestLog digest_tamper = valid;
    const size_t driver_digest_offset = spec_id().size() + 14U;
    digest_tamper.log[driver_digest_offset] ^= 0x01U;
    Sha256Digest tampered_digest = valid.driver_digest;
    tampered_digest[0] ^= 0x01U;
    const TrustedDigestList tamper_whitelist{valid.driver_digest, tampered_digest};
    check_status("event digest tamper causes PCR mismatch", digest_tamper.log, valid_pcrs, tamper_whitelist, VerificationStatus::PcrReplayMismatch);

    TestLog tail_smuggling = valid;
    tail_smuggling.log.push_back(0x42U);
    check_status("tail smuggling", tail_smuggling.log, valid_pcrs, trusted, VerificationStatus::EventLogTailSmuggling);

    {
        PcrSnapshot wrong_if_no_action_extended = valid_pcrs;
        Bytes extension;
        extension.insert(extension.end(), wrong_if_no_action_extended[1].begin(), wrong_if_no_action_extended[1].end());
        extension.insert(extension.end(), digest_from_seed(2U).begin(), digest_from_seed(2U).end());
        wrong_if_no_action_extended[1] = sha256(extension);
        check_status(
            "EV_NO_ACTION must not extend PCR",
            valid.log,
            wrong_if_no_action_extended,
            trusted,
            VerificationStatus::PcrReplayMismatch
        );
    }

    {
        TestLog mutated_no_action = make_valid_log();
        mutated_no_action.log.back() ^= 0x01U;
        check_status(
            "EV_NO_ACTION payload is not part of PCR replay",
            mutated_no_action.log,
            valid_pcrs,
            trusted,
            VerificationStatus::Success
        );
    }

    {
        TestLog missing = make_valid_log();
        const size_t separator_record_size = 12U + 2U + 32U + 4U + separator_payload(0U).size();
        const size_t last_separator_start =
            pre_separator_offset + (7U * separator_record_size);
        missing.log.erase(
            missing.log.begin() + static_cast<std::ptrdiff_t>(last_separator_start),
            missing.log.begin() + static_cast<std::ptrdiff_t>(last_separator_start + separator_record_size)
        );
        check_status("missing separator", missing.log, PcrSnapshot{}, trusted, VerificationStatus::MissingSeparator);
    }

    {
        TestLog truncated = make_valid_log();
        truncated.log.resize(truncated.log.size() - 1U);
        check_status("truncated event log", truncated.log, valid_pcrs, trusted, VerificationStatus::EventLogTruncated);
    }

    {
        TestLog duplicate = make_valid_log();
        const Sha256Digest separator_digest = sha256(separator_payload(0U));
        append_event2(duplicate.log, 0U, EV_SEPARATOR, {{TPM_ALG_SHA256, separator_digest}}, separator_payload(0U));
        check_status("duplicate separator", duplicate.log, valid_pcrs, trusted, VerificationStatus::DuplicateSeparator);
    }

    {
        TestLog error_payload = make_valid_log();
        const size_t first_separator_event_offset = pre_separator_offset + 50U;
        const Bytes bad = separator_payload(0xffffffffU);
        std::memcpy(error_payload.log.data() + first_separator_event_offset, bad.data(), bad.size());
        check_status("0xffffffff separator payload", error_payload.log, valid_pcrs, trusted, VerificationStatus::InvalidSeparatorPayload);
    }

    {
        TestLog nonstandard = make_valid_log();
        const size_t separator_record_size = 12U + 2U + 32U + 4U + separator_payload(0U).size();
        const size_t fifth_separator_event_offset =
            pre_separator_offset + (4U * separator_record_size) + 50U;
        Bytes nonstandard_payload(5U, 0U);
        nonstandard_payload[0] = 0x01U;
        std::memcpy(
            nonstandard.log.data() + fifth_separator_event_offset,
            nonstandard_payload.data(),
            nonstandard_payload.size()
        );
        check_status("nonstandard separator payload", nonstandard.log, valid_pcrs, trusted, VerificationStatus::InvalidSeparatorPayload);
    }

    {
        TestLog separator_digest_tamper = make_valid_log();
        const size_t first_separator_digest_data =
            pre_separator_offset + 12U + 2U;
        separator_digest_tamper.log[first_separator_digest_data] ^= 0x01U;
        check_status(
            "separator digest tamper",
            separator_digest_tamper.log,
            valid_pcrs,
            trusted,
            VerificationStatus::SeparatorDigestMismatch
        );
    }

    {
        TestLog post_separator = make_valid_log();
        const size_t no_action_record_size = 12U + 2U + 32U + 4U + 3U;
        const size_t before_no_action = post_separator.log.size() - no_action_record_size;
        post_separator.log.resize(before_no_action);
        append_event2(
            post_separator.log,
            2U,
            EV_EFI_BOOT_SERVICES_DRIVER,
            {{TPM_ALG_SHA256, valid.driver_digest}},
            image_event()
        );
        check_status("post separator driver load", post_separator.log, valid_pcrs, trusted, VerificationStatus::PostSeparatorDriverLoad);
    }

    check_status("untrusted driver digest", valid.log, valid_pcrs, TrustedDigestList{}, VerificationStatus::UntrustedEfiDriverDigest);

    {
        TestLog malformed_image = make_valid_log();
        const Bytes short_image(24U, 0U);
        const size_t driver_event_size_offset = spec_id().size() + 12U + 2U + 32U;
        malformed_image.log.resize(driver_event_size_offset);
        append_u32(malformed_image.log, static_cast<uint32_t>(short_image.size()));
        append_bytes(malformed_image.log, short_image.data(), short_image.size());
        check_status("malformed UEFI image", malformed_image.log, valid_pcrs, trusted, VerificationStatus::MalformedUefiImage);
    }

    {
        TestLog zero_length_image = make_valid_log();
        const size_t image_length_offset = spec_id().size() + 12U + 2U + 32U + 4U + 4U;
        zero_length_image.log[image_length_offset] = 0U;
        zero_length_image.log[image_length_offset + 1U] = 0U;
        zero_length_image.log[image_length_offset + 2U] = 0U;
        zero_length_image.log[image_length_offset + 3U] = 0U;
        check_status("zero-length UEFI image", zero_length_image.log, valid_pcrs, trusted, VerificationStatus::MalformedUefiImage);
    }

    check_status("invalid sha256 digest size", spec_id({{TPM_ALG_SHA256, 31U}}), PcrSnapshot{}, trusted, VerificationStatus::InvalidDigestSize);
    check_status("duplicate Spec ID algorithm", spec_id({{TPM_ALG_SHA256, 32U}, {TPM_ALG_SHA256, 32U}}), PcrSnapshot{}, trusted, VerificationStatus::DuplicateAlgorithm);

    {
        Bytes bad_signature = spec_id();
        bad_signature[32U] ^= 0x01U;
        check_status("invalid Spec ID signature", bad_signature, PcrSnapshot{}, trusted, VerificationStatus::MalformedSpecId);
    }

    {
        Bytes wrong_first_record = spec_id();
        wrong_first_record[0U] = 0x01U;
        check_status("Spec ID must use PCR 0", wrong_first_record, PcrSnapshot{}, trusted, VerificationStatus::MalformedSpecId);
    }

    {
        Bytes vendor_overflow = spec_id();
        const size_t vendor_size_field = spec_id().size() - 4U;
        vendor_overflow[vendor_size_field] = 0x01U;
        check_status("vendor info overflow", vendor_overflow, PcrSnapshot{}, trusted, VerificationStatus::VendorInfoOverflow);
    }

    {
        Bytes algorithm_mismatch = make_valid_log().log;
        const size_t event_digest_count = spec_id().size() + 8U;
        algorithm_mismatch[event_digest_count] = 0x02U;
        check_status("event algorithm set mismatch", algorithm_mismatch, valid_pcrs, trusted, VerificationStatus::AlgorithmSetMismatch);
    }

    {
        Bytes multi_algorithm_log = spec_id({{TPM_ALG_SHA384, 48U}, {TPM_ALG_SHA256, 32U}, {TPM_ALG_SHA1, 20U}});
        check_status("crypto agile algorithm support without events", multi_algorithm_log, PcrSnapshot{}, trusted, VerificationStatus::MissingSeparator);
    }

    {
        TestLog multi = make_valid_log();
        multi.log = spec_id({{TPM_ALG_SHA384, 48U}, {TPM_ALG_SHA256, 32U}, {TPM_ALG_SHA1, 20U}});
        const Bytes sha384_digest = make_digest_bytes(TPM_ALG_SHA384, 3U);
        const Bytes sha1_digest = make_digest_bytes(TPM_ALG_SHA1, 4U);
        append_event2(
            multi.log,
            2U,
            EV_EFI_BOOT_SERVICES_DRIVER,
            {
                {TPM_ALG_SHA384, sha384_digest},
                {TPM_ALG_SHA256, Bytes(multi.driver_digest.begin(), multi.driver_digest.end())},
                {TPM_ALG_SHA1, sha1_digest}
            },
            image_event()
        );
        append_event2(
            multi.log,
            4U,
            EV_EFI_BOOT_SERVICES_APPLICATION,
            {
                {TPM_ALG_SHA384, sha384_digest},
                {TPM_ALG_SHA256, Bytes(multi.driver_digest.begin(), multi.driver_digest.end())},
                {TPM_ALG_SHA1, sha1_digest}
            },
            image_event()
        );
        const Bytes zero_separator = separator_payload(0U);
        const Sha256Digest separator_digest = sha256(zero_separator);
        for (uint32_t pcr_index = 0U; pcr_index < 8U; ++pcr_index) {
            const Bytes separator_sha384 = make_digest_bytes(TPM_ALG_SHA384, 5U);
            const Bytes separator_sha1 = make_digest_bytes(TPM_ALG_SHA1, 6U);
            append_event2(
                multi.log,
                pcr_index,
                EV_SEPARATOR,
                {
                    {TPM_ALG_SHA384, separator_sha384},
                    {TPM_ALG_SHA256, Bytes(separator_digest.begin(), separator_digest.end())},
                    {TPM_ALG_SHA1, separator_sha1}
                },
                zero_separator
            );
        }
        check_status(
            "full crypto agile event digest sets",
            multi.log,
            expected_valid_pcrs(multi),
            trusted,
            VerificationStatus::Success
        );
    }

    {
        const Sha256Digest empty_sha256 = {
            0xe3U, 0xb0U, 0xc4U, 0x42U, 0x98U, 0xfcU, 0x1cU, 0x14U,
            0x9aU, 0xfbU, 0xf4U, 0xc8U, 0x99U, 0x6fU, 0xb9U, 0x24U,
            0x27U, 0xaeU, 0x41U, 0xe4U, 0x64U, 0x9bU, 0x93U, 0x4cU,
            0xa4U, 0x95U, 0x99U, 0x1bU, 0x78U, 0x52U, 0xb8U, 0x55U
        };
        check_true("FIPS SHA-256 empty input vector", sha256(Bytes{}) == empty_sha256);
    }

    if (g_failed_checks == 0) {
        std::cout << "all attestation verifier tests passed\n";
        return 0;
    }
    std::cout << g_failed_checks << " attestation verifier test(s) failed\n";
    return 1;
}
