#include "gsb/boot_guard.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

using gsb::Sha256Digest;
using gsb::Sha256;
using gsb::constant_time_equal;
using namespace gsb::boot_guard;

namespace {

int g_check_count = 0;
int g_failure_count = 0;

void check_true(bool condition,
                const char* expression,
                const char* file,
                int line) {
    ++g_check_count;
    if (!condition) {
        ++g_failure_count;
        std::cerr << "CHECK FAILED " << file << ':' << line << " (" << expression << ")\n";
    }
}

#define CHECK(condition) check_true((condition), #condition, __FILE__, __LINE__)

void print_report(const VerificationReport& report) {
    std::cerr << "  report valid=" << (report.valid ? "true" : "false")
              << " error=" << error_code_name(report.error) << '\n';
    for (const Issue& issue : report.issues) {
        std::cerr << "  issue " << error_code_name(issue.code) << ": " << issue.message << '\n';
    }
}

#define CHECK_OK(report)                                      \
    do {                                                      \
        if (!(report).valid) {                                 \
            print_report(report);                            \
        }                                                     \
        CHECK((report).valid);                                \
    } while (0)

void append_u8(std::vector<std::uint8_t>& buffer, std::uint8_t value) {
    buffer.push_back(value);
}

void append_u16_le(std::vector<std::uint8_t>& buffer, std::uint16_t value) {
    buffer.push_back(static_cast<std::uint8_t>(value & 0xffU));
    buffer.push_back(static_cast<std::uint8_t>((value >> 8) & 0xffU));
}

void append_u32_le(std::vector<std::uint8_t>& buffer, std::uint32_t value) {
    buffer.push_back(static_cast<std::uint8_t>(value & 0xffU));
    buffer.push_back(static_cast<std::uint8_t>((value >> 8) & 0xffU));
    buffer.push_back(static_cast<std::uint8_t>((value >> 16) & 0xffU));
    buffer.push_back(static_cast<std::uint8_t>((value >> 24) & 0xffU));
}

void write_u16_le(std::uint8_t* pointer, std::uint16_t value) {
    pointer[0] = static_cast<std::uint8_t>(value & 0xffU);
    pointer[1] = static_cast<std::uint8_t>((value >> 8) & 0xffU);
}

void write_u32_le(std::uint8_t* pointer, std::uint32_t value) {
    pointer[0] = static_cast<std::uint8_t>(value & 0xffU);
    pointer[1] = static_cast<std::uint8_t>((value >> 8) & 0xffU);
    pointer[2] = static_cast<std::uint8_t>((value >> 16) & 0xffU);
    pointer[3] = static_cast<std::uint8_t>((value >> 24) & 0xffU);
}

void write_u64_le(std::uint8_t* pointer, std::uint64_t value) {
    for (std::size_t index = 0; index < 8; ++index) {
        pointer[index] = static_cast<std::uint8_t>((value >> (8U * index)) & 0xffU);
    }
}

void append_tag(std::vector<std::uint8_t>& buffer, const char tag[4]) {
    buffer.insert(buffer.end(), tag, tag + 4);
}

void append_signature(std::vector<std::uint8_t>& buffer, const char signature[8]) {
    buffer.insert(buffer.end(), signature, signature + 8);
}

std::vector<std::uint8_t> make_test_key(const char* label) {
    std::vector<std::uint8_t> key(64);
    const std::size_t label_length = std::strlen(label);
    for (std::size_t index = 0; index < key.size(); ++index) {
        const std::uint8_t label_byte = static_cast<std::uint8_t>(label[index % label_length]);
        key[index] = static_cast<std::uint8_t>((static_cast<unsigned>(label_byte) +
                                                index * 7U) &
                                               0xffU);
    }
    return key;
}

std::vector<std::uint8_t> make_test_signature(const std::vector<std::uint8_t>& message) {
    const Sha256Digest digest = Sha256::hash(message);
    std::vector<std::uint8_t> signature(256, 0xa5U);
    std::copy(digest.begin(), digest.end(), signature.begin());
    return signature;
}

// Test double for the integrator-supplied RSA-PSS callback. A real pipeline passes
// a callback that performs RSA-PSS verification with the embedded public key.
bool test_pss_verify(const std::uint8_t* public_key,
                     std::size_t public_key_size,
                     const std::uint8_t* signed_message,
                     std::size_t signed_message_size,
                     const std::uint8_t* signature,
                     std::size_t signature_size,
                     void*) {
    if (public_key == nullptr || public_key_size != 64U || signed_message == nullptr ||
        signature == nullptr || signature_size != 256U) {
        return false;
    }
    const Sha256Digest expected_digest = Sha256::hash(signed_message, signed_message_size);
    if (std::memcmp(signature, expected_digest.data(), expected_digest.size()) != 0) {
        return false;
    }
    for (std::size_t index = expected_digest.size(); index < signature_size; ++index) {
        if (signature[index] != 0xa5U) {
            return false;
        }
    }
    return true;
}

bool failing_pss_verify(const std::uint8_t*,
                       std::size_t,
                       const std::uint8_t*,
                       std::size_t,
                       const std::uint8_t*,
                       std::size_t,
                       void*) {
    return false;
}

struct SegmentSpec {
    std::uint32_t base;
    std::uint32_t length;
    std::uint32_t flags = 0;
};

struct BuilderConfig {
    std::size_t image_size = 1U << 20;
    std::uint32_t km_svn = 2;
    std::uint32_t bpm_svn = 2;
    std::uint32_t km_id = 0x11223344U;
    std::uint32_t bpm_id = 0x44332211U;
    std::uint32_t policy_flags = kPolicyVerifiedBoot | kPolicyMeasuredBoot;
    std::uint32_t error_action = kPolicyActionEnforceShutdown;
    bool authorize_bpm_key = true;
    bool include_gap = false;
    bool exclude_reset_vector = false;
    bool overlapping_segments = false;
};

std::size_t round_up_16(std::size_t value) {
    return (value + 15U) & ~static_cast<std::size_t>(15U);
}

class FirmwareImageBuilder {
public:
    explicit FirmwareImageBuilder(BuilderConfig config = BuilderConfig{})
        : config_(config),
          image_(config.image_size, 0xffU),
          spi_base_(kFourGiB - static_cast<std::uint32_t>(config.image_size)),
          km_key_(make_test_key("KM-ROOT-KEY")),
          bpm_key_(make_test_key("BPM-POLICY-KEY")) {
        configure_segments();
        fill_code_regions();
    }

    std::vector<std::uint8_t> build() {
        place_startup_acm();

        const std::vector<std::uint8_t> key_manifest = build_key_manifest();
        write_at(km_offset_, key_manifest);

        const std::size_t bpm_size = bpm_total_size();
        write_fit_table_and_pointer(key_manifest.size(), bpm_size);
        write_reset_vector_marker();

        last_ibb_digest_ = compute_ibb_digest();
        const std::vector<std::uint8_t> policy_manifest =
            build_boot_policy_manifest(last_ibb_digest_);
        CHECK(policy_manifest.size() == bpm_size);
        write_at(bpm_offset_, policy_manifest);
        return image_;
    }

    std::size_t fit_offset() const noexcept { return fit_offset_; }
    std::size_t km_offset() const noexcept { return km_offset_; }
    std::size_t bpm_offset() const noexcept { return bpm_offset_; }
    std::uint64_t spi_base() const noexcept { return spi_base_; }
    const std::vector<SegmentSpec>& segments() const noexcept { return segments_; }
    Sha256Digest last_ibb_digest() const noexcept { return last_ibb_digest_; }

    std::size_t segment_image_offset(const SegmentSpec& segment) const {
        return static_cast<std::size_t>(static_cast<std::uint64_t>(segment.base) - spi_base_);
    }

private:
    void configure_segments() {
        if (config_.overlapping_segments) {
            segments_ = {
                {0xfff80000U, 0x00010000U, 0},
                {0xfff88000U, 0x00010000U, 0},
            };
        } else if (config_.exclude_reset_vector) {
            segments_ = {
                {0xfff80000U, 0x0007f000U, 0},
            };
        } else if (config_.include_gap) {
            segments_ = {
                {0xfff80000U, 0x00002000U, 0},
                {0xfff84000U, 0x0007c000U, 0},
            };
        } else {
            segments_ = {
                {0xfff80000U, 0x00008000U, 0},
                {0xfff88000U, 0x00078000U, 0},
            };
        }
    }

    void fill_code_regions() {
        for (std::size_t segment_index = 0; segment_index < segments_.size(); ++segment_index) {
            const SegmentSpec& segment = segments_[segment_index];
            const std::size_t offset = segment_image_offset(segment);
            for (std::size_t byte_index = 0; byte_index < segment.length; ++byte_index) {
                const std::size_t pattern =
                    0x40U + segment_index * 17U + (byte_index & 0xffU) + (byte_index >> 8);
                image_[offset + byte_index] = static_cast<std::uint8_t>(pattern & 0xffU);
            }
        }

        if (config_.include_gap) {
            const std::size_t gap_offset =
                static_cast<std::size_t>(0xfff82000U - static_cast<std::uint32_t>(spi_base_));
            std::fill(image_.data() + gap_offset,
                      image_.data() + gap_offset + 0x2000U,
                      static_cast<std::uint8_t>(0xc3U));
        }
    }

    void write_at(std::size_t offset, const std::vector<std::uint8_t>& bytes) {
        CHECK(offset + bytes.size() <= image_.size());
        std::copy(bytes.begin(), bytes.end(), image_.data() + offset);
    }

    void place_startup_acm() {
        std::vector<std::uint8_t> acm(acm_size_, 0xaaU);
        const char marker[] = "GSB-STARTUP-ACM";
        std::copy(marker, marker + sizeof(marker) - 1, acm.begin());
        for (std::size_t index = 16; index < acm.size(); ++index) {
            acm[index] = static_cast<std::uint8_t>((index * 13U) & 0xffU);
        }
        write_at(acm_offset_, acm);
    }

    std::vector<std::uint8_t> build_key_manifest() const {
        const std::size_t km_total_size =
            kKmHeaderSizeForTest + 32U + 4U + km_key_.size() + 4U + 256U;

        std::vector<std::uint8_t> body;
        body.reserve(km_total_size);
    append_signature(body, kKeyManifestSignature);
        append_u8(body, 1);
        append_u8(body, 0);
        append_u16_le(body, static_cast<std::uint16_t>(FitType::KeyManifest));
        append_u32_le(body, config_.km_svn);
        append_u32_le(body, config_.km_id);
        append_u32_le(body, static_cast<std::uint32_t>(km_total_size));
        append_u32_le(body, 1);
        append_u32_le(body, 32);

        Sha256Digest authorized_key_hash;
        if (config_.authorize_bpm_key) {
            authorized_key_hash = Sha256::hash(bpm_key_);
        } else {
            const std::vector<std::uint8_t> unauthorized_key =
                make_test_key("UNAUTHORIZED-BPM-KEY");
            authorized_key_hash = Sha256::hash(unauthorized_key);
        }
        body.insert(body.end(), authorized_key_hash.begin(), authorized_key_hash.end());

        const std::vector<std::uint8_t> signature = make_test_signature(body);
        std::vector<std::uint8_t> manifest = body;
        append_u32_le(manifest, static_cast<std::uint32_t>(km_key_.size()));
        manifest.insert(manifest.end(), km_key_.begin(), km_key_.end());
        append_u32_le(manifest, static_cast<std::uint32_t>(signature.size()));
        manifest.insert(manifest.end(), signature.begin(), signature.end());

        CHECK(manifest.size() == km_total_size);
        return manifest;
    }

    std::size_t bpm_total_size() const {
        const std::size_t ibbs_payload_size =
            kIbssFixedPayloadSizeForTest + segments_.size() * kSegmentWireSizeForTest;
        const std::size_t pmsg_payload_size = 4U + bpm_key_.size() + 4U + 256U;
        return kBpmHeaderSizeForTest + kElementHeaderSizeForTest + ibbs_payload_size +
               kElementHeaderSizeForTest + pmsg_payload_size;
    }

    std::vector<std::uint8_t> build_boot_policy_manifest(const Sha256Digest& ibb_digest) const {
        std::vector<std::uint8_t> signed_prefix;
        signed_prefix.reserve(bpm_total_size());

        append_signature(signed_prefix, kBootPolicySignature);
        append_tag(signed_prefix, kBpmHeaderTag);
        append_u8(signed_prefix, 1);
        append_u8(signed_prefix, 0);
        append_u16_le(signed_prefix, static_cast<std::uint16_t>(FitType::BootPolicyManifest));
        append_u32_le(signed_prefix, config_.bpm_svn);
        append_u32_le(signed_prefix, config_.bpm_id);
        append_u32_le(signed_prefix, static_cast<std::uint32_t>(bpm_total_size()));
        append_u32_le(signed_prefix, 0);

        append_tag(signed_prefix, kIbssTag);
        const std::uint32_t ibbs_payload_size = static_cast<std::uint32_t>(
            kIbssFixedPayloadSizeForTest + segments_.size() * kSegmentWireSizeForTest);
        append_u32_le(signed_prefix, ibbs_payload_size);
        append_u32_le(signed_prefix, 1);
        append_u32_le(signed_prefix, config_.policy_flags);
        append_u32_le(signed_prefix, config_.error_action);
        append_u32_le(signed_prefix, kHashAlgorithmSha256);
        signed_prefix.insert(signed_prefix.end(), ibb_digest.begin(), ibb_digest.end());
        append_u32_le(signed_prefix, static_cast<std::uint32_t>(segments_.size()));
        append_u32_le(signed_prefix, kSegmentWireSizeForTest);
        for (const SegmentSpec& segment : segments_) {
            append_u32_le(signed_prefix, segment.base);
            append_u32_le(signed_prefix, segment.length);
            append_u32_le(signed_prefix, segment.flags);
        }

        const std::vector<std::uint8_t> signature = make_test_signature(signed_prefix);
        std::vector<std::uint8_t> manifest = signed_prefix;
        append_tag(manifest, kPmsgTag);
        const std::uint32_t pmsg_payload_size =
            static_cast<std::uint32_t>(4U + bpm_key_.size() + 4U + signature.size());
        append_u32_le(manifest, pmsg_payload_size);
        append_u32_le(manifest, static_cast<std::uint32_t>(bpm_key_.size()));
        manifest.insert(manifest.end(), bpm_key_.begin(), bpm_key_.end());
        append_u32_le(manifest, static_cast<std::uint32_t>(signature.size()));
        manifest.insert(manifest.end(), signature.begin(), signature.end());
        return manifest;
    }

    void write_fit_table_and_pointer(std::size_t km_size, std::size_t bpm_size) {
        std::vector<std::uint8_t> fit(kFitEntrySize * 4U, 0);
        std::copy(kFitSignature, kFitSignature + 8, fit.begin());
        // FIT header Size is a 24-bit field at bytes 8..10 and counts 16-byte entries.
        fit[8] = 4;
        fit[9] = 0;
        fit[10] = 0;
        write_u16_le(fit.data() + 12, 0x0100U);
        fit[14] = static_cast<std::uint8_t>(FitType::Header);
        unsigned int header_sum = 0;
        for (std::size_t index = 0; index < 15; ++index) {
            header_sum += fit[index];
        }
        fit[15] = static_cast<std::uint8_t>((0x100U - (header_sum & 0xffU)) & 0xffU);

        write_fit_entry(fit, 1, spi_base_ + acm_offset_,
                        acm_size_ / kFitEntrySize, 0x0100U,
                        static_cast<std::uint8_t>(FitType::StartupAcm));
        write_fit_entry(fit, 2, spi_base_ + km_offset_,
                        round_up_16(km_size) / kFitEntrySize, 0x0100U,
                        static_cast<std::uint8_t>(FitType::KeyManifest));
        write_fit_entry(fit, 3, spi_base_ + bpm_offset_,
                        round_up_16(bpm_size) / kFitEntrySize, 0x0100U,
                        static_cast<std::uint8_t>(FitType::BootPolicyManifest));

        write_at(fit_offset_, fit);
        const std::size_t pointer_offset = image_.size() - 0x40U;
        write_u32_le(image_.data() + pointer_offset,
                     static_cast<std::uint32_t>(spi_base_ + fit_offset_));
    }

    void write_fit_entry(std::vector<std::uint8_t>& fit,
                         std::size_t index,
                         std::uint64_t address,
                         std::size_t size_units,
                         std::uint16_t version,
                         std::uint8_t type) {
        std::size_t offset = index * kFitEntrySize;
        write_u64_le(fit.data() + offset, address);
        fit[offset + 8] = static_cast<std::uint8_t>(size_units & 0xffU);
        fit[offset + 9] = static_cast<std::uint8_t>((size_units >> 8) & 0xffU);
        fit[offset + 10] = static_cast<std::uint8_t>((size_units >> 16) & 0xffU);
        fit[offset + 11] = 0;
        write_u16_le(fit.data() + offset + 12, version);
        fit[offset + 14] = type;
        fit[offset + 15] = 0;
    }

    void write_reset_vector_marker() {
        const std::size_t reset_offset = image_.size() - kResetVectorWindowSize;
        image_[reset_offset] = 0xeaU;
        image_[reset_offset + 1] = 0x00U;
        image_[reset_offset + 2] = 0x00U;
        image_[reset_offset + 3] = 0x00U;
    }

    Sha256Digest compute_ibb_digest() const {
        Sha256 hasher;
        for (const SegmentSpec& segment : segments_) {
            hasher.update(image_.data() + segment_image_offset(segment), segment.length);
        }
        return hasher.final_digest();
    }

    static constexpr std::size_t kKmHeaderSizeForTest = 32;
    static constexpr std::size_t kBpmHeaderSizeForTest = 32;
    static constexpr std::size_t kElementHeaderSizeForTest = 8;
    static constexpr std::size_t kIbssFixedPayloadSizeForTest = 56;
    static constexpr std::size_t kSegmentWireSizeForTest = 12;

    BuilderConfig config_;
    std::vector<std::uint8_t> image_;
    std::uint64_t spi_base_;
    std::vector<std::uint8_t> km_key_;
    std::vector<std::uint8_t> bpm_key_;
    std::vector<SegmentSpec> segments_;
    Sha256Digest last_ibb_digest_{};

    static constexpr std::size_t acm_offset_ = 0x1000;
    static constexpr std::size_t km_offset_ = 0x2000;
    static constexpr std::size_t bpm_offset_ = 0x3000;
    static constexpr std::size_t fit_offset_ = 0xe0000;
    static constexpr std::size_t acm_size_ = 128;
};

VerifyOptions test_options(std::uint32_t svn_floor = 2) {
    VerifyOptions options = VerifyOptions::WithPlatformSvnFloor(svn_floor);
    options.pss_verify = test_pss_verify;
    return options;
}

void test_sha256_known_vectors() {
    const Sha256Digest empty = Sha256::hash(nullptr, 0);
    const std::uint8_t expected_empty[32] = {
        0xe3, 0xb0, 0xc4, 0x42, 0x98, 0xfc, 0x1c, 0x14,
        0x9a, 0xfb, 0xf4, 0xc8, 0x99, 0x6f, 0xb9, 0x24,
        0x27, 0xae, 0x41, 0xe4, 0x64, 0x9b, 0x93, 0x4c,
        0xa4, 0x95, 0x99, 0x1b, 0x78, 0x52, 0xb8, 0x55};
    CHECK(std::memcmp(empty.data(), expected_empty, sizeof(expected_empty)) == 0);

    const std::string abc = "abc";
    const Sha256Digest abc_digest = Sha256::hash(
        reinterpret_cast<const std::uint8_t*>(abc.data()), abc.size());
    const std::uint8_t expected_abc[32] = {
        0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea,
        0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
        0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c,
        0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad};
    CHECK(std::memcmp(abc_digest.data(), expected_abc, sizeof(expected_abc)) == 0);

    const std::string two_block =
        "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    const Sha256Digest two_block_digest = Sha256::hash(
        reinterpret_cast<const std::uint8_t*>(two_block.data()), two_block.size());
    const std::uint8_t expected_two_block[32] = {
        0x24, 0x8d, 0x6a, 0x61, 0xd2, 0x06, 0x38, 0xb8,
        0xe5, 0xc0, 0x26, 0x93, 0x0c, 0x3e, 0x60, 0x39,
        0xa3, 0x3c, 0xe4, 0x59, 0x64, 0xff, 0x21, 0x67,
        0xf6, 0xec, 0xed, 0xd4, 0x19, 0xdb, 0x06, 0xc1};
    CHECK(two_block.size() == 56U);
    CHECK(std::memcmp(two_block_digest.data(), expected_two_block,
                      sizeof(expected_two_block)) == 0);

    Sha256 streaming;
    streaming.update(reinterpret_cast<const std::uint8_t*>("ab"), 2);
    streaming.update(reinterpret_cast<const std::uint8_t*>("c"), 1);
    const Sha256Digest streamed = streaming.final_digest();
    CHECK(constant_time_equal(streamed, abc_digest));
}

void test_compliant_image_passes() {
    FirmwareImageBuilder builder;
    const std::vector<std::uint8_t> image = builder.build();
    const VerificationReport report = verify_boot_guard_image(
        image.data(), image.size(), test_options(2));

    CHECK_OK(report);
    CHECK(report.error == ErrorCode::Ok);
    CHECK(report.fit_entries.size() == 4U);
    CHECK(report.key_manifest.svn == 2U);
    CHECK(report.key_manifest.id == 0x11223344U);
    CHECK(report.key_manifest.authorized_key_hashes.size() == 1U);
    CHECK(report.boot_policy.svn == 2U);
    CHECK(report.boot_policy.id == 0x44332211U);
    CHECK(report.boot_policy.policy_flags ==
          (kPolicyVerifiedBoot | kPolicyMeasuredBoot));
    CHECK(report.boot_policy.error_action == kPolicyActionEnforceShutdown);
    CHECK(report.boot_policy.segments.size() == 2U);
    CHECK(report.km_signature_verified);
    CHECK(report.bpm_signature_verified);
    CHECK(constant_time_equal(report.calculated_ibb_digest,
                              report.boot_policy.declared_ibb_digest));
    CHECK(constant_time_equal(report.calculated_ibb_digest, builder.last_ibb_digest()));
}

void test_svn_rollback_is_blocked() {
    BuilderConfig km_rollback_config;
    km_rollback_config.km_svn = 1;
    km_rollback_config.bpm_svn = 1;
    FirmwareImageBuilder km_rollback_builder(km_rollback_config);
    const std::vector<std::uint8_t> km_rollback_image = km_rollback_builder.build();
    const VerificationReport km_report = verify_boot_guard_image(
        km_rollback_image.data(), km_rollback_image.size(), test_options(2));
    CHECK(!km_report.valid);
    CHECK(km_report.error == ErrorCode::KmSvnRollback);

    const VerificationReport baseline_equal_report = verify_boot_guard_image(
        km_rollback_image.data(), km_rollback_image.size(), test_options(1));
    CHECK_OK(baseline_equal_report);

    BuilderConfig bpm_rollback_config;
    bpm_rollback_config.km_svn = 2;
    bpm_rollback_config.bpm_svn = 1;
    FirmwareImageBuilder bpm_rollback_builder(bpm_rollback_config);
    const std::vector<std::uint8_t> bpm_rollback_image = bpm_rollback_builder.build();
    const VerificationReport bpm_report = verify_boot_guard_image(
        bpm_rollback_image.data(), bpm_rollback_image.size(), test_options(2));
    CHECK(!bpm_report.valid);
    CHECK(bpm_report.error == ErrorCode::BpmSvnRollback);
}

void test_unauthorized_bpm_key_is_blocked() {
    BuilderConfig config;
    config.authorize_bpm_key = false;
    FirmwareImageBuilder builder(config);
    const std::vector<std::uint8_t> image = builder.build();
    const VerificationReport report = verify_boot_guard_image(
        image.data(), image.size(), test_options(2));
    CHECK(!report.valid);
    CHECK(report.error == ErrorCode::BpmKeyNotAuthorized);
}

void test_reset_vector_coverage_is_required() {
    BuilderConfig config;
    config.exclude_reset_vector = true;
    FirmwareImageBuilder builder(config);
    const std::vector<std::uint8_t> image = builder.build();
    const VerificationReport report = verify_boot_guard_image(
        image.data(), image.size(), test_options(2));
    CHECK(!report.valid);
    CHECK(report.error == ErrorCode::ResetVectorNotCovered);
}

void test_ibb_gap_between_segments_is_blocked() {
    BuilderConfig config;
    config.include_gap = true;
    FirmwareImageBuilder builder(config);
    const std::vector<std::uint8_t> image = builder.build();
    const VerificationReport report = verify_boot_guard_image(
        image.data(), image.size(), test_options(2));
    CHECK(!report.valid);
    CHECK(report.error == ErrorCode::IbbUncoveredGap);
}

void test_ibb_segment_tamper_is_detected() {
    FirmwareImageBuilder builder;
    std::vector<std::uint8_t> image = builder.build();
    const SegmentSpec& first_segment = builder.segments().front();
    const std::size_t tamper_offset =
        builder.segment_image_offset(first_segment) + 41U;
    image[tamper_offset] = static_cast<std::uint8_t>(image[tamper_offset] ^ 0x01U);

    const VerificationReport report = verify_boot_guard_image(
        image.data(), image.size(), test_options(2));
    CHECK(!report.valid);
    CHECK(report.error == ErrorCode::IbbDigestMismatch);
}

void test_fit_header_corruption_is_detected() {
    FirmwareImageBuilder builder;
    const std::vector<std::uint8_t> original = builder.build();

    std::vector<std::uint8_t> bad_signature = original;
    bad_signature[builder.fit_offset()] ^= 0x01U;
    const VerificationReport signature_report = verify_boot_guard_image(
        bad_signature.data(), bad_signature.size(), test_options(2));
    CHECK(!signature_report.valid);
    CHECK(signature_report.error == ErrorCode::FitSignatureInvalid);

    std::vector<std::uint8_t> bad_checksum = original;
    bad_checksum[builder.fit_offset() + 15U] ^= 0xffU;
    const VerificationReport checksum_report = verify_boot_guard_image(
        bad_checksum.data(), bad_checksum.size(), test_options(2));
    CHECK(!checksum_report.valid);
    CHECK(checksum_report.error == ErrorCode::FitChecksumInvalid);

    std::vector<std::uint8_t> bad_pointer = original;
    write_u32_le(bad_pointer.data() + bad_pointer.size() - 0x40U, 0x12345678U);
    const VerificationReport pointer_report = verify_boot_guard_image(
        bad_pointer.data(), bad_pointer.size(), test_options(2));
    CHECK(!pointer_report.valid);
    CHECK(pointer_report.error == ErrorCode::FitPointerOutOfRange);
}

void test_pss_callback_failure_is_blocked() {
    FirmwareImageBuilder builder;
    const std::vector<std::uint8_t> image = builder.build();
    VerifyOptions options = test_options(2);
    options.pss_verify = failing_pss_verify;
    const VerificationReport report = verify_boot_guard_image(
        image.data(), image.size(), options);
    CHECK(!report.valid);
    CHECK(report.error == ErrorCode::KmPssVerificationFailed);
}

void test_ibbs_policy_requirements() {
    BuilderConfig verified_only;
    verified_only.policy_flags = kPolicyVerifiedBoot;
    FirmwareImageBuilder verified_builder(verified_only);
    const std::vector<std::uint8_t> verified_image = verified_builder.build();
    const VerificationReport verified_report = verify_boot_guard_image(
        verified_image.data(), verified_image.size(), test_options(2));
    CHECK(!verified_report.valid);
    CHECK(verified_report.error == ErrorCode::BpmMeasuredBootDisabled);

    BuilderConfig measured_only;
    measured_only.policy_flags = kPolicyMeasuredBoot;
    FirmwareImageBuilder measured_builder(measured_only);
    const std::vector<std::uint8_t> measured_image = measured_builder.build();
    const VerificationReport measured_report = verify_boot_guard_image(
        measured_image.data(), measured_image.size(), test_options(2));
    CHECK(!measured_report.valid);
    CHECK(measured_report.error == ErrorCode::BpmVerifiedBootDisabled);

    BuilderConfig wrong_action;
    wrong_action.error_action = kPolicyActionHalt;
    FirmwareImageBuilder action_builder(wrong_action);
    const std::vector<std::uint8_t> action_image = action_builder.build();
    const VerificationReport action_report = verify_boot_guard_image(
        action_image.data(), action_image.size(), test_options(2));
    CHECK(!action_report.valid);
    CHECK(action_report.error == ErrorCode::BpmErrorActionInvalid);
}

void test_fit_component_overlap_is_blocked() {
    FirmwareImageBuilder builder;
    std::vector<std::uint8_t> image = builder.build();
    const std::size_t km_entry_offset = builder.fit_offset() + 2U * kFitEntrySize;
    write_u64_le(image.data() + km_entry_offset, builder.spi_base() + builder.bpm_offset());

    const VerificationReport report = verify_boot_guard_image(
        image.data(), image.size(), test_options(2));
    CHECK(!report.valid);
    CHECK(report.error == ErrorCode::FitEntryOverlap);
}

void test_ibb_segment_overlap_is_blocked() {
    BuilderConfig config;
    config.overlapping_segments = true;
    FirmwareImageBuilder builder(config);
    const std::vector<std::uint8_t> image = builder.build();
    const VerificationReport report = verify_boot_guard_image(
        image.data(), image.size(), test_options(2));
    CHECK(!report.valid);
    CHECK(report.error == ErrorCode::IbbSegmentOverlap);
}

}  // namespace

int main() {
    test_sha256_known_vectors();
    test_compliant_image_passes();
    test_svn_rollback_is_blocked();
    test_unauthorized_bpm_key_is_blocked();
    test_reset_vector_coverage_is_required();
    test_ibb_gap_between_segments_is_blocked();
    test_ibb_segment_tamper_is_detected();
    test_fit_header_corruption_is_detected();
    test_pss_callback_failure_is_blocked();
    test_ibbs_policy_requirements();
    test_fit_component_overlap_is_blocked();
    test_ibb_segment_overlap_is_blocked();

    std::cout << "\n" << g_check_count << " checks, " << g_failure_count << " failures\n";
    return g_failure_count == 0 ? 0 : 1;
}
