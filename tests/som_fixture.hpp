// Deterministic SOM fixture builder for the somgate test suite.
//
// It emits a canonical big-endian SOM container following the wire layout
// used by the library (and by binutils/Ghidra/HP-UX a.out(4)). The valid
// image is internally consistent; attack variants are produced by field
// mutations or by the dedicated overlapping-slice configuration.

#pragma once

#include "somgate/som_gate.hpp"
#include "som_layout.hpp"

#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace somgate_test {

using namespace somgate::layout;

inline void put_be16(std::vector<std::uint8_t>& buffer, std::size_t offset,
                     std::uint16_t value) {
    buffer[offset + 0] = static_cast<std::uint8_t>(value >> 8);
    buffer[offset + 1] = static_cast<std::uint8_t>(value & 0xFFu);
}

inline void put_be32(std::vector<std::uint8_t>& buffer, std::size_t offset,
                     std::uint32_t value) {
    buffer[offset + 0] = static_cast<std::uint8_t>(value >> 24);
    buffer[offset + 1] = static_cast<std::uint8_t>(value >> 16);
    buffer[offset + 2] = static_cast<std::uint8_t>(value >> 8);
    buffer[offset + 3] = static_cast<std::uint8_t>(value & 0xFFu);
}

inline std::uint32_t get_be32(const std::vector<std::uint8_t>& buffer,
                              std::size_t offset) {
    return (static_cast<std::uint32_t>(buffer[offset + 0]) << 24) |
           (static_cast<std::uint32_t>(buffer[offset + 1]) << 16) |
           (static_cast<std::uint32_t>(buffer[offset + 2]) << 8) |
           static_cast<std::uint32_t>(buffer[offset + 3]);
}

class StringTableBuilder {
public:
    std::uint32_t add(const std::string& value) {
        const std::uint32_t offset = static_cast<std::uint32_t>(bytes_.size());
        offsets_[value] = offset;
        bytes_.insert(bytes_.end(), value.begin(), value.end());
        bytes_.push_back(0);
        return offset;
    }

    std::uint32_t offset_of(const std::string& value) const {
        return offsets_.at(value);
    }

    const std::vector<std::uint8_t>& bytes() const { return bytes_; }
    std::uint32_t size() const { return static_cast<std::uint32_t>(bytes_.size()); }

private:
    std::vector<std::uint8_t> bytes_;
    std::unordered_map<std::string, std::uint32_t> offsets_;
};

class ImageWriter {
public:
    explicit ImageWriter(std::size_t reserve_bytes = 4096) {
        buffer_.reserve(reserve_bytes);
    }

    std::size_t size() const { return buffer_.size(); }
    const std::vector<std::uint8_t>& buffer() const { return buffer_; }
    std::vector<std::uint8_t> take() { return std::move(buffer_); }

    std::size_t append_zeros(std::size_t count) {
        const std::size_t offset = buffer_.size();
        buffer_.insert(buffer_.end(), count, 0);
        return offset;
    }

    std::size_t append_bytes(const std::vector<std::uint8_t>& bytes) {
        const std::size_t offset = buffer_.size();
        buffer_.insert(buffer_.end(), bytes.begin(), bytes.end());
        return offset;
    }

    std::size_t append_u32(std::uint32_t value) {
        const std::size_t offset = buffer_.size();
        buffer_.push_back(static_cast<std::uint8_t>(value >> 24));
        buffer_.push_back(static_cast<std::uint8_t>(value >> 16));
        buffer_.push_back(static_cast<std::uint8_t>(value >> 8));
        buffer_.push_back(static_cast<std::uint8_t>(value & 0xFFu));
        return offset;
    }

    void patch_u32(std::size_t offset, std::uint32_t value) {
        put_be32(buffer_, offset, value);
    }

    void patch_u16(std::size_t offset, std::uint16_t value) {
        put_be16(buffer_, offset, value);
    }

    void patch_byte(std::size_t offset, std::uint8_t value) {
        buffer_[offset] = value;
    }

private:
    std::vector<std::uint8_t> buffer_;
};

struct FixtureLayout {
    std::size_t aux = 0;
    std::size_t code_data = 0;
    std::size_t data_data = 0;
    std::size_t spaces = 0;
    std::size_t subspaces = 0;
    std::size_t space_strings = 0;
    std::size_t symbols = 0;
    std::size_t fixups = 0;
    std::size_t symbol_strings = 0;
    std::uint32_t space_string_size = 0;
    std::uint32_t symbol_string_size = 0;
    std::uint32_t code_size = 0x100;
    std::uint32_t data_size = 0x80;
};

struct Fixture {
    std::vector<std::uint8_t> image;
    FixtureLayout layout;
};

struct BuildConfig {
    std::uint16_t system_id = SOM_SID_PARISC_1_0;
    std::uint16_t magic = SOM_EXEC_NONSHARE;
    bool overlapping_space_slices = false;
};

/// Build a coherent canonical SOM executable with one space, two subspaces,
/// two symbols and two fixups plus both string tables.
inline Fixture build_fixture(const BuildConfig& config = {}) {
    Fixture fixture;
    FixtureLayout& layout = fixture.layout;
    ImageWriter writer(4096);

    writer.append_zeros(HEADER_SIZE_FULL); // main header at offset 0

    // Auxiliary (executable) header: aux_id + flags + length + 10 fields.
    layout.aux = writer.size();
    writer.append_u32(0x00000001u);                 // aux_id = exec header
    writer.append_u32(0x80000000u);                 // aux_flags: mandatory
    writer.append_u32(EXEC_AUXHDR_SIZE);             // aux_length
    for (int i = 0; i < 10; ++i) {
        writer.append_u32(0);                       // exec fields, patched later
    }

    // Initialized data blobs referenced by subspace file_loc_init values and
    // by the exec auxiliary header segment extents.
    layout.code_data = writer.size();
    {
        std::vector<std::uint8_t> code_blob(layout.code_size);
        for (std::uint32_t i = 0; i < layout.code_size; ++i) {
            code_blob[i] = static_cast<std::uint8_t>(0x6Bu ^ (i & 0xFFu));
        }
        writer.append_bytes(code_blob);
    }
    layout.data_data = writer.size();
    {
        std::vector<std::uint8_t> data_blob(layout.data_size);
        for (std::uint32_t i = 0; i < layout.data_size; ++i) {
            data_blob[i] = static_cast<std::uint8_t>(0xC0u ^ (i & 0xFFu));
        }
        writer.append_bytes(data_blob);
    }

    // String tables are built first so name offsets are known.
    StringTableBuilder space_strings;
    const std::uint32_t space_name_off = space_strings.add("$SPACE$");
    std::uint32_t second_space_name_off = 0;
    if (config.overlapping_space_slices) {
        second_space_name_off = space_strings.add("$SPACE2$");
    }
    const std::uint32_t code_name_off = space_strings.add("$CODE$");
    const std::uint32_t data_name_off = space_strings.add("$DATA$");

    StringTableBuilder symbol_strings;
    const std::uint32_t main_name_off = symbol_strings.add("main");
    const std::uint32_t helper_name_off = symbol_strings.add("helper");

    // Space dictionary.
    layout.spaces = writer.size();
    const std::uint32_t space_count = config.overlapping_space_slices ? 2u : 1u;
    for (std::uint32_t i = 0; i < space_count; ++i) {
        const std::uint32_t name = (i == 0) ? space_name_off : second_space_name_off;
        const std::uint32_t flags = SPF_IS_LOADABLE | SPF_IS_DEFINED;
        const std::uint32_t number = i;
        // Space 0 owns subspace records [0,2); the extra space in the
        // overlap variant claims [1,2), deliberately overlapping slice 1.
        const std::uint32_t sub_index = (config.overlapping_space_slices && i == 1) ? 1u : 0u;
        const std::uint32_t sub_quantity = (config.overlapping_space_slices && i == 1) ? 1u : 2u;
        writer.append_u32(name);
        writer.append_u32(flags);
        writer.append_u32(number);
        writer.append_u32(sub_index);
        writer.append_u32(sub_quantity);
        writer.append_u32(0); // loader_fix_index
        writer.append_u32(0); // loader_fix_quantity
        writer.append_u32(0); // init_pointer_quantity
    }

    // Subspace dictionary: code subspace then data subspace.
    layout.subspaces = writer.size();
    {
        // $CODE$: address 0x1000, 0x100 bytes, initialized from code blob.
        writer.append_u32(0);                            // space_index
        writer.append_u32(0);                            // flags
        writer.append_u32(static_cast<std::uint32_t>(layout.code_data));
        writer.append_u32(layout.code_size);
        writer.append_u32(0x00001000u);                  // start
        writer.append_u32(layout.code_size);             // length
        writer.append_u32(4);                            // alignment
        writer.append_u32(code_name_off);                // name
        writer.append_u32(0);                            // fixup_request_index
        writer.append_u32(1);                            // fixup_request_quantity
    }
    {
        // $DATA$: address 0x2000, 0x80 bytes, initialized from data blob.
        writer.append_u32(0);                            // space_index
        writer.append_u32(0);                            // flags
        writer.append_u32(static_cast<std::uint32_t>(layout.data_data));
        writer.append_u32(layout.data_size);
        writer.append_u32(0x00002000u);                  // start
        writer.append_u32(layout.data_size);             // length
        writer.append_u32(4);                            // alignment
        writer.append_u32(data_name_off);                // name
        writer.append_u32(1);                            // fixup_request_index
        writer.append_u32(1);                            // fixup_request_quantity
    }

    // Space/ subspace string table.
    layout.space_strings = writer.append_bytes(space_strings.bytes());
    layout.space_string_size = space_strings.size();

    // Symbol dictionary (24-byte records).
    layout.symbols = writer.size();
    {
        writer.append_u32(0);                  // flags
        writer.append_u32(main_name_off);       // name
        writer.append_u32(0);                  // flags2
        writer.append_u32(0);                  // qualifier
        writer.append_u32(0);                  // info
        writer.append_u32(0x40001000u);        // value (main)
    }
    {
        writer.append_u32(0);                  // flags
        writer.append_u32(helper_name_off);    // name
        writer.append_u32(0);                  // flags2
        writer.append_u32(0);                  // qualifier
        writer.append_u32(0);                  // info
        writer.append_u32(0x40001100u);        // value (helper)
    }
    layout.symbol_string_size = symbol_strings.size();

    // Fixup request table (20-byte records).
    layout.fixups = writer.size();
    {
        writer.append_u32(0);                  // bits
        writer.append_u32(0x10);               // subspace_offset ($CODE$)
        writer.append_u32(0);                  // symbol_one -> main
        writer.append_u32(0);                  // symbol_two
        writer.append_u32(0);                  // constant
    }
    {
        writer.append_u32(0);                  // bits
        writer.append_u32(0x20);               // subspace_offset ($DATA$)
        writer.append_u32(1);                  // symbol_one -> helper
        writer.append_u32(0);                  // symbol_two
        writer.append_u32(0);                  // constant
    }

    // Symbol string table.
    layout.symbol_strings = writer.append_bytes(symbol_strings.bytes());

    const std::uint32_t total_size = static_cast<std::uint32_t>(writer.size());

    // Patch the main header.
    writer.patch_u16(HDR_SYSTEM_ID, config.system_id);
    writer.patch_u16(HDR_A_MAGIC, config.magic);
    writer.patch_u32(HDR_VERSION_ID, 0x96010100u);
    writer.patch_u32(HDR_FILE_TIME + 0, 0);
    writer.patch_u32(HDR_FILE_TIME + 4, 0);
    writer.patch_u32(HDR_ENTRY_SPACE, 0);
    writer.patch_u32(HDR_ENTRY_SUBSPACE, 0);
    writer.patch_u32(HDR_ENTRY_OFFSET, 0x00001000u);
    writer.patch_u32(HDR_AUX_LOC, static_cast<std::uint32_t>(layout.aux));
    writer.patch_u32(HDR_AUX_SIZE, EXEC_AUXHDR_SIZE);
    writer.patch_u32(HDR_SOM_LENGTH, total_size);
    writer.patch_u32(HDR_PRESUMED_DP, 0);
    writer.patch_u32(HDR_SPACE_LOC, static_cast<std::uint32_t>(layout.spaces));
    writer.patch_u32(HDR_SPACE_TOTAL, space_count);
    writer.patch_u32(HDR_SUBSPACE_LOC,
                     static_cast<std::uint32_t>(layout.subspaces));
    writer.patch_u32(HDR_SUBSPACE_TOTAL, 2);
    writer.patch_u32(HDR_LOADER_FIX_LOC, 0);
    writer.patch_u32(HDR_LOADER_FIX_TOTAL, 0);
    writer.patch_u32(HDR_SPACE_STR_LOC,
                     static_cast<std::uint32_t>(layout.space_strings));
    writer.patch_u32(HDR_SPACE_STR_SIZE, layout.space_string_size);
    writer.patch_u32(HDR_INIT_ARRAY_LOC, 0);
    writer.patch_u32(HDR_COMPILER_LOC, 0);
    writer.patch_u32(HDR_SYMBOL_LOC,
                     static_cast<std::uint32_t>(layout.symbols));
    writer.patch_u32(HDR_SYMBOL_TOTAL, 2);
    writer.patch_u32(HDR_FIXUP_LOC,
                     static_cast<std::uint32_t>(layout.fixups));
    writer.patch_u32(HDR_FIXUP_TOTAL, 2);
    writer.patch_u32(HDR_SYMBOL_STR_LOC,
                     static_cast<std::uint32_t>(layout.symbol_strings));
    writer.patch_u32(HDR_SYMBOL_STR_SIZE, layout.symbol_string_size);
    writer.patch_u32(HDR_UNLOADABLE_LOC, 0);
    writer.patch_u32(HDR_CHECKSUM, 0);

    // Patch exec auxiliary header segment extents.
    writer.patch_u32(layout.aux + EXEC_TSIZE, layout.code_size);
    writer.patch_u32(layout.aux + EXEC_TMEM, 0x40000000u);
    writer.patch_u32(layout.aux + EXEC_TFILE,
                     static_cast<std::uint32_t>(layout.code_data));
    writer.patch_u32(layout.aux + EXEC_DSIZE, layout.data_size);
    writer.patch_u32(layout.aux + EXEC_DMEM, 0x40010000u);
    writer.patch_u32(layout.aux + EXEC_DFILE,
                     static_cast<std::uint32_t>(layout.data_data));
    writer.patch_u32(layout.aux + EXEC_BSIZE, 0);
    writer.patch_u32(layout.aux + EXEC_ENTRY, 0x40001000u);
    writer.patch_u32(layout.aux + EXEC_FLAGS, 0);
    writer.patch_u32(layout.aux + EXEC_BFILL, 0);

    fixture.image = writer.take();
    return fixture;
}

/// Convenience: audit a fixture image with default options.
inline somgate::AuditReport audit_fixture(const Fixture& fixture,
                                         const somgate::AuditOptions& options = {}) {
    return somgate::audit_memory(fixture.image.data(), fixture.image.size(),
                                 options);
}

/// Return a mutable copy of the fixture image for mutation tests.
inline std::vector<std::uint8_t> mutated_copy(const Fixture& fixture) {
    return fixture.image;
}

} // namespace somgate_test
