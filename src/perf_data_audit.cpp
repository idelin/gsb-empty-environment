#include "perf_data_audit.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <unordered_set>
#include <utility>

namespace perf_audit {

namespace {

constexpr uint64_t kPerfAttrSampleTypeOffset = 24;
constexpr uint64_t kPerfAttrFlagsOffset = 40;
constexpr uint64_t kPerfAttrSampleIdAllBit = 18;

constexpr uint64_t kSampleIdTidBytes = 8;
constexpr uint64_t kSampleIdTimeBytes = 8;
constexpr uint64_t kSampleIdIdBytes = 8;
constexpr uint64_t kSampleIdStreamIdBytes = 8;
constexpr uint64_t kSampleIdCpuBytes = 8;
constexpr uint64_t kSampleIdIdentifierBytes = 8;

constexpr uint64_t kMmapFixedSize = 32;
constexpr uint64_t kMmap2FixedSize = 64;
constexpr uint64_t kCommFixedSize = 8;
constexpr uint64_t kForkFixedSize = 24;

bool add_overflow(uint64_t a, uint64_t b, uint64_t* out) noexcept {
    if (a > UINT64_MAX - b) {
        return true;
    }
    *out = a + b;
    return false;
}

uint16_t load_le16(const uint8_t* p) noexcept {
    uint16_t value = static_cast<uint16_t>(p[0]);
    value = static_cast<uint16_t>(
        value | static_cast<uint16_t>(static_cast<uint16_t>(p[1]) << 8));
    return value;
}

uint32_t load_le32(const uint8_t* p) noexcept {
    uint32_t value = 0;
    for (int i = 3; i >= 0; --i) {
        value = static_cast<uint32_t>(
            (value << 8) | static_cast<uint32_t>(p[static_cast<std::size_t>(i)]));
    }
    return value;
}

uint64_t load_le64(const uint8_t* p) noexcept {
    uint64_t value = 0;
    for (int i = 7; i >= 0; --i) {
        value = (value << 8) |
                static_cast<uint64_t>(p[static_cast<std::size_t>(i)]);
    }
    return value;
}

std::size_t popcount64(uint64_t value) noexcept {
    std::size_t count = 0;
    while (value != 0) {
        value &= value - 1ULL;
        ++count;
    }
    return count;
}

bool is_control_byte(uint8_t byte) noexcept {
    return byte < 0x20U || byte == 0x7FU;
}

bool starts_with(const std::string& value, const char* prefix,
                 std::size_t prefix_size) {
    return value.size() >= prefix_size &&
           value.compare(0, prefix_size, prefix, prefix_size) == 0;
}

bool is_anonymous_mapping(const std::string& name) {
    return name.empty() || name == "anon" || starts_with(name, "//anon", 6) ||
           starts_with(name, "[anon", 5);
}

struct Region {
    FileSection section;
    std::string label;
};

struct SampleIdLayout {
    bool enabled = false;
    bool has_time = false;
    uint64_t size = 0;
    uint64_t time_offset = 0;
};

class Auditor {
public:
    Auditor(const uint8_t* data, std::size_t size) noexcept
        : data_(data), size_(static_cast<uint64_t>(size)) {}

    AuditReport run() {
        if (data_ == nullptr && size_ != 0) {
            fail(ErrorCode::kNullBuffer, 0, "null input buffer with non-zero size");
            return std::move(report_);
        }

        if (!parse_header()) {
            return std::move(report_);
        }
        if (!validate_feature_sections()) {
            return std::move(report_);
        }
        if (!validate_region_overlaps()) {
            return std::move(report_);
        }
        if (!parse_attrs()) {
            return std::move(report_);
        }
        warn_ids_section_overlaps();
        if (!parse_data()) {
            return std::move(report_);
        }
        return std::move(report_);
    }

private:
    bool range_ok(uint64_t offset, uint64_t length) const noexcept {
        uint64_t end = 0;
        if (add_overflow(offset, length, &end)) {
            return false;
        }
        return end <= size_;
    }

    const uint8_t* ptr(uint64_t offset) const noexcept {
        return data_ + static_cast<std::size_t>(offset);
    }

    bool read_u16(uint64_t offset, uint16_t* out) const noexcept {
        if (!range_ok(offset, 2)) {
            return false;
        }
        *out = load_le16(ptr(offset));
        return true;
    }

    bool read_u32(uint64_t offset, uint32_t* out) const noexcept {
        if (!range_ok(offset, 4)) {
            return false;
        }
        *out = load_le32(ptr(offset));
        return true;
    }

    bool read_u64(uint64_t offset, uint64_t* out) const noexcept {
        if (!range_ok(offset, 8)) {
            return false;
        }
        *out = load_le64(ptr(offset));
        return true;
    }

    bool fail(ErrorCode code, uint64_t offset, std::string detail) {
        report_.status = code;
        report_.issues.push_back(AuditIssue{Severity::kError, code, offset,
                                           std::move(detail)});
        return false;
    }

    void warn(ErrorCode code, uint64_t offset, std::string detail) {
        report_.issues.push_back(AuditIssue{Severity::kWarning, code, offset,
                                           std::move(detail)});
    }

    bool validate_region(const FileSection& section, const std::string& label,
                         ErrorCode bounds_code, ErrorCode header_code) {
        if (section.empty()) {
            return true;
        }
        uint64_t end = 0;
        if (add_overflow(section.offset, section.size, &end)) {
            return fail(ErrorCode::kSectionOverflow, section.offset,
                        label + " offset+size overflows uint64");
        }
        if (end > size_) {
            return fail(bounds_code, section.offset,
                        label + " extends beyond end of file");
        }
        if (section.offset < kPerfFileHeaderSize) {
            return fail(header_code, section.offset,
                        label + " overlaps the 104-byte file header");
        }
        return true;
    }

    bool add_region(const FileSection& section, std::string label,
                    ErrorCode bounds_code, ErrorCode header_code) {
        if (!validate_region(section, label, bounds_code, header_code)) {
            return false;
        }
        if (!section.empty()) {
            regions_.push_back(Region{section, std::move(label)});
        }
        return true;
    }

    bool parse_header() {
        if (size_ < kPerfFileHeaderSize) {
            return fail(ErrorCode::kFileTooShort, 0,
                        "file is smaller than perf_file_header (104 bytes)");
        }
        if (std::memcmp(data_, "PERFILE2", 8) != 0) {
            return fail(ErrorCode::kBadMagic, 0,
                        "magic is not the little-endian PERFILE2 marker");
        }

        uint64_t header_size = 0;
        if (!read_u64(8, &header_size)) {
            return fail(ErrorCode::kFileTooShort, 8,
                        "cannot read perf_file_header.size");
        }
        if (header_size != kPerfFileHeaderSize) {
            return fail(ErrorCode::kBadHeaderSize, 8,
                        "perf_file_header.size must be 104");
        }

        uint64_t attr_size = 0;
        if (!read_u64(16, &attr_size)) {
            return fail(ErrorCode::kFileTooShort, 16,
                        "cannot read perf_file_header.attr_size");
        }
        if (attr_size < kMinPerfEventAttrSize) {
            return fail(ErrorCode::kBadAttrSize, 16,
                        "attr_size is smaller than the 16-byte minimum");
        }
        if (attr_size > UINT64_MAX - kPerfFileSectionSize) {
            return fail(ErrorCode::kBadAttrSize, 16,
                        "attr_size makes the attrs entry stride overflow");
        }

        PerfFileHeader header{};
        header.attr_size = attr_size;
        if (!read_u64(24, &header.attrs.offset) ||
            !read_u64(32, &header.attrs.size) ||
            !read_u64(40, &header.data.offset) ||
            !read_u64(48, &header.data.size) ||
            !read_u64(56, &header.event_types.offset) ||
            !read_u64(64, &header.event_types.size)) {
            return fail(ErrorCode::kFileTooShort, 24,
                        "cannot read perf_file_header section descriptors");
        }
        for (std::size_t i = 0; i < header.adds_features.size(); ++i) {
            if (!read_u64(72 + static_cast<uint64_t>(i) * 8,
                          &header.adds_features[i])) {
                return fail(ErrorCode::kFileTooShort, 72,
                            "cannot read adds_features bitmap");
            }
        }
        report_.header = header;

        if (!add_region(header.attrs, "attrs", ErrorCode::kSectionOutOfBounds,
                        ErrorCode::kSectionOverlapsHeader) ||
            !add_region(header.data, "data", ErrorCode::kSectionOutOfBounds,
                        ErrorCode::kSectionOverlapsHeader) ||
            !add_region(header.event_types, "event_types",
                        ErrorCode::kSectionOutOfBounds,
                        ErrorCode::kSectionOverlapsHeader)) {
            return false;
        }
        return true;
    }

    bool validate_feature_sections() {
        std::size_t feature_count = 0;
        for (uint64_t word : report_.header.adds_features) {
            feature_count += popcount64(word);
        }

        uint64_t table_offset = 0;
        if (add_overflow(report_.header.data.offset,
                         report_.header.data.size, &table_offset)) {
            return fail(ErrorCode::kSectionOverflow,
                        report_.header.data.offset,
                        "data.offset+data.size overflows uint64");
        }
        const uint64_t table_size =
            static_cast<uint64_t>(feature_count) * kPerfFileSectionSize;
        if (!range_ok(table_offset, table_size)) {
            return fail(ErrorCode::kFeatureTableOutOfBounds, table_offset,
                        "feature section descriptor table extends beyond file");
        }
        if (table_size != 0) {
            if (!add_region(FileSection{table_offset, table_size},
                            "feature-descriptor-table",
                            ErrorCode::kFeatureTableOutOfBounds,
                            ErrorCode::kSectionOverlapsHeader)) {
                return false;
            }
        }

        uint64_t descriptor_offset = table_offset;
        for (std::size_t bit = 0; bit < kPerfFeatureBitCount; ++bit) {
            if (!report_.header.has_feature(bit)) {
                continue;
            }
            FeatureSection feature{};
            feature.index = static_cast<uint32_t>(bit);
            if (!read_u64(descriptor_offset, &feature.offset) ||
                !read_u64(descriptor_offset + 8, &feature.size)) {
                return fail(ErrorCode::kFeatureTableOutOfBounds,
                            descriptor_offset,
                            "cannot read feature section descriptor");
            }
            descriptor_offset += kPerfFileSectionSize;
            report_.features.push_back(feature);

            if (feature.size == 0) {
                continue;
            }
            const std::string label = "feature[" + std::to_string(bit) + "]";
            if (!add_region(FileSection{feature.offset, feature.size}, label,
                            ErrorCode::kSectionOutOfBounds,
                            ErrorCode::kSectionOverlapsHeader)) {
                return false;
            }
        }
        return true;
    }

    bool validate_region_overlaps() {
        for (std::size_t i = 0; i < regions_.size(); ++i) {
            uint64_t i_end = 0;
            (void)add_overflow(regions_[i].section.offset,
                               regions_[i].section.size, &i_end);
            for (std::size_t j = i + 1; j < regions_.size(); ++j) {
                uint64_t j_end = 0;
                (void)add_overflow(regions_[j].section.offset,
                                   regions_[j].section.size, &j_end);
                if (regions_[i].section.offset < j_end &&
                    regions_[j].section.offset < i_end) {
                    fail(ErrorCode::kSectionOverlap,
                         regions_[j].section.offset,
                         regions_[i].label + " physically overlaps " +
                             regions_[j].label);
                    return false;
                }
            }
        }
        return true;
    }

    bool parse_attrs() {
        const FileSection& attrs = report_.header.attrs;
        if (attrs.empty()) {
            return true;
        }

        const uint64_t stride = report_.header.attr_size + kPerfFileSectionSize;
        if (attrs.size % stride != 0) {
            return fail(ErrorCode::kBadAttrsLayout, attrs.offset,
                        "attrs.size is not a multiple of attr_size+16");
        }
        const uint64_t count = attrs.size / stride;
        std::unordered_set<uint64_t> sample_ids;

        for (uint64_t index = 0; index < count; ++index) {
            const uint64_t entry =
                attrs.offset + index * stride;
            AttrRecord record{};
            record.entry_offset = entry;

            uint32_t attr_type = 0;
            uint32_t attr_size = 0;
            if (!read_u32(entry, &attr_type) ||
                !read_u32(entry + 4, &attr_size)) {
                return fail(ErrorCode::kBadAttrEntry, entry,
                            "cannot read perf_event_attr header fields");
            }
            record.type = attr_type;
            record.attr_size = attr_size;
            if (attr_size > report_.header.attr_size) {
                return fail(ErrorCode::kBadAttrEntry, entry,
                            "perf_event_attr.size exceeds header attr_size");
            }

            if (attr_size >= kPerfAttrSampleTypeOffset + 8) {
                if (!read_u64(entry + kPerfAttrSampleTypeOffset,
                              &record.sample_type)) {
                    return fail(ErrorCode::kBadAttrEntry, entry,
                                "cannot read perf_event_attr.sample_type");
                }
            }
            if (attr_size >= kPerfAttrFlagsOffset + 8) {
                uint64_t flags = 0;
                if (!read_u64(entry + kPerfAttrFlagsOffset, &flags)) {
                    return fail(ErrorCode::kBadAttrEntry, entry,
                                "cannot read perf_event_attr flags");
                }
                record.sample_id_all =
                    ((flags >> kPerfAttrSampleIdAllBit) & 1ULL) != 0;
            }

            const uint64_t ids_descriptor = entry + report_.header.attr_size;
            if (!read_u64(ids_descriptor, &record.ids.offset) ||
                !read_u64(ids_descriptor + 8, &record.ids.size)) {
                return fail(ErrorCode::kBadAttrEntry, ids_descriptor,
                            "cannot read attr ids section descriptor");
            }

            report_.attrs.push_back(record);
            if (record.ids.empty()) {
                continue;
            }

            const std::string ids_label =
                "ids[" + std::to_string(index) + "]";
            if (!validate_region(record.ids, ids_label,
                                 ErrorCode::kIdsSectionOutOfBounds,
                                 ErrorCode::kSectionOverlapsHeader)) {
                return false;
            }
            if (record.ids.size % 8 != 0) {
                return fail(ErrorCode::kIdsSectionMisaligned, record.ids.offset,
                            ids_label + " size is not a multiple of 8");
            }

            const uint64_t id_count = record.ids.size / 8;
            for (uint64_t id_index = 0; id_index < id_count; ++id_index) {
                uint64_t sample_id = 0;
                if (!read_u64(record.ids.offset + id_index * 8, &sample_id)) {
                    return fail(ErrorCode::kIdsSectionOutOfBounds,
                                record.ids.offset,
                                ids_label + " cannot read sample_id entry");
                }
                if (!sample_ids.insert(sample_id).second) {
                    return fail(ErrorCode::kDuplicateSampleId,
                                record.ids.offset + id_index * 8,
                                "duplicate sample_id value " +
                                    std::to_string(sample_id));
                }
                report_.attrs.back().sample_ids.push_back(sample_id);
            }
        }
        return true;
    }

    void warn_ids_section_overlaps() {
        for (std::size_t i = 0; i < report_.attrs.size(); ++i) {
            const FileSection& ids = report_.attrs[i].ids;
            if (ids.empty()) {
                continue;
            }
            uint64_t ids_end = 0;
            (void)add_overflow(ids.offset, ids.size, &ids_end);
            for (const Region& region : regions_) {
                uint64_t region_end = 0;
                (void)add_overflow(region.section.offset, region.section.size,
                                   &region_end);
                if (ids.offset < region_end &&
                    region.section.offset < ids_end) {
                    warn(ErrorCode::kIdsSectionOverlap, ids.offset,
                         "ids[" + std::to_string(i) + "] overlaps " +
                             region.label);
                }
            }
        }
    }

    SampleIdLayout sample_id_layout() const {
        SampleIdLayout layout{};
        for (const AttrRecord& attr : report_.attrs) {
            if (!attr.sample_id_all) {
                continue;
            }
            const uint64_t type = attr.sample_type;
            uint64_t offset = 0;
            if ((type & kPerfSampleTid) != 0) {
                offset += kSampleIdTidBytes;
            }
            if ((type & kPerfSampleTime) != 0) {
                layout.has_time = true;
                layout.time_offset = offset;
                offset += kSampleIdTimeBytes;
            }
            if ((type & kPerfSampleId) != 0) {
                offset += kSampleIdIdBytes;
            }
            if ((type & kPerfSampleStreamId) != 0) {
                offset += kSampleIdStreamIdBytes;
            }
            if ((type & kPerfSampleCpu) != 0) {
                offset += kSampleIdCpuBytes;
            }
            if ((type & kPerfSampleIdentifier) != 0) {
                offset += kSampleIdIdentifierBytes;
            }
            layout.enabled = true;
            layout.size = offset;
            break;
        }
        return layout;
    }

    bool read_c_string(uint64_t begin, uint64_t end, std::string* out,
                       const std::string& label) {
        if (begin >= end) {
            return fail(ErrorCode::kBadString, begin,
                        label + " has no NUL-terminated payload");
        }
        uint64_t terminator = begin;
        bool found = false;
        while (terminator < end) {
            const uint8_t byte = *ptr(terminator);
            if (byte == 0) {
                found = true;
                break;
            }
            if (is_control_byte(byte)) {
                return fail(ErrorCode::kBadString, terminator,
                            label + " contains a control byte");
            }
            ++terminator;
        }
        if (!found) {
            return fail(ErrorCode::kBadString, begin,
                        label + " is not NUL-terminated within the record");
        }
        const uint64_t length = terminator - begin;
        out->assign(reinterpret_cast<const char*>(ptr(begin)),
                    static_cast<std::size_t>(length));
        return true;
    }

    bool parse_single_event(uint64_t record_offset, uint32_t type,
                            uint16_t misc, uint16_t event_size,
                            uint64_t payload_begin, uint64_t payload_end,
                            EventRecord* record) {
        record->offset = record_offset;
        record->type = type;
        record->misc = misc;
        record->size = event_size;
        const uint64_t payload_size = payload_end - payload_begin;

        switch (type) {
            case kPerfRecordMmap: {
                if (payload_size < kMmapFixedSize) {
                    return fail(ErrorCode::kBadMmapLayout, record_offset,
                                "PERF_RECORD_MMAP payload is too short");
                }
                MmapRecord mmap{};
                if (!read_u32(payload_begin, &mmap.pid) ||
                    !read_u32(payload_begin + 4, &mmap.tid) ||
                    !read_u64(payload_begin + 8, &mmap.addr) ||
                    !read_u64(payload_begin + 16, &mmap.len) ||
                    !read_u64(payload_begin + 24, &mmap.pgoff)) {
                    return fail(ErrorCode::kBadMmapLayout, record_offset,
                                "cannot read PERF_RECORD_MMAP fixed fields");
                }
                if (mmap.addr > UINT64_MAX - mmap.len) {
                    return fail(ErrorCode::kAddressOverflow, record_offset,
                                "PERF_RECORD_MMAP addr+len wraps uint64");
                }
                if (!read_c_string(payload_begin + kMmapFixedSize, payload_end,
                                   &mmap.filename, "PERF_RECORD_MMAP filename")) {
                    return false;
                }
                mmap.anonymous = is_anonymous_mapping(mmap.filename);
                record->mmap = std::move(mmap);
                return true;
            }
            case kPerfRecordMmap2: {
                if (payload_size < kMmap2FixedSize) {
                    return fail(ErrorCode::kBadMmapLayout, record_offset,
                                "PERF_RECORD_MMAP2 payload is too short");
                }
                MmapRecord mmap{};
                if (!read_u32(payload_begin, &mmap.pid) ||
                    !read_u32(payload_begin + 4, &mmap.tid) ||
                    !read_u64(payload_begin + 8, &mmap.addr) ||
                    !read_u64(payload_begin + 16, &mmap.len) ||
                    !read_u64(payload_begin + 24, &mmap.pgoff) ||
                    !read_u32(payload_begin + 56, &mmap.prot) ||
                    !read_u32(payload_begin + 60, &mmap.flags)) {
                    return fail(ErrorCode::kBadMmapLayout, record_offset,
                                "cannot read PERF_RECORD_MMAP2 fixed fields");
                }
                mmap.has_prot = true;
                if (mmap.addr > UINT64_MAX - mmap.len) {
                    return fail(ErrorCode::kAddressOverflow, record_offset,
                                "PERF_RECORD_MMAP2 addr+len wraps uint64");
                }
                if (!read_c_string(payload_begin + kMmap2FixedSize, payload_end,
                                   &mmap.filename,
                                   "PERF_RECORD_MMAP2 filename")) {
                    return false;
                }
                mmap.anonymous = is_anonymous_mapping(mmap.filename);
                mmap.writable_executable =
                    (mmap.prot & (kProtWrite | kProtExec)) ==
                    (kProtWrite | kProtExec);
                if (mmap.anonymous && mmap.writable_executable) {
                    warn(ErrorCode::kWritableExecutableMapping, record_offset,
                         "anonymous mapping has PROT_WRITE|PROT_EXEC");
                }
                record->mmap = std::move(mmap);
                return true;
            }
            case kPerfRecordComm: {
                if (payload_size < kCommFixedSize) {
                    return fail(ErrorCode::kBadCommLayout, record_offset,
                                "PERF_RECORD_COMM payload is too short");
                }
                CommRecord comm{};
                if (!read_u32(payload_begin, &comm.pid) ||
                    !read_u32(payload_begin + 4, &comm.tid)) {
                    return fail(ErrorCode::kBadCommLayout, record_offset,
                                "cannot read PERF_RECORD_COMM fixed fields");
                }
                if (!read_c_string(payload_begin + kCommFixedSize, payload_end,
                                   &comm.comm, "PERF_RECORD_COMM name")) {
                    return false;
                }
                record->comm = std::move(comm);
                return true;
            }
            case kPerfRecordFork: {
                if (payload_size < kForkFixedSize) {
                    return fail(ErrorCode::kBadForkLayout, record_offset,
                                "PERF_RECORD_FORK payload is too short");
                }
                ForkRecord fork{};
                if (!read_u32(payload_begin, &fork.pid) ||
                    !read_u32(payload_begin + 4, &fork.ppid) ||
                    !read_u32(payload_begin + 8, &fork.tid) ||
                    !read_u32(payload_begin + 12, &fork.ptid) ||
                    !read_u64(payload_begin + 16, &fork.time)) {
                    return fail(ErrorCode::kBadForkLayout, record_offset,
                                "cannot read PERF_RECORD_FORK fixed fields");
                }
                record->fork = fork;
                return true;
            }
            default:
                return true;
        }
    }

    bool parse_data() {
        const FileSection& data = report_.header.data;
        if (data.empty()) {
            return true;
        }
        const SampleIdLayout id_layout = sample_id_layout();
        uint64_t position = data.offset;
        const uint64_t end = data.offset + data.size;
        bool have_timestamp = false;
        uint64_t last_timestamp = 0;

        while (position < end) {
            const uint64_t remaining = end - position;
            if (remaining < kPerfEventHeaderSize) {
                return fail(ErrorCode::kTruncatedEventHeader, position,
                            "fewer than 8 bytes remain for perf_event_header");
            }
            uint32_t type = 0;
            uint16_t misc = 0;
            uint16_t event_size = 0;
            if (!read_u32(position, &type) ||
                !read_u16(position + 4, &misc) ||
                !read_u16(position + 6, &event_size)) {
                return fail(ErrorCode::kTruncatedEventHeader, position,
                            "cannot read perf_event_header");
            }
            if (event_size < kPerfEventHeaderSize) {
                return fail(ErrorCode::kInvalidEventSize, position,
                            "perf_event_header.size is smaller than 8");
            }
            if ((static_cast<unsigned int>(event_size) % 8U) != 0U) {
                return fail(ErrorCode::kUnalignedEventSize, position,
                            "perf_event_header.size is not 8-byte aligned");
            }
            if (static_cast<uint64_t>(event_size) > remaining) {
                return fail(ErrorCode::kEventOutOfBounds, position,
                            "event record extends beyond the data section");
            }

            const uint64_t record_end =
                position + static_cast<uint64_t>(event_size);
            uint64_t payload_end = record_end;
            EventRecord event{};

            // PERF_RECORD_SAMPLE carries sample data, not a sample_id trailer.
            if (id_layout.enabled && type != 2U) {
                const uint64_t payload_bytes =
                    static_cast<uint64_t>(event_size) - kPerfEventHeaderSize;
                if (id_layout.size > payload_bytes) {
                    return fail(ErrorCode::kSampleIdTruncated, position,
                                "sample_id trailer is truncated");
                }
                payload_end = record_end - id_layout.size;
                if (id_layout.has_time) {
                    uint64_t timestamp = 0;
                    if (!read_u64(payload_end + id_layout.time_offset,
                                  &timestamp)) {
                        return fail(ErrorCode::kSampleIdTruncated, position,
                                    "sample_id time field is truncated");
                    }
                    event.has_sample_id = true;
                    event.sample_id_time = timestamp;
                    if (have_timestamp && timestamp < last_timestamp) {
                        return fail(ErrorCode::kTimestampRegression, position,
                                    "sample_id timestamp regressed from " +
                                        std::to_string(last_timestamp) + " to " +
                                        std::to_string(timestamp));
                    }
                    last_timestamp = timestamp;
                    have_timestamp = true;
                }
            }

            if (!parse_single_event(position, type, misc, event_size,
                                    position + kPerfEventHeaderSize,
                                    payload_end, &event)) {
                return false;
            }
            report_.events.push_back(std::move(event));
            position = record_end;
        }
        return true;
    }

    const uint8_t* data_;
    uint64_t size_;
    AuditReport report_{};
    std::vector<Region> regions_;
};

}  // namespace

const char* error_code_name(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::kOk:
            return "kOk";
        case ErrorCode::kNullBuffer:
            return "kNullBuffer";
        case ErrorCode::kFileTooShort:
            return "kFileTooShort";
        case ErrorCode::kBadMagic:
            return "kBadMagic";
        case ErrorCode::kBadHeaderSize:
            return "kBadHeaderSize";
        case ErrorCode::kBadAttrSize:
            return "kBadAttrSize";
        case ErrorCode::kSectionOverflow:
            return "kSectionOverflow";
        case ErrorCode::kSectionOutOfBounds:
            return "kSectionOutOfBounds";
        case ErrorCode::kSectionOverlapsHeader:
            return "kSectionOverlapsHeader";
        case ErrorCode::kFeatureTableOutOfBounds:
            return "kFeatureTableOutOfBounds";
        case ErrorCode::kSectionOverlap:
            return "kSectionOverlap";
        case ErrorCode::kBadAttrsLayout:
            return "kBadAttrsLayout";
        case ErrorCode::kBadAttrEntry:
            return "kBadAttrEntry";
        case ErrorCode::kIdsSectionOutOfBounds:
            return "kIdsSectionOutOfBounds";
        case ErrorCode::kIdsSectionMisaligned:
            return "kIdsSectionMisaligned";
        case ErrorCode::kDuplicateSampleId:
            return "kDuplicateSampleId";
        case ErrorCode::kTruncatedEventHeader:
            return "kTruncatedEventHeader";
        case ErrorCode::kInvalidEventSize:
            return "kInvalidEventSize";
        case ErrorCode::kUnalignedEventSize:
            return "kUnalignedEventSize";
        case ErrorCode::kEventOutOfBounds:
            return "kEventOutOfBounds";
        case ErrorCode::kBadMmapLayout:
            return "kBadMmapLayout";
        case ErrorCode::kAddressOverflow:
            return "kAddressOverflow";
        case ErrorCode::kBadCommLayout:
            return "kBadCommLayout";
        case ErrorCode::kBadForkLayout:
            return "kBadForkLayout";
        case ErrorCode::kBadString:
            return "kBadString";
        case ErrorCode::kSampleIdTruncated:
            return "kSampleIdTruncated";
        case ErrorCode::kTimestampRegression:
            return "kTimestampRegression";
        case ErrorCode::kWritableExecutableMapping:
            return "kWritableExecutableMapping";
        case ErrorCode::kIdsSectionOverlap:
            return "kIdsSectionOverlap";
    }
    return "kUnknown";
}

bool AuditReport::has_warning(ErrorCode code) const noexcept {
    for (const AuditIssue& issue : issues) {
        if (issue.severity == Severity::kWarning && issue.code == code) {
            return true;
        }
    }
    return false;
}

const AuditIssue* AuditReport::first_error() const noexcept {
    for (const AuditIssue& issue : issues) {
        if (issue.severity == Severity::kError) {
            return &issue;
        }
    }
    return nullptr;
}

AuditReport audit(const uint8_t* data, std::size_t size) {
    Auditor auditor(data, size);
    return auditor.run();
}

}  // namespace perf_audit
