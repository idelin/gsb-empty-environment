// Minimal, dependency-free byte-level ISO 9660 / Rock Ridge image builder used
// by the unit tests and the sample generator.  It deliberately exposes raw
// encoders so malformed/attack samples can violate any invariant.

#pragma once

#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace iso9660test {

constexpr std::uint32_t kSectorSize = 2048;

inline void put_u16_le(std::vector<std::uint8_t>& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value & 0xffu));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xffu));
}

inline void put_u16_be(std::vector<std::uint8_t>& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xffu));
    out.push_back(static_cast<std::uint8_t>(value & 0xffu));
}

inline void put_u32_le(std::vector<std::uint8_t>& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>(value & 0xffu));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xffu));
    out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xffu));
    out.push_back(static_cast<std::uint8_t>((value >> 24) & 0xffu));
}

inline void put_u32_be(std::vector<std::uint8_t>& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>((value >> 24) & 0xffu));
    out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xffu));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xffu));
    out.push_back(static_cast<std::uint8_t>(value & 0xffu));
}

// ECMA-119 7.3.3 both-endian 32-bit field (LE copy followed by BE copy).
inline void put_u32_both(std::vector<std::uint8_t>& out, std::uint32_t value) {
    put_u32_le(out, value);
    put_u32_be(out, value);
}

inline void put_u16_both(std::vector<std::uint8_t>& out, std::uint16_t value) {
    put_u16_le(out, value);
    put_u16_be(out, value);
}

inline void put_u16_le_at(std::vector<std::uint8_t>& buffer, std::size_t offset,
                          std::uint16_t value) {
    buffer[offset] = static_cast<std::uint8_t>(value & 0xffu);
    buffer[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xffu);
}

inline void put_u16_be_at(std::vector<std::uint8_t>& buffer, std::size_t offset,
                          std::uint16_t value) {
    buffer[offset] = static_cast<std::uint8_t>((value >> 8) & 0xffu);
    buffer[offset + 1] = static_cast<std::uint8_t>(value & 0xffu);
}

inline void put_u16_both_at(std::vector<std::uint8_t>& buffer, std::size_t offset,
                            std::uint16_t value) {
    put_u16_le_at(buffer, offset, value);
    put_u16_be_at(buffer, offset + 2, value);
}

inline void put_u32_le_at(std::vector<std::uint8_t>& buffer, std::size_t offset,
                          std::uint32_t value) {
    for (int i = 0; i < 4; ++i)
        buffer[offset + i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xffu);
}

inline void put_u32_be_at(std::vector<std::uint8_t>& buffer, std::size_t offset,
                          std::uint32_t value) {
    for (int i = 0; i < 4; ++i)
        buffer[offset + 3 - i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xffu);
}

inline void put_u32_both_at(std::vector<std::uint8_t>& buffer, std::size_t offset,
                             std::uint32_t value) {
    put_u32_le_at(buffer, offset, value);
    put_u32_be_at(buffer, offset + 4, value);
}

inline std::vector<std::uint8_t> susp_entry(const std::string& signature,
                                             const std::vector<std::uint8_t>& payload,
                                             std::uint8_t version = 1,
                                             int forced_length = -1) {
    std::vector<std::uint8_t> entry;
    entry.push_back(static_cast<std::uint8_t>(signature[0]));
    entry.push_back(static_cast<std::uint8_t>(signature[1]));
    const std::uint8_t length =
        forced_length >= 0 ? static_cast<std::uint8_t>(forced_length)
                          : static_cast<std::uint8_t>(payload.size() + 4);
    entry.push_back(length);
    entry.push_back(version);
    entry.insert(entry.end(), payload.begin(), payload.end());
    return entry;
}

inline std::vector<std::uint8_t> susp_sp() {
    return {0x53, 0x50, 0x07, 0x01, 0xBE, 0xEF, 0x00};  // "SP"
}

inline std::vector<std::uint8_t> susp_re() {
    return {0x52, 0x45, 0x04, 0x01};  // "RE"
}

inline std::vector<std::uint8_t> susp_ce(std::uint32_t block, std::uint32_t offset,
                                         std::uint32_t length,
                                         bool endian_mismatch = false,
                                         std::uint32_t be_block_override = 0,
                                         std::uint32_t be_offset_override = 0,
                                         std::uint32_t be_length_override = 0) {
    std::vector<std::uint8_t> payload;
    put_u32_le(payload, block);
    put_u32_be(payload, endian_mismatch ? be_block_override : block);
    put_u32_le(payload, offset);
    put_u32_be(payload, endian_mismatch ? be_offset_override : offset);
    put_u32_le(payload, length);
    put_u32_be(payload, endian_mismatch ? be_length_override : length);
    return susp_entry("CE", payload);  // 4 + 24 = 28 bytes
}

inline std::vector<std::uint8_t> susp_link(const std::string& signature, std::uint32_t location,
                                           bool endian_mismatch = false,
                                           std::uint32_t be_override = 0) {
    std::vector<std::uint8_t> payload;
    put_u32_le(payload, location);
    put_u32_be(payload, endian_mismatch ? be_override : location);
    return susp_entry(signature, payload);  // 4 + 8 = 12 bytes
}

inline std::vector<std::uint8_t> susp_nm(const std::vector<std::uint8_t>& name,
                                         std::uint8_t flags = 0) {
    std::vector<std::uint8_t> payload;
    payload.push_back(flags);
    payload.insert(payload.end(), name.begin(), name.end());
    return susp_entry("NM", payload);
}

inline std::vector<std::uint8_t> susp_nm_str(const std::string& name,
                                              std::uint8_t flags = 0) {
    return susp_nm(std::vector<std::uint8_t>(name.begin(), name.end()), flags);
}

struct SlComponentSpec {
    std::uint8_t flags = 0;
    std::vector<std::uint8_t> text;
};

inline SlComponentSpec sl_text(const std::string& text, std::uint8_t flags = 0) {
    SlComponentSpec component;
    component.flags = flags;
    component.text.assign(text.begin(), text.end());
    return component;
}

inline SlComponentSpec sl_special(std::uint8_t flags) {
    return SlComponentSpec{flags, {}};
}

inline std::vector<std::uint8_t> susp_sl(const std::vector<SlComponentSpec>& components,
                                         std::uint8_t entry_flags = 0) {
    std::vector<std::uint8_t> payload;
    payload.push_back(entry_flags);
    for (const SlComponentSpec& component : components) {
        payload.push_back(component.flags);
        payload.push_back(static_cast<std::uint8_t>(component.text.size()));
        payload.insert(payload.end(), component.text.begin(), component.text.end());
    }
    return susp_entry("SL", payload);
}

// SL entry whose last component declares a text length larger than the entry.
inline std::vector<std::uint8_t> susp_sl_truncated_component() {
    std::vector<std::uint8_t> payload;
    payload.push_back(0);  // SL entry flags
    payload.push_back(0);   // component flags (plain text)
    payload.push_back(40);  // component text length claims 40 bytes
    payload.push_back('x');
    return susp_entry("SL", payload);  // entry length = 4 + 4 = 8
}

struct DirectoryRecordSpec {
    std::uint32_t extent = 0;
    std::uint32_t data_length = 0;
    std::uint8_t flags = 0;  // bit 0x04 = directory
    std::vector<std::uint8_t> file_id;
    std::vector<std::uint8_t> sua;
    std::uint16_t volume_sequence = 1;
    std::uint8_t extended_attribute_length = 0;
    bool extent_mismatch = false;
    std::uint32_t extent_be_override = 0;
    bool size_mismatch = false;
    std::uint32_t size_be_override = 0;
};

inline std::vector<std::uint8_t> directory_record(const DirectoryRecordSpec& spec) {
    std::vector<std::uint8_t> record;
    record.push_back(0);  // length patched at the end
    record.push_back(spec.extended_attribute_length);

    put_u32_le(record, spec.extent);
    put_u32_be(record, spec.extent_mismatch ? spec.extent_be_override : spec.extent);

    put_u32_le(record, spec.data_length);
    put_u32_be(record, spec.size_mismatch ? spec.size_be_override : spec.data_length);

    for (int i = 0; i < 7; ++i) record.push_back(0);  // recording date/time
    record.push_back(spec.flags);
    record.push_back(0);  // file unit size
    record.push_back(0);  // interleave gap
    put_u16_both(record, spec.volume_sequence);

    record.push_back(static_cast<std::uint8_t>(spec.file_id.size()));
    record.insert(record.end(), spec.file_id.begin(), spec.file_id.end());

    // Padding makes the pre-SUA part even (fixed header is 33 bytes).
    const std::uint32_t padding = (33u + static_cast<std::uint32_t>(spec.file_id.size())) & 1u;
    for (std::uint32_t i = 0; i < padding; ++i) record.push_back(0);

    record.insert(record.end(), spec.sua.begin(), spec.sua.end());
    record[0] = static_cast<std::uint8_t>(record.size());
    return record;
}

inline std::vector<std::uint8_t> root_directory_record(std::uint32_t root_lba,
                                                      std::uint32_t root_length,
                                                      const std::vector<std::uint8_t>& sua = {}) {
    DirectoryRecordSpec spec;
    spec.extent = root_lba;
    spec.data_length = root_length;
    spec.flags = 0x04;
    spec.file_id = {0x00};
    spec.sua = sua;
    return directory_record(spec);
}

struct PathTableEntrySpec {
    std::vector<std::uint8_t> name;
    std::uint32_t extent = 0;
    std::uint16_t parent = 1;
};

inline std::vector<std::uint8_t> path_table(const std::vector<PathTableEntrySpec>& entries,
                                           bool big_endian) {
    std::vector<std::uint8_t> table;
    for (const PathTableEntrySpec& entry : entries) {
        table.push_back(static_cast<std::uint8_t>(entry.name.size()));
        table.push_back(0);  // extended attribute record length
        if (big_endian) {
            put_u32_be(table, entry.extent);
            put_u16_be(table, entry.parent);
        } else {
            put_u32_le(table, entry.extent);
            put_u16_le(table, entry.parent);
        }
        table.insert(table.end(), entry.name.begin(), entry.name.end());
        const std::uint32_t padding = (8u + static_cast<std::uint32_t>(entry.name.size())) & 1u;
        for (std::uint32_t i = 0; i < padding; ++i) table.push_back(0);
    }
    return table;
}

class ImageBuilder {
public:
    std::vector<std::uint8_t> image;
    std::uint32_t sector_count;
    std::uint32_t alloc_cursor;

    explicit ImageBuilder(std::uint32_t sector_count = 128, std::uint32_t alloc_start = 200)
        : image(static_cast<std::size_t>(sector_count) * kSectorSize, 0),
          sector_count(sector_count),
          alloc_cursor(alloc_start) {}

    std::uint8_t* sector_ptr(std::uint32_t lba) {
        return image.data() + static_cast<std::size_t>(lba) * kSectorSize;
    }

    void write_raw(std::uint32_t lba, std::uint32_t offset, const void* data,
                   std::size_t length) {
        const std::size_t absolute = static_cast<std::size_t>(lba) * kSectorSize + offset;
        if (absolute + length > image.size()) throw std::runtime_error("ImageBuilder write OOB");
        std::memcpy(image.data() + absolute, data, length);
    }

    void put_bytes(std::uint32_t lba, std::uint32_t offset,
                   const std::vector<std::uint8_t>& bytes) {
        write_raw(lba, offset, bytes.data(), bytes.size());
    }

    void fill_sector(std::uint32_t lba, std::uint8_t value) {
        std::memset(sector_ptr(lba), value, kSectorSize);
    }

    std::uint32_t allocate_lba() { return alloc_cursor++; }

    std::int64_t find_pattern(const std::vector<std::uint8_t>& needle,
                              std::size_t from = 0) const {
        for (std::size_t i = from; i + needle.size() <= image.size(); ++i) {
            if (std::memcmp(image.data() + i, needle.data(), needle.size()) == 0)
                return static_cast<std::int64_t>(i);
        }
        return -1;
    }

    std::vector<std::uint8_t> take() { return std::move(image); }
};

struct VolumeDescriptorSpec {
    std::uint8_t type = 1;
    std::uint32_t lba = 16;
    std::string volume_id = "TESTVOL";
    std::uint32_t volume_space_sectors = 128;
    std::uint32_t path_table_size = 0;
    std::uint32_t type_l_path_table_lba = 20;
    std::uint32_t type_m_path_table_lba = 21;
    std::uint16_t logical_block_size = 2048;
    std::vector<std::uint8_t> root_record;
};

inline void write_volume_descriptor(ImageBuilder& builder, const VolumeDescriptorSpec& spec) {
    std::vector<std::uint8_t> vd(kSectorSize, 0);
    vd[0] = spec.type;
    std::memcpy(vd.data() + 1, "CD001", 5);
    vd[6] = 1;
    vd[7] = 0;

    std::string volume_id = spec.volume_id;
    while (volume_id.size() < 32) volume_id.push_back(' ');
    if (volume_id.size() > 32) volume_id.resize(32);
    std::memcpy(vd.data() + 40, volume_id.data(), 32);

    put_u32_both_at(vd, 80, spec.volume_space_sectors);
    put_u16_both_at(vd, 120, 1);  // volume set size
    put_u16_both_at(vd, 124, 1);   // volume sequence number
    put_u16_both_at(vd, 128, spec.logical_block_size);
    put_u32_both_at(vd, 132, spec.path_table_size);

    put_u32_le_at(vd, 140, spec.type_l_path_table_lba);
    put_u32_le_at(vd, 144, 0);
    put_u32_be_at(vd, 148, spec.type_m_path_table_lba);
    put_u32_be_at(vd, 152, 0);

    if (!spec.root_record.empty()) {
        const std::size_t copy_length =
            std::min(spec.root_record.size(), static_cast<std::size_t>(kSectorSize - 156));
        std::memcpy(vd.data() + 156, spec.root_record.data(), copy_length);
    }
    vd[519] = 1;  // file structure version
    builder.put_bytes(spec.lba, 0, vd);
}

inline void write_terminator(ImageBuilder& builder, std::uint32_t lba) {
    std::vector<std::uint8_t> terminator(kSectorSize, 0);
    terminator[0] = 255;
    std::memcpy(terminator.data() + 1, "CD001", 5);
    terminator[6] = 1;
    builder.put_bytes(lba, 0, terminator);
}

// Writes the standard VD set (PVD at 16, optional SVD at 17, terminator),
// the L/M path tables at LBAs 20/21 and the embedded PVD root record.
inline void write_standard_volume(ImageBuilder& builder, std::uint32_t root_lba,
                                  std::uint32_t root_length,
                                  const std::vector<PathTableEntrySpec>& path_entries,
                                  bool with_svd = false,
                                  std::uint32_t terminator_lba = 17) {
    const std::vector<std::uint8_t> table_l = path_table(path_entries, false);
    const std::vector<std::uint8_t> table_m = path_table(path_entries, true);
    builder.put_bytes(20, 0, table_l);
    builder.put_bytes(21, 0, table_m);

    const std::vector<std::uint8_t> root_record = root_directory_record(root_lba, root_length);
    VolumeDescriptorSpec pvd;
    pvd.type = 1;
    pvd.lba = 16;
    pvd.volume_space_sectors = builder.sector_count;
    pvd.path_table_size = static_cast<std::uint32_t>(table_l.size());
    pvd.root_record = root_record;
    write_volume_descriptor(builder, pvd);

    if (with_svd) {
        VolumeDescriptorSpec svd = pvd;
        svd.type = 2;
        svd.lba = 17;
        svd.volume_id = "TESTVOL-SVD";
        write_volume_descriptor(builder, svd);
        write_terminator(builder, 18);
    } else {
        write_terminator(builder, terminator_lba);
    }
}

// Concatenates directory records into a stream and returns it.
inline std::vector<std::uint8_t> concatenate_records(
    const std::vector<std::vector<std::uint8_t>>& records) {
    std::vector<std::uint8_t> stream;
    for (const auto& record : records) {
        stream.insert(stream.end(), record.begin(), record.end());
    }
    return stream;
}

}  // namespace iso9660test
