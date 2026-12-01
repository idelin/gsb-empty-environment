// luks2_verify: command-line front-end for the luks2guard metadata security
// library. Reads a raw LUKS2 image/device prefix and prints a verification
// report. Exit status: 0 = accepted, 1 = rejected or unreadable image,
// 2 = bad command-line arguments.

#include "luks2_guard/luks2.hpp"

#include <cstdlib>
#include <iostream>
#include <string>

namespace {

void printUsage(std::ostream& out) {
    out <<
        "Usage: luks2_verify <image-file> [options]\n"
        "\n"
        "Verifies LUKS2 primary/backup binary headers, SHA-256 header checksums,\n"
        "strict JSON metadata, keyslot KDF/cipher policy and global physical\n"
        "offset non-overlap. Exits 0 when accepted, 1 when rejected.\n"
        "\n"
        "Options:\n"
        "  --volume-size <bytes>       Override total volume size for range audit\n"
        "                              (default: file size)\n"
        "  --min-argon2-time <n>       Minimum Argon2id time cost (default 4)\n"
        "  --min-argon2-memory-kib <n> Minimum Argon2id memory in KiB (default 262144)\n"
        "  --max-json-depth <n>        Strict JSON nesting limit (default 32)\n"
        "  -h, --help                  Show this help\n";
}

std::uint64_t parseUnsigned(const std::string& text, const char* option) {
    char* end = nullptr;
    const unsigned long long value = std::strtoull(text.c_str(), &end, 10);
    if (end == text.c_str() || *end != '\0') {
        std::cerr << "luks2_verify: invalid numeric value for " << option << ": "
                  << text << "\n";
        std::exit(2);
    }
    return static_cast<std::uint64_t>(value);
}

} // namespace

int main(int argc, char** argv) {
    std::string path;
    luks2guard::Policy policy;
    std::uint64_t volume_size_override = 0;

    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        auto requireValue = [&](const char* option) -> std::string {
            if (i + 1 >= argc) {
                std::cerr << "luks2_verify: option " << option << " requires a value\n";
                std::exit(2);
            }
            return std::string(argv[++i]);
        };

        if (argument == "-h" || argument == "--help") {
            printUsage(std::cout);
            return 0;
        }
        if (argument == "--volume-size") {
            volume_size_override = parseUnsigned(requireValue("--volume-size"),
                                                 "--volume-size");
        } else if (argument == "--min-argon2-time") {
            policy.argon2id_min_time = static_cast<std::uint32_t>(
                parseUnsigned(requireValue("--min-argon2-time"),
                              "--min-argon2-time"));
        } else if (argument == "--min-argon2-memory-kib") {
            policy.argon2id_min_memory_kib = parseUnsigned(
                requireValue("--min-argon2-memory-kib"), "--min-argon2-memory-kib");
        } else if (argument == "--max-json-depth") {
            policy.max_json_depth = static_cast<std::size_t>(
                parseUnsigned(requireValue("--max-json-depth"), "--max-json-depth"));
        } else if (!argument.empty() && argument[0] == '-') {
            std::cerr << "luks2_verify: unknown option '" << argument << "'\n";
            printUsage(std::cerr);
            return 2;
        } else if (path.empty()) {
            path = argument;
        } else {
            std::cerr << "luks2_verify: unexpected extra argument '" << argument << "'\n";
            return 2;
        }
    }

    if (path.empty()) {
        printUsage(std::cerr);
        return 2;
    }

    const luks2guard::VerifyResult result =
        luks2guard::verifyFile(path, policy, volume_size_override);
    std::cout << luks2guard::formatReport(result);
    return result.valid ? 0 : 1;
}
