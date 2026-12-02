// Zero-dependency unit tests for qcow2_security.
//
// The tests synthesize valid QCOW2 v2/v3 images in memory (big-endian layout,
// L1/L2 tables, refcount table/blocks) and a full set of adversarial images:
//   - /etc/passwd and traversal/protocol/NUL backing files
//   - backing descriptor out of bounds
//   - L1 entry pointing at the header / L1 / refcount metadata regions
//   - duplicate L2 tables, reserved bits, unaligned offsets
//   - shared data cluster with forged refcount=1
//   - active L2 table with declared refcount=0
//   - illegal cluster_bits, bad version/magic/crypt/refcount-order/header-length
//   - unknown incompatible feature bits
//   - compressed cluster descriptor out of bounds / reserved bits
//   - header extension length overflow / boundary crossing / missing end marker /
//     unknown extension / Backing File Format extension
//   - refcount table self-reference and out-of-range pointers

#include "qcow2_inspector.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

using namespace qcow2;

namespace testfw {

struct TestCase {
    const char* name;
    std::function<void()> fn;
};

std::vector<TestCase>& cases() {
    static std::vector<TestCase> registry;
    return registry;
}

int& failure_count() {
    static int count = 0;
    return count;
}

int& check_count() {
    static int count = 0;
    return count;
}

struct Registrar {
    Registrar(const char* name, std::function<void()> fn) {
        cases().push_back({name, std::move(fn)});
    }
};

}  // namespace testfw

#define TEST_CASE(name)                                                                         \
    static void name();                                                                         \
    static testfw::Registrar registrar_##name(#name, &name);                                    \
    static void name()

#define CHECK(cond)                                                                              \
    do {                                                                                        \
        ++testfw::check_count();                                                                \
        if (!(cond)) {                                                                          \
            ++testfw::failure_count();                                                          \
            std::cerr << "  CHECK failed at " << __FILE__ << ":" << __LINE__ << ": " #cond      \
                      << '\n';                                                                   \
        }                                                                                       \
    } while (0)

#define CHECK_EQ(a, b)                                                                           \
    do {                                                                                        \
        ++testfw::check_count();                                                                \
        const auto check_actual_ = (a);                                                        \
        const auto check_expected_ = (b);                                                       \
        if (!(check_actual_ == check_expected_)) {                                              \
            ++testfw::failure_count();                                                          \
            std::cerr << "  CHECK_EQ failed at " << __FILE__ << ":" << __LINE__ << ": " #a      \
                      << " (" << check_actual_ << ") != " #b << " (" << check_expected_ << ")\n"; \
        }                                                                                       \
    } while (0)

namespace {

constexpr uint64_t kFlagCopied = 1ULL << 63;
constexpr uint64_t kFlagCompressed = 1ULL << 62;
constexpr uint32_t kMagic = 0x514649fbU;

void putBe16(std::vector<uint8_t>& image, std::size_t offset, uint16_t value) {
    if (image.size() < offset + 2) image.resize(offset + 2, 0);
    image[offset] = static_cast<uint8_t>((value >> 8) & 0xFF);
    image[offset + 1] = static_cast<uint8_t>(value & 0xFF);
}

void putBe32(std::vector<uint8_t>& image, std::size_t offset, uint32_t value) {
    if (image.size() < offset + 4) image.resize(offset + 4, 0);
    image[offset] = static_cast<uint8_t>((value >> 24) & 0xFF);
    image[offset + 1] = static_cast<uint8_t>((value >> 16) & 0xFF);
    image[offset + 2] = static_cast<uint8_t>((value >> 8) & 0xFF);
    image[offset + 3] = static_cast<uint8_t>(value & 0xFF);
}

void putBe64(std::vector<uint8_t>& image, std::size_t offset, uint64_t value) {
    if (image.size() < offset + 8) image.resize(offset + 8, 0);
    for (int i = 0; i < 8; ++i) {
        image[offset + i] = static_cast<uint8_t>((value >> (56 - 8 * i)) & 0xFF);
    }
}

void putBytes(std::vector<uint8_t>& image, std::size_t offset, const void* data,
              std::size_t length) {
    if (image.size() < offset + length) image.resize(offset + length, 0);
    std::memcpy(image.data() + offset, data, length);
}

void putString(std::vector<uint8_t>& image, std::size_t offset, const std::string& value) {
    putBytes(image, offset, value.data(), value.size());
}

// Writes one refcount entry for cluster `cluster` in the block at rbOffset
// using the given refcount_order (entry width = 1 << order bits, MSB packed
// for sub-byte widths). The synthetic layout always uses refcount block slot 0.
void writeRefcountEntry(std::vector<uint8_t>& image, uint64_t rb_offset, uint32_t cb,
                        uint32_t refcount_order, uint64_t cluster, uint64_t value) {
    const uint64_t cluster_size = 1ULL << cb;
    const uint64_t entry_bits = 1ULL << refcount_order;
    const uint64_t entries_per_block = (cluster_size * 8) / entry_bits;
    const uint64_t index = cluster % entries_per_block;

    if (entry_bits >= 8) {
        const unsigned entry_bytes = static_cast<unsigned>(entry_bits / 8);
        const std::size_t offset = static_cast<std::size_t>(rb_offset + index * entry_bytes);
        for (unsigned i = 0; i < entry_bytes; ++i) {
            image[offset + i] =
                static_cast<uint8_t>((value >> (8 * (entry_bytes - 1 - i))) & 0xFF);
        }
        return;
    }

    for (unsigned bit = 0; bit < static_cast<unsigned>(entry_bits); ++bit) {
        const uint64_t stream_bit = index * entry_bits + bit;
        const std::size_t byte_offset = static_cast<std::size_t>(rb_offset + stream_bit / 8);
        const unsigned bit_in_byte = static_cast<unsigned>(stream_bit % 8);
        const bool set = ((value >> (entry_bits - 1 - bit)) & 1ULL) != 0;
        if (set) {
            image[byte_offset] |= static_cast<uint8_t>(1U << (7 - bit_in_byte));
        }
    }
}

// Builds a clean, internally consistent QCOW2 image with this layout:
//   cluster 0: header (+ optional END extension)
//   cluster 1: L1 table (l1_size entries; L1[0] -> L2 cluster 4)
//   cluster 2: refcount table (1 cluster; slot 0 -> refcount block cluster 3)
//   cluster 3: refcount block (counts for clusters 0..6 are all 1)
//   cluster 4: L2 table (L2[0] -> data cluster 5, L2[1] -> data cluster 6)
//   clusters 5..6: data clusters
std::vector<uint8_t> buildStandardImage(bool v3, uint32_t cluster_bits = 12,
                                        uint32_t refcount_order = 4,
                                        uint64_t virtual_size = 1ULL << 20,
                                        bool end_extension = true) {
    const uint64_t c = 1ULL << cluster_bits;
    std::vector<uint8_t> image;
    image.resize(static_cast<std::size_t>(7 * c), 0);

    putBe32(image, 0, kMagic);
    putBe32(image, 4, v3 ? 3U : 2U);
    putBe64(image, 8, 0);                    // backing_file_offset
    putBe32(image, 16, 0);                   // backing_file_size
    putBe32(image, 20, cluster_bits);
    putBe64(image, 24, virtual_size);
    putBe32(image, 32, 0);                   // crypt_method = none
    putBe32(image, 36, 1);                    // l1_size
    putBe64(image, 40, c);                   // l1_table_offset = cluster 1
    putBe64(image, 48, 2 * c);                // refcount_table_offset = cluster 2
    putBe32(image, 56, 1);                   // refcount_table_clusters
    putBe32(image, 60, 0);                   // nb_snapshots
    putBe64(image, 64, 0);                   // snapshots_offset

    if (v3) {
        putBe64(image, 72, 0);               // incompatible_features
        putBe64(image, 80, 0);               // compatible_features
        putBe64(image, 88, 0);               // autoclear_features
        putBe32(image, 96, refcount_order);
        putBe32(image, 100, 104);            // header_length
        if (end_extension) {
            putBe32(image, 104, 0);          // END extension type
            putBe32(image, 108, 0);           // END extension length
        }
    }

    // L1[0] -> L2 table at cluster 4.
    putBe64(image, c + 0, kFlagCopied | (4 * c));

    // Refcount table slot 0 -> refcount block at cluster 3.
    putBe64(image, 2 * c, 3 * c);

    // Declared refcounts: every metadata/data cluster 0..6 has refcount 1.
    for (uint64_t cluster = 0; cluster <= 6; ++cluster) {
        writeRefcountEntry(image, 3 * c, cluster_bits, refcount_order, cluster, 1);
    }

    // L2 entries: two standard data clusters.
    putBe64(image, 4 * c + 0, kFlagCopied | (5 * c));
    putBe64(image, 4 * c + 8, kFlagCopied | (6 * c));

    return image;
}

Qcow2Report inspectBytes(const std::vector<uint8_t>& image, Qcow2Policy policy = Qcow2Policy{}) {
    return Qcow2Inspector(policy).inspect(image);
}

const Qcow2Finding* requireCode(const Qcow2Report& report, Qcow2FindingCode code) {
    const Qcow2Finding* finding = report.find(code);
    if (finding == nullptr) {
        ++testfw::failure_count();
        std::cerr << "  expected finding " << Qcow2FindingCodeName(code)
                  << " but it was not emitted. Report:\n"
                  << report.summarize();
    } else {
        ++testfw::check_count();
    }
    return finding;
}

std::vector<uint8_t> withBackingFile(std::vector<uint8_t> image, const std::string& path,
                                     uint64_t offset = 256) {
    putBe64(image, 8, offset);
    putBe32(image, 16, static_cast<uint32_t>(path.size()));
    putString(image, static_cast<std::size_t>(offset), path);
    return image;
}

}  // namespace

// ---------------------------------------------------------------------------
// Valid images
// ---------------------------------------------------------------------------

TEST_CASE(valid_v2_image_is_accepted_and_clean) {
    std::vector<uint8_t> image = buildStandardImage(false);
    Qcow2Report report = inspectBytes(image);
    CHECK(report.parsed);
    CHECK(report.accepted());
    CHECK_EQ(report.header.version, 2U);
    CHECK_EQ(report.header.refcount_order, 4U);
    CHECK_EQ(report.header.cluster_size, 4096ULL);
    CHECK_EQ(report.findings.size(), 0U);
}

TEST_CASE(valid_v3_image_is_accepted_and_clean) {
    std::vector<uint8_t> image = buildStandardImage(true);
    Qcow2Report report = inspectBytes(image);
    CHECK(report.accepted());
    CHECK_EQ(report.header.version, 3U);
    CHECK_EQ(report.header.header_length, 104ULL);
    CHECK(report.end_marker_found);
    CHECK_EQ(report.extensions.size(), 1U);
    CHECK(report.extensions[0].end_marker);
    CHECK_EQ(report.findings.size(), 0U);
    CHECK_EQ(report.refcount_audit.mismatch_count, 0U);
}

TEST_CASE(valid_v3_refcount_order_6_64bit) {
    std::vector<uint8_t> image = buildStandardImage(true, 12, 6);
    Qcow2Report report = inspectBytes(image);
    CHECK(report.accepted());
    CHECK_EQ(report.findings.size(), 0U);
}

TEST_CASE(valid_v3_refcount_order_2_nibble_packed) {
    std::vector<uint8_t> image = buildStandardImage(true, 12, 2);
    Qcow2Report report = inspectBytes(image);
    CHECK(report.accepted());
    CHECK_EQ(report.findings.size(), 0U);
}

TEST_CASE(cluster_bits_boundary_values_9_and_21_accepted) {
    std::vector<uint8_t> small = buildStandardImage(true, 9, 4, 32768);
    Qcow2Report small_report = inspectBytes(small);
    CHECK(!small_report.has(Qcow2FindingCode::InvalidClusterBits));
    CHECK(small_report.accepted());

    std::vector<uint8_t> large = buildStandardImage(true, 21);
    Qcow2Report large_report = inspectBytes(large);
    CHECK(!large_report.has(Qcow2FindingCode::InvalidClusterBits));
    CHECK(large_report.accepted());
}

// ---------------------------------------------------------------------------
// Header strong validation
// ---------------------------------------------------------------------------

TEST_CASE(bad_magic_is_rejected) {
    std::vector<uint8_t> image(64, 0);
    putBe32(image, 0, 0x12345678U);
    Qcow2Report report = inspectBytes(image);
    CHECK(!report.accepted());
    requireCode(report, Qcow2FindingCode::BadMagic);
    CHECK(Qcow2Inspector::isQcow2(buildStandardImage(true)));
    CHECK(!Qcow2Inspector::isQcow2(image));
}

TEST_CASE(unsupported_version_is_rejected) {
    std::vector<uint8_t> image = buildStandardImage(true);
    putBe32(image, 4, 4);
    Qcow2Report report = inspectBytes(image);
    CHECK(!report.accepted());
    requireCode(report, Qcow2FindingCode::UnsupportedVersion);
}

TEST_CASE(truncated_header_is_rejected) {
    std::vector<uint8_t> tiny(3, 0);
    Qcow2Report tiny_report = inspectBytes(tiny);
    requireCode(tiny_report, Qcow2FindingCode::TruncatedImage);

    std::vector<uint8_t> short_header = buildStandardImage(true);
    short_header.resize(70);
    Qcow2Report short_report = inspectBytes(short_header);
    requireCode(short_report, Qcow2FindingCode::HeaderTruncated);
}

TEST_CASE(illegal_cluster_bits_are_rejected) {
    for (uint32_t bad : {8U, 22U, 0U, 31U}) {
        // Build a full standard image first so the header is complete, then
        // force the exact illegal cluster_bits value.
        std::vector<uint8_t> image = buildStandardImage(true);
        putBe32(image, 20, bad);
        Qcow2Report report = inspectBytes(image);
        CHECK(!report.accepted());
        const Qcow2Finding* finding =
            requireCode(report, Qcow2FindingCode::InvalidClusterBits);
        if (finding != nullptr) {
            CHECK_EQ(finding->actual, static_cast<uint64_t>(bad));
        }
    }
}

TEST_CASE(illegal_crypt_method_is_rejected) {
    std::vector<uint8_t> image = buildStandardImage(true);
    putBe32(image, 32, 9);
    Qcow2Report report = inspectBytes(image);
    requireCode(report, Qcow2FindingCode::InvalidCryptMethod);
    CHECK_EQ(report.count(Qcow2FindingCode::InvalidCryptMethod), 1U);
}

TEST_CASE(encryption_methods_are_info) {
    for (uint32_t method : {1U, 2U}) {
        std::vector<uint8_t> image = buildStandardImage(true);
        putBe32(image, 32, method);
        Qcow2Report report = inspectBytes(image);
        CHECK(report.accepted());  // encrypted metadata still structurally sound
        requireCode(report, Qcow2FindingCode::EncryptionPresent);
    }
}

TEST_CASE(illegal_refcount_order_is_rejected) {
    std::vector<uint8_t> image = buildStandardImage(true, 12, 7);
    Qcow2Report report = inspectBytes(image);
    requireCode(report, Qcow2FindingCode::InvalidRefcountOrder);
    CHECK(!report.accepted());
}

TEST_CASE(invalid_header_length_variants) {
    {
        std::vector<uint8_t> image = buildStandardImage(true);
        putBe32(image, 100, 100);
        Qcow2Report report = inspectBytes(image);
        requireCode(report, Qcow2FindingCode::InvalidHeaderLength);
    }
    {
        std::vector<uint8_t> image = buildStandardImage(true);
        putBe32(image, 100, 106);  // not 8-byte aligned
        Qcow2Report report = inspectBytes(image);
        requireCode(report, Qcow2FindingCode::InvalidHeaderLength);
    }
    {
        std::vector<uint8_t> image = buildStandardImage(true);
        putBe32(image, 100, 4104);  // > cluster size 4096
        Qcow2Report report = inspectBytes(image);
        const Qcow2Finding* finding =
            requireCode(report, Qcow2FindingCode::InvalidHeaderLength);
        CHECK(finding != nullptr);
        CHECK(report.find(finding->code) != nullptr);
    }
    // header_length == cluster size is legal (spans exactly cluster 0).
    {
        std::vector<uint8_t> image = buildStandardImage(true);
        putBe32(image, 100, 4096);
        Qcow2Report report = inspectBytes(image);
        CHECK(!report.has(Qcow2FindingCode::InvalidHeaderLength));
        CHECK(report.accepted());
    }
}

TEST_CASE(unknown_incompatible_feature_bits_are_rejected) {
    std::vector<uint8_t> image = buildStandardImage(true);
    putBe64(image, 72, 1ULL << 50);
    Qcow2Report report = inspectBytes(image);
    const Qcow2Finding* finding =
        requireCode(report, Qcow2FindingCode::UnknownIncompatibleFeature);
    CHECK(finding != nullptr);
    CHECK(!report.accepted());

    // Known CORRUPT bit is recognized but still blocks admission.
    std::vector<uint8_t> corrupt = buildStandardImage(true);
    putBe64(corrupt, 72, 1ULL << 1);
    Qcow2Report corrupt_report = inspectBytes(corrupt);
    requireCode(corrupt_report, Qcow2FindingCode::ImageMarkedCorrupt);
    CHECK(!corrupt_report.accepted());

    // Known DIRTY bit is informational and does not block a clean structure.
    std::vector<uint8_t> dirty = buildStandardImage(true);
    putBe64(dirty, 72, 1ULL << 0);
    Qcow2Report dirty_report = inspectBytes(dirty);
    requireCode(dirty_report, Qcow2FindingCode::DirtyBitSet);
    CHECK(dirty_report.accepted());
}

// ---------------------------------------------------------------------------
// Backing file attacks
// ---------------------------------------------------------------------------

TEST_CASE(backing_etc_passwd_is_blocked) {
    std::vector<uint8_t> image = withBackingFile(buildStandardImage(true), "/etc/passwd");
    Qcow2Report report = inspectBytes(image);
    const Qcow2Finding* finding = requireCode(report, Qcow2FindingCode::DangerousBackingFile);
    CHECK(finding != nullptr);
    CHECK_EQ(finding->severity, Qcow2Severity::Critical);
    CHECK(report.header.backing_file == "/etc/passwd");
    CHECK(finding->message.find("/etc/passwd") != std::string::npos);
    CHECK(!report.accepted());
    CHECK_EQ(report.exitCode(), 1);
}

TEST_CASE(backing_traversal_and_protocols_are_blocked) {
    const std::vector<std::string> evil = {
        "../etc/shadow",
        "../../root/.ssh/id_rsa",
        "nbd://10.0.0.1:10809/disk",
        "http://attacker.example/base.qcow2",
        "https://attacker.example/base.qcow2",
        "file:/etc/shadow",
        "ssh://host/path/disk.qcow2",
        "/etc/shadow",
    };
    for (const std::string& path : evil) {
        std::vector<uint8_t> image = withBackingFile(buildStandardImage(true), path);
        Qcow2Report report = inspectBytes(image);
        const Qcow2Finding* finding =
            requireCode(report, Qcow2FindingCode::DangerousBackingFile);
        CHECK(finding != nullptr);
        CHECK(finding->message.find(path.substr(0, 8)) != std::string::npos ||
              finding->message.find("risk indicator") != std::string::npos);
        CHECK(!report.accepted());
    }
}

TEST_CASE(backing_embedded_nul_is_blocked) {
    // Construct with explicit length so the embedded NUL is preserved (the
    // const-char* std::string constructor would stop at the first NUL).
    const std::string path("/etc/passwd\0tail", 16);
    std::vector<uint8_t> image = withBackingFile(buildStandardImage(true), path);
    Qcow2Report report = inspectBytes(image);
    const Qcow2Finding* finding =
        requireCode(report, Qcow2FindingCode::DangerousBackingFile);
    CHECK(finding != nullptr);
    CHECK_EQ(path.size(), 16U);
    CHECK(finding->message.find("NUL") != std::string::npos);
}

TEST_CASE(backing_descriptor_out_of_bounds) {
    std::vector<uint8_t> image = buildStandardImage(true);
    putBe64(image, 8, image.size());  // offset exactly at EOF
    putBe32(image, 16, 128);
    Qcow2Report report = inspectBytes(image);
    requireCode(report, Qcow2FindingCode::BackingFileOutOfBounds);
    CHECK(!report.has(Qcow2FindingCode::DangerousBackingFile));
    CHECK(!report.accepted());
}

TEST_CASE(relaxed_policy_allows_benign_relative_backing_but_still_blocks_attacks) {
    Qcow2Policy policy;
    policy.block_all_backing_files = false;

    std::vector<uint8_t> benign = withBackingFile(buildStandardImage(true), "base-images/ubuntu.qcow2");
    Qcow2Report benign_report = Qcow2Inspector(policy).inspect(benign);
    CHECK(!benign_report.has(Qcow2FindingCode::DangerousBackingFile));
    CHECK(benign_report.accepted());

    std::vector<uint8_t> evil = withBackingFile(buildStandardImage(true), "/etc/shadow");
    Qcow2Report evil_report = Qcow2Inspector(policy).inspect(evil);
    requireCode(evil_report, Qcow2FindingCode::DangerousBackingFile);
    CHECK(!evil_report.accepted());
}

// ---------------------------------------------------------------------------
// Header extensions
// ---------------------------------------------------------------------------

TEST_CASE(extension_length_overflow_is_detected) {
    std::vector<uint8_t> image = buildStandardImage(true);
    putBe32(image, 104, 0x41424344U);
    putBe32(image, 108, 0xFFFFFFFFU);
    Qcow2Report report = inspectBytes(image);
    requireCode(report, Qcow2FindingCode::HeaderExtensionLengthOverflow);
    CHECK(!report.accepted());
}

TEST_CASE(extension_crossing_cluster_boundary_is_detected) {
    std::vector<uint8_t> image = buildStandardImage(true);
    putBe32(image, 104, 0x11111111U);
    putBe32(image, 108, 4000);  // 104+8+4000 = 4112 > cluster size 4096
    Qcow2Report report = inspectBytes(image);
    requireCode(report, Qcow2FindingCode::HeaderExtensionBoundaryViolation);
    CHECK(!report.accepted());
}

TEST_CASE(extension_missing_end_marker_is_detected) {
    std::vector<uint8_t> image = buildStandardImage(true);
    putBe32(image, 104, 0x22222222U);
    putBe32(image, 108, 3984);  // TLV ends exactly at offset 4096
    Qcow2Report report = inspectBytes(image);
    requireCode(report, Qcow2FindingCode::HeaderExtensionMissingEndMarker);
    requireCode(report, Qcow2FindingCode::UnknownHeaderExtension);
    CHECK(!report.end_marker_found);
}

TEST_CASE(unknown_extension_is_flagged_but_medium) {
    std::vector<uint8_t> image = buildStandardImage(true);
    putBe32(image, 104, 0xDEADBEEFU);
    putBe32(image, 108, 0);
    putBe32(image, 112, 0);  // END marker right after the unknown TLV
    putBe32(image, 116, 0);
    Qcow2Report report = inspectBytes(image);
    const Qcow2Finding* finding = requireCode(report, Qcow2FindingCode::UnknownHeaderExtension);
    CHECK(finding != nullptr);
    CHECK_EQ(finding->severity, Qcow2Severity::Medium);
    CHECK(report.end_marker_found);
    CHECK(report.accepted());
}

TEST_CASE(backing_format_extension_is_blocked) {
    std::vector<uint8_t> image = buildStandardImage(true);
    putBe32(image, 104, 0xE2792ACAU);  // QCOW2_EXT_MAGIC_BACKING_FORMAT
    putBe32(image, 108, 4);
    putString(image, 112, "raw");
    putBe32(image, 120, 0);  // END marker
    putBe32(image, 124, 0);
    Qcow2Report report = inspectBytes(image);
    const Qcow2Finding* finding = requireCode(report, Qcow2FindingCode::BackingFormatExtension);
    CHECK(finding != nullptr);
    CHECK(finding->message.find("raw") != std::string::npos);
    CHECK(report.end_marker_found);
    CHECK(!report.accepted());
}

// ---------------------------------------------------------------------------
// L1 / L2 mapping table attacks
// ---------------------------------------------------------------------------

TEST_CASE(l1_size_too_small_is_detected) {
    std::vector<uint8_t> image = buildStandardImage(true);
    putBe64(image, 24, 1ULL << 40);  // 1 TiB virtual disk, l1_size stays 1
    Qcow2Report report = inspectBytes(image);
    const Qcow2Finding* finding = requireCode(report, Qcow2FindingCode::L1SizeTooSmall);
    CHECK(finding != nullptr);
    CHECK_EQ(finding->expected, 1ULL << 19);  // 2 MiB covered per L1 entry
    CHECK_EQ(finding->actual, 1U);
}

TEST_CASE(l1_table_offset_unaligned_and_in_header) {
    {
        std::vector<uint8_t> image = buildStandardImage(true);
        putBe64(image, 40, 4096 + 4);
        Qcow2Report report = inspectBytes(image);
        requireCode(report, Qcow2FindingCode::L1OffsetUnaligned);
        CHECK(!report.accepted());
    }
    {
        std::vector<uint8_t> image = buildStandardImage(true);
        putBe64(image, 40, 0);
        Qcow2Report report = inspectBytes(image);
        const Qcow2Finding* finding =
            requireCode(report, Qcow2FindingCode::L1OffsetInHeaderCluster);
        CHECK(finding != nullptr);
        CHECK_EQ(finding->cluster_index, 0ULL);
    }
}

TEST_CASE(l1_entry_pointing_to_header_cluster_is_blocked) {
    std::vector<uint8_t> image = buildStandardImage(true);
    putBe64(image, 4096, kFlagCopied);  // masked offset == 0 -> cluster 0
    Qcow2Report report = inspectBytes(image);
    const Qcow2Finding* finding =
        requireCode(report, Qcow2FindingCode::L1TargetOverlapsMetadata);
    CHECK(finding != nullptr);
    CHECK_EQ(finding->cluster_index, 0ULL);
    CHECK_EQ(finding->severity, Qcow2Severity::Critical);
}

TEST_CASE(l1_entry_pointing_to_l1_and_refcount_regions) {
    {
        std::vector<uint8_t> image = buildStandardImage(true);
        putBe64(image, 4096, kFlagCopied | 4096);  // cluster 1 = L1 table
        Qcow2Report report = inspectBytes(image);
        const Qcow2Finding* finding =
            requireCode(report, Qcow2FindingCode::L1TargetOverlapsMetadata);
        CHECK(finding != nullptr);
        CHECK_EQ(finding->cluster_index, 1ULL);
    }
    {
        std::vector<uint8_t> image = buildStandardImage(true);
        putBe64(image, 4096, kFlagCopied | 2 * 4096);  // cluster 2 = refcount table
        Qcow2Report report = inspectBytes(image);
        const Qcow2Finding* finding =
            requireCode(report, Qcow2FindingCode::L1TargetOverlapsMetadata);
        CHECK(finding != nullptr);
        CHECK_EQ(finding->cluster_index, 2ULL);
    }
}

TEST_CASE(duplicate_l2_table_is_detected) {
    std::vector<uint8_t> image = buildStandardImage(true);
    putBe32(image, 36, 2);  // l1_size = 2
    putBe64(image, 4096 + 8, kFlagCopied | 4 * 4096);  // L1[1] aliases L2 cluster 4
    Qcow2Report report = inspectBytes(image);
    const Qcow2Finding* finding = requireCode(report, Qcow2FindingCode::DuplicateL2Table);
    CHECK(finding != nullptr);
    CHECK_EQ(finding->cluster_index, 4ULL);
    // The shared L2 table is referenced twice but declared refcount is 1.
    requireCode(report, Qcow2FindingCode::RefcountSharedButOne);
}

TEST_CASE(l1_entry_reserved_bits_are_detected) {
    std::vector<uint8_t> image = buildStandardImage(true);
    putBe64(image, 4096, kFlagCopied | (1ULL << 60) | (4 * 4096));
    Qcow2Report report = inspectBytes(image);
    requireCode(report, Qcow2FindingCode::L1EntryReservedBits);
    CHECK(!report.accepted());
}

TEST_CASE(l1_entry_unaligned_offset_with_64k_clusters) {
    std::vector<uint8_t> image = buildStandardImage(true, 16);  // 64 KiB clusters
    const uint64_t c = 1ULL << 16;
    putBe64(image, c, kFlagCopied | (4 * c + 0x1000));
    Qcow2Report report = inspectBytes(image);
    requireCode(report, Qcow2FindingCode::L1EntryUnaligned);
}

TEST_CASE(l2_data_cluster_overlapping_metadata_is_detected) {
    std::vector<uint8_t> image = buildStandardImage(true);
    putBe64(image, 4 * 4096, kFlagCopied | 4096);  // L2[0] -> cluster 1 (L1 table)
    Qcow2Report report = inspectBytes(image);
    const Qcow2Finding* finding =
        requireCode(report, Qcow2FindingCode::DataClusterOverlapsMetadata);
    CHECK(finding != nullptr);
    CHECK_EQ(finding->cluster_index, 1ULL);
}

TEST_CASE(l2_unaligned_host_offset_with_64k_clusters) {
    std::vector<uint8_t> image = buildStandardImage(true, 16);
    const uint64_t c = 1ULL << 16;
    putBe64(image, 4 * c, kFlagCopied | (5 * c + 0x1000));
    Qcow2Report report = inspectBytes(image);
    requireCode(report, Qcow2FindingCode::L2ClusterUnaligned);
}

TEST_CASE(l2_entry_reserved_bits_are_detected) {
    std::vector<uint8_t> image = buildStandardImage(true);
    putBe64(image, 4 * 4096, kFlagCopied | (1ULL << 60) | (5 * 4096));
    Qcow2Report report = inspectBytes(image);
    requireCode(report, Qcow2FindingCode::L2EntryReservedBits);
}

TEST_CASE(compressed_cluster_out_of_bounds_is_detected) {
    std::vector<uint8_t> image = buildStandardImage(true);  // cb=12 -> x=58
    constexpr uint32_t cb = 12;
    constexpr uint32_t offset_bits = 62 - (cb - 8);  // 58
    const uint64_t host_offset = 6 * 4096;           // 0x6000
    const uint64_t extra_sectors = 15;               // 4-bit field max
    const uint64_t payload = host_offset | (extra_sectors << offset_bits);
    const uint64_t entry = kFlagCopied | kFlagCompressed | payload;
    putBe64(image, 4 * 4096, entry);
    Qcow2Report report = inspectBytes(image);
    const Qcow2Finding* finding =
        requireCode(report, Qcow2FindingCode::CompressedClusterOutOfBounds);
    CHECK(finding != nullptr);
    CHECK(finding->message.find("beyond file size") != std::string::npos);
    CHECK(!report.accepted());
}

TEST_CASE(compressed_descriptor_in_bounds_decodes_cleanly) {
    std::vector<uint8_t> image = buildStandardImage(true);
    constexpr uint32_t offset_bits = 58;
    const uint64_t host_offset = 5 * 4096;  // cluster 5, one sector span
    const uint64_t payload = host_offset | (0ULL << offset_bits);
    putBe64(image, 4 * 4096, kFlagCopied | kFlagCompressed | payload);
    Qcow2Report report = inspectBytes(image);
    CHECK(!report.has(Qcow2FindingCode::CompressedClusterOutOfBounds));
    CHECK(report.accepted());
}

TEST_CASE(compressed_descriptor_upper_reserved_bits_checked) {
    // cb=9 -> offset field is 61 bits and may reach bit 56+; spec requires
    // bits above 55 of the offset field to be zero.
    std::vector<uint8_t> image = buildStandardImage(true, 9, 4, 32768);
    const uint64_t host_offset = (1ULL << 56) | (5 * 512);
    const uint64_t entry = kFlagCopied | kFlagCompressed | host_offset;
    putBe64(image, 4 * 512, entry);
    Qcow2Report report = inspectBytes(image);
    requireCode(report, Qcow2FindingCode::CompressedDescriptorReservedBits);
    requireCode(report, Qcow2FindingCode::CompressedClusterOutOfBounds);
}

// ---------------------------------------------------------------------------
// Refcount cross audit
// ---------------------------------------------------------------------------

TEST_CASE(active_l2_table_with_declared_refcount_zero) {
    std::vector<uint8_t> image = buildStandardImage(true);
    putBe16(image, 3 * 4096 + 4 * 2, 0);  // refcount of L2 cluster 4 -> 0
    Qcow2Report report = inspectBytes(image);
    const Qcow2Finding* finding =
        requireCode(report, Qcow2FindingCode::RefcountActiveButZero);
    CHECK(finding != nullptr);
    CHECK_EQ(finding->cluster_index, 4ULL);
    CHECK_EQ(finding->expected, 1ULL);
    CHECK_EQ(finding->actual, 0ULL);
    CHECK_EQ(report.refcount_audit.active_zero_count, 1U);
    CHECK(!report.accepted());
}

TEST_CASE(shared_data_cluster_with_forged_refcount_one) {
    std::vector<uint8_t> image = buildStandardImage(true);
    // Both L2[0] and L2[1] map to host data cluster 5; declared refcount stays 1.
    putBe64(image, 4 * 4096 + 8, kFlagCopied | (5 * 4096));
    Qcow2Report report = inspectBytes(image);
    const Qcow2Finding* finding =
        requireCode(report, Qcow2FindingCode::RefcountSharedButOne);
    CHECK(finding != nullptr);
    CHECK_EQ(finding->cluster_index, 5ULL);
    CHECK_EQ(finding->expected, 2ULL);
    CHECK_EQ(finding->actual, 1ULL);
    CHECK_EQ(report.refcount_audit.shared_one_count, 1U);
    CHECK(!report.accepted());
}

TEST_CASE(refcount_table_entry_pointing_outside_file) {
    std::vector<uint8_t> image = buildStandardImage(true);
    putBe64(image, 2 * 4096, 0xfffffffffffff000ULL);  // aligned but far beyond EOF
    Qcow2Report report = inspectBytes(image);
    requireCode(report, Qcow2FindingCode::RefcountBlockOutOfBounds);
    CHECK(!report.accepted());
}

TEST_CASE(refcount_table_slot_beyond_table_is_detected) {
    std::vector<uint8_t> image = buildStandardImage(true);
    putBe32(image, 56, 0x1000);  // refcount_table_clusters = 4096
    Qcow2Report report = inspectBytes(image);
    requireCode(report, Qcow2FindingCode::RefcountTableEntryOutOfRange);
    requireCode(report, Qcow2FindingCode::RefcountTableOutOfBounds);
}

TEST_CASE(refcount_table_self_reference_is_detected) {
    std::vector<uint8_t> image = buildStandardImage(true);
    putBe64(image, 2 * 4096, 2 * 4096);  // RT slot 0 -> RT table cluster 2
    Qcow2Report report = inspectBytes(image);
    const Qcow2Finding* finding = requireCode(report, Qcow2FindingCode::RefcountSelfReference);
    CHECK(finding != nullptr);
    CHECK_EQ(finding->cluster_index, 2ULL);
    CHECK_EQ(finding->severity, Qcow2Severity::Critical);
}

TEST_CASE(refcount_block_overlapping_l1_is_detected) {
    std::vector<uint8_t> image = buildStandardImage(true);
    putBe64(image, 2 * 4096, 4096);  // RT slot 0 -> cluster 1 (L1 table)
    Qcow2Report report = inspectBytes(image);
    requireCode(report, Qcow2FindingCode::RefcountBlockOverlapsMetadata);
}

TEST_CASE(refcount_table_clusters_zero_is_rejected) {
    std::vector<uint8_t> image = buildStandardImage(true);
    putBe32(image, 56, 0);
    Qcow2Report report = inspectBytes(image);
    requireCode(report, Qcow2FindingCode::RefcountTableInvalid);
}

// ---------------------------------------------------------------------------
// File API
// ---------------------------------------------------------------------------

TEST_CASE(inspect_file_roundtrip_and_missing_file) {
    const std::string path = "qcow2_security_test_image.qcow2";
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        std::vector<uint8_t> image = buildStandardImage(true);
        out.write(reinterpret_cast<const char*>(image.data()),
                  static_cast<std::streamsize>(image.size()));
    }
    Qcow2Inspector inspector;
    Qcow2Report report = inspector.inspectFile(path);
    CHECK(report.accepted());
    CHECK_EQ(report.header.version, 3U);

    std::remove(path.c_str());

    Qcow2Report missing = inspector.inspectFile(path);
    requireCode(missing, Qcow2FindingCode::IoError);
    CHECK_EQ(missing.exitCode(), 2);
}

int main() {
    std::cout << "QCOW2 security inspector unit tests\n";
    for (const testfw::TestCase& test : testfw::cases()) {
        std::cout << "[ RUN  ] " << test.name << '\n';
        try {
            test.fn();
        } catch (const std::exception& ex) {
            ++testfw::failure_count();
            std::cerr << "  EXCEPTION in " << test.name << ": " << ex.what() << '\n';
        } catch (...) {
            ++testfw::failure_count();
            std::cerr << "  UNKNOWN EXCEPTION in " << test.name << '\n';
        }
    }
    std::cout << "\n==================================================\n";
    std::cout << testfw::cases().size() << " test cases, " << testfw::check_count()
              << " checks, " << testfw::failure_count() << " failures\n";
    return testfw::failure_count() == 0 ? 0 : 1;
}
