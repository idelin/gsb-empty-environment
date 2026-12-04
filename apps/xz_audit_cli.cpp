// xz-audit: command line front-end for the xz_audit library.
// Exit codes: 0 = all inputs accepted; 3 = one or more rejected;
//             2 = usage / I/O error.
#include "xz_audit/xz_audit.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

void print_usage(FILE *out, const char *argv0) {
    std::fprintf(out,
                 "Usage: %s [options] <file.xz> [file2.xz ...]\n"
                 "Pre-decompression structural + bomb audit for .xz containers.\n\n"
                 "Options:\n"
                 "  --max-input-bytes N        Reject inputs larger than N bytes\n"
                 "  --max-streams N            Maximum concatenated Streams (default 16)\n"
                 "  --no-multi-stream          Reject concatenated multi-stream files\n"
                 "  --max-block-uncompressed N Cap per-Block uncompressed bytes\n"
                 "  --max-total-uncompressed N Cap aggregate uncompressed bytes\n"
                 "  --max-block-ratio N        Per-Block expansion ratio cap (0=off)\n"
                 "  --max-total-ratio N        Aggregate expansion ratio cap (0=off)\n"
                 "  -h, --help                 Show this help\n",
                 argv0);
}

bool parse_u64(const char *text, std::uint64_t &value) {
    if (text == nullptr || *text == '\0') {
        return false;
    }
    char *end = nullptr;
    unsigned long long parsed = std::strtoull(text, &end, 10);
    if (end == text || *end != '\0') {
        return false;
    }
    value = static_cast<std::uint64_t>(parsed);
    return true;
}

void print_report(const std::string &path, const xz_audit::AuditResult &r) {
    std::printf("%s: %s\n", path.c_str(), r.ok ? "ACCEPT" : "REJECT");
    if (!r.ok) {
        std::printf("  code:   %s\n", xz_audit::error_code_name(r.code));
        std::printf("  offset: %zu\n", r.error_offset);
        std::printf("  reason: %s\n", r.message.c_str());
    }
    std::printf("  streams: %u  blocks:", r.stream_count);
    std::size_t blocks = 0;
    for (const auto &s : r.streams) {
        blocks += s.block_count;
    }
    std::printf(" %zu\n", blocks);
    std::printf("  uncompressed total: %llu bytes\n",
                static_cast<unsigned long long>(r.total_uncompressed));
    std::printf("  compressed data:     %llu bytes\n",
                static_cast<unsigned long long>(r.total_compressed_data));
    for (std::size_t i = 0; i < r.streams.size(); ++i) {
        const auto &s = r.streams[i];
        std::printf("  stream %zu: check=%u index=%llu blocks=%llu "
                    "uncompressed=%llu\n",
                    i, static_cast<unsigned>(s.check_type),
                    static_cast<unsigned long long>(s.index_size),
                    static_cast<unsigned long long>(s.block_count),
                    static_cast<unsigned long long>(s.total_uncompressed));
    }
}

} // namespace

int main(int argc, char **argv) {
    xz_audit::Limits limits;
    std::vector<std::string> files;

    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i];
        auto need_value = [&](const char *name) -> const char * {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "option %s requires a value\n", name);
                return nullptr;
            }
            return argv[++i];
        };
        if (std::strcmp(arg, "-h") == 0 || std::strcmp(arg, "--help") == 0) {
            print_usage(stdout, argv[0]);
            return 0;
        } else if (std::strcmp(arg, "--no-multi-stream") == 0) {
            limits.allow_concatenated_streams = false;
            limits.max_streams = 1;
        } else if (std::strcmp(arg, "--max-streams") == 0) {
            const char *v = need_value(arg);
            if (!v || !parse_u64(v, limits.max_streams)) return 2;
        } else if (std::strcmp(arg, "--max-input-bytes") == 0) {
            const char *v = need_value(arg);
            if (!v || !parse_u64(v, limits.max_input_bytes)) return 2;
        } else if (std::strcmp(arg, "--max-block-uncompressed") == 0) {
            const char *v = need_value(arg);
            if (!v || !parse_u64(v, limits.max_block_uncompressed)) return 2;
        } else if (std::strcmp(arg, "--max-total-uncompressed") == 0) {
            const char *v = need_value(arg);
            if (!v || !parse_u64(v, limits.max_total_uncompressed)) return 2;
        } else if (std::strcmp(arg, "--max-block-ratio") == 0) {
            const char *v = need_value(arg);
            if (!v || !parse_u64(v, limits.max_block_expansion_ratio)) return 2;
        } else if (std::strcmp(arg, "--max-total-ratio") == 0) {
            const char *v = need_value(arg);
            if (!v || !parse_u64(v, limits.max_total_expansion_ratio)) return 2;
        } else if (arg[0] == '-') {
            std::fprintf(stderr, "unknown option: %s\n", arg);
            print_usage(stderr, argv[0]);
            return 2;
        } else {
            files.emplace_back(arg);
        }
    }

    if (files.empty()) {
        print_usage(stderr, argv[0]);
        return 2;
    }

    int rejected = 0;
    int io_failed = 0;
    for (const auto &path : files) {
        xz_audit::AuditResult result = xz_audit::audit_file(path, limits);
        if (result.code == xz_audit::ErrorCode::IoError) {
            std::fprintf(stderr, "%s: %s\n", path.c_str(),
                         result.message.c_str());
            ++io_failed;
            continue;
        }
        print_report(path, result);
        if (!result.ok) {
            ++rejected;
        }
    }

    if (io_failed != 0) {
        return 2;
    }
    return rejected == 0 ? 0 : 3;
}
