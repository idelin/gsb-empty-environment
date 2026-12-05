#include "engine.hpp"

#include "detail.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <set>
#include <sstream>
#include <unordered_map>
#include <utility>

namespace iso9660scan {

namespace {

std::string cycle_signature(const std::vector<std::uint32_t>& cycle_nodes) {
    // cycle_nodes includes the repeated closing node at the end; drop it and
    // rotate the remaining cycle to its smallest LBA for dedupe.
    std::vector<std::uint32_t> nodes = cycle_nodes;
    if (nodes.size() > 1 && nodes.front() == nodes.back()) nodes.pop_back();
    if (nodes.empty()) return {};
    std::size_t min_pos = 0;
    for (std::size_t i = 1; i < nodes.size(); ++i) {
        if (nodes[i] < nodes[min_pos]) min_pos = i;
    }
    std::ostringstream out;
    for (std::size_t k = 0; k < nodes.size(); ++k) {
        if (k) out << '-';
        out << nodes[(min_pos + k) % nodes.size()];
    }
    return out.str();
}

std::string join_path(const std::string& parent, const std::string& segment) {
    if (parent.empty() || parent == "/") return "/" + segment;
    return parent + "/" + segment;
}

}  // namespace

Engine::Engine(const std::uint8_t* data, std::size_t size, ScanOptions options)
    : img_(data), size_(size), opt_(std::move(options)) {}

const std::uint8_t* Engine::ptr_at(std::uint64_t offset, std::size_t length) const {
    if (offset <= size_ && length <= static_cast<std::uint64_t>(size_) - offset) {
        return img_ + static_cast<std::size_t>(offset);
    }
    return nullptr;
}

std::uint64_t Engine::sector_byte_base(std::uint32_t lba) const {
    return static_cast<std::uint64_t>(lba) * opt_.sector_size;
}

SourceLocation Engine::location_at(std::uint64_t offset, std::string label) const {
    SourceLocation location(std::move(label));
    location.set_offset(offset);
    if (opt_.sector_size != 0) {
        location.lba = static_cast<std::uint32_t>(offset / opt_.sector_size);
        location.has_lba = true;
    }
    return location;
}

void Engine::add_finding(Finding finding) {
    findings_.push_back(std::move(finding));
}

void Engine::add_budget_note_once() {
    if (budget_hit_) return;
    budget_hit_ = true;
    result_.truncated_by_budget = true;
    Finding finding(rule::kScanBudget, Severity::Info,
                    "Scan stopped early because a safety budget was reached",
                    "The image contains more records/entries/chains than the configured "
                    "limits; results below may be incomplete.");
    add_finding(std::move(finding));
}

void Engine::report_endian_mismatch(const char* field, std::uint64_t field_offset,
                                    std::uint32_t le_value, std::uint32_t be_value,
                                    const SourceLocation& context,
                                    const std::string& path) {
    Finding finding(rule::kEndianMismatch, Severity::High,
                    std::string("Dual-endian field disagreement in ") + field,
                    "The little-endian and big-endian copies of this ECMA-119 7.3.x "
                    "field contain different values. A parser that trusts only one "
                    "byte order can be misled by this disguised inconsistency.");
    SourceLocation field_location = location_at(field_offset, std::string(field) + " (LE/BE pair)");
    if (!path.empty()) field_location.set_path(path);
    finding.add_location(field_location);
    SourceLocation context_copy = context;
    if (!path.empty()) context_copy.set_path(path);
    finding.add_location(std::move(context_copy));
    finding.add_evidence("field", field);
    finding.add_evidence("little_endian", "0x" + detail::to_hex(le_value, 8));
    finding.add_evidence("big_endian", "0x" + detail::to_hex(be_value, 8));
    finding.add_evidence("le_dec", detail::to_dec(le_value));
    finding.add_evidence("be_dec", detail::to_dec(be_value));
    add_finding(std::move(finding));
}

void Engine::check_range_arithmetic(std::uint32_t lba, std::uint32_t offset,
                                    std::uint32_t length, std::uint64_t byte_end,
                                    std::uint64_t sector_end,
                                    const SourceLocation& location,
                                    const char* context_name) {
    const bool byte_overflow_32 = byte_end > 0xFFFFFFFFULL;
    const bool sector_overflow_32 = sector_end > 0xFFFFFFFFULL;
    if (!byte_overflow_32 && !sector_overflow_32) return;

    Finding finding(rule::kIntegerOverflow, Severity::High,
                    std::string("32-bit LBA/length arithmetic overflow in ") + context_name,
                    "The untrusted 32-bit LBA, offset and length values make the canonical "
                    "range computation exceed 32 bits; native 32-bit arithmetic would wrap "
                    "and produce a bogus short range or offset.");
    finding.add_location(location);
    finding.add_evidence("lba", detail::to_dec(lba));
    finding.add_evidence("offset", detail::to_dec(offset));
    finding.add_evidence("length", detail::to_dec(length));
    finding.add_evidence("computed_byte_end", "0x" + detail::to_hex(byte_end));
    finding.add_evidence("computed_sector_end", detail::to_dec(sector_end));
    finding.add_evidence("u32_byte_wrap", byte_overflow_32 ? "true" : "false");
    finding.add_evidence("u32_sector_wrap", sector_overflow_32 ? "true" : "false");
    add_finding(std::move(finding));
}

ScanResult Engine::run() {
    result_.image_size = size_;
    result_.sector_size = opt_.sector_size;
    result_.scanned = true;

    const std::uint64_t vd_first_offset =
        static_cast<std::uint64_t>(kVolumeDescriptorStartLba) * opt_.sector_size;
    if (size_ < vd_first_offset + 7) {
        Finding finding(rule::kTruncatedImage, Severity::Critical,
                        "Image is too small to contain the Volume Descriptor Set",
                        "The canonical Volume Descriptor Set starts at LBA 16; the buffer "
                        "does not even contain its header.");
        finding.add_location(location_at(0, "image start"));
        finding.add_evidence("image_size", detail::to_dec(size_));
        finding.add_evidence("required_for_vd_header", detail::to_dec(vd_first_offset + 7));
        add_finding(std::move(finding));
        finalize_result();
        return result_;
    }

    parse_volume_descriptors();
    expand_directory_tree();
    detect_child_graph_cycles();
    detect_relocation_pointer_cycles();
    if (opt_.analyze_sector_overlap) analyze_sector_overlaps();
    finalize_result();
    return result_;
}

void Engine::parse_volume_descriptors() {
    std::uint64_t offset =
        static_cast<std::uint64_t>(kVolumeDescriptorStartLba) * opt_.sector_size;

    for (std::uint32_t descriptor_index = 0;
         descriptor_index < opt_.max_vd_descriptors; ++descriptor_index) {
        const std::uint8_t* header = ptr_at(offset, 7);
        if (header == nullptr) {
            Finding finding(rule::kVdTruncated, Severity::High,
                            "Volume descriptor sector is truncated",
                            "The descriptor at the current LBA is not fully present in the buffer.");
            finding.add_location(location_at(offset, "volume descriptor"));
            add_finding(std::move(finding));
            return;
        }

        const std::uint8_t type_code = header[0];
        const bool magic_ok = std::memcmp(header + 1, "CD001", 5) == 0;
        const std::uint8_t version = header[6];
        const std::uint32_t lba = kVolumeDescriptorStartLba + descriptor_index;

        if (descriptor_index == 0 && !magic_ok) {
            Finding finding(rule::kNoVolumeDescriptor, Severity::High,
                            "No ISO 9660 Volume Descriptor at LBA 16",
                            "The canonical Primary Volume Descriptor slot does not carry the "
                            "CD001 standard identifier. The buffer is not a parseable ISO 9660 image.");
            SourceLocation location = location_at(offset, "expected PVD (LBA 16)");
            finding.add_location(location);
            finding.add_evidence("byte_at_type_slot", detail::to_hex(type_code, 2));
            add_finding(std::move(finding));
            return;
        }
        if (!magic_ok) {
            Finding finding(rule::kVdBadMagic, Severity::Medium,
                            "Volume descriptor has invalid CD001 magic",
                            "Descriptor walking stopped at a non-CD001 sector.");
            finding.add_location(location_at(offset, "volume descriptor"));
            add_finding(std::move(finding));
            return;
        }

        result_.iso9660_detected = true;
        ++result_.volume_descriptors;
        if (version != 1) {
            Finding finding(rule::kVdBadMagic, Severity::Low,
                            "Unexpected volume descriptor version",
                            "ECMA-119 volume descriptors use version byte 1.");
            finding.add_location(location_at(offset + 6, "VD version byte"));
            finding.add_evidence("version", detail::to_dec(version));
            add_finding(std::move(finding));
        }

        if (type_code == 255) {
            break;  // Volume Descriptor Set Terminator
        }
        if (type_code == 1 || type_code == 2) {
            if (type_code == 2 && !opt_.parse_supplementary_volume) {
                offset += opt_.sector_size;
                continue;
            }
            parse_volume(lba, offset, type_code);
        }
        offset += opt_.sector_size;
    }
}

void Engine::inspect_root_record(std::uint64_t root_offset, VolumeInfo& volume) {
    const std::uint8_t* root = ptr_at(root_offset, 34);
    SourceLocation root_location = location_at(root_offset + 0, "PVD root directory record");
    root_location.set_lba(volume.lba);
    if (root == nullptr) {
        Finding finding(rule::kDirRecordMalformed, Severity::High,
                        "PVD root directory record is truncated",
                        "The 34-byte root directory record embedded in the volume descriptor "
                        "is not fully present.");
        finding.add_location(root_location);
        add_finding(std::move(finding));
        return;
    }

    const std::uint8_t record_length = root[0];
    if (record_length < 34 || root_offset + record_length > size_) {
        Finding finding(rule::kDirRecordMalformed, Severity::High,
                         "PVD root directory record has an invalid length",
                         "The root directory record must be at least 34 bytes and fit inside "
                         "the volume descriptor sector.");
        finding.add_location(root_location);
        finding.add_evidence("record_length", detail::to_dec(record_length));
        add_finding(std::move(finding));
    }

    const detail::BothU32 extent = detail::read_both_u32(root + 2);
    const detail::BothU32 data_length = detail::read_both_u32(root + 10);
    if (extent.mismatch) {
        report_endian_mismatch("root_directory_record.extent", root_offset + 2,
                               extent.le, extent.be, root_location);
    }
    if (data_length.mismatch) {
        report_endian_mismatch("root_directory_record.data_length", root_offset + 10,
                               data_length.le, data_length.be, root_location);
    }
    if ((root[25] & 0x04) == 0) {
        Finding finding(rule::kDirRecordMalformed, Severity::Medium,
                        "PVD root record lacks the directory flag",
                        "The root directory record file flags must have bit 2 (0x04) set.");
        finding.add_location(location_at(root_offset + 25, "root record file flags"));
        add_finding(std::move(finding));
    }
    if (root[32] != 1 || root[33] != 0x00) {
        Finding finding(rule::kDirRecordMalformed, Severity::Medium,
                        "PVD root record file identifier is not 0x00",
                        "The root directory identifier must be a single byte 0x00.");
        finding.add_location(location_at(root_offset + 32, "root file identifier"));
        add_finding(std::move(finding));
    }

    volume.root_lba = extent.le;
    volume.root_data_length = data_length.le;
}

void Engine::parse_volume(std::uint32_t lba, std::uint64_t offset, std::uint8_t type) {
    const std::uint8_t* vd = ptr_at(offset, opt_.sector_size);
    VolumeInfo volume;
    volume.type_code = type;
    volume.lba = lba;
    volume.offset = offset;

    if (vd == nullptr) {
        Finding finding(rule::kVdTruncated, Severity::High,
                        "Volume descriptor sector is truncated",
                        "The full descriptor block is not present in the buffer.");
        finding.add_location(location_at(offset, "volume descriptor"));
        add_finding(std::move(finding));
        result_.volumes.push_back(std::move(volume));
        return;
    }

    volume.standard_id.assign(reinterpret_cast<const char*>(vd + 1), 5);
    volume.version = vd[6];
    volume.volume_id = detail::trim_padded(std::string(reinterpret_cast<const char*>(vd + 40), 32));

    const detail::BothU16 set_size = detail::read_both_u16(vd + 120);
    const detail::BothU16 sequence = detail::read_both_u16(vd + 124);
    const detail::BothU16 block_size = detail::read_both_u16(vd + 128);
    const detail::BothU32 space_size = detail::read_both_u32(vd + 80);
    const detail::BothU32 table_size = detail::read_both_u32(vd + 132);

    const SourceLocation vd_context = location_at(offset, type == 1 ? "PVD" : "SVD");
    if (set_size.mismatch) {
        report_endian_mismatch("volume_set_size", offset + 120, set_size.le, set_size.be, vd_context);
        volume.dual_endian_consistent = false;
    }
    if (sequence.mismatch) {
        report_endian_mismatch("volume_sequence_number", offset + 124, sequence.le, sequence.be, vd_context);
        volume.dual_endian_consistent = false;
    }
    if (block_size.mismatch) {
        report_endian_mismatch("logical_block_size", offset + 128, block_size.le, block_size.be, vd_context);
        volume.dual_endian_consistent = false;
    }
    if (space_size.mismatch) {
        report_endian_mismatch("volume_space_size", offset + 80, space_size.le, space_size.be, vd_context);
        volume.dual_endian_consistent = false;
    }
    if (table_size.mismatch) {
        report_endian_mismatch("path_table_size", offset + 132, table_size.le, table_size.be, vd_context);
        volume.dual_endian_consistent = false;
    }

    volume.logical_block_size_le = block_size.le;
    volume.logical_block_size_be = block_size.be;
    volume.volume_space_size_le = space_size.le;
    volume.volume_space_size_be = space_size.be;
    volume.path_table_size_le = table_size.le;
    volume.path_table_size_be = table_size.be;
    volume.type_l_path_table_lba = detail::read_u32_le(vd + 140);
    volume.type_m_path_table_lba = detail::read_u32_be(vd + 148);

    if (block_size.le != kDefaultSectorSize) {
        Finding finding(rule::kBlockSizeUnusual, Severity::Info,
                        "Logical block size is not the CD-ROM default 2048",
                        "LBA-to-offset mapping in this scanner uses the configured sector size; "
                        "verify the image geometry for non-2048 logical blocks.");
        finding.add_location(location_at(offset + 128, "logical block size"));
        finding.add_evidence("logical_block_size", detail::to_dec(block_size.le));
        add_finding(std::move(finding));
    }

    inspect_root_record(offset + 156, volume);

    SourceLocation l_context =
        location_at(offset + 140, "Location of Type-L (little-endian) path table");
    SourceLocation m_context =
        location_at(offset + 148, "Location of Type-M (big-endian) path table");

    std::vector<PathEntry> table_l =
        parse_path_table(volume.type_l_path_table_lba, table_size.le, false, l_context);
    std::vector<PathEntry> table_m =
        parse_path_table(volume.type_m_path_table_lba, table_size.le, true, m_context);

    if (type == 1) {
        pt_l_ = std::move(table_l);
        pt_m_ = std::move(table_m);
        cross_check_path_tables(vd_context);
    }

    result_.volumes.push_back(std::move(volume));
}

std::vector<PathEntry> Engine::parse_path_table(std::uint32_t lba, std::uint32_t table_size,
                                                bool big_endian, const SourceLocation& context) {
    std::vector<PathEntry> entries;
    if (table_size == 0) return entries;

    const std::uint64_t base = sector_byte_base(lba);
    if (!detail::in_bounds(size_, base, table_size)) {
        Finding finding(rule::kPathTableTruncated, Severity::High,
                        "Path table range is outside the image buffer",
                        "The path table declared by the volume descriptor cannot be read.");
        finding.add_location(context);
        finding.add_evidence("lba", detail::to_dec(lba));
        finding.add_evidence("table_size", detail::to_dec(table_size));
        finding.add_evidence("byte_start", "0x" + detail::to_hex(base));
        finding.add_evidence("image_size", detail::to_dec(size_));
        add_finding(std::move(finding));
        return entries;
    }

    const std::uint64_t end = base + table_size;
    std::uint64_t position = base;
    std::uint32_t count = 0;

    while (position < end) {
        const std::uint8_t* header = ptr_at(position, 8);
        if (header == nullptr) {
            Finding finding(rule::kPathTableMalformed, Severity::Medium,
                            "Path table record header is truncated", {});
            finding.add_location(location_at(position, "path table record"));
            add_finding(std::move(finding));
            break;
        }

        const std::uint8_t id_length = header[0];
        if (id_length == 0) {
            Finding finding(rule::kPathTableMalformed, Severity::Medium,
                           "Path table record has a zero directory identifier length",
                           "Path table records are packed and a zero length terminates the walk "
                           "only at the declared table end.");
            finding.add_location(location_at(position, "path table record"));
            add_finding(std::move(finding));
            break;
        }

        // Path-table fixed header is 8 bytes; padding makes the whole record even.
        const std::uint32_t padding = (8u + id_length) & 1u;
        const std::uint32_t record_total = 8u + id_length + padding;
        if (position + record_total > end) {
            Finding finding(rule::kPathTableMalformed, Severity::Medium,
                            "Path table record overruns the declared path table size", {});
            finding.add_location(location_at(position, "path table record"));
            finding.add_evidence("id_length", detail::to_dec(id_length));
            finding.add_evidence("record_total", detail::to_dec(record_total));
            finding.add_evidence("remaining", detail::to_dec(end - position));
            add_finding(std::move(finding));
            break;
        }

        PathEntry entry;
        entry.index = ++count;
        entry.id_len = id_length;
        entry.ext_attr = header[1];
        entry.extent = big_endian ? detail::read_u32_be(header + 2)
                                  : detail::read_u32_le(header + 2);
        entry.parent = big_endian ? detail::read_u16_be(header + 6)
                                  : detail::read_u16_le(header + 6);
        const std::uint8_t* name = ptr_at(position + 8, id_length);
        if (name != nullptr) entry.name.assign(name, name + id_length);
        entry.offset = position;

        if (entry.parent < 1 || entry.parent > count ||
            (count > 1 && entry.parent >= count)) {
            Finding finding(rule::kPathTableBadParent, Severity::Medium,
                            "Path table record has an out-of-range parent directory number",
                            "Parent numbers are 1-based record indices; the root is record 1 "
                            "and every other parent must precede its child.");
            finding.add_location(location_at(position + 6, "parent directory number"));
            finding.add_evidence("record_index", detail::to_dec(entry.index));
            finding.add_evidence("parent", detail::to_dec(entry.parent));
            add_finding(std::move(finding));
        }

        path_label_by_lba_[entry.extent] =
            detail::printable_bytes(entry.name.data(), entry.name.size(), 64);
        entries.push_back(std::move(entry));
        ++result_.path_table_records;

        if (count >= opt_.max_directory_records) {
            add_budget_note_once();
            break;
        }
        position += record_total;
    }

    return entries;
}

void Engine::cross_check_path_tables(const SourceLocation& context) {
    if (pt_l_.empty() && pt_m_.empty()) return;
    if (pt_l_.size() != pt_m_.size()) {
        Finding finding(rule::kPathTableConflict, Severity::High,
                        "Type-L and Type-M path tables have different record counts",
                        "The little-endian and big-endian path tables describe the same "
                        "directory hierarchy and must contain the same records.");
        finding.add_location(context);
        finding.add_evidence("type_l_records", detail::to_dec(pt_l_.size()));
        finding.add_evidence("type_m_records", detail::to_dec(pt_m_.size()));
        add_finding(std::move(finding));
        return;
    }

    std::size_t mismatches = 0;
    for (std::size_t i = 0; i < pt_l_.size(); ++i) {
        const PathEntry& left = pt_l_[i];
        const PathEntry& right = pt_m_[i];
        if (left.extent == right.extent && left.parent == right.parent &&
            left.name == right.name) {
            continue;
        }
        ++mismatches;
        Finding finding(rule::kPathTableConflict, Severity::High,
                        "Type-L/Type-M path table disagreement (endian disguise)",
                        "Corresponding path-table records disagree on extent, parent or name; "
                        "the two byte orders cannot both describe the same tree.");
        SourceLocation l_location = location_at(left.offset, "Type-L path table record");
        SourceLocation m_location = location_at(right.offset, "Type-M path table record");
        finding.add_location(l_location);
        finding.add_location(m_location);
        finding.add_evidence("record_index", detail::to_dec(left.index));
        finding.add_evidence("l_extent", "0x" + detail::to_hex(left.extent, 8));
        finding.add_evidence("m_extent", "0x" + detail::to_hex(right.extent, 8));
        finding.add_evidence("l_parent", detail::to_dec(left.parent));
        finding.add_evidence("m_parent", detail::to_dec(right.parent));
        add_finding(std::move(finding));
        if (mismatches >= 16) {
            add_budget_note_once();
            break;
        }
    }
}

SuspParseResult Engine::parse_susp_stream(std::uint64_t start, std::uint32_t length,
                                          std::uint32_t owner_lba,
                                          const std::string& owner_path,
                                          std::uint32_t dir_depth,
                                          const SourceLocation& context) {
    SuspParseResult parsed;
    (void)owner_lba;
    const std::uint64_t end = start + length;
    std::uint64_t position = start;

    while (position + 4 <= end && position + 4 <= size_) {
        const std::uint8_t* header = ptr_at(position, 4);
        if (header == nullptr) break;

        const char sig0 = static_cast<char>(header[0]);
        const char sig1 = static_cast<char>(header[1]);
        const std::uint8_t entry_length = header[2];
        const std::uint8_t entry_version = header[3];

        const bool signature_valid =
            sig0 >= 'A' && sig0 <= 'Z' && sig1 >= 'A' && sig1 <= 'Z';
        if (!signature_valid) {
            Finding finding(rule::kSuspMalformed, Severity::Medium,
                            "Invalid SUSP entry signature",
                            "System Use entries start with two uppercase signature bytes.");
            finding.add_location(location_at(position, "SUSP entry"));
            finding.add_evidence("bytes", detail::printable_bytes(header, 4));
            finding.add_location(context);
            add_finding(std::move(finding));
            parsed.malformed = true;
            break;
        }

        if (entry_length < 4 || position + entry_length > end) {
            Finding finding(rule::kSuspMalformed, Severity::Medium,
                            "SUSP entry length overruns its containing area",
                            "The entry length must be at least 4 and stay inside the SUA or "
                            "CE continuation window.");
            finding.add_location(location_at(position + 2, "SUSP entry length byte"));
            finding.add_evidence("signature", std::string(1, sig0) + sig1);
            finding.add_evidence("entry_length", detail::to_dec(entry_length));
            finding.add_evidence("area_remaining", detail::to_dec(end - position));
            add_finding(std::move(finding));
            parsed.malformed = true;
            break;
        }

        SuspEntry entry;
        entry.sig = std::string(1, sig0) + sig1;
        entry.length = entry_length;
        entry.version = entry_version;
        entry.offset = position;
        if (entry_length > 4) {
            const std::uint8_t* payload = ptr_at(position + 4, entry_length - 4);
            if (payload != nullptr) {
                entry.payload.assign(payload, payload + (entry_length - 4));
            }
        }
        parsed.entries.push_back(entry);
        ++result_.susp_entries_parsed;

        const std::string signature = entry.sig;

        if (signature == "SP") {
            parsed.has_sp = true;
            if (entry_length >= 6 && img_[position + 4] == 0xBE &&
                img_[position + 5] == 0xEF) {
                parsed.sp_magic_ok = true;
            } else {
                Finding finding(rule::kSuspMalformed, Severity::Low,
                                "SP SUSP indicator lacks the BE EF magic",
                                "The SP entry should carry the 0xBE 0xEF sharing-protocol magic.");
                finding.add_location(location_at(position + 4, "SP magic bytes"));
                add_finding(std::move(finding));
            }
        } else if (signature == "CE") {
            if (entry_length < 28) {
                Finding finding(rule::kSuspMalformed, Severity::Medium,
                                "CE continuation entry has an invalid length",
                                "A CE entry carries three both-endian 32-bit ranges and is 28 bytes.");
                finding.add_location(location_at(position, "CE entry"));
                finding.add_evidence("entry_length", detail::to_dec(entry_length));
                add_finding(std::move(finding));
            } else {
                CeRef ce;
                ce.entry_offset = position;
                const detail::BothU32 block = detail::read_both_u32(img_ + position + 4);
                const detail::BothU32 offset = detail::read_both_u32(img_ + position + 12);
                const detail::BothU32 length = detail::read_both_u32(img_ + position + 20);
                ce.block_le = block.le; ce.block_be = block.be; ce.block_mismatch = block.mismatch;
                ce.offset_le = offset.le; ce.offset_be = offset.be; ce.offset_mismatch = offset.mismatch;
                ce.length_le = length.le; ce.length_be = length.be; ce.length_mismatch = length.mismatch;
                SourceLocation ce_context = location_at(position, "CE continuation entry");
                ce_context.set_path(owner_path);
                if (block.mismatch)
                    report_endian_mismatch("CE.block_location", position + 4, block.le, block.be,
                                           ce_context, owner_path);
                if (offset.mismatch)
                    report_endian_mismatch("CE.offset", position + 12, offset.le, offset.be,
                                           ce_context, owner_path);
                if (length.mismatch)
                    report_endian_mismatch("CE.length", position + 20, length.le, length.be,
                                           ce_context, owner_path);
                parsed.ces.push_back(std::move(ce));
                ++result_.ce_entries_found;
            }
        } else if (signature == "CL" || signature == "PL") {
            if (entry_length < 12) {
                Finding finding(rule::kSuspMalformed, Severity::Medium,
                                signature + " relocation entry has an invalid length",
                                "A " + signature + " entry carries one both-endian 32-bit LBA "
                                "and is 12 bytes.");
                finding.add_location(location_at(position, signature + " entry"));
                finding.add_evidence("entry_length", detail::to_dec(entry_length));
                add_finding(std::move(finding));
            } else {
                LinkRef link;
                link.kind = signature;
                link.entry_offset = position;
                const detail::BothU32 target = detail::read_both_u32(img_ + position + 4);
                link.target_le = target.le;
                link.target_be = target.be;
                link.mismatch = target.mismatch;
                if (target.mismatch) {
                    SourceLocation link_context = location_at(position, signature + " entry");
                    link_context.set_path(owner_path);
                    report_endian_mismatch((signature + ".location").c_str(), position + 4,
                                           target.le, target.be, link_context, owner_path);
                }
                parsed.links.push_back(std::move(link));
                if (signature == "CL") ++result_.cl_entries_found;
                else ++result_.pl_entries_found;
            }
        } else if (signature == "RE") {
            parsed.has_re = true;
            ++result_.re_entries_found;
        } else if (signature == "NM") {
            if (entry_length < 5) {
                Finding finding(rule::kSuspMalformed, Severity::Medium,
                                "NM name entry has an invalid length", {});
                finding.add_location(location_at(position, "NM entry"));
                add_finding(std::move(finding));
            } else {
                NmRef nm;
                nm.entry_offset = position;
                nm.flags = img_[position + 4];
                nm.name_offset = position + 5;
                nm.name.assign(img_ + position + 5, img_ + position + entry_length);
                parsed.nms.push_back(nm);
                ++result_.nm_entries_found;
                analyze_nm(parsed.nms.back(), owner_path);
            }
        } else if (signature == "SL") {
            if (entry_length < 5) {
                Finding finding(rule::kSuspMalformed, Severity::Medium,
                                "SL symbolic-link entry has an invalid length", {});
                finding.add_location(location_at(position, "SL entry"));
                add_finding(std::move(finding));
            } else {
                SlRef sl;
                sl.entry_offset = position;
                sl.flags = img_[position + 4];
                std::uint64_t component_position = position + 5;
                const std::uint64_t component_end = position + entry_length;
                bool component_error = false;
                while (component_position + 2 <= component_end) {
                    const std::uint8_t component_flags = img_[component_position];
                    const std::uint8_t component_length = img_[component_position + 1];
                    if (component_position + 2 + component_length > component_end) {
                        Finding finding(rule::kSuspMalformed, Severity::High,
                                        "SL link component overruns the SL record",
                                        "A component declares a text length that runs past the "
                                        "System Use entry; a naive parser would read out of bounds.");
                        finding.add_location(
                            location_at(component_position + 1, "SL component length byte"));
                        finding.add_evidence("component_flags",
                                            detail::to_dec(component_flags));
                        finding.add_evidence("component_length",
                                            detail::to_dec(component_length));
                        finding.add_evidence("record_remaining",
                                            detail::to_dec(component_end - component_position));
                        add_finding(std::move(finding));
                        component_error = true;
                        break;
                    }
                    SlComponent component;
                    component.flags = component_flags;
                    component.length = component_length;
                    component.text_offset = component_position + 2;
                    if (component_length > 0) {
                        component.text.assign(img_ + component_position + 2,
                                               img_ + component_position + 2 + component_length);
                    }
                    sl.components.push_back(std::move(component));
                    component_position += 2 + component_length;
                }
                if (!component_error) {
                    parsed.sls.push_back(std::move(sl));
                    ++result_.sl_entries_found;
                    analyze_sl(parsed.sls.back(), dir_depth, owner_path);
                }
            }
        }

        position += entry_length;
    }

    return parsed;
}

void Engine::analyze_nm(const NmRef& nm, const std::string& owner_path) {
    const std::vector<std::uint8_t>& name = nm.name;

    for (std::size_t i = 0; i < name.size(); ++i) {
        if (name[i] != 0) continue;
        Finding finding(rule::kNmNulInjection, Severity::Critical,
                        "NUL byte injection in Rock Ridge NM name",
                        "The alternate filename contains an embedded NUL. Hosts that treat "
                        "the name as a C string truncate it, enabling name confusion and "
                        "path-injection attacks.");
        SourceLocation location = location_at(nm.name_offset + i, "NUL inside NM name");
        location.set_path(owner_path);
        finding.add_location(location);
        finding.add_location(location_at(nm.entry_offset, "NM entry header")
                                 .set_path(owner_path));
        finding.add_evidence("nm_flags", detail::to_dec(nm.flags));
        finding.add_evidence("name_preview",
                             detail::printable_bytes(name.data(), name.size()));
        add_finding(std::move(finding));
    }

    std::size_t bad_offset = static_cast<std::size_t>(-1);
    std::string reasons;
    std::size_t segment_start = 0;
    for (std::size_t i = 0; i <= name.size(); ++i) {
        const bool at_end = i == name.size();
        const bool separator = !at_end && (name[i] == '/' || name[i] == '\\');
        if (at_end || separator) {
            const std::string segment(reinterpret_cast<const char*>(name.data()) + segment_start,
                                      i - segment_start);
            if (segment == "..") {
                if (bad_offset == static_cast<std::size_t>(-1)) bad_offset = segment_start;
                reasons += "parent segment '..'; ";
            }
            if (separator) {
                if (bad_offset == static_cast<std::size_t>(-1)) bad_offset = i;
                reasons += std::string("path separator '") + static_cast<char>(name[i]) + "'; ";
            }
            segment_start = i + 1;
        }
    }

    if (bad_offset != static_cast<std::size_t>(-1)) {
        Finding finding(rule::kNmPathEscape, Severity::High,
                        "Path traversal content in Rock Ridge NM name",
                        "An NM entry is a single filename component but contains parent "
                        "segments or path separators, which can escape the intended directory "
                        "when a host reconstructs paths.");
        SourceLocation location = location_at(nm.name_offset + bad_offset,
                                              "traversal byte in NM name");
        location.set_path(owner_path);
        finding.add_location(location);
        finding.add_location(location_at(nm.entry_offset, "NM entry header")
                                 .set_path(owner_path));
        finding.add_evidence("reasons", reasons.empty() ? "traversal" : reasons);
        finding.add_evidence("name_preview",
                             detail::printable_bytes(name.data(), name.size()));
        add_finding(std::move(finding));
    }
}

void Engine::analyze_sl(const SlRef& sl, std::uint32_t dir_depth,
                        const std::string& owner_path) {
    for (const SlComponent& component : sl.components) {
        for (std::size_t i = 0; i < component.text.size(); ++i) {
            if (component.text[i] != 0) continue;
            Finding finding(rule::kSlNulInjection, Severity::Critical,
                            "NUL byte injection in Rock Ridge SL symlink target",
                            "The symbolic-link component text contains an embedded NUL, which "
                            "truncates the target for C-string consumers.");
            SourceLocation location =
                location_at(component.text_offset + i, "NUL inside SL component text");
            location.set_path(owner_path);
            finding.add_location(location);
            finding.add_location(location_at(sl.entry_offset, "SL entry header")
                                     .set_path(owner_path));
            add_finding(std::move(finding));
        }
    }

    struct Token {
        std::string text;
        std::uint64_t offset = 0;
        std::uint8_t special = 0;  // 0=text, 2=CURRENT, 4=PARENT, 8=ROOT
    };
    std::vector<Token> tokens;
    std::string pending;
    std::uint64_t pending_offset = 0;
    bool have_pending = false;
    auto flush_pending = [&]() {
        if (!have_pending) return;
        tokens.push_back(Token{pending, pending_offset, 0});
        pending.clear();
        have_pending = false;
    };

    for (const SlComponent& component : sl.components) {
        const std::uint8_t flags = component.flags;
        if (flags & (0x02u | 0x04u | 0x08u)) {
            flush_pending();
            Token token;
            token.special = static_cast<std::uint8_t>(flags & (0x02u | 0x04u | 0x08u));
            token.offset = component.text_offset >= 2 ? component.text_offset - 2
                                                       : sl.entry_offset;
            tokens.push_back(token);
        } else {
            const std::string text(reinterpret_cast<const char*>(component.text.data()),
                                    component.text.size());
            if (have_pending) {
                pending += text;
            } else {
                pending = text;
                pending_offset = component.text_offset;
                have_pending = true;
            }
            if ((flags & 0x01u) == 0) flush_pending();
        }
    }
    flush_pending();

    long long depth = static_cast<long long>(dir_depth);
    bool absolute = false;
    bool escaped = false;
    int parent_count = 0;
    int extra_parents = 0;
    std::uint64_t escape_offset = std::numeric_limits<std::uint64_t>::max();
    std::uint64_t parent_offset = std::numeric_limits<std::uint64_t>::max();
    std::string target_display;

    auto note_parent = [&](std::uint64_t offset) {
        ++parent_count;
        if (parent_offset == std::numeric_limits<std::uint64_t>::max()) parent_offset = offset;
        if (depth > 0) {
            --depth;
        } else {
            escaped = true;
            ++extra_parents;
            if (escape_offset == std::numeric_limits<std::uint64_t>::max()) escape_offset = offset;
        }
    };

    for (const Token& token : tokens) {
        if (token.special & 0x08u) {
            absolute = true;
            depth = 0;
            target_display += "/";
            if (parent_offset == std::numeric_limits<std::uint64_t>::max())
                parent_offset = token.offset;
        }
        if (token.special & 0x02u) {
            target_display += "./";
        }
        if (token.special & 0x04u) {
            target_display += "../";
            note_parent(token.offset);
        }
        if (token.special == 0) {
            std::size_t cursor = 0;
            if (!token.text.empty() && (token.text[0] == '/' || token.text[0] == '\\')) {
                absolute = true;
                depth = 0;
                target_display += "/";
                cursor = 1;
            }
            std::size_t segment_start = cursor;
            for (std::size_t i = cursor; i <= token.text.size(); ++i) {
                const bool at_end = i == token.text.size();
                const bool separator =
                    !at_end && (token.text[i] == '/' || token.text[i] == '\\');
                if (at_end || separator) {
                    const std::string segment =
                        token.text.substr(segment_start, i - segment_start);
                    const std::uint64_t segment_offset = token.offset + segment_start;
                    if (segment == "..") {
                        target_display += "..";
                        note_parent(segment_offset);
                    } else if (segment == ".") {
                        target_display += ".";
                    } else {
                        depth++;
                        target_display += segment;
                    }
                    if (separator) target_display += '/';
                    segment_start = i + 1;
                }
            }
        }
    }

    if (escaped) {
        Finding finding(rule::kSlPathEscape, Severity::High,
                         "Symbolic link target escapes the image root via parent traversal",
                         "Resolving the SL components against the containing directory depth "
                         "requires more '..' steps than the directory hierarchy contains; a "
                         "host extraction or follow operation can leave the image root.");
        SourceLocation location = location_at(escape_offset, "root-escaping '..' component");
        location.set_path(owner_path);
        finding.add_location(location);
        finding.add_location(location_at(sl.entry_offset, "SL entry header")
                                 .set_path(owner_path));
        finding.add_evidence("containing_depth", detail::to_dec(dir_depth));
        finding.add_evidence("parent_components", detail::to_dec(parent_count));
        finding.add_evidence("extra_parent_steps", detail::to_dec(extra_parents));
        finding.add_evidence("resolved_depth", detail::to_dec(depth < 0 ? 0 : depth));
        finding.add_evidence("target", detail::printable_string(target_display));
        add_finding(std::move(finding));
    } else if (parent_count > 0 || absolute) {
        Finding finding(rule::kSlParentRef, Severity::Medium,
                        "Symbolic link contains parent or absolute reference",
                        "The SL target uses '..' or an absolute root. In this image the "
                        "reference stays inside the image root, but hosts that resolve links "
                        "against a host filesystem should treat it as traversal-capable.");
        SourceLocation location =
            location_at(parent_offset != std::numeric_limits<std::uint64_t>::max()
                            ? parent_offset
                            : sl.entry_offset,
                        "parent/root SL component");
        location.set_path(owner_path);
        finding.add_location(location);
        finding.add_location(location_at(sl.entry_offset, "SL entry header")
                                 .set_path(owner_path));
        finding.add_evidence("absolute", absolute ? "true" : "false");
        finding.add_evidence("parent_components", detail::to_dec(parent_count));
        finding.add_evidence("target", detail::printable_string(target_display));
        add_finding(std::move(finding));
    }
}

void Engine::expand_ce(const CeRef& ce, std::uint32_t owner_lba,
                      const std::string& owner_path, std::uint32_t dir_depth,
                      const SourceLocation& origin, std::vector<SourceLocation>* chain) {
    if (!opt_.follow_ce_continuation) return;

    const std::uint64_t start = sector_byte_base(ce.block_le) + ce.offset_le;
    const std::uint64_t length = ce.length_le;
    const std::uint64_t end = start + length;
    const std::uint64_t sector_count =
        (static_cast<std::uint64_t>(length) + opt_.sector_size - 1) / opt_.sector_size;
    const std::uint64_t sector_end = static_cast<std::uint64_t>(ce.block_le) + sector_count;

    SourceLocation ce_location = location_at(ce.entry_offset, "CE continuation entry");
    ce_location.set_path(owner_path);
    check_range_arithmetic(ce.block_le, ce.offset_le, ce.length_le, end, sector_end,
                           ce_location, "CE continuation");

    if (end > size_ || start > size_) {
        Finding finding(rule::kCeOob, Severity::High,
                        "CE continuation window crosses the image boundary",
                        "The CE block/offset/length triple addresses a byte range that is not "
                        "fully contained in the buffer; a parser following it would read out "
                        "of bounds (including cross-sector windows).");
        finding.add_location(ce_location);
        finding.add_location(origin);
        finding.add_evidence("block_lba", detail::to_dec(ce.block_le));
        finding.add_evidence("offset", detail::to_dec(ce.offset_le));
        finding.add_evidence("length", detail::to_dec(ce.length_le));
        finding.add_evidence("byte_start", "0x" + detail::to_hex(start));
        finding.add_evidence("byte_end", "0x" + detail::to_hex(end));
        finding.add_evidence("image_size", detail::to_dec(size_));
        add_finding(std::move(finding));
        return;
    }

    const std::pair<std::uint64_t, std::uint64_t> window_key{start, end};
    if (ce_done_.count(window_key)) {
        return;
    }
    if (ce_active_.count(window_key)) {
        Finding finding(rule::kCeCycle, Severity::Critical,
                         "CE continuation pointers form a cycle",
                         "Following CE entries revisits an already-active continuation window; "
                         "a naive CE walker would loop forever.");
        if (chain != nullptr) {
            for (const SourceLocation& chain_location : *chain) {
                finding.add_location(chain_location);
            }
        }
        finding.add_location(ce_location);
        finding.add_location(origin);
        finding.add_evidence("window_start", "0x" + detail::to_hex(start));
        finding.add_evidence("window_end", "0x" + detail::to_hex(end));
        finding.add_evidence("ce_hops", detail::to_dec(ce_hops_));
        add_finding(std::move(finding));
        return;
    }

    if (ce_hops_ >= opt_.max_ce_hops) {
        add_budget_note_once();
        return;
    }

    ce_active_.insert(window_key);
    ++ce_hops_;
    ++result_.ce_windows_expanded;

    std::vector<SourceLocation> next_chain;
    if (chain != nullptr) next_chain = *chain;
    next_chain.push_back(ce_location);

    SuspParseResult continuation =
        parse_susp_stream(start, static_cast<std::uint32_t>(length), owner_lba, owner_path,
                          dir_depth, ce_location);

    for (const LinkRef& link : continuation.links) {
        GEdge edge;
        edge.from = owner_lba;
        edge.to = link.target_le;
        edge.kind = link.kind;
        edge.via = "SUSP entry inside CE continuation window";
        edge.record_role = "ce";
        edge.loc = location_at(link.entry_offset, link.kind + " entry in CE block");
        edge.loc.set_path(owner_path);
        edges_.push_back(std::move(edge));
    }
    if (continuation.has_re) re_nodes_.insert(owner_lba);

    for (const CeRef& child_ce : continuation.ces) {
        expand_ce(child_ce, owner_lba, owner_path, dir_depth, ce_location, &next_chain);
    }

    ce_active_.erase(window_key);
    ce_done_.insert(window_key);
}

DirRecord Engine::parse_directory_record(std::uint64_t offset, std::uint64_t /*limit*/,
                                         std::uint32_t index, std::uint32_t owner_lba,
                                         const std::string& owner_path,
                                         std::uint32_t dir_depth,
                                         const std::string& record_role) {
    DirRecord record;
    record.offset = offset;
    record.index = index;
    record.rec_len = img_[offset];
    record.ext_attr_len = img_[offset + 1];

    // The fixed directory-record header through the file-identifier-length byte
    // is 33 bytes. A shorter declared record is malformed; never read past it.
    const std::uint8_t* fixed_header = ptr_at(offset, 33);
    if (record.rec_len < 33 || fixed_header == nullptr) {
        Finding finding(rule::kDirRecordMalformed, Severity::Medium,
                        "Directory record is shorter than its 33-byte fixed header",
                        "The record length field is too small to contain the standard fields.");
        finding.add_location(location_at(offset, "directory record"));
        finding.add_evidence("record_length", detail::to_dec(record.rec_len));
        add_finding(std::move(finding));
        return record;
    }

    SourceLocation record_context =
        location_at(offset, "directory record (" + record_role + ")");
    record_context.set_path(owner_path);

    const detail::BothU32 extent = detail::read_both_u32(fixed_header + 2);
    const detail::BothU32 data_length = detail::read_both_u32(fixed_header + 10);
    record.extent_le = extent.le;
    record.extent_be = extent.be;
    record.extent_mismatch = extent.mismatch;
    record.size_le = data_length.le;
    record.size_be = data_length.be;
    record.size_mismatch = data_length.mismatch;
    if (extent.mismatch) {
        report_endian_mismatch("directory_record.extent", offset + 2, extent.le, extent.be,
                               record_context, owner_path);
    }
    if (data_length.mismatch) {
        report_endian_mismatch("directory_record.data_length", offset + 10,
                               data_length.le, data_length.be, record_context, owner_path);
    }

    record.flags = fixed_header[25];
    record.file_id_len = fixed_header[32];

    if (33u + record.file_id_len > record.rec_len) {
        Finding finding(rule::kDirRecordMalformed, Severity::Medium,
                        "Directory record file identifier exceeds record length", {});
        finding.add_location(location_at(offset + 32, "file identifier length"));
        finding.add_evidence("file_id_len", detail::to_dec(record.file_id_len));
        finding.add_evidence("record_length", detail::to_dec(record.rec_len));
        add_finding(std::move(finding));
        return record;
    }

    record.file_id.assign(img_ + offset + 33, img_ + offset + 33 + record.file_id_len);

    // Padding makes the pre-SUA portion even: fixed header is 33 bytes.
    const std::uint32_t padding = (33u + record.file_id_len) & 1u;
    std::uint32_t sua_relative = 33u + record.file_id_len + padding;
    if (sua_relative > record.rec_len) sua_relative = record.rec_len;
    record.sua_offset = offset + sua_relative;
    record.sua_len = record.rec_len - sua_relative;

    if (record.sua_len > 0) {
        record.susp = parse_susp_stream(record.sua_offset, record.sua_len, owner_lba,
                                        owner_path, dir_depth, record_context);
    }
    return record;
}

void Engine::register_claim(std::uint32_t lba, std::uint32_t byte_length, bool is_dir,
                            int role, const std::string& label, const std::string& path,
                            const SourceLocation& location) {
    const std::uint64_t start_sector = lba;
    const std::uint64_t sector_count =
        (static_cast<std::uint64_t>(byte_length) + opt_.sector_size - 1) / opt_.sector_size;
    const std::uint64_t end_sector = start_sector + sector_count;
    const std::uint64_t byte_end = sector_byte_base(lba) + byte_length;

    check_range_arithmetic(lba, 0, byte_length, byte_end, end_sector, location,
                           is_dir ? "directory extent" : "file extent");

    if (!is_dir && byte_end > size_) {
        Finding finding(rule::kExtentOob, Severity::High,
                        "File extent range is outside the image buffer",
                        "The file's LBA and data length address bytes beyond the image.");
        finding.add_location(location);
        finding.add_evidence("lba", detail::to_dec(lba));
        finding.add_evidence("data_length", detail::to_dec(byte_length));
        finding.add_evidence("byte_end", "0x" + detail::to_hex(byte_end));
        finding.add_evidence("image_size", detail::to_dec(size_));
        add_finding(std::move(finding));
    }

    Claim claim;
    claim.start_sector = start_sector;
    claim.end_sector = end_sector;
    claim.lba = lba;
    claim.byte_len = byte_length;
    claim.is_dir = is_dir;
    claim.role = role;
    claim.label = label;
    claim.path = path;
    claim.loc = location;
    claims_.push_back(std::move(claim));
}

std::vector<DirTask> Engine::process_directory_stream(const DirTask& task) {
    std::vector<DirTask> children;
    const std::uint32_t lba = task.lba;
    const std::uint32_t declared_length = task.data_length;
    const std::uint64_t base = sector_byte_base(lba);
    const std::uint64_t declared_end = base + declared_length;
    std::uint64_t parse_limit = declared_end;

    if (base >= size_) {
        Finding finding(rule::kDirStreamOob, Severity::High,
                        "Directory stream LBA is beyond the image",
                        "The directory record stream starts at an LBA whose sector is not "
                        "present in the buffer.");
        SourceLocation location = task.origin;
        location.set_offset(base).set_lba(lba);
        finding.add_location(location);
        finding.add_evidence("lba", detail::to_dec(lba));
        finding.add_evidence("byte_start", "0x" + detail::to_hex(base));
        finding.add_evidence("image_size", detail::to_dec(size_));
        add_finding(std::move(finding));
        return children;
    }

    if (declared_end > size_) {
        Finding finding(rule::kDirStreamOob, Severity::High,
                        "Directory record stream extends beyond the image",
                        "The declared directory data length runs past the end of the buffer; "
                        "the stream is parsed only within available bytes.");
        SourceLocation location = task.origin;
        location.set_offset(base).set_lba(lba);
        finding.add_location(location);
        finding.add_evidence("lba", detail::to_dec(lba));
        finding.add_evidence("data_length", detail::to_dec(declared_length));
        finding.add_evidence("declared_end", "0x" + detail::to_hex(declared_end));
        finding.add_evidence("image_size", detail::to_dec(size_));
        add_finding(std::move(finding));
        parse_limit = size_;
        const std::uint64_t sector_count =
            (static_cast<std::uint64_t>(declared_length) + opt_.sector_size - 1) /
            opt_.sector_size;
        check_range_arithmetic(lba, 0, declared_length, declared_end,
                               static_cast<std::uint64_t>(lba) + sector_count, location,
                               "directory stream");
    }

    std::uint64_t position = base;
    std::uint32_t index = 0;

    while (position < parse_limit) {
        if (result_.directory_records_parsed >= opt_.max_directory_records) {
            add_budget_note_once();
            return children;
        }
        const std::uint8_t* length_byte = ptr_at(position, 1);
        if (length_byte == nullptr) break;
        const std::uint8_t record_length = img_[position];

        if (record_length == 0) {
            Finding finding(rule::kDirRecordMalformed, Severity::Medium,
                            "Zero-length directory record inside directory stream",
                            "A record length of 0 makes the stream impossible to advance; "
                            "parsing of this directory stops.");
            finding.add_location(location_at(position, "directory record length byte"));
            add_finding(std::move(finding));
            return children;
        }
        if (position + record_length > parse_limit || position + record_length > size_) {
            Finding finding(rule::kDirRecordMalformed, Severity::Medium,
                            "Directory record length overruns the directory stream",
                            "The declared record extends past the end of its directory data.");
            finding.add_location(location_at(position, "directory record"));
            finding.add_evidence("record_length", detail::to_dec(record_length));
            finding.add_evidence("stream_remaining",
                                 detail::to_dec(parse_limit > position ? parse_limit - position : 0));
            add_finding(std::move(finding));
            return children;
        }

        DirRecord record = parse_directory_record(position, parse_limit, index, lba, task.path,
                                                  task.depth, "stream");
        ++index;
        ++result_.directory_records_parsed;

        const bool is_dot = record.file_id_len == 1 && record.file_id.size() == 1 &&
                            record.file_id[0] == 0x00;
        const bool is_dotdot = record.file_id_len == 1 && record.file_id.size() == 1 &&
                               record.file_id[0] == 0x01;
        const int claim_role = is_dot ? 2 : is_dotdot ? 3 : (record.flags & 0x04) ? 1 : 0;

        std::string display_name;
        if (is_dot) display_name = ".";
        else if (is_dotdot) display_name = "..";
        else if (!record.susp.nms.empty()) {
            display_name = detail::printable_bytes(record.susp.nms.front().name.data(),
                                                  record.susp.nms.front().name.size(), 64);
        } else {
            display_name = detail::printable_bytes(record.file_id.data(), record.file_id.size(), 64);
        }
        const std::string record_path = join_path(task.path, display_name);

        SourceLocation record_location = location_at(position, "directory record " + display_name);
        record_location.set_path(task.path);
        record_location.set_record_index(index - 1);

        register_claim(record.extent_le, record.size_le, (record.flags & 0x04) != 0,
                       claim_role, display_name, task.path, record_location);

        if (is_dot && record.extent_le != lba) {
            Finding finding(rule::kDirRecordMalformed, Severity::Medium,
                            "The '.' record extent does not match its containing directory LBA",
                            "A dot record must point at the directory stream that contains it; "
                            "the mismatch is a relocation/alias inconsistency.");
            finding.add_location(location_at(record.offset + 2, "dot record extent"));
            finding.add_evidence("stream_lba", detail::to_dec(lba));
            finding.add_evidence("dot_extent", detail::to_dec(record.extent_le));
            add_finding(std::move(finding));
        }

        for (const LinkRef& link : record.susp.links) {
            GEdge edge;
            edge.from = lba;
            edge.to = link.target_le;
            edge.kind = link.kind;
            edge.via = display_name;
            edge.record_role = is_dotdot ? "dotdot" : is_dot ? "dot" : "normal";
            edge.loc = location_at(link.entry_offset, link.kind + " entry in " + display_name);
            edge.loc.set_path(task.path);
            edges_.push_back(std::move(edge));
        }
        if (record.susp.has_re) re_nodes_.insert(lba);

        for (const CeRef& ce : record.susp.ces) {
            expand_ce(ce, lba, task.path, task.depth, record_location, nullptr);
        }

        if ((record.flags & 0x04) != 0 && !is_dot && !is_dotdot) {
            std::uint32_t target_lba = record.extent_le;
            bool via_cl = false;
            SourceLocation child_location = record_location;
            for (const LinkRef& link : record.susp.links) {
                if (link.kind == "CL") {
                    target_lba = link.target_le;
                    via_cl = true;
                    child_location = location_at(link.entry_offset,
                                                 "CL child link for " + display_name);
                    child_location.set_path(task.path);
                    break;
                }
            }

            GEdge child_edge;
            child_edge.from = lba;
            child_edge.to = target_lba;
            child_edge.kind = via_cl ? "child+CL" : "child";
            child_edge.via = display_name;
            child_edge.record_role = "normal";
            child_edge.loc = child_location;
            edges_.push_back(std::move(child_edge));

            if (task.depth + 1 > opt_.max_directory_depth) {
                add_budget_note_once();
            } else {
                DirTask child;
                child.lba = target_lba;
                child.data_length = record.size_le;
                child.path = record_path;
                child.depth = task.depth + 1;
                child.parent_lba = lba;
                child.origin = child_location;
                children.push_back(std::move(child));
            }
        }

        position += record_length;
    }

    return children;
}

void Engine::expand_directory_tree() {
    std::vector<DirTask> stack;
    std::unordered_set<std::uint32_t> enqueued;

    for (const VolumeInfo& volume : result_.volumes) {
        if (volume.root_lba == 0 && volume.root_data_length == 0) continue;
        DirTask root;
        root.lba = volume.root_lba;
        root.data_length = volume.root_data_length;
        root.path = "/";
        root.depth = 0;
        root.parent_lba = 0;
        root.origin = SourceLocation("root directory record in volume descriptor")
                          .set_offset(volume.offset + 156);
        if (enqueued.insert(root.lba).second) {
            stack.push_back(std::move(root));
            register_claim(volume.root_lba, volume.root_data_length, true, 4,
                           "volume descriptor root", "/",
                           SourceLocation("PVD/SVD root directory record")
                               .set_offset(volume.offset + 156));
        }
    }

    while (!stack.empty()) {
        DirTask task = std::move(stack.back());
        stack.pop_back();
        ++result_.directories_visited;

        std::vector<DirTask> children = process_directory_stream(task);
        for (DirTask& child : children) {
            if (enqueued.insert(child.lba).second) {
                stack.push_back(std::move(child));
            }
        }
    }
}

void Engine::detect_child_graph_cycles() {
    std::unordered_map<std::uint32_t, std::vector<std::size_t>> adjacency;
    std::vector<std::uint32_t> nodes;
    std::unordered_set<std::uint32_t> node_seen;

    for (std::size_t i = 0; i < edges_.size(); ++i) {
        const GEdge& edge = edges_[i];
        if (edge.kind.rfind("child", 0) != 0) continue;
        adjacency[edge.from].push_back(i);
        if (node_seen.insert(edge.from).second) nodes.push_back(edge.from);
        if (node_seen.insert(edge.to).second) nodes.push_back(edge.to);
    }

    std::unordered_map<std::uint32_t, int> color;
    std::unordered_map<std::uint32_t, std::size_t> path_position;
    std::vector<std::uint32_t> dfs_path;
    std::vector<std::size_t> edge_path;

    for (std::uint32_t root : nodes) {
        if (color[root] != 0) continue;
        std::vector<std::pair<std::uint32_t, std::size_t>> frames;
        color[root] = 1;
        path_position[root] = 0;
        dfs_path.push_back(root);
        frames.emplace_back(root, 0);

        while (!frames.empty()) {
            const std::uint32_t u = frames.back().first;
            std::size_t& next_index = frames.back().second;
            const auto adjacency_it = adjacency.find(u);
            if (adjacency_it == adjacency.end() ||
                next_index >= adjacency_it->second.size()) {
                color[u] = 2;
                path_position.erase(u);
                dfs_path.pop_back();
                if (!edge_path.empty()) edge_path.pop_back();
                frames.pop_back();
                continue;
            }

            const std::size_t edge_index = adjacency_it->second[next_index++];
            const GEdge& edge = edges_[edge_index];
            const std::uint32_t v = edge.to;
            if (color[v] == 0) {
                color[v] = 1;
                edge_path.push_back(edge_index);
                path_position[v] = dfs_path.size();
                dfs_path.push_back(v);
                frames.emplace_back(v, 0);
            } else if (color[v] == 1) {
                const std::size_t start = path_position[v];
                std::vector<std::uint32_t> cycle_nodes =
                    std::vector<std::uint32_t>(dfs_path.begin() +
                                                   static_cast<std::ptrdiff_t>(start),
                                               dfs_path.end());
                cycle_nodes.push_back(v);
                std::vector<std::size_t> cycle_edges =
                    std::vector<std::size_t>(edge_path.begin() +
                                                 static_cast<std::ptrdiff_t>(start),
                                             edge_path.end());
                cycle_edges.push_back(edge_index);
                emit_graph_cycle(cycle_nodes, cycle_edges, false);
            }
        }
    }
}

void Engine::detect_relocation_pointer_cycles() {
    std::unordered_map<std::uint32_t, std::vector<std::size_t>> adjacency;
    std::vector<std::uint32_t> nodes;
    std::unordered_set<std::uint32_t> node_seen;

    for (std::size_t i = 0; i < edges_.size(); ++i) {
        const GEdge& edge = edges_[i];
        if (edge.kind != "CL" && edge.kind != "PL") continue;
        adjacency[edge.from].push_back(i);
        if (node_seen.insert(edge.from).second) nodes.push_back(edge.from);
        if (node_seen.insert(edge.to).second) nodes.push_back(edge.to);
    }

    std::unordered_map<std::uint32_t, int> color;
    std::unordered_map<std::uint32_t, std::size_t> path_position;
    std::vector<std::uint32_t> dfs_path;
    std::vector<std::size_t> edge_path;

    for (std::uint32_t root : nodes) {
        if (color[root] != 0) continue;
        std::vector<std::pair<std::uint32_t, std::size_t>> frames;
        color[root] = 1;
        path_position[root] = 0;
        dfs_path.push_back(root);
        frames.emplace_back(root, 0);

        while (!frames.empty()) {
            const std::uint32_t u = frames.back().first;
            std::size_t& next_index = frames.back().second;
            const auto adjacency_it = adjacency.find(u);
            if (adjacency_it == adjacency.end() ||
                next_index >= adjacency_it->second.size()) {
                color[u] = 2;
                path_position.erase(u);
                dfs_path.pop_back();
                if (!edge_path.empty()) edge_path.pop_back();
                frames.pop_back();
                continue;
            }

            const std::size_t edge_index = adjacency_it->second[next_index++];
            const GEdge& edge = edges_[edge_index];
            const std::uint32_t v = edge.to;
            if (color[v] == 0) {
                color[v] = 1;
                edge_path.push_back(edge_index);
                path_position[v] = dfs_path.size();
                dfs_path.push_back(v);
                frames.emplace_back(v, 0);
            } else if (color[v] == 1) {
                const std::size_t start = path_position[v];
                std::vector<std::uint32_t> cycle_nodes =
                    std::vector<std::uint32_t>(dfs_path.begin() +
                                                   static_cast<std::ptrdiff_t>(start),
                                               dfs_path.end());
                cycle_nodes.push_back(v);
                std::vector<std::size_t> cycle_edges =
                    std::vector<std::size_t>(edge_path.begin() +
                                                 static_cast<std::ptrdiff_t>(start),
                                             edge_path.end());
                cycle_edges.push_back(edge_index);

                const std::string signature = cycle_signature(cycle_nodes);
                if (cycle_signatures_.count(signature)) continue;

                // Well-formed Rock Ridge deep-directory relocation is the canonical
                // P --CL--> T / T --PL--> P pair with an RE marker in T. It does not
                // recurse: CL is a child link while PL resolves the parent ("..").
                bool canonical_relocation = false;
                std::vector<std::uint32_t> distinct = cycle_nodes;
                if (!distinct.empty() && distinct.front() == distinct.back()) distinct.pop_back();
                if (distinct.size() == 2) {
                    const std::uint32_t p = distinct[0];
                    const std::uint32_t t = distinct[1];
                    bool has_cl_normal = false;
                    bool has_pl_dotdot = false;
                    for (std::size_t ei : cycle_edges) {
                        const GEdge& cycle_edge = edges_[ei];
                        if (cycle_edge.kind == "CL" && cycle_edge.from == p &&
                            cycle_edge.to == t && cycle_edge.record_role == "normal") {
                            has_cl_normal = true;
                        }
                        if (cycle_edge.kind == "PL" && cycle_edge.from == t &&
                            cycle_edge.to == p && cycle_edge.record_role == "dotdot") {
                            has_pl_dotdot = true;
                        }
                        // The orientation may be rotated in the reconstructed cycle.
                        if (cycle_edge.kind == "CL" && cycle_edge.from == t &&
                            cycle_edge.to == p && cycle_edge.record_role == "normal") {
                            has_cl_normal = true;
                        }
                        if (cycle_edge.kind == "PL" && cycle_edge.from == p &&
                            cycle_edge.to == t && cycle_edge.record_role == "dotdot") {
                            has_pl_dotdot = true;
                        }
                    }
                    const std::uint32_t relocated_node =
                        has_cl_normal ? (cycle_edges.empty() ? t : [&]() {
                            for (std::size_t ei : cycle_edges) {
                                const GEdge& ce = edges_[ei];
                                if (ce.kind == "CL" && ce.record_role == "normal")
                                    return ce.to;
                            }
                            return t;
                        }())
                                      : t;
                    canonical_relocation = has_cl_normal && has_pl_dotdot &&
                                           re_nodes_.count(relocated_node) != 0;
                }

                if (canonical_relocation) {
                    cycle_signatures_.insert(signature);
                    continue;
                }
                emit_graph_cycle(cycle_nodes, cycle_edges, true);
            }
        }
    }
}

void Engine::emit_graph_cycle(const std::vector<std::uint32_t>& cycle_nodes,
                              const std::vector<std::size_t>& cycle_edges,
                              bool relocation_analysis) {
    const std::string signature = cycle_signature(cycle_nodes);
    if (!cycle_signatures_.insert(signature).second) return;

    bool uses_cl = false;
    bool uses_pl = false;
    std::ostringstream chain;
    for (std::size_t k = 0; k < cycle_edges.size(); ++k) {
        const GEdge& edge = edges_[cycle_edges[k]];
        if (edge.kind.find("CL") != std::string::npos) uses_cl = true;
        if (edge.kind == "PL") uses_pl = true;
        if (k) chain << " -> ";
        chain << "LBA " << edge.from << " --" << edge.kind
              << "(" << edge.via << ")--> LBA " << edge.to;
    }

    const bool relocation_cycle = uses_cl || uses_pl || relocation_analysis;
    const std::string rule_id = relocation_cycle ? rule::kRelocCycle
                                                 : rule::kDirGraphCycle;
    Finding finding(rule_id, Severity::Critical,
                     relocation_cycle
                         ? "CL/PL relocation entries create a cyclic directory graph"
                         : "Directory records form a cyclic directory graph",
                     "Recursive directory expansion would revisit the same directory forever; "
                     "this scanner terminates via visited-state tracking and reports the "
                     "closing edge chain.");
    for (std::size_t k = 0; k < cycle_edges.size() && k < 24; ++k) {
        finding.add_location(edges_[cycle_edges[k]].loc);
    }
    finding.add_evidence("cycle", chain.str());
    finding.add_evidence("node_count", detail::to_dec(cycle_nodes.size() - 1));
    finding.add_evidence("uses_CL", uses_cl ? "true" : "false");
    finding.add_evidence("uses_PL", uses_pl ? "true" : "false");
    add_finding(std::move(finding));
}

void Engine::analyze_sector_overlaps() {
    std::vector<Claim> sorted_claims = claims_;
    std::sort(sorted_claims.begin(), sorted_claims.end(),
              [](const Claim& a, const Claim& b) {
                  if (a.start_sector != b.start_sector)
                      return a.start_sector < b.start_sector;
                  if (a.end_sector != b.end_sector) return a.end_sector < b.end_sector;
                  return a.loc.image_offset < b.loc.image_offset;
              });

    std::set<std::pair<std::uint64_t, std::size_t>> active;  // (end sector, claim index)
    std::size_t reported = 0;

    for (std::size_t i = 0; i < sorted_claims.size(); ++i) {
        const Claim& current = sorted_claims[i];
        while (!active.empty() && active.begin()->first <= current.start_sector) {
            active.erase(active.begin());
        }

        for (const auto& active_entry : active) {
            const Claim& previous = sorted_claims[active_entry.second];
            if (previous.end_sector <= current.start_sector) continue;

            const bool both_directory_alias_reference =
                previous.is_dir && current.is_dir && previous.lba == current.lba &&
                (previous.role == 2 || previous.role == 3 || previous.role == 4 ||
                 current.role == 2 || current.role == 3 || current.role == 4);
            if (both_directory_alias_reference) continue;

            const std::uint64_t overlap_start =
                std::max(previous.start_sector, current.start_sector);
            const std::uint64_t overlap_end =
                std::min(previous.end_sector, current.end_sector);

            Finding finding(rule::kSectorOverlap, Severity::High,
                            "File/directory sector interval overlap alias",
                            "Two distinct objects claim overlapping sector ranges; a host that "
                            "maps either object can read or overwrite the other's sectors.");
            finding.add_location(previous.loc);
            finding.add_location(current.loc);
            const auto object_label = [](const Claim& claim) {
                if (claim.path.empty() || claim.path == "/") return "/" + claim.label;
                return claim.path + "/" + claim.label;
            };
            finding.add_evidence("object_a",
                                 object_label(previous) +
                                     " [" + detail::to_dec(previous.start_sector) + "," +
                                     detail::to_dec(previous.end_sector) + ")");
            finding.add_evidence("object_b",
                                 object_label(current) +
                                     " [" + detail::to_dec(current.start_sector) + "," +
                                     detail::to_dec(current.end_sector) + ")");
            finding.add_evidence("overlap_sectors",
                                 "[" + detail::to_dec(overlap_start) + "," +
                                     detail::to_dec(overlap_end) + ")");
            finding.add_evidence("a_kind", previous.is_dir ? "directory" : "file");
            finding.add_evidence("b_kind", current.is_dir ? "directory" : "file");
            add_finding(std::move(finding));
            ++reported;
            if (reported >= opt_.max_findings_per_rule) {
                add_budget_note_once();
                return;
            }
        }
        active.insert({current.end_sector, i});
    }
}

void Engine::finalize_result() {
    std::sort(findings_.begin(), findings_.end(), [](const Finding& a, const Finding& b) {
        if (static_cast<int>(a.severity) != static_cast<int>(b.severity))
            return static_cast<int>(a.severity) > static_cast<int>(b.severity);
        const std::uint64_t a_offset =
            a.locations.empty() || !a.locations[0].has_offset
                ? std::numeric_limits<std::uint64_t>::max()
                : a.locations[0].image_offset;
        const std::uint64_t b_offset =
            b.locations.empty() || !b.locations[0].has_offset
                ? std::numeric_limits<std::uint64_t>::max()
                : b.locations[0].image_offset;
        if (a_offset != b_offset) return a_offset < b_offset;
        if (a.rule != b.rule) return a.rule < b.rule;
        return a.title < b.title;
    });

    std::unordered_map<std::string, std::size_t> rule_counts;
    std::vector<Finding> limited;
    limited.reserve(findings_.size());
    bool truncated = false;
    for (Finding& finding : findings_) {
        std::size_t& count = rule_counts[finding.rule];
        if (count >= opt_.max_findings_per_rule) {
            truncated = true;
            continue;
        }
        ++count;
        limited.push_back(std::move(finding));
    }
    if (truncated) {
        result_.truncated_by_budget = true;
        limited.emplace_back(rule::kScanBudget, Severity::Info,
                             "Finding list truncated per rule limit",
                             "More than max_findings_per_rule findings were emitted for at "
                             "least one rule; increase ScanOptions to see all.");
    }
    result_.findings = std::move(limited);
}

}  // namespace iso9660scan
