#include "dwarf_line/elf.hpp"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

std::vector<std::uint8_t> read_binary_file(const std::string& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file.is_open()) {
        throw std::runtime_error("cannot open input file: " + path);
    }
    const std::streamoff length = file.tellg();
    if (length < 0) {
        throw std::runtime_error("cannot determine input file size: " + path);
    }
    std::vector<std::uint8_t> data(static_cast<std::size_t>(length));
    file.seekg(0, std::ios::beg);
    if (!file.read(reinterpret_cast<char*>(data.data()), length)) {
        throw std::runtime_error("failed to read input file: " + path);
    }
    return data;
}

const char* bool_text(bool value) {
    return value ? "true" : "false";
}

void print_row(const dwarf_line::LineRow& row) {
    std::printf(
        "  addr=0x%016llx op_index=%llu file=%llu line=%llu column=%llu "
        "isa=%llu discriminator=%llu stmt=%s bb=%s prologue=%s epilogue=%s end=%s\n",
        static_cast<unsigned long long>(row.address),
        static_cast<unsigned long long>(row.op_index),
        static_cast<unsigned long long>(row.file),
        static_cast<unsigned long long>(row.line),
        static_cast<unsigned long long>(row.column),
        static_cast<unsigned long long>(row.isa),
        static_cast<unsigned long long>(row.discriminator),
        bool_text(row.is_stmt), bool_text(row.basic_block),
        bool_text(row.prologue_end), bool_text(row.epilogue_begin),
        bool_text(row.end_sequence));
    std::printf("    source: %s\n", row.source_path.empty() ? "<unresolved>"
                                                            : row.source_path.c_str());
}

void print_lookup(const dwarf_line::DebugLine& debug_line, std::uint64_t address) {
    const auto result = debug_line.lookup(address);
    std::printf("lookup(0x%llx): ", static_cast<unsigned long long>(address));
    if (!result.has_value()) {
        std::printf("no mapping (hole or sequence boundary)\n");
        return;
    }
    std::printf("%s:%llu:%llu [0x%llx,0x%llx) op_index=%llu\n",
                result->row.source_path.empty() ? "<unresolved>"
                                                : result->row.source_path.c_str(),
                static_cast<unsigned long long>(result->row.line),
                static_cast<unsigned long long>(result->row.column),
                static_cast<unsigned long long>(result->range_begin),
                static_cast<unsigned long long>(result->range_end),
                static_cast<unsigned long long>(result->row.op_index));
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2 || argc > 3) {
        std::fprintf(stderr,
                     "Usage: %s <elf-or-raw-debug-line> [pc-address-hex]\n",
                     argv[0]);
        return 2;
    }

    try {
        const std::string path = argv[1];
        const std::vector<std::uint8_t> image = read_binary_file(path);
        dwarf_line::DebugLine debug_line;

        if (image.size() >= 4 && image[0] == 0x7F && image[1] == 'E' &&
            image[2] == 'L' && image[3] == 'F') {
            debug_line = dwarf_line::parse_elf_debug_line(image);
        } else {
            debug_line = dwarf_line::parse_debug_line(image);
        }

        std::printf("units=%zu mappings=%zu operation_points=%zu\n",
                    debug_line.units.size(), debug_line.mappings.size(),
                    debug_line.operation_index.size());
        for (std::size_t unit_index = 0; unit_index < debug_line.units.size();
             ++unit_index) {
            const dwarf_line::LineUnit& unit = debug_line.units[unit_index];
            const dwarf_line::LineHeader& header = unit.header;
            std::printf(
                "unit %zu: version=%u dwarf64=%s address_size=%u min_insn=%u "
                "max_ops=%u line_base=%d line_range=%u opcode_base=%u "
                "directories=%zu files=%zu sequences=%zu\n",
                unit_index, static_cast<unsigned>(header.version),
                bool_text(header.dwarf64), static_cast<unsigned>(header.address_size),
                static_cast<unsigned>(header.minimum_instruction_length),
                static_cast<unsigned>(header.maximum_operations_per_instruction),
                static_cast<int>(header.line_base),
                static_cast<unsigned>(header.line_range),
                static_cast<unsigned>(header.opcode_base),
                header.directories.size(), header.files.size(),
                unit.sequences.size());

            for (const dwarf_line::LineSequence& sequence : unit.sequences) {
                for (const dwarf_line::LineRow& row : sequence.rows) {
                    print_row(row);
                }
            }
        }

        if (argc == 3) {
            char* end = nullptr;
            const unsigned long long address = std::strtoull(argv[2], &end, 0);
            if (end == argv[2] || *end != '\0') {
                throw std::runtime_error("invalid PC address: " + std::string(argv[2]));
            }
            print_lookup(debug_line, static_cast<std::uint64_t>(address));
        }
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "dwarf-line-dump: %s\n", error.what());
        return 1;
    }
}
