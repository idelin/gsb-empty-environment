// SPDX-License-Identifier: MIT
//
// Command-line front-end for the jbd2 verification library.  Reads a raw
// JBD2 journal image file and prints an admission verdict.  This is also the
// reference integration pattern for an embedded scan service.
#include "jbd2/jbd2.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

struct Options {
    std::string image_path;
    jbd2::AuditPolicy policy;
    bool json_output = false;
    bool show_help = false;
};

bool parse_range(const std::string& text, jbd2::BlockRange& range) {
    const std::size_t colon = text.find(':');
    if (colon == std::string::npos || colon == 0 ||
        colon + 1 >= text.size()) {
        return false;
    }
    try {
        const uint64_t begin =
            static_cast<uint64_t>(std::stoull(text.substr(0, colon)));
        const uint64_t end =
            static_cast<uint64_t>(std::stoull(text.substr(colon + 1)));
        if (end <= begin) {
            return false;
        }
        range = jbd2::BlockRange{begin, end};
        return true;
    } catch (...) {
        return false;
    }
}

bool parse_u64(const std::string& text, uint64_t& value) {
    if (text.empty()) {
        return false;
    }
    std::size_t consumed = 0;
    try {
        unsigned long long parsed = std::stoull(text, &consumed, 10);
        if (consumed != text.size()) {
            return false;
        }
        value = static_cast<uint64_t>(parsed);
        return true;
    } catch (...) {
        return false;
    }
}

void print_usage(const char* program) {
    std::cout
        << "Usage: " << program
        << " <journal-image> [options]\n"
        << "\n"
        << "Verify a raw big-endian JBD2 (CSUM_V3/64BIT) journal image and\n"
        << "audit its replay targets before kernel mount replay.\n"
        "\n"
        << "Options:\n"
        << "  --fs-blocks N          Filesystem total block count (boundary check)\n"
        << "  --fs-block-size N      Outer ext4 block size (auto-protect sb backups)\n"
        << "  --blocks-per-group N  ext4 blocks-per-group (with --fs-block-size)\n"
        << "  --protect B:E         Extra read-only half-open block range [B,E)\n"
        << "                         (repeatable; boot block 0 is protected by default)\n"
        << "  --journal B:E         Journal physical extent [B,E) in fs block space\n"
        << "                         (repeatable; enables self-overwrite detection)\n"
        << "  --no-boot-protect     Do not implicitly protect block 0\n"
        << "  --json                Emit machine-readable JSON report\n"
        << "  -h, --help            Show this help\n"
        << "\n"
        << "Exit codes: 0 accepted, 1 verification/audit rejected, 2 usage/I/O error.\n";
}

std::vector<uint8_t> read_file(const std::string& path, bool& ok) {
    ok = false;
    std::ifstream file(path, std::ios::binary);
    if (!file.good()) {
        std::cerr << "error: cannot open image: " << path << "\n";
        return {};
    }
    file.seekg(0, std::ios::end);
    const std::streamoff size_signed = file.tellg();
    if (size_signed < 0) {
        std::cerr << "error: cannot determine image size: " << path << "\n";
        return {};
    }
    file.seekg(0, std::ios::beg);
    std::vector<uint8_t> data(static_cast<std::size_t>(size_signed));
    if (!data.empty()) {
        file.read(reinterpret_cast<char*>(data.data()), size_signed);
        if (!file.good()) {
            std::cerr << "error: failed reading image: " << path << "\n";
            return {};
        }
    }
    ok = true;
    return data;
}

std::string json_escape(const std::string& value) {
    std::string out;
    out.reserve(value.size() + 8);
    for (char ch : value) {
        switch (ch) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (static_cast<unsigned char>(ch) < 0x20) {
                char buffer[8];
                std::snprintf(buffer, sizeof(buffer), "\\u%04x",
                              static_cast<unsigned char>(ch));
                out += buffer;
            } else {
                out += ch;
            }
        }
    }
    return out;
}

std::string report_to_json(const jbd2::Report& report) {
    std::ostringstream json;
    json << "{\n";
    json << "  \"accepted\": " << (report.ok() ? "true" : "false") << ",\n";
    json << "  \"error\": \"" << jbd2::error_string(report.error) << "\",\n";
    json << "  \"error_code\": " << static_cast<int>(report.error) << ",\n";
    json << "  \"error_message\": \"" << json_escape(report.error_message)
         << "\",\n";
    json << "  \"error_block\": " << report.error_block << ",\n";
    json << "  \"blocksize\": " << report.superblock.blocksize << ",\n";
    json << "  \"maxlen\": " << report.superblock.maxlen << ",\n";
    json << "  \"first\": " << report.superblock.first << ",\n";
    json << "  \"start\": " << report.superblock.start << ",\n";
    json << "  \"sequence\": " << report.superblock.sequence << ",\n";
    json << "  \"transactions\": " << report.transactions.size() << ",\n";
    json << "  \"accepted_targets\": [";
    for (std::size_t i = 0; i < report.accepted_targets.size(); ++i) {
        if (i != 0) {
            json << ",";
        }
        json << "{\"block\":" << report.accepted_targets[i].block
             << ",\"sequence\":"
             << report.accepted_targets[i].transaction_sequence
             << ",\"escaped\":" << (report.accepted_targets[i].escaped
                                         ? "true"
                                         : "false")
             << "}";
    }
    json << "],\n";
    json << "  \"suppressed_targets\": [";
    for (std::size_t i = 0; i < report.suppressed_targets.size(); ++i) {
        if (i != 0) {
            json << ",";
        }
        json << "{\"block\":" << report.suppressed_targets[i].block
             << ",\"tx_sequence\":"
             << report.suppressed_targets[i].transaction_sequence
             << ",\"revoke_sequence\":"
             << report.suppressed_targets[i].revoke_sequence << "}";
    }
    json << "],\n";
    json << "  \"warnings\": [";
    for (std::size_t i = 0; i < report.warnings.size(); ++i) {
        if (i != 0) {
            json << ",";
        }
        json << "\"" << json_escape(report.warnings[i]) << "\"";
    }
    json << "]\n}\n";
    return json.str();
}

void print_human_report(const jbd2::Report& report) {
    const jbd2::SuperblockInfo& sb = report.superblock;
    std::cout << "JBD2 admission verdict: "
              << (report.ok() ? "ACCEPT" : "REJECT") << "\n";
    if (!report.ok()) {
        std::cout << "  error: [" << static_cast<int>(report.error) << "] "
                  << jbd2::error_string(report.error) << "\n";
        if (!report.error_message.empty()) {
            std::cout << "  detail: " << report.error_message << "\n";
        }
        if (report.error_block != 0 || report.error_offset != 0) {
            std::cout << "  location: journal block " << report.error_block
                      << " offset " << report.error_offset << "\n";
        }
    }

    if (sb.blocksize != 0) {
        std::cout << "superblock: magic=0x" << std::hex << sb.magic
                  << " type=" << std::dec << sb.block_type
                  << " blocksize=" << sb.blocksize
                  << " maxlen=" << sb.maxlen
                  << " first=" << sb.first << " start=" << sb.start
                  << " s_sequence=" << sb.sequence << "\n";
        std::cout << "  feature_incompat=0x" << std::hex
                  << sb.feature_incompat << " checksum_type="
                  << static_cast<unsigned>(sb.checksum_type) << std::dec
                  << "\n";
        std::cout << "  uuid=";
        for (std::size_t i = 0; i < sb.uuid.size(); ++i) {
            if (i == 4 || i == 6 || i == 8 || i == 10) {
                std::cout << "-";
            }
            static const char hex_digits[] = "0123456789abcdef";
            std::cout << hex_digits[(sb.uuid[i] >> 4) & 0xFu]
                      << hex_digits[sb.uuid[i] & 0xFu];
        }
        std::cout << "\n";
        if (sb.stored_superblock_checksum != sb.computed_superblock_checksum ||
            report.error == jbd2::Error::SuperblockChecksum) {
            std::cout << "  superblock crc: stored=0x" << std::hex
                      << sb.stored_superblock_checksum << " computed=0x"
                      << sb.computed_superblock_checksum << std::dec << "\n";
        }
    }

    std::cout << "transactions verified: " << report.transactions.size()
              << "\n";
    for (const jbd2::TransactionInfo& tx : report.transactions) {
        std::cout << "  tx seq=" << tx.sequence
                  << " desc_block=" << tx.descriptor_block
                  << " commit_block=" << tx.commit_block
                  << " tags=" << tx.tags.size();
        if (tx.has_revoke_block) {
            std::cout << " revoke_block=" << tx.revoke_block
                      << " revoke_records=" << tx.revokes.size();
        }
        std::cout << "\n";
        for (const jbd2::TagInfo& tag : tx.tags) {
            std::cout << "    tag#" << tag.tag_index
                      << " target_block=" << tag.target_block
                      << " flags=0x" << std::hex << tag.flags << std::dec;
            if (tag.escaped) {
                std::cout << " ESCAPE";
            }
            if (!tag.same_uuid) {
                std::cout << " inline-uuid";
            }
            if (tag.last_tag) {
                std::cout << " LAST";
            }
            std::cout << "\n";
        }
    }

    std::cout << "replay targets accepted after audit: "
              << report.accepted_targets.size() << "\n";
    for (const jbd2::AuditedTarget& target : report.accepted_targets) {
        std::cout << "  block=" << target.block
                  << " (tx " << target.transaction_sequence << ")";
        if (target.escaped) {
            std::cout << " [escape-restore]";
        }
        std::cout << "\n";
    }
    std::cout << "targets suppressed by later revokes: "
              << report.suppressed_targets.size() << "\n";
    for (const jbd2::SuppressedTarget& target : report.suppressed_targets) {
        std::cout << "  block=" << target.block << " (tx "
                  << target.transaction_sequence << " revoked by seq "
                  << target.revoke_sequence << ")\n";
    }
    for (const std::string& warning : report.warnings) {
        std::cout << "warning: " << warning << "\n";
    }
}

} // namespace

int main(int argc, char** argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        auto need_value = [&](const std::string& name) -> std::string {
            if (i + 1 >= argc) {
                std::cerr << "error: option " << name << " requires a value\n";
                std::exit(2);
            }
            return std::string(argv[++i]);
        };
        if (argument == "-h" || argument == "--help") {
            options.show_help = true;
        } else if (argument == "--json") {
            options.json_output = true;
        } else if (argument == "--no-boot-protect") {
            options.policy.protect_boot_block = false;
        } else if (argument == "--fs-blocks") {
            uint64_t total = 0;
            if (!parse_u64(need_value(argument), total)) {
                std::cerr << "error: invalid --fs-blocks value\n";
                return 2;
            }
            options.policy.fs_total_blocks = total;
        } else if (argument == "--fs-block-size") {
            uint64_t value = 0;
            if (!parse_u64(need_value(argument), value) || value > 0xFFFFFFFFu) {
                std::cerr << "error: invalid --fs-block-size value\n";
                return 2;
            }
            options.policy.fs_block_size = static_cast<uint32_t>(value);
        } else if (argument == "--blocks-per-group") {
            uint64_t value = 0;
            if (!parse_u64(need_value(argument), value) || value > 0xFFFFFFFFu) {
                std::cerr << "error: invalid --blocks-per-group value\n";
                return 2;
            }
            options.policy.blocks_per_group = static_cast<uint32_t>(value);
        } else if (argument == "--protect") {
            jbd2::BlockRange range;
            if (!parse_range(need_value(argument), range)) {
                std::cerr << "error: invalid --protect range, expected B:E\n";
                return 2;
            }
            options.policy.protected_ranges.push_back(range);
        } else if (argument == "--journal") {
            jbd2::BlockRange range;
            if (!parse_range(need_value(argument), range)) {
                std::cerr << "error: invalid --journal range, expected B:E\n";
                return 2;
            }
            options.policy.journal_ranges.push_back(range);
        } else if (!argument.empty() && argument[0] == '-') {
            std::cerr << "error: unknown option: " << argument << "\n";
            print_usage(argv[0]);
            return 2;
        } else if (options.image_path.empty()) {
            options.image_path = argument;
        } else {
            std::cerr << "error: unexpected positional argument: " << argument
                      << "\n";
            return 2;
        }
    }

    if (options.show_help || options.image_path.empty()) {
        print_usage(argv[0]);
        return options.show_help ? 0 : 2;
    }

    bool read_ok = false;
    std::vector<uint8_t> image = read_file(options.image_path, read_ok);
    if (!read_ok) {
        return 2;
    }

    jbd2::Report report =
        jbd2::verify_jbd2_image(image.data(), image.size(), options.policy);

    if (options.json_output) {
        std::cout << report_to_json(report);
    } else {
        print_human_report(report);
    }
    return report.ok() ? 0 : 1;
}
