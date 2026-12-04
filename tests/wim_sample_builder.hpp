// Header-only deterministic WIM sample builder used by the unit tests and by
// tools/gen_samples.cpp.  It produces byte streams that follow the on-disk
// layout documented in src/wim_format.h and can apply single-field malicious
// mutations with tracked precise offsets.

#ifndef WIM_AUDIT_TEST_WIM_SAMPLE_BUILDER_HPP
#define WIM_AUDIT_TEST_WIM_SAMPLE_BUILDER_HPP

#include "wim_audit/wim_audit.h"

#include <cstdio>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace wim_sample {

using Bytes = std::vector<std::uint8_t>;

inline void put_u16_le(Bytes& b, std::size_t off, std::uint16_t v) {
    b[off + 0] = static_cast<std::uint8_t>(v & 0xFF);
    b[off + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
}

inline void put_u32_le(Bytes& b, std::size_t off, std::uint32_t v) {
    for (std::size_t i = 0; i < 4; ++i) {
        b[off + i] = static_cast<std::uint8_t>((v >> (8 * i)) & 0xFF);
    }
}

inline void put_u64_le(Bytes& b, std::size_t off, std::uint64_t v) {
    for (std::size_t i = 0; i < 8; ++i) {
        b[off + i] = static_cast<std::uint8_t>((v >> (8 * i)) & 0xFF);
    }
}

inline void append_u16_le(Bytes& b, std::uint16_t v) {
    b.push_back(static_cast<std::uint8_t>(v & 0xFF));
    b.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
}

inline void append_u32_le(Bytes& b, std::uint32_t v) {
    for (std::size_t i = 0; i < 4; ++i) {
        b.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFF));
    }
}

inline void append_u64_le(Bytes& b, std::uint64_t v) {
    for (std::size_t i = 0; i < 8; ++i) {
        b.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFF));
    }
}

inline Bytes utf8_ascii_to_utf16le(const std::string& s) {
    Bytes out;
    out.reserve(s.size() * 2);
    for (char ch : s) {
        out.push_back(static_cast<std::uint8_t>(ch));
        out.push_back(0x00);
    }
    return out;
}

// Precise anchors of a built image, used by tests to assert exact offsets.
struct EntryLayout {
    std::uint64_t record_off = 0;
    std::uint64_t size_field_off = 0;
    std::uint64_t flags_off = 0;
    std::uint64_t offset_field_off = 0;
    std::uint64_t original_size_field_off = 0;
    std::uint64_t offset = 0;
    std::uint64_t stored_size = 0;
    std::uint8_t flags = 0;
};

struct Layout {
    std::uint64_t file_size = 0;
    std::array<std::uint64_t, 4> desc_offs = {0x30, 0x48, 0x60, 0x78};
    std::uint64_t table_off = 0;
    std::uint64_t table_size = 0;
    std::vector<EntryLayout> entries;

    std::uint64_t meta_phys = 0;
    std::uint64_t meta_size = 0;
    std::map<std::string, std::uint64_t> dir_sec_off;
    std::uint64_t root_children_sec = 0;

    std::uint64_t chunk_phys = 0;
    std::uint64_t chunk_stored = 0;
    std::uint64_t chunk_original = 70000;
    std::uint32_t chunk_size = 32768;
    std::vector<std::uint64_t> chunk_entry_file_offs;
};

struct BuiltImage {
    Bytes bytes;
    Layout layout;
};

// Builds the DIRENTRY necklace metadata blob for a known compliant tree:
//
//   root (sec 0)
//   +- root children necklace @ RC
//   |   +- Windows/  -> WC
//   |   |   +- System32/ -> S32C
//   |   |   |   +- drivers/ -> DRVC (empty terminator necklace)
//   |   |   |   +- <term>
//   |   |   +- notepad.exe
//   |   |   +- <term>
//   |   +- readme.txt
//   |   +- <term>
//   +- Program Files/ -> PFC
//       +- App/ -> APPC (empty terminator necklace)
//       +- <term>
//
// Every necklace ends with a liLength==0 terminator; record lengths are
// 8-byte aligned so sibling records are reached by liLength walking.
class MetadataTreeBuilder {
public:
    std::uint64_t add_record(const std::string& name, std::uint32_t attributes,
                             std::uint64_t subdir_offset, const std::string& key) {
        align8();
        const std::uint64_t record_off = buf_.size();
        const Bytes name_bytes = utf8_ascii_to_utf16le(name);
        const std::uint16_t name_byte_len = static_cast<std::uint16_t>(name_bytes.size());
        const std::uint64_t raw_len = 102 + name_bytes.size();
        const std::uint64_t total_len = (raw_len + 7) & ~std::uint64_t(7);

        Bytes rec(static_cast<std::size_t>(total_len), 0);
        put_u64_le(rec, 0x00, total_len);
        put_u32_le(rec, 0x08, attributes);
        put_u32_le(rec, 0x0C, 0);  // dwSecurityId (none)
        put_u64_le(rec, 0x10, subdir_offset);
        put_u64_le(rec, 0x18, 0);  // liUnused1
        put_u64_le(rec, 0x20, 0);  // liUnused2
        put_u64_le(rec, 0x28, 0x00000001D0000000ULL);  // timestamps (fixed)
        put_u64_le(rec, 0x30, 0x00000001D0000000ULL);
        put_u64_le(rec, 0x38, 0x00000001D0000000ULL);
        for (std::size_t i = 0; i < 20; ++i) {
            rec[0x40 + i] = static_cast<std::uint8_t>(
                (record_off * 13 + i * 7 + static_cast<unsigned char>(name.empty() ? 0 : name[0])) &
                0xFF);
        }
        put_u32_le(rec, 0x54, 0);  // unknown1
        put_u64_le(rec, 0x58, 0);  // union hardlink/reparse
        put_u16_le(rec, 0x60, 0);  // wStreams
        put_u16_le(rec, 0x62, 0);  // wShortNameLength
        put_u16_le(rec, 0x64, name_byte_len);
        if (!name_bytes.empty()) {
            std::memcpy(rec.data() + 0x66, name_bytes.data(), name_bytes.size());
        }
        buf_.insert(buf_.end(), rec.begin(), rec.end());
        if (!key.empty()) {
            offsets_[key] = record_off;
        }
        return record_off;
    }

    std::uint64_t add_terminator() {
        align8();
        const std::uint64_t at = buf_.size();
        append_u64_le(buf_, 0);
        return at;
    }

    void patch_subdir(const std::string& key, std::uint64_t subdir_offset) {
        put_u64_le(buf_, static_cast<std::size_t>(offsets_.at(key) + 0x10),
                   subdir_offset);
    }

    const std::map<std::string, std::uint64_t>& offsets() const { return offsets_; }
    std::uint64_t size() const { return buf_.size(); }
    Bytes finish() { return std::move(buf_); }

private:
    void align8() {
        while (buf_.size() % 8 != 0) {
            buf_.push_back(0);
        }
    }

    Bytes buf_;
    std::map<std::string, std::uint64_t> offsets_;
};

struct BuildConfig {
    bool compressed_resource = true;
    std::uint32_t header_flags = 0x00000002u;  // WIM_HDR_FLAG_COMPRESSION
    std::uint32_t chunk_size = 32768;
};

inline Bytes build_metadata_tree(Layout& layout) {
    MetadataTreeBuilder mb;

    mb.add_record("", 0x10, 0, "root");  // FILE_ATTRIBUTE_DIRECTORY
    const std::uint64_t root_children = mb.size();
    layout.root_children_sec = root_children;

    mb.add_record("Windows", 0x10, 0, "Windows");
    mb.add_record("Program Files", 0x10, 0, "Program Files");
    mb.add_record("readme.txt", 0x80, 0, "readme.txt");  // FILE_ATTRIBUTE_NORMAL
    mb.add_terminator();  // end of root children necklace

    const std::uint64_t windows_children = mb.size();
    mb.add_record("System32", 0x10, 0, "System32");
    mb.add_record("notepad.exe", 0x80, 0, "notepad.exe");
    mb.add_terminator();  // end of Windows children

    const std::uint64_t system32_children = mb.size();
    mb.add_record("drivers", 0x10, 0, "drivers");
    mb.add_terminator();  // end of System32 children
    const std::uint64_t drivers_children = mb.add_terminator();  // empty necklace

    const std::uint64_t program_files_children = mb.size();
    mb.add_record("App", 0x10, 0, "App");
    mb.add_terminator();  // end of Program Files children
    const std::uint64_t app_children = mb.add_terminator();  // empty necklace

    mb.patch_subdir("root", root_children);
    mb.patch_subdir("Windows", windows_children);
    mb.patch_subdir("Program Files", program_files_children);
    mb.patch_subdir("System32", system32_children);
    mb.patch_subdir("drivers", drivers_children);
    mb.patch_subdir("App", app_children);

    layout.dir_sec_off = mb.offsets();
    return mb.finish();
}

// Builds a compressed-style resource: u32 chunk table followed by fake
// (non-decompressed) chunk payloads whose declared spans are consistent.
inline Bytes build_chunked_resource(Layout& layout) {
    const std::uint32_t logical_chunk_sizes[] = {32768, 32768, 4464};
    const std::uint32_t stored_chunk_lengths[] = {1200, 1500, 300};
    const std::size_t chunk_count = 3;

    Bytes payload;
    for (std::size_t i = 0; i < chunk_count; ++i) {
        append_u32_le(payload, 0);  // chunk table placeholder
    }
    std::vector<std::uint32_t> chunk_offsets;
    for (std::size_t i = 0; i < chunk_count; ++i) {
        chunk_offsets.push_back(static_cast<std::uint32_t>(payload.size()));
        for (std::uint32_t j = 0; j < stored_chunk_lengths[i]; ++j) {
            payload.push_back(static_cast<std::uint8_t>((i * 31 + j * 7 + 0xA5) & 0xFF));
        }
    }
    layout.chunk_original =
        static_cast<std::uint64_t>(logical_chunk_sizes[0]) +
        logical_chunk_sizes[1] + logical_chunk_sizes[2];

    for (std::size_t i = 0; i < chunk_count; ++i) {
        put_u32_le(payload, i * 4, chunk_offsets[i]);
        layout.chunk_entry_file_offs.push_back(0);  // patched after placement
    }
    layout.chunk_stored = payload.size();
    return payload;
}

inline void write_reshdr(Bytes& image, std::uint64_t rec_off, std::uint64_t offset,
                         std::uint64_t stored_size, std::uint8_t flags,
                         std::uint64_t original_size) {
    put_u64_le(image, static_cast<std::size_t>(rec_off + 0x00),
               stored_size | (static_cast<std::uint64_t>(flags) << 56));
    put_u64_le(image, static_cast<std::size_t>(rec_off + 0x08), offset);
    put_u64_le(image, static_cast<std::size_t>(rec_off + 0x10), original_size);
}

inline BuiltImage build_valid_image(const BuildConfig& config = BuildConfig{}) {
    BuiltImage image;
    Layout& layout = image.layout;
    Bytes& b = image.bytes;
    b.assign(208, 0);  // WIMHeader placeholder

    auto align8 = [&]() {
        while (b.size() % 8 != 0) {
            b.push_back(0);
        }
    };
    auto place_blob = [&](Bytes payload) -> std::uint64_t {
        align8();
        const std::uint64_t phys = b.size();
        b.insert(b.end(), payload.begin(), payload.end());
        return phys;
    };

    // rhXmlData: a minimal WIM XML manifest.
    const std::string xml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<WIM><IMAGE><NAME>CompliantSample</NAME>"
        "<DESCRIPTION>structural audit golden image</DESCRIPTION>"
        "<TOTALBYTES>100000</TOTALBYTES></IMAGE></WIM>";
    const std::uint64_t xml_phys = place_blob(Bytes(xml.begin(), xml.end()));

    // rhBootMetadata: small placeholder boot metadata blob.
    Bytes boot(44, 0);
    const std::string boot_tag = "WIMBOOT-METADATA-SAMPLE";
    std::memcpy(boot.data(), boot_tag.data(), boot_tag.size());
    const std::uint64_t boot_phys = place_blob(boot);

    // rhIntegrity: placeholder integrity table (zero hashes).
    const std::uint64_t integrity_phys = place_blob(Bytes(64, 0));

    // Metadata resource (uncompressed DIRENTRY necklace tree).
    Bytes meta = build_metadata_tree(layout);
    const std::uint64_t meta_size = static_cast<std::uint64_t>(meta.size());
    layout.meta_size = meta_size;
    layout.meta_phys = place_blob(std::move(meta));

    // Compressed chunk resource (optional in the uncompressed preset).
    std::uint64_t chunk_phys = 0;
    Bytes chunk_payload;
    if (config.compressed_resource) {
        chunk_payload = build_chunked_resource(layout);
        chunk_phys = place_blob(chunk_payload);
        layout.chunk_phys = chunk_phys;
        for (std::size_t i = 0; i < layout.chunk_entry_file_offs.size(); ++i) {
            layout.chunk_entry_file_offs[i] = chunk_phys + i * 4;
        }
    }

    // Plain uncompressed file resource.
    const std::string plain_text = "This is an uncompressed WIM file resource.\n";
    const Bytes plain(plain_text.begin(), plain_text.end());
    const std::uint64_t plain_phys = place_blob(plain);

    // Lookup table: RESHDR_DISK records (50 bytes each).
    struct Spec {
        std::uint8_t flags;
        std::uint64_t offset;
        std::uint64_t stored;
        std::uint64_t original;
    };
    std::vector<Spec> specs;
    specs.push_back({0x02, layout.meta_phys, meta_size, meta_size});
    if (config.compressed_resource) {
        specs.push_back({0x04, chunk_phys, layout.chunk_stored, layout.chunk_original});
    }
    specs.push_back({0x00, plain_phys, static_cast<std::uint64_t>(plain.size()),
                     static_cast<std::uint64_t>(plain.size())});

    Bytes table;
    for (std::size_t i = 0; i < specs.size(); ++i) {
        const Spec& s = specs[i];
        append_u64_le(table, s.stored | (static_cast<std::uint64_t>(s.flags) << 56));
        append_u64_le(table, s.offset);
        append_u64_le(table, s.original);
        append_u16_le(table, 1);  // PartNumber
        append_u32_le(table, 1);  // RefCount
        for (std::size_t h = 0; h < 20; ++h) {
            table.push_back(static_cast<std::uint8_t>((i * 17 + h * 3 + 0x51) & 0xFF));
        }
        EntryLayout el;
        el.record_off = 0;  // filled after placement
        el.flags = s.flags;
        el.offset = s.offset;
        el.stored_size = s.stored;
        layout.entries.push_back(el);
    }

    align8();
    const std::uint64_t table_off = b.size();
    b.insert(b.end(), table.begin(), table.end());
    layout.table_off = table_off;
    layout.table_size = table.size();
    for (std::size_t i = 0; i < layout.entries.size(); ++i) {
        EntryLayout& el = layout.entries[i];
        el.record_off = table_off + i * 50;
        el.size_field_off = el.record_off + 0x00;
        el.flags_off = el.record_off + 0x07;
        el.offset_field_off = el.record_off + 0x08;
        el.original_size_field_off = el.record_off + 0x10;
    }

    // Header fields.
    static const std::uint8_t magic[8] = {0x4D, 0x53, 0x57, 0x49, 0x4D, 0, 0, 0};
    std::memcpy(b.data() + 0x00, magic, 8);
    put_u32_le(b, 0x08, 208);
    put_u32_le(b, 0x0C, 0x00010D00u);
    put_u32_le(b, 0x10, config.header_flags);
    put_u32_le(b, 0x14, config.chunk_size);
    for (std::size_t i = 0; i < 16; ++i) {
        b[0x18 + i] = static_cast<std::uint8_t>(0x10 + i);
    }
    put_u16_le(b, 0x28, 1);
    put_u16_le(b, 0x2A, 1);
    put_u32_le(b, 0x2C, 1);

    write_reshdr(b, 0x30, table_off, table.size(), 0, table.size());
    write_reshdr(b, 0x48, xml_phys, xml.size(), 0, xml.size());
    write_reshdr(b, 0x60, boot_phys, boot.size(), 0, boot.size());
    write_reshdr(b, 0x78, integrity_phys, 64, 0, 64);

    layout.file_size = b.size();
    return image;
}

// Convenience presets.
inline BuiltImage build_valid_rich() {
    return build_valid_image(BuildConfig{true, 0x00000002u, 32768});
}

inline BuiltImage build_valid_uncompressed() {
    return build_valid_image(BuildConfig{false, 0x00000000u, 0});
}

// ---- Malicious samples (single-field mutations of the rich golden image) --

inline BuiltImage mal_bad_magic() {
    BuiltImage im = build_valid_rich();
    im.bytes[0] = static_cast<std::uint8_t>('X');
    return im;
}

inline BuiltImage mal_bad_header_size() {
    BuiltImage im = build_valid_rich();
    put_u32_le(im.bytes, 0x08, 200);
    return im;
}

inline BuiltImage mal_header_truncated() {
    BuiltImage im = build_valid_rich();
    im.bytes.resize(120);
    im.layout.file_size = 120;
    return im;
}

inline BuiltImage mal_offset_wrap() {
    BuiltImage im = build_valid_rich();
    const EntryLayout& e = im.layout.entries[1];  // compressed resource
    put_u64_le(im.bytes, static_cast<std::size_t>(e.offset_field_off),
               0xFFFFFFFF00000000ULL);
    put_u64_le(im.bytes, static_cast<std::size_t>(e.size_field_off),
               (static_cast<std::uint64_t>(e.flags) << 56) | 0x0000000100000000ULL);
    return im;
}

inline BuiltImage mal_range_truncated() {
    BuiltImage im = build_valid_rich();
    const EntryLayout& e = im.layout.entries[2];  // plain resource
    const std::uint64_t inflated = im.bytes.size() + 100000ULL;
    put_u64_le(im.bytes, static_cast<std::size_t>(e.size_field_off),
               inflated | (static_cast<std::uint64_t>(e.flags) << 56));
    return im;
}

inline BuiltImage mal_overlap() {
    BuiltImage im = build_valid_rich();
    const EntryLayout& chunk = im.layout.entries[1];
    const EntryLayout& plain = im.layout.entries[2];
    // Move the plain resource 16 bytes inside the chunk resource range.
    put_u64_le(im.bytes, static_cast<std::size_t>(plain.offset_field_off),
               chunk.offset + 16);
    return im;
}

inline BuiltImage mal_chunk_regression() {
    BuiltImage im = build_valid_rich();
    put_u32_le(im.bytes, static_cast<std::size_t>(im.layout.chunk_entry_file_offs[1]), 5);
    return im;
}

inline BuiltImage mal_chunk_offset_oob() {
    BuiltImage im = build_valid_rich();
    put_u32_le(im.bytes, static_cast<std::size_t>(im.layout.chunk_entry_file_offs[2]),
               static_cast<std::uint32_t>(im.layout.chunk_stored + 0x1000));
    return im;
}

inline BuiltImage mal_decompression_bomb() {
    BuiltImage im = build_valid_rich();
    const EntryLayout& chunk = im.layout.entries[1];
    put_u64_le(im.bytes, static_cast<std::size_t>(chunk.original_size_field_off),
               1ULL << 40);  // 1 TiB declared vs ~3 KB stored
    return im;
}

inline BuiltImage mal_dir_cycle() {
    BuiltImage im = build_valid_rich();
    const std::uint64_t windows_sec = im.layout.dir_sec_off.at("Windows");
    put_u64_le(im.bytes,
               static_cast<std::size_t>(im.layout.meta_phys + windows_sec + 0x10),
               im.layout.root_children_sec);  // Windows -> root children necklace
    return im;
}

inline BuiltImage mal_dir_self_loop() {
    BuiltImage im = build_valid_rich();
    const std::uint64_t pf_sec = im.layout.dir_sec_off.at("Program Files");
    put_u64_le(im.bytes,
               static_cast<std::size_t>(im.layout.meta_phys + pf_sec + 0x10),
               pf_sec);  // directory necklace starts at its own record
    return im;
}

inline BuiltImage mal_dir_subdir_oob() {
    BuiltImage im = build_valid_rich();
    const std::uint64_t windows_sec = im.layout.dir_sec_off.at("Windows");
    put_u64_le(im.bytes,
               static_cast<std::size_t>(im.layout.meta_phys + windows_sec + 0x10),
               0xFFFFFFFFULL);
    return im;
}

inline BuiltImage mal_dir_bad_length() {
    BuiltImage im = build_valid_rich();
    const std::uint64_t readme_sec = im.layout.dir_sec_off.at("readme.txt");
    put_u64_le(im.bytes,
               static_cast<std::size_t>(im.layout.meta_phys + readme_sec + 0x00),
               5);  // liLength smaller than the 102-byte fixed header
    return im;
}

inline BuiltImage mal_lookup_table_size() {
    BuiltImage im = build_valid_rich();
    put_u64_le(im.bytes, 0x30, im.layout.table_size + 1);  // 151 != multiple of 50
    im.bytes.push_back(0);  // keep the inflated table range inside the file
    im.layout.file_size = im.bytes.size();
    return im;
}

inline bool write_built_image(const std::string& path, const BuiltImage& image) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (f == nullptr) {
        return false;
    }
    const std::size_t written = std::fwrite(image.bytes.data(), 1, image.bytes.size(), f);
    const bool ok = written == image.bytes.size() && std::fclose(f) == 0;
    return ok;
}

}  // namespace wim_sample

#endif  // WIM_AUDIT_TEST_WIM_SAMPLE_BUILDER_HPP
