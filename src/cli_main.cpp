#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#include "jfsverify/verifier.hpp"

namespace {

void print_usage(const char* program) {
    std::cout
        << "jfsverify - IBM JFS forensic consistency verifier (C++17)\n\n"
        << "Usage: " << program << " <image> [options]\n\n"
        << "Options:\n"
        << "  --root <byte-offset>      Inline xtroot_t offset in the image "
           "(repeatable)\n"
        << "  --dmap <page-block>:<base-block>\n"
        << "                            DMap leaf page block and first covered "
           "block (repeatable)\n"
        << "  --dmap-words <n>         Bitmap u32 words per dmap (default 8)\n"
        << "  --dmap-levels <n>         Buddy stree levels (default 4)\n"
        << "  --block-size <n>          Fallback fs block size if SB invalid "
           "(default 4096)\n"
        << "  --primary-sb <off>        Primary superblock offset (default "
           "32768)\n"
        << "  --backup-sb <off>         Backup superblock offset (default "
           "61440)\n"
        << "  --no-backup               Do not require/compare backup "
           "superblock\n"
        << "  -h, --help                Show this help\n";
}

bool parse_u64(const std::string& text, std::uint64_t& value) {
    try {
        std::size_t consumed = 0;
        value = static_cast<std::uint64_t>(
            std::stoull(text, &consumed, text.rfind("0x", 0) == 0 ? 16 : 10));
        return consumed == text.size();
    } catch (...) {
        return false;
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        print_usage(argv[0]);
        return 2;
    }

    std::string image_path;
    jfsverify::VerificationPlan plan;
    std::uint32_t cli_dmap_words = 8;
    std::uint32_t cli_dmap_levels = 4;
    std::vector<std::string> args(argv + 1, argv + argc);

    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& arg = args[i];
        auto next_value = [&](const char* name) -> std::string {
            if (i + 1 >= args.size()) {
                std::cerr << "jfsverify: missing value for " << name << '\n';
                std::exit(2);
            }
            return args[++i];
        };

        if (arg == "-h" || arg == "--help") {
            print_usage(argv[0]);
            return 0;
        } else if (arg == "--root") {
            std::uint64_t offset = 0;
            if (!parse_u64(next_value("--root"), offset)) {
                std::cerr << "jfsverify: bad --root offset\n";
                return 2;
            }
            plan.trees.push_back(
                jfsverify::InodeTreeRef{0, static_cast<std::size_t>(offset)});
        } else if (arg == "--dmap") {
            const std::string spec = next_value("--dmap");
            const std::size_t colon = spec.find(':');
            if (colon == std::string::npos) {
                std::cerr << "jfsverify: --dmap expects <page-block>:<base-block>\n";
                return 2;
            }
            std::uint64_t page_block = 0;
            std::uint64_t base_block = 0;
            if (!parse_u64(spec.substr(0, colon), page_block) ||
                !parse_u64(spec.substr(colon + 1), base_block)) {
                std::cerr << "jfsverify: bad --dmap specification\n";
                return 2;
            }
            jfsverify::DmapRef ref;
            ref.page_block = page_block;
            ref.base_block = base_block;
            ref.geometry.words = cli_dmap_words;
            ref.geometry.levels = cli_dmap_levels;
            plan.dmaps.push_back(ref);
        } else if (arg == "--dmap-words") {
            std::uint64_t words = 0;
            if (!parse_u64(next_value("--dmap-words"), words)) {
                std::cerr << "jfsverify: bad --dmap-words\n";
                return 2;
            }
            cli_dmap_words = static_cast<std::uint32_t>(words);
            for (auto& dmap : plan.dmaps) {
                dmap.geometry.words = cli_dmap_words;
            }
        } else if (arg == "--dmap-levels") {
            std::uint64_t levels = 0;
            if (!parse_u64(next_value("--dmap-levels"), levels)) {
                std::cerr << "jfsverify: bad --dmap-levels\n";
                return 2;
            }
            cli_dmap_levels = static_cast<std::uint32_t>(levels);
            for (auto& dmap : plan.dmaps) {
                dmap.geometry.levels = cli_dmap_levels;
            }
        } else if (arg == "--block-size") {
            std::uint64_t size = 0;
            if (!parse_u64(next_value("--block-size"), size)) {
                std::cerr << "jfsverify: bad --block-size\n";
                return 2;
            }
            plan.fallback_block_size = static_cast<std::uint32_t>(size);
        } else if (arg == "--primary-sb") {
            std::uint64_t offset = 0;
            if (!parse_u64(next_value("--primary-sb"), offset)) {
                std::cerr << "jfsverify: bad --primary-sb offset\n";
                return 2;
            }
            plan.superblock.primary_offset = static_cast<std::size_t>(offset);
        } else if (arg == "--backup-sb") {
            std::uint64_t offset = 0;
            if (!parse_u64(next_value("--backup-sb"), offset)) {
                std::cerr << "jfsverify: bad --backup-sb offset\n";
                return 2;
            }
            plan.superblock.backup_offset = static_cast<std::size_t>(offset);
        } else if (arg == "--no-backup") {
            plan.superblock.require_backup = false;
        } else if (!arg.empty() && arg[0] != '-') {
            if (!image_path.empty()) {
                std::cerr << "jfsverify: unexpected positional argument: " << arg
                          << '\n';
                return 2;
            }
            image_path = arg;
        } else {
            std::cerr << "jfsverify: unknown argument: " << arg << '\n';
            print_usage(argv[0]);
            return 2;
        }
    }

    if (image_path.empty()) {
        std::cerr << "jfsverify: missing image path\n";
        print_usage(argv[0]);
        return 2;
    }

    // Apply global dmap geometry defaults to any dmap refs created before the
    // geometry flags (argument order independent for the common case).
    // (Geometry defaults are already 8/4; flags mutate existing refs.)

    jfsverify::Report report;
    std::string load_error;
    const bool ok =
        jfsverify::verify_image_file(image_path, plan, report, load_error);
    std::cout << report.format();
    std::cout << (ok ? "VERDICT: PASS\n" : "VERDICT: FAIL\n");
    return ok ? 0 : 1;
}
