#include "test_framework.hpp"

#include "xz_audit/xz_audit.hpp"

#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

#ifndef XZ_AUDIT_FIXTURE_DIR
#define XZ_AUDIT_FIXTURE_DIR "tests/fixtures"
#endif

using namespace xz_audit;

namespace {

std::vector<std::uint8_t> read_fixture(const std::string &name, bool &opened) {
    const std::string path =
        std::string(XZ_AUDIT_FIXTURE_DIR) + "/golden/" + name;
    std::ifstream file(path, std::ios::binary);
    opened = static_cast<bool>(file);
    return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(file)),
                                     std::istreambuf_iterator<char>());
}

void expect_golden(const std::string &name, std::uint32_t streams,
                   std::uint64_t uncompressed, std::uint8_t check) {
    bool opened = false;
    std::vector<std::uint8_t> data = read_fixture(name, opened);
    XZ_CHECK(opened);
    if (!opened) {
        std::printf("    missing fixture: %s\n", name.c_str());
        return;
    }
    const AuditResult r = audit_xz(data.data(), data.size());
    XZ_CHECK(r.ok);
    if (!r.ok) {
        std::printf("    %s rejected: code=%s msg=%s off=%zu\n", name.c_str(),
                    error_code_name(r.code), r.message.c_str(), r.error_offset);
    }
    XZ_CHECK_EQ(r.stream_count, streams);
    XZ_CHECK_EQ(r.total_uncompressed, uncompressed);
    if (streams == 1) {
        XZ_CHECK_EQ(r.streams[0].check_type, static_cast<unsigned>(check));
        XZ_CHECK_EQ(r.streams[0].block_count, 1u);
    }
}

} // namespace

XZ_TEST(golden_liblzma_single_streams) {
    expect_golden("golden_bsdtar_tar_crc64.xz", 1, 4096, 4);
    expect_golden("golden_crc32_zeros_200k.xz", 1, 200000, 1);
    expect_golden("golden_crc64_repeat.xz", 1, 18600, 4);
    expect_golden("golden_none_text.xz", 1, 74400, 0);
    expect_golden("golden_sha256_small.xz", 1, 4650, 10);
}

XZ_TEST(golden_liblzma_large_multi_chunk_lzma2) {
    // 3 MiB of highly patterned data forces multiple LZMA2 uncompressed-size
    // chunks inside one Block; the framing walker must stay in sync.
    expect_golden("golden_crc64_big_3m.xz", 1, 3u * 1024u * 1024u, 4);
}

XZ_TEST(golden_liblzma_concatenated_streams) {
    expect_golden("golden_multi_stream.xz", 2, 21000 + 32000, 0);
    expect_golden("golden_multi_stream_pad.xz", 2, 21000 + 32000, 0);

    bool opened = false;
    const auto data = read_fixture("golden_multi_stream.xz", opened);
    XZ_CHECK(opened);
    const AuditResult r = audit_xz(data.data(), data.size());
    XZ_CHECK(r.ok);
    XZ_CHECK_EQ(r.streams[0].check_type, 1u);
    XZ_CHECK_EQ(r.streams[1].check_type, 4u);
    XZ_CHECK_EQ(r.streams[0].total_uncompressed, 21000u);
    XZ_CHECK_EQ(r.streams[1].total_uncompressed, 32000u);
}

XZ_TEST(golden_files_pass_under_tight_but_sane_policy) {
    Limits limits;
    limits.max_block_expansion_ratio = 100000;
    limits.max_total_expansion_ratio = 100000;
    limits.max_block_uncompressed = 64ULL * 1024 * 1024;
    limits.max_total_uncompressed = 64ULL * 1024 * 1024;
    for (const std::string &name :
         {"golden_bsdtar_tar_crc64.xz", "golden_crc32_zeros_200k.xz",
          "golden_crc64_repeat.xz", "golden_none_text.xz",
          "golden_sha256_small.xz", "golden_crc64_big_3m.xz",
          "golden_multi_stream.xz", "golden_multi_stream_pad.xz"}) {
        bool opened = false;
        const auto data = read_fixture(name, opened);
        XZ_CHECK(opened);
        const AuditResult r = audit_xz(data.data(), data.size(), limits);
        XZ_CHECK(r.ok);
        if (!r.ok) {
            std::printf("    %s under policy: %s\n", name.c_str(),
                        error_code_name(r.code));
        }
    }
}
