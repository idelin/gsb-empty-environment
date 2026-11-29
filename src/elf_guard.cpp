#include "elf_guard.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace elf_guard {
namespace {

constexpr std::uint16_t kElfTypeExec = 2;
constexpr std::uint16_t kElfTypeDyn = 3;

constexpr std::uint32_t kPtLoad = 1;
constexpr std::uint32_t kPtDynamic = 2;
constexpr std::uint32_t kPtGnuEhFrame = 0x6474e550U;
constexpr std::uint32_t kPfX = 1U;

constexpr std::uint32_t kShtProgBits = 1;
constexpr std::uint32_t kShtStrtab = 3;
constexpr std::uint32_t kShtDynsym = 11;
constexpr std::uint32_t kShtGnuHash = 0x6ffffff6U;
constexpr std::uint32_t kShtNoBits = 8;

constexpr std::uint64_t kShfAlloc = 0x2U;
constexpr std::uint16_t kShnXindex = 0xffffU;
constexpr std::uint16_t kPnXnum = 0xffffU;

constexpr std::int64_t kDtNull = 0;
constexpr std::int64_t kDtStrtab = 5;
constexpr std::int64_t kDtSymtab = 6;
constexpr std::int64_t kDtStrsz = 10;
constexpr std::int64_t kDtSyment = 11;
constexpr std::int64_t kDtGnuHash = 0x6ffffef5LL;

constexpr std::uint8_t kDwEhPeOmit = 0xffU;
constexpr std::uint8_t kDwEhPeIndirect = 0x80U;
constexpr std::uint8_t kDwEhPeApplicationMask = 0x70U;
constexpr std::uint8_t kDwEhPeFormatMask = 0x0fU;
constexpr std::uint8_t kDwEhPeAbsptr = 0x00U;
constexpr std::uint8_t kDwEhPePcrel = 0x10U;
constexpr std::uint8_t kDwEhPeDatarel = 0x30U;

struct Segment {
    std::uint32_t type = 0;
    std::uint32_t flags = 0;
    std::uint64_t offset = 0;
    std::uint64_t vaddr = 0;
    std::uint64_t filesz = 0;
    std::uint64_t memsz = 0;
    std::uint64_t align = 0;
};

struct Section {
    std::uint32_t name_offset = 0;
    std::uint32_t type = 0;
    std::uint64_t flags = 0;
    std::uint64_t addr = 0;
    std::uint64_t offset = 0;
    std::uint64_t size = 0;
    std::uint64_t addralign = 0;
    std::uint64_t entsize = 0;
    std::string name;
};

struct DynamicEntry {
    std::int64_t tag = 0;
    std::uint64_t value = 0;
};

struct ParsedImage {
    std::vector<Segment> segments;
    std::vector<Section> sections;
    std::vector<DynamicEntry> dynamic;
    std::optional<std::size_t> eh_frame_index;
    std::optional<std::size_t> gnu_hash_index;
    std::optional<std::size_t> dynsym_index;
    std::optional<std::size_t> dynstr_index;
    std::uint64_t dynsym_count = 0;
};

struct CieState {
    std::uint64_t offset = 0;
    std::uint8_t version = 0;
    std::uint8_t fde_encoding = kDwEhPeAbsptr;
    std::uint64_t code_alignment = 0;
    std::int64_t data_alignment = 0;
    std::uint64_t return_register = 0;
    bool has_z_augmentation = false;
    bool has_lsda_encoding = false;
    std::uint8_t lsda_encoding = kDwEhPeOmit;
};

struct FdeRange {
    std::uint64_t begin = 0;
    std::uint64_t end = 0;
    std::uint64_t record_offset = 0;
};

struct PointerResult {
    std::uint64_t value = 0;
    std::uint64_t next = 0;
    bool indirect = false;
};

struct PointerContext {
    std::uint64_t field_vaddr = 0;
    std::uint64_t data_vaddr = 0;
};

class Auditor {
public:
    Auditor(const std::uint8_t* data, std::size_t size)
        : data_(data)
        , size_(static_cast<std::uint64_t>(size))
    {
    }

    AuditReport run()
    {
        if (data_ == nullptr) {
            add(ErrorCode::file_too_small, 0, "input buffer is null");
            return std::move(report_);
        }

        if (size_ < 64U) {
            add(ErrorCode::file_too_small, 0, "ELF64 header is truncated");
            return std::move(report_);
        }

        ParsedImage image;
        if (!parse_elf_header()) {
            return std::move(report_);
        }
        if (!parse_section_headers(image)) {
            return std::move(report_);
        }
        if (!resolve_section_names(image)) {
            return std::move(report_);
        }
        if (!parse_program_headers(image)) {
            return std::move(report_);
        }
        validate_segments(image);
        validate_sections(image);
        locate_required_sections(image);
        validate_dynamic(image);
        validate_dynsym(image);

        if (image.eh_frame_index.has_value()) {
            audit_eh_frame(image);
        }
        if (image.gnu_hash_index.has_value() && image.dynsym_index.has_value()
            && image.dynstr_index.has_value()) {
            audit_gnu_hash(image);
        }
        return std::move(report_);
    }

private:
    void add(ErrorCode code, std::uint64_t offset, std::string message)
    {
        report_.errors.push_back(AuditError {code, offset, std::move(message)});
    }

    [[nodiscard]] bool in_file(std::uint64_t offset, std::uint64_t length) const
    {
        return offset <= size_ && length <= size_ - offset;
    }

    [[nodiscard]] bool add_u64(std::uint64_t lhs, std::uint64_t rhs,
        std::uint64_t& result) const
    {
        if (lhs > std::numeric_limits<std::uint64_t>::max() - rhs) {
            return false;
        }
        result = lhs + rhs;
        return true;
    }

    [[nodiscard]] bool mul_u64(std::uint64_t lhs, std::uint64_t rhs,
        std::uint64_t& result) const
    {
        if (lhs != 0U && rhs > std::numeric_limits<std::uint64_t>::max() / lhs) {
            return false;
        }
        result = lhs * rhs;
        return true;
    }

    [[nodiscard]] std::uint16_t read_u16(std::uint64_t offset) const
    {
        const auto* p = data_ + static_cast<std::size_t>(offset);
        return static_cast<std::uint16_t>(
            static_cast<std::uint16_t>(p[0])
            | static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[1]) << 8U));
    }

    [[nodiscard]] std::uint32_t read_u32(std::uint64_t offset) const
    {
        const auto* p = data_ + static_cast<std::size_t>(offset);
        return static_cast<std::uint32_t>(p[0])
            | (static_cast<std::uint32_t>(p[1]) << 8U)
            | (static_cast<std::uint32_t>(p[2]) << 16U)
            | (static_cast<std::uint32_t>(p[3]) << 24U);
    }

    [[nodiscard]] std::uint64_t read_u64(std::uint64_t offset) const
    {
        const auto* p = data_ + static_cast<std::size_t>(offset);
        std::uint64_t result = 0;
        for (unsigned int i = 0; i < 8U; ++i) {
            result |= static_cast<std::uint64_t>(p[i]) << (i * 8U);
        }
        return result;
    }

    [[nodiscard]] std::int64_t read_i64(std::uint64_t offset) const
    {
        return static_cast<std::int64_t>(read_u64(offset));
    }

    bool parse_elf_header()
    {
        static constexpr std::array<std::uint8_t, 4> magic {
            0x7fU, static_cast<std::uint8_t>('E'), static_cast<std::uint8_t>('L'),
            static_cast<std::uint8_t>('F')};
        if (!std::equal(magic.begin(), magic.end(), data_)) {
            add(ErrorCode::bad_elf_magic, 0, "ELF magic is invalid");
            return false;
        }
        if (data_[4] != 2U) {
            add(ErrorCode::bad_elf_class, 4, "EI_CLASS is not ELFCLASS64");
            return false;
        }
        if (data_[5] != 1U) {
            add(ErrorCode::bad_elf_data, 5, "EI_DATA is not little-endian");
            return false;
        }
        if (data_[6] != 1U || read_u32(20) != 1U) {
            add(ErrorCode::bad_elf_header, 6,
                "ELF identification or header version is not 1");
            return false;
        }
        const std::uint16_t type = read_u16(16);
        if (type != kElfTypeExec && type != kElfTypeDyn) {
            add(ErrorCode::bad_elf_type, 16,
                "e_type is neither ET_EXEC nor ET_DYN");
            return false;
        }
        if (read_u16(52) < 64U) {
            add(ErrorCode::bad_elf_header, 52, "e_ehsize is smaller than ELF64 header");
            return false;
        }
        ehsize_ = read_u16(52);
        phoff_ = read_u64(32);
        shoff_ = read_u64(40);
        phentsize_ = read_u16(54);
        shentsize_ = read_u16(58);
        shnum_ = read_u16(60);
        shstrndx_ = read_u16(62);
        phnum_ = read_u16(56);
        (void)ehsize_;
        return true;
    }

    bool parse_section_headers(ParsedImage& image)
    {
        if (shoff_ == 0U) {
            add(ErrorCode::bad_section_header_table, 40,
                "e_shoff is zero; required sections are unavailable");
            return false;
        }
        if (shentsize_ < 64U) {
            add(ErrorCode::bad_section_header_table, 58,
                "e_shentsize is smaller than Elf64_Shdr");
            return false;
        }

        std::uint64_t actual_shnum = shnum_;
        if (shnum_ == 0U) {
            if (!in_file(shoff_, 64U)) {
                add(ErrorCode::file_range_out_of_bounds, shoff_,
                    "section header zero is outside the file");
                return false;
            }
            actual_shnum = read_u64(shoff_ + 32U);
        }
        if (actual_shnum == 0U) {
            add(ErrorCode::bad_section_header_table, 60, "section count is zero");
            return false;
        }

        std::uint64_t table_size = 0;
        if (!mul_u64(actual_shnum, shentsize_, table_size)
            || !in_file(shoff_, table_size)) {
            add(ErrorCode::file_range_out_of_bounds, shoff_,
                "section header table exceeds the file");
            return false;
        }
        if (actual_shnum > size_ / 64U) {
            add(ErrorCode::bad_section_header_table, 60,
                "section count is implausible for the file size");
            return false;
        }

        image.sections.reserve(static_cast<std::size_t>(actual_shnum));
        for (std::uint64_t i = 0; i < actual_shnum; ++i) {
            std::uint64_t offset = 0;
            if (!mul_u64(i, shentsize_, offset)
                || !add_u64(shoff_, offset, offset)) {
                add(ErrorCode::range_overflow, shoff_, "section header offset overflow");
                return false;
            }
            Section section;
            section.name_offset = read_u32(offset);
            section.type = read_u32(offset + 4U);
            section.flags = read_u64(offset + 8U);
            section.addr = read_u64(offset + 16U);
            section.offset = read_u64(offset + 24U);
            section.size = read_u64(offset + 32U);
            section.addralign = read_u64(offset + 48U);
            section.entsize = read_u64(offset + 56U);
            image.sections.push_back(std::move(section));
        }
        report_.stats.section_headers = actual_shnum;

        if (shnum_ == 0U) {
            shnum_ = static_cast<std::uint16_t>(
                std::min<std::uint64_t>(actual_shnum, 0xffffU));
        }
        return true;
    }

    bool resolve_section_names(ParsedImage& image)
    {
        std::uint64_t name_table_index = shstrndx_;
        if (shstrndx_ == kShnXindex) {
            name_table_index = read_u32(shoff_ + 40U);
        }
        if (name_table_index >= image.sections.size()) {
            add(ErrorCode::bad_section_name_table, 62,
                "e_shstrndx is outside the section table");
            return false;
        }
        const Section& names = image.sections[static_cast<std::size_t>(name_table_index)];
        if (names.type != kShtStrtab || names.size == 0U
            || !in_file(names.offset, names.size)) {
            add(ErrorCode::bad_section_name_table, names.offset,
                ".shstrtab is invalid or outside the file");
            return false;
        }

        for (Section& section : image.sections) {
            if (section.name_offset >= names.size) {
                add(ErrorCode::bad_section_name_table, names.offset,
                    "section name offset is outside .shstrtab");
                return false;
            }
            const std::uint64_t name_file_offset = names.offset + section.name_offset;
            const std::uint64_t limit = names.offset + names.size;
            std::uint64_t cursor = name_file_offset;
            while (cursor < limit && data_[static_cast<std::size_t>(cursor)] != 0U) {
                ++cursor;
            }
            if (cursor == limit) {
                add(ErrorCode::bad_section_name_table, name_file_offset,
                    "unterminated section name");
                return false;
            }
            const auto length = static_cast<std::size_t>(cursor - name_file_offset);
            section.name.assign(
                reinterpret_cast<const char*>(data_ + name_file_offset), length);
        }
        return true;
    }

    bool parse_program_headers(ParsedImage& image)
    {
        std::uint64_t actual_phnum = phnum_;
        if (phnum_ == kPnXnum) {
            if (image.sections.empty()) {
                add(ErrorCode::bad_program_header_table, 56,
                    "PN_XNUM requires a valid section zero");
                return false;
            }
            actual_phnum = read_u32(shoff_ + 44U);
        }
        if (actual_phnum == 0U) {
            add(ErrorCode::missing_program_header, 56,
                "ELF image has no program headers");
            return false;
        }
        if (phentsize_ < 56U) {
            add(ErrorCode::bad_program_header_table, 54,
                "e_phentsize is smaller than Elf64_Phdr");
            return false;
        }
        std::uint64_t table_size = 0;
        if (phoff_ == 0U || !mul_u64(actual_phnum, phentsize_, table_size)
            || !in_file(phoff_, table_size)) {
            add(ErrorCode::file_range_out_of_bounds, phoff_,
                "program header table exceeds the file");
            return false;
        }
        if (actual_phnum > size_ / 56U) {
            add(ErrorCode::bad_program_header_table, 56,
                "program header count is implausible for the file size");
            return false;
        }

        image.segments.reserve(static_cast<std::size_t>(actual_phnum));
        for (std::uint64_t i = 0; i < actual_phnum; ++i) {
            std::uint64_t offset = 0;
            if (!mul_u64(i, phentsize_, offset)
                || !add_u64(phoff_, offset, offset)) {
                add(ErrorCode::range_overflow, phoff_,
                    "program header offset overflow");
                return false;
            }
            Segment segment;
            segment.type = read_u32(offset);
            segment.flags = read_u32(offset + 4U);
            segment.offset = read_u64(offset + 8U);
            segment.vaddr = read_u64(offset + 16U);
            segment.filesz = read_u64(offset + 32U);
            segment.memsz = read_u64(offset + 40U);
            segment.align = read_u64(offset + 48U);
            image.segments.push_back(segment);
        }
        report_.stats.program_headers = actual_phnum;
        return true;
    }

    static bool is_power_of_two(std::uint64_t value)
    {
        return value != 0U && (value & (value - 1U)) == 0U;
    }

    bool segment_range_ok(const Segment& segment)
    {
        std::uint64_t file_end = 0;
        std::uint64_t mem_end = 0;
        std::uint64_t file_virtual_end = 0;
        if (!add_u64(segment.offset, segment.filesz, file_end)
            || file_end > size_) {
            add(ErrorCode::file_range_out_of_bounds, segment.offset,
                "segment file range exceeds the file");
            return false;
        }
        if (!add_u64(segment.vaddr, segment.memsz, mem_end)) {
            add(ErrorCode::range_overflow, segment.vaddr,
                "segment virtual range wraps around");
            return false;
        }
        if (!add_u64(segment.vaddr, segment.filesz, file_virtual_end)) {
            add(ErrorCode::range_overflow, segment.vaddr,
                "segment file-backed virtual range wraps around");
            return false;
        }
        return true;
    }

    void validate_segments(ParsedImage& image)
    {
        bool has_load = false;
        bool has_dynamic = false;
        bool has_eh_frame = false;

        for (const Segment& segment : image.segments) {
            if (segment.type != kPtLoad && segment.type != kPtDynamic
                && segment.type != kPtGnuEhFrame) {
                continue;
            }
            (void)segment_range_ok(segment);

            if (segment.align > 1U) {
                if (!is_power_of_two(segment.align)) {
                    add(ErrorCode::bad_segment_alignment, segment.offset,
                        "segment p_align is not a power of two");
                } else if ((segment.vaddr % segment.align)
                    != (segment.offset % segment.align)) {
                    add(ErrorCode::bad_segment_alignment, segment.offset,
                        "segment p_vaddr and p_offset are not congruent modulo p_align");
                }
            }

            if (segment.type == kPtLoad) {
                has_load = true;
                if (segment.filesz > segment.memsz) {
                    add(ErrorCode::invalid_load_segment, segment.offset,
                        "PT_LOAD p_filesz exceeds p_memsz");
                }
                if ((segment.flags & kPfX) != 0U) {
                    ++report_.stats.executable_load_segments;
                }
            } else if (segment.type == kPtDynamic) {
                if (has_dynamic) {
                    add(ErrorCode::invalid_dynamic_segment, segment.offset,
                        "multiple PT_DYNAMIC segments are not allowed");
                }
                has_dynamic = true;
                if (segment.filesz == 0U || (segment.filesz % 16U) != 0U) {
                    add(ErrorCode::invalid_dynamic_segment, segment.offset,
                        "PT_DYNAMIC size is zero or not a multiple of Elf64_Dyn");
                }
            } else if (segment.type == kPtGnuEhFrame) {
                if (has_eh_frame) {
                    add(ErrorCode::invalid_eh_frame_segment, segment.offset,
                        "multiple PT_GNU_EH_FRAME segments are not allowed");
                }
                has_eh_frame = true;
                if (segment.filesz == 0U) {
                    add(ErrorCode::invalid_eh_frame_segment, segment.offset,
                        "PT_GNU_EH_FRAME has zero size");
                } else if (!any_load_contains(
                               image, segment.vaddr, segment.filesz)) {
                    add(ErrorCode::invalid_eh_frame_segment, segment.offset,
                        "PT_GNU_EH_FRAME is not covered by a PT_LOAD");
                }
            }
        }

        if (!has_load) {
            add(ErrorCode::missing_program_header, 0, "PT_LOAD segment is missing");
        }
        if (!has_dynamic) {
            add(ErrorCode::missing_program_header, 0, "PT_DYNAMIC segment is missing");
        }
        if (!has_eh_frame) {
            add(ErrorCode::missing_program_header, 0,
                "PT_GNU_EH_FRAME segment is missing");
        }
    }

    [[nodiscard]] bool segment_contains_mem(const Segment& segment,
        std::uint64_t address, std::uint64_t length) const
    {
        if (length > segment.memsz || address < segment.vaddr) {
            return false;
        }
        const std::uint64_t delta = address - segment.vaddr;
        return delta <= segment.memsz - length;
    }

    [[nodiscard]] bool segment_maps_file(const Segment& segment,
        std::uint64_t address, std::uint64_t file_offset,
        std::uint64_t length) const
    {
        if (!segment_contains_mem(segment, address, length)
            || length > segment.filesz || address < segment.vaddr
            || file_offset < segment.offset) {
            return false;
        }
        const std::uint64_t vaddr_delta = address - segment.vaddr;
        const std::uint64_t file_delta = file_offset - segment.offset;
        return vaddr_delta == file_delta
            && length <= segment.filesz - vaddr_delta;
    }

    [[nodiscard]] bool any_load_contains(const ParsedImage& image,
        std::uint64_t address, std::uint64_t length) const
    {
        return std::any_of(image.segments.begin(), image.segments.end(),
            [&](const Segment& segment) {
                return segment.type == kPtLoad
                    && segment_contains_mem(segment, address, length);
            });
    }

    [[nodiscard]] bool any_load_maps_file(const ParsedImage& image,
        std::uint64_t address, std::uint64_t file_offset,
        std::uint64_t length) const
    {
        return std::any_of(image.segments.begin(), image.segments.end(),
            [&](const Segment& segment) {
                return segment.type == kPtLoad
                    && segment_maps_file(
                        segment, address, file_offset, length);
            });
    }

    void validate_sections(const ParsedImage& image)
    {
        for (std::size_t i = 0; i < image.sections.size(); ++i) {
            const Section& section = image.sections[i];
            if (section.addralign != 0U
                && !is_power_of_two(section.addralign)) {
                add(ErrorCode::bad_section_alignment, section.offset,
                    "section sh_addralign is not a power of two");
            }
            if ((section.flags & kShfAlloc) != 0U
                && section.addralign > 1U
                && (section.addr % section.addralign) != 0U) {
                add(ErrorCode::bad_section_alignment, section.addr,
                    "allocated section address violates sh_addralign");
            }
            std::uint64_t virtual_end = 0;
            if (section.size != 0U
                && !add_u64(section.addr, section.size, virtual_end)) {
                add(ErrorCode::range_overflow, section.addr,
                    "section virtual range wraps around");
                continue;
            }

            if (section.type != kShtNoBits && section.size != 0U) {
                if (!in_file(section.offset, section.size)) {
                    add(ErrorCode::file_range_out_of_bounds, section.offset,
                        "section file range exceeds the file");
                    continue;
                }
            }

            if ((section.flags & kShfAlloc) != 0U && section.size != 0U) {
                if (!any_load_contains(image, section.addr, section.size)) {
                    add(ErrorCode::invalid_section_mapping, section.addr,
                        "allocated section is not covered by a PT_LOAD");
                } else if (section.type != kShtNoBits
                    && !any_load_maps_file(image, section.addr, section.offset,
                        section.size)) {
                    add(ErrorCode::invalid_section_mapping, section.addr,
                        "allocated section file/VMA mapping is inconsistent");
                }
            }
            (void)i;
        }
    }

    void locate_required_sections(ParsedImage& image)
    {
        struct Requirement {
            const char* name;
            std::optional<std::size_t>* target;
        };
        const std::array<Requirement, 4> requirements {{
            {".eh_frame", &image.eh_frame_index},
            {".gnu.hash", &image.gnu_hash_index},
            {".dynsym", &image.dynsym_index},
            {".dynstr", &image.dynstr_index},
        }};

        for (const Requirement& requirement : requirements) {
            for (std::size_t i = 0; i < image.sections.size(); ++i) {
                if (image.sections[i].name != requirement.name) {
                    continue;
                }
                if (requirement.target->has_value()) {
                    add(ErrorCode::duplicate_section, image.sections[i].offset,
                        std::string("duplicate section ") + requirement.name);
                    continue;
                }
                *requirement.target = i;
            }
            if (!requirement.target->has_value()) {
                add(ErrorCode::missing_section, 0,
                    std::string("required section ") + requirement.name
                        + " is missing");
            }
        }

        if (image.eh_frame_index.has_value()) {
            const Section& section = image.sections[*image.eh_frame_index];
            if (section.type != kShtProgBits) {
                add(ErrorCode::invalid_eh_frame_segment, section.offset,
                    ".eh_frame is not SHT_PROGBITS");
            }
        }
        if (image.gnu_hash_index.has_value()) {
            const Section& section = image.sections[*image.gnu_hash_index];
            if (section.type != kShtGnuHash) {
                add(ErrorCode::bad_gnu_hash_header, section.offset,
                    ".gnu.hash has an unexpected sh_type");
            }
        }
        if (image.dynstr_index.has_value()) {
            const Section& section = image.sections[*image.dynstr_index];
            if (section.type != kShtStrtab) {
                add(ErrorCode::invalid_dynstr, section.offset,
                    ".dynstr is not SHT_STRTAB");
            }
        }
        if (image.dynsym_index.has_value()) {
            const Section& section = image.sections[*image.dynsym_index];
            if (section.type != kShtDynsym) {
                add(ErrorCode::invalid_dynsym, section.offset,
                    ".dynsym is not SHT_DYNSYM");
            }
            if (section.entsize != 24U || (section.size % 24U) != 0U) {
                add(ErrorCode::invalid_dynsym, section.offset,
                    ".dynsym size/entsize is not a whole number of Elf64_Sym");
            }
        }
    }

    void validate_dynamic(ParsedImage& image)
    {
        const Segment* dynamic = nullptr;
        for (const Segment& segment : image.segments) {
            if (segment.type == kPtDynamic) {
                dynamic = &segment;
                break;
            }
        }
        if (dynamic == nullptr) {
            return;
        }
        if (!in_file(dynamic->offset, dynamic->filesz)) {
            return;
        }
        if (!any_load_contains(image, dynamic->vaddr, dynamic->filesz)) {
            add(ErrorCode::invalid_dynamic_segment, dynamic->offset,
                "PT_DYNAMIC is not covered by a PT_LOAD");
        }

        bool terminated = false;
        const std::uint64_t count = dynamic->filesz / 16U;
        for (std::uint64_t i = 0; i < count; ++i) {
            const std::uint64_t offset = dynamic->offset + i * 16U;
            DynamicEntry entry;
            entry.tag = read_i64(offset);
            entry.value = read_u64(offset + 8U);
            if (entry.tag == kDtNull) {
                terminated = true;
                break;
            }
            image.dynamic.push_back(entry);
        }
        if (!terminated) {
            add(ErrorCode::bad_dynamic_table, dynamic->offset,
                "PT_DYNAMIC has no DT_NULL terminator");
        }

        for (const DynamicEntry& entry : image.dynamic) {
            if (entry.tag == kDtSyment && entry.value != 24U) {
                add(ErrorCode::bad_dynamic_table, dynamic->offset,
                    "DT_SYMENT is not sizeof(Elf64_Sym)");
            }
        }
        if (image.dynsym_index.has_value()
            && image.dynstr_index.has_value() && !image.dynamic.empty()) {
            const Section& dynsym = image.sections[*image.dynsym_index];
            const Section& dynstr = image.sections[*image.dynstr_index];
            for (const DynamicEntry& entry : image.dynamic) {
                if (entry.tag == kDtSymtab && entry.value != dynsym.addr) {
                    add(ErrorCode::bad_dynamic_table, dynamic->offset,
                        "DT_SYMTAB does not match .dynsym address");
                } else if (entry.tag == kDtStrtab && entry.value != dynstr.addr) {
                    add(ErrorCode::bad_dynamic_table, dynamic->offset,
                        "DT_STRTAB does not match .dynstr address");
                } else if (entry.tag == kDtStrsz && entry.value != dynstr.size) {
                    add(ErrorCode::bad_dynamic_table, dynamic->offset,
                        "DT_STRSZ does not match .dynstr size");
                } else if (entry.tag == kDtGnuHash
                    && image.gnu_hash_index.has_value()) {
                    const Section& gnu_hash =
                        image.sections[*image.gnu_hash_index];
                    if (entry.value != gnu_hash.addr) {
                        add(ErrorCode::bad_dynamic_table, dynamic->offset,
                            "DT_GNU_HASH does not match .gnu.hash address");
                    }
                }
            }
        }
    }

    void validate_dynsym(ParsedImage& image)
    {
        if (!image.dynsym_index.has_value() || !image.dynstr_index.has_value()) {
            return;
        }
        const Section& dynsym = image.sections[*image.dynsym_index];
        const Section& dynstr = image.sections[*image.dynstr_index];
        if (!in_file(dynsym.offset, dynsym.size)) {
            add(ErrorCode::invalid_dynsym, dynsym.offset,
                ".dynsym is outside the file");
            return;
        }
        if (dynstr.size == 0U || !in_file(dynstr.offset, dynstr.size)) {
            add(ErrorCode::invalid_dynstr, dynstr.offset,
                ".dynstr is empty or outside the file");
            return;
        }
        if (data_[static_cast<std::size_t>(dynstr.offset)] != 0U) {
            add(ErrorCode::invalid_dynstr, dynstr.offset,
                ".dynstr does not begin with a NUL byte");
        }
        if (dynsym.size % 24U != 0U) {
            return;
        }
        image.dynsym_count = dynsym.size / 24U;
        if (image.dynsym_count == 0U) {
            add(ErrorCode::invalid_dynsym, dynsym.offset,
                ".dynsym contains no entries");
            return;
        }
        if (image.dynsym_count > size_ / 24U) {
            add(ErrorCode::invalid_dynsym, dynsym.offset,
                "dynamic symbol count is implausible for the file size");
            return;
        }

        for (std::uint64_t i = 0; i < image.dynsym_count; ++i) {
            const std::uint64_t symbol_offset = dynsym.offset + i * 24U;
            const std::uint32_t name_offset = read_u32(symbol_offset);
            if (name_offset >= dynstr.size) {
                add(ErrorCode::invalid_dynstr, symbol_offset,
                    "dynamic symbol st_name is outside .dynstr");
                continue;
            }
            const std::uint64_t start = dynstr.offset + name_offset;
            const std::uint64_t end = dynstr.offset + dynstr.size;
            std::uint64_t cursor = start;
            while (cursor < end && data_[static_cast<std::size_t>(cursor)] != 0U) {
                ++cursor;
            }
            if (cursor == end) {
                add(ErrorCode::invalid_dynstr, start,
                    "dynamic symbol name is not NUL-terminated");
            }
        }
    }

    [[nodiscard]] const std::uint8_t* section_data(const Section& section) const
    {
        return data_ + static_cast<std::size_t>(section.offset);
    }

    bool read_uleb(const std::uint8_t* bytes, std::uint64_t end,
        std::uint64_t& position, std::uint64_t& value) const
    {
        value = 0;
        unsigned int shift = 0;
        for (unsigned int count = 0; count < 10U; ++count) {
            if (position >= end) {
                return false;
            }
            const std::uint8_t byte = bytes[static_cast<std::size_t>(position)];
            ++position;
            if (shift == 63U && (byte & 0xfeU) != 0U) {
                return false;
            }
            value |= static_cast<std::uint64_t>(byte & 0x7fU) << shift;
            if ((byte & 0x80U) == 0U) {
                return true;
            }
            shift += 7U;
        }
        return false;
    }

    bool read_sleb(const std::uint8_t* bytes, std::uint64_t end,
        std::uint64_t& position, std::int64_t& value) const
    {
        std::uint64_t raw = 0;
        unsigned int shift = 0;
        std::uint8_t byte = 0;
        bool complete = false;
        for (unsigned int count = 0; count < 10U; ++count) {
            if (position >= end) {
                return false;
            }
            byte = bytes[static_cast<std::size_t>(position)];
            ++position;
            if (shift == 63U && (byte & 0x7eU) != 0U) {
                return false;
            }
            raw |= static_cast<std::uint64_t>(byte & 0x7fU) << shift;
            if ((byte & 0x80U) == 0U) {
                complete = true;
                break;
            }
            shift += 7U;
        }
        if (!complete) {
            return false;
        }
        if (shift < 63U && (byte & 0x40U) != 0U) {
            raw |= (~std::uint64_t {0}) << (shift + 7U);
        }
        value = static_cast<std::int64_t>(raw);
        return true;
    }

    static bool pointer_application_supported(std::uint8_t encoding)
    {
        if (encoding == kDwEhPeOmit) {
            return true;
        }
        const std::uint8_t application =
            encoding & kDwEhPeApplicationMask;
        return application == kDwEhPeAbsptr
            || application == kDwEhPePcrel
            || application == kDwEhPeDatarel;
    }

    static bool pointer_format_supported(std::uint8_t encoding)
    {
        const std::uint8_t format = encoding & kDwEhPeFormatMask;
        switch (format) {
        case 0x00U:
        case 0x02U:
        case 0x03U:
        case 0x04U:
        case 0x0aU:
        case 0x0bU:
        case 0x0cU:
            return true;
        default:
            return false;
        }
    }

    static bool add_signed_base(std::uint64_t base, std::uint64_t raw,
        bool is_signed, std::uint64_t& result)
    {
        if (!is_signed) {
            if (base > std::numeric_limits<std::uint64_t>::max() - raw) {
                return false;
            }
            result = base + raw;
            return true;
        }
        const bool negative = (raw & (std::uint64_t {1} << 63U)) != 0U;
        if (!negative) {
            if (base > std::numeric_limits<std::uint64_t>::max() - raw) {
                return false;
            }
            result = base + raw;
            return true;
        }
        const std::uint64_t magnitude = (~raw) + 1U;
        if (base < magnitude) {
            return false;
        }
        result = base - magnitude;
        return true;
    }

    bool decode_pointer(const std::uint8_t* bytes, std::uint64_t end,
        std::uint64_t position, std::uint8_t encoding,
        const PointerContext& context, PointerResult& result) const
    {
        if (encoding == kDwEhPeOmit || !pointer_application_supported(encoding)
            || !pointer_format_supported(encoding)) {
            return false;
        }

        const std::uint8_t format = encoding & kDwEhPeFormatMask;
        const bool indirect = (encoding & kDwEhPeIndirect) != 0U;
        std::uint64_t raw = 0;
        bool is_signed = false;
        unsigned int width = 0;
        switch (format) {
        case 0x00U:
            width = 8U;
            break;
        case 0x02U:
            width = 2U;
            break;
        case 0x03U:
        case 0x0bU:
            width = 4U;
            break;
        case 0x04U:
        case 0x0cU:
            width = 8U;
            break;
        case 0x0aU:
            width = 2U;
            is_signed = true;
            break;
        default:
            return false;
        }
        if (width > end - position) {
            return false;
        }
        for (unsigned int i = 0; i < width; ++i) {
            raw |= static_cast<std::uint64_t>(
                       bytes[static_cast<std::size_t>(position + i)])
                << (i * 8U);
        }
        if (is_signed && width < 8U) {
            const unsigned int sign_bit = width * 8U - 1U;
            if ((raw & (std::uint64_t {1} << sign_bit)) != 0U) {
                raw |= (~std::uint64_t {0}) << (sign_bit + 1U);
            }
        }

        const std::uint8_t application =
            encoding & kDwEhPeApplicationMask;
        std::uint64_t base = 0;
        if (application == kDwEhPePcrel) {
            base = context.field_vaddr;
        } else if (application == kDwEhPeDatarel) {
            base = context.data_vaddr;
        }
        if (!add_signed_base(base, raw, is_signed, result.value)) {
            return false;
        }
        result.next = position + width;
        result.indirect = indirect;
        return true;
    }

    bool decode_range(const std::uint8_t* bytes, std::uint64_t end,
        std::uint64_t position, std::uint8_t encoding, std::uint64_t& value,
        std::uint64_t& next) const
    {
        const std::uint8_t format = encoding & kDwEhPeFormatMask;
        unsigned int width = 0;
        switch (format) {
        case 0x00U:
            width = 8U;
            break;
        case 0x02U:
        case 0x0aU:
            width = 2U;
            break;
        case 0x03U:
        case 0x0bU:
            width = 4U;
            break;
        case 0x04U:
        case 0x0cU:
            width = 8U;
            break;
        default:
            return false;
        }
        if (width > end - position) {
            return false;
        }
        value = 0;
        for (unsigned int i = 0; i < width; ++i) {
            value |= static_cast<std::uint64_t>(
                         bytes[static_cast<std::size_t>(position + i)])
                << (i * 8U);
        }
        next = position + width;
        return true;
    }

    bool skip_bytes(std::uint64_t end, std::uint64_t& position,
        std::uint64_t count) const
    {
        if (count > end - position) {
            return false;
        }
        position += count;
        return true;
    }

    bool validate_cfa_instructions(const Section& section,
        std::uint64_t begin, std::uint64_t end, std::uint64_t file_base)
    {
        const std::uint8_t* bytes = section_data(section);
        std::uint64_t position = begin;
        while (position < end) {
            const std::uint8_t opcode =
                bytes[static_cast<std::size_t>(position)];
            const std::uint8_t primary = opcode & 0xc0U;
            if (primary == 0x40U || primary == 0xc0U) {
                ++position;
                continue;
            }
            if (primary == 0x80U) {
                ++position;
                std::uint64_t ignored = 0;
                if (!read_uleb(bytes, end, position, ignored)) {
                    add(ErrorCode::bad_cfi_instruction,
                        file_base + position,
                        "truncated DW_CFA_offset operand");
                    return false;
                }
                continue;
            }

            ++position;
            std::uint64_t operand = 0;
            std::uint64_t block_size = 0;
            std::int64_t signed_operand = 0;
            switch (opcode) {
            case 0x00U: // DW_CFA_nop
                break;
            case 0x01U: // DW_CFA_set_loc
                if (!skip_bytes(end, position, 8U)) {
                    add(ErrorCode::bad_cfi_instruction,
                        file_base + position,
                        "truncated DW_CFA_set_loc");
                    return false;
                }
                break;
            case 0x05U: // DW_CFA_offset_extended
            case 0x09U: // DW_CFA_register
            case 0x0cU: // DW_CFA_def_cfa
            case 0x14U: // DW_CFA_val_offset
            case 0x2fU: // DW_CFA_GNU_negative_offset_extended
                if (!read_uleb(bytes, end, position, operand)
                    || !read_uleb(bytes, end, position, operand)) {
                    add(ErrorCode::bad_cfi_instruction,
                        file_base + position,
                        "truncated DW_CFA ULEB128 operands");
                    return false;
                }
                break;
            case 0x02U: // DW_CFA_advance_loc1
                if (!skip_bytes(end, position, 1U)) {
                    add(ErrorCode::bad_cfi_instruction,
                        file_base + position,
                        "truncated DW_CFA_advance_loc1");
                    return false;
                }
                break;
            case 0x03U: // DW_CFA_advance_loc2
                if (!skip_bytes(end, position, 2U)) {
                    add(ErrorCode::bad_cfi_instruction,
                        file_base + position,
                        "truncated DW_CFA_advance_loc2");
                    return false;
                }
                break;
            case 0x04U: // DW_CFA_advance_loc4
                if (!skip_bytes(end, position, 4U)) {
                    add(ErrorCode::bad_cfi_instruction,
                        file_base + position,
                        "truncated DW_CFA_advance_loc4");
                    return false;
                }
                break;
            case 0x06U: // DW_CFA_restore_extended
            case 0x07U: // DW_CFA_undefined
            case 0x08U: // DW_CFA_same_value
            case 0x0dU: // DW_CFA_def_cfa_register
            case 0x0eU: // DW_CFA_def_cfa_offset
            case 0x2eU: // DW_CFA_GNU_args_size
                if (!read_uleb(bytes, end, position, operand)) {
                    add(ErrorCode::bad_cfi_instruction,
                        file_base + position,
                        "truncated DW_CFA ULEB128 operand");
                    return false;
                }
                break;
            case 0x0aU: // DW_CFA_remember_state
            case 0x0bU: // DW_CFA_restore_state
            case 0x2dU: // DW_CFA_GNU_window_save / AArch64 negate_ra_state
                break;
            case 0x0fU: // DW_CFA_def_cfa_expression
                if (!read_uleb(bytes, end, position, block_size)
                    || !skip_bytes(end, position, block_size)) {
                    add(ErrorCode::bad_cfi_instruction,
                        file_base + position,
                        "truncated DW_CFA_def_cfa_expression");
                    return false;
                }
                break;
            case 0x10U: // DW_CFA_expression
            case 0x16U: // DW_CFA_val_expression
                if (!read_uleb(bytes, end, position, operand)
                    || !read_uleb(bytes, end, position, block_size)
                    || !skip_bytes(end, position, block_size)) {
                    add(ErrorCode::bad_cfi_instruction,
                        file_base + position,
                        "truncated DW_CFA expression");
                    return false;
                }
                break;
            case 0x11U: // DW_CFA_offset_extended_sf
            case 0x12U: // DW_CFA_def_cfa_sf
            case 0x15U: // DW_CFA_val_offset_sf
                if (!read_uleb(bytes, end, position, operand)
                    || !read_sleb(bytes, end, position, signed_operand)) {
                    add(ErrorCode::bad_cfi_instruction,
                        file_base + position,
                        "truncated DW_CFA SLEB128 operands");
                    return false;
                }
                break;
            case 0x13U: // DW_CFA_def_cfa_offset_sf
                if (!read_sleb(bytes, end, position, signed_operand)) {
                    add(ErrorCode::bad_cfi_instruction,
                        file_base + position,
                        "truncated DW_CFA_def_cfa_offset_sf");
                    return false;
                }
                break;
            default:
                add(ErrorCode::bad_cfi_instruction, file_base + position - 1U,
                    "unsupported DW_CFA opcode");
                return false;
            }
        }
        return true;
    }

    bool parse_cie(const Section& section, std::uint64_t record_offset,
        std::uint64_t content_offset, std::uint64_t record_end,
        std::uint64_t data_vaddr, CieState& cie)
    {
        const std::uint8_t* bytes = section_data(section);
        std::uint64_t position = content_offset;
        if (position >= record_end) {
            add(ErrorCode::bad_cie, section.offset + record_offset,
                "CIE is truncated before its version");
            return false;
        }
        cie.offset = record_offset;
        cie.version = bytes[static_cast<std::size_t>(position)];
        ++position;
        if (cie.version != 1U && cie.version != 3U) {
            add(ErrorCode::unsupported_cie_version,
                section.offset + record_offset,
                "CIE version is not 1 or 3");
            return false;
        }

        const std::uint64_t augmentation_start = position;
        while (position < record_end
            && bytes[static_cast<std::size_t>(position)] != 0U) {
            ++position;
        }
        if (position == record_end) {
            add(ErrorCode::invalid_augmentation,
                section.offset + augmentation_start,
                "CIE augmentation string is not NUL-terminated");
            return false;
        }
        const auto augmentation_size =
            static_cast<std::size_t>(position - augmentation_start);
        const std::string augmentation(
            reinterpret_cast<const char*>(
                bytes + static_cast<std::size_t>(augmentation_start)),
            augmentation_size);
        ++position; // NUL

        bool seen_z = false;
        bool seen_l = false;
        bool seen_p = false;
        bool seen_r = false;
        bool seen_s = false;
        for (std::size_t index = 0; index < augmentation.size(); ++index) {
            const char character = augmentation[index];
            switch (character) {
            case 'z':
                if (seen_z) {
                    add(ErrorCode::invalid_augmentation,
                        section.offset + augmentation_start,
                        "duplicate CIE augmentation character z");
                    return false;
                }
                if (index != 0U) {
                    add(ErrorCode::invalid_augmentation,
                        section.offset + augmentation_start,
                        "CIE augmentation character z is not first");
                    return false;
                }
                seen_z = true;
                break;
            case 'L':
                if (seen_l) {
                    add(ErrorCode::invalid_augmentation,
                        section.offset + augmentation_start,
                        "duplicate CIE augmentation character L");
                    return false;
                }
                seen_l = true;
                break;
            case 'P':
                if (seen_p) {
                    add(ErrorCode::invalid_augmentation,
                        section.offset + augmentation_start,
                        "duplicate CIE augmentation character P");
                    return false;
                }
                seen_p = true;
                break;
            case 'R':
                if (seen_r) {
                    add(ErrorCode::invalid_augmentation,
                        section.offset + augmentation_start,
                        "duplicate CIE augmentation character R");
                    return false;
                }
                seen_r = true;
                break;
            case 'S':
                if (seen_s) {
                    add(ErrorCode::invalid_augmentation,
                        section.offset + augmentation_start,
                        "duplicate CIE augmentation character S");
                    return false;
                }
                seen_s = true;
                break;
            default:
                add(ErrorCode::invalid_augmentation,
                    section.offset + augmentation_start,
                    "unsupported CIE augmentation character");
                return false;
            }
        }
        cie.has_z_augmentation = seen_z;
        cie.has_lsda_encoding = seen_l;

        if (!read_uleb(bytes, record_end, position, cie.code_alignment)
            || cie.code_alignment == 0U) {
            add(ErrorCode::bad_cie, section.offset + position,
                "CIE code alignment factor is missing or zero");
            return false;
        }
        if (!read_sleb(bytes, record_end, position, cie.data_alignment)) {
            add(ErrorCode::bad_cie, section.offset + position,
                "CIE data alignment factor is truncated");
            return false;
        }
        if (cie.version == 1U) {
            if (position >= record_end) {
                add(ErrorCode::bad_cie, section.offset + position,
                    "CIE version 1 return register is truncated");
                return false;
            }
            cie.return_register =
                bytes[static_cast<std::size_t>(position)];
            ++position;
        } else if (!read_uleb(bytes, record_end, position,
                       cie.return_register)) {
            add(ErrorCode::bad_cie, section.offset + position,
                "CIE return address register is truncated");
            return false;
        }

        std::uint64_t augmentation_end = record_end;
        if (seen_z) {
            std::uint64_t augmentation_length = 0;
            if (!read_uleb(bytes, record_end, position, augmentation_length)
                || augmentation_length > record_end - position) {
                add(ErrorCode::invalid_augmentation,
                    section.offset + position,
                    "CIE augmentation data length is outside the record");
                return false;
            }
            augmentation_end = position + augmentation_length;
        }

        for (char character : augmentation) {
            switch (character) {
            case 'z':
            case 'S':
                break;
            case 'L': {
                if (position >= augmentation_end) {
                    add(ErrorCode::invalid_augmentation,
                        section.offset + position,
                        "CIE LSDA encoding byte is truncated");
                    return false;
                }
                const std::uint8_t encoding =
                    bytes[static_cast<std::size_t>(position)];
                ++position;
                if (encoding != kDwEhPeOmit
                    && (!pointer_application_supported(encoding)
                        || !pointer_format_supported(encoding))) {
                    add(ErrorCode::unsupported_pointer_encoding,
                        section.offset + position - 1U,
                        "CIE LSDA pointer encoding is unsupported");
                    return false;
                }
                cie.lsda_encoding = encoding;
                break;
            }
            case 'P': {
                if (position >= augmentation_end) {
                    add(ErrorCode::invalid_augmentation,
                        section.offset + position,
                        "CIE personality encoding byte is truncated");
                    return false;
                }
                const std::uint8_t encoding =
                    bytes[static_cast<std::size_t>(position)];
                ++position;
                if (!pointer_application_supported(encoding)
                    || !pointer_format_supported(encoding)) {
                    add(ErrorCode::unsupported_pointer_encoding,
                        section.offset + position - 1U,
                        "CIE personality pointer encoding is unsupported");
                    return false;
                }
                const PointerContext context {
                    section.addr + position,
                    data_vaddr};
                PointerResult personality;
                if (!decode_pointer(bytes, augmentation_end, position,
                        encoding, context, personality)) {
                    add(ErrorCode::invalid_pointer_encoding,
                        section.offset + position,
                        "CIE personality pointer is truncated or overflows");
                    return false;
                }
                position = personality.next;
                break;
            }
            case 'R': {
                if (position >= augmentation_end) {
                    add(ErrorCode::invalid_augmentation,
                        section.offset + position,
                        "CIE FDE encoding byte is truncated");
                    return false;
                }
                cie.fde_encoding =
                    bytes[static_cast<std::size_t>(position)];
                ++position;
                if (cie.fde_encoding == kDwEhPeOmit
                    || !pointer_application_supported(cie.fde_encoding)
                    || !pointer_format_supported(cie.fde_encoding)
                    || (cie.fde_encoding & kDwEhPeIndirect) != 0U) {
                    add(ErrorCode::unsupported_pointer_encoding,
                        section.offset + position - 1U,
                        "CIE FDE pointer encoding is unsupported");
                    return false;
                }
                break;
            }
            default:
                break;
            }
        }
        if (seen_z && position != augmentation_end) {
            add(ErrorCode::invalid_augmentation,
                section.offset + position,
                "CIE augmentation data length does not match its fields");
            return false;
        }

        const std::uint64_t cfi_begin = seen_z ? augmentation_end : position;
        if (!validate_cfa_instructions(
                section, cfi_begin, record_end, section.offset)) {
            return false;
        }
        return true;
    }

    static bool range_contains(const Segment& segment, std::uint64_t begin,
        std::uint64_t end)
    {
        return end >= begin && begin >= segment.vaddr
            && end - begin <= segment.memsz
            && begin - segment.vaddr <= segment.memsz - (end - begin);
    }

    [[nodiscard]] bool pc_in_exec_segment(const ParsedImage& image,
        std::uint64_t begin, std::uint64_t end) const
    {
        return std::any_of(image.segments.begin(), image.segments.end(),
            [&](const Segment& segment) {
                return segment.type == kPtLoad && (segment.flags & kPfX) != 0U
                    && range_contains(segment, begin, end);
            });
    }

    bool parse_fde(const ParsedImage& image, const Section& section,
        std::uint64_t record_offset, std::uint64_t content_offset,
        std::uint64_t record_end, std::uint32_t cie_pointer,
        std::uint64_t data_vaddr,
        const std::map<std::uint64_t, CieState>& cies,
        std::vector<FdeRange>& ranges)
    {
        const std::uint8_t* bytes = section_data(section);
        std::uint64_t cie_target = 0;
        // CIE_pointer is relative to the field itself: record_offset + 4 for
        // standard records, or record_offset + 12 with a DWARF64 length.
        if (static_cast<std::uint64_t>(cie_pointer) > content_offset) {
            add(ErrorCode::cie_target_invalid,
                section.offset + record_offset,
                "FDE CIE pointer represents a forward or underflowed reference");
            return false;
        }
        cie_target = content_offset - cie_pointer;
        if (cie_target >= record_offset) {
            add(ErrorCode::cie_target_invalid,
                section.offset + record_offset,
                "FDE CIE pointer does not reference an earlier record");
            return false;
        }
        const auto cie_iterator = cies.find(cie_target);
        if (cie_iterator == cies.end()) {
            add(ErrorCode::cie_target_invalid,
                section.offset + record_offset,
                "FDE CIE pointer does not reference a previously parsed CIE");
            return false;
        }
        const CieState& cie = cie_iterator->second;

        std::uint64_t position = content_offset + 4U;
        const PointerContext context {
            section.addr + position,
            data_vaddr};
        PointerResult initial;
        if (!decode_pointer(bytes, record_end, position, cie.fde_encoding,
                context, initial)) {
            add(ErrorCode::invalid_pointer_encoding,
                section.offset + position,
                "FDE initial_location is truncated, overflows, or uses an unsupported encoding");
            return false;
        }
        position = initial.next;
        std::uint64_t range = 0;
        std::uint64_t range_end = 0;
        if (!decode_range(bytes, record_end, position, cie.fde_encoding,
                range, range_end)) {
            add(ErrorCode::bad_fde, section.offset + position,
                "FDE address_range is truncated or uses an unsupported format");
            return false;
        }
        position = range_end;
        if (range == 0U) {
            add(ErrorCode::fde_pc_invalid,
                section.offset + record_offset,
                "FDE address_range is zero");
            return false;
        }

        if (cie.has_z_augmentation) {
            std::uint64_t fde_augmentation_length = 0;
            if (!read_uleb(bytes, record_end, position,
                    fde_augmentation_length)
                || fde_augmentation_length > record_end - position) {
                add(ErrorCode::invalid_augmentation,
                    section.offset + position,
                    "FDE augmentation data length is outside the record");
                return false;
            }
            const std::uint64_t augmentation_end =
                position + fde_augmentation_length;
            if (cie.has_lsda_encoding
                && cie.lsda_encoding != kDwEhPeOmit
                && augmentation_end != position) {
                const PointerContext context {
                    section.addr + position,
                    data_vaddr};
                PointerResult lsda;
                if (!decode_pointer(bytes, augmentation_end, position,
                        cie.lsda_encoding, context, lsda)) {
                    add(ErrorCode::invalid_pointer_encoding,
                        section.offset + position,
                        "FDE LSDA pointer is truncated or uses an unsupported encoding");
                    return false;
                }
                position = lsda.next;
            }
            if (position != augmentation_end) {
                add(ErrorCode::invalid_augmentation,
                    section.offset + position,
                    "FDE augmentation data length does not match its fields");
                return false;
            }
            position = augmentation_end;
        }

        std::uint64_t end = 0;
        if (!add_u64(initial.value, range, end)) {
            add(ErrorCode::fde_pc_invalid, section.offset + record_offset,
                "FDE PC range wraps around the 64-bit address space");
            return false;
        }
        if (!pc_in_exec_segment(image, initial.value, end)) {
            add(ErrorCode::fde_pc_not_executable,
                section.offset + record_offset,
                "FDE PC range is not fully contained in an executable PT_LOAD");
            return false;
        }
        if (!validate_cfa_instructions(
                section, position, record_end, section.offset)) {
            return false;
        }
        ranges.push_back(FdeRange {initial.value, end, record_offset});
        ++report_.stats.fde_count;
        return true;
    }

    void audit_fde_overlaps(std::vector<FdeRange>& ranges,
        const Section& section)
    {
        std::sort(ranges.begin(), ranges.end(),
            [](const FdeRange& lhs, const FdeRange& rhs) {
                if (lhs.begin != rhs.begin) {
                    return lhs.begin < rhs.begin;
                }
                return lhs.end < rhs.end;
            });
        for (std::size_t i = 1; i < ranges.size(); ++i) {
            if (ranges[i].begin < ranges[i - 1U].end) {
                add(ErrorCode::fde_pc_overlap,
                    section.offset + ranges[i].record_offset,
                    "FDE PC ranges overlap");
            }
        }
    }

    void audit_eh_frame(const ParsedImage& image)
    {
        const Section& section = image.sections[*image.eh_frame_index];
        if (section.size == 0U || !in_file(section.offset, section.size)) {
            add(ErrorCode::bad_eh_frame_record, section.offset,
                ".eh_frame is empty or outside the file");
            return;
        }
        const std::uint8_t* bytes = section_data(section);
        std::uint64_t data_vaddr = section.addr;
        for (const Segment& segment : image.segments) {
            if (segment.type == kPtGnuEhFrame) {
                data_vaddr = segment.vaddr;
                break;
            }
        }
        std::map<std::uint64_t, CieState> cies;
        std::vector<FdeRange> ranges;
        std::uint64_t position = 0;
        bool terminated = false;

        while (position < section.size) {
            if (section.size - position < 4U) {
                add(ErrorCode::bad_eh_frame_record, section.offset + position,
                    "truncated .eh_frame record length");
                break;
            }
            const std::uint32_t short_length =
                read_u32(section.offset + position);
            if (short_length == 0U) {
                terminated = true;
                position += 4U;
                while (position < section.size) {
                    if (bytes[static_cast<std::size_t>(position)] != 0U) {
                        add(ErrorCode::bad_eh_frame_record,
                            section.offset + position,
                            "non-zero data follows the .eh_frame terminator");
                        break;
                    }
                    ++position;
                }
                break;
            }

            const std::uint64_t record_offset = position;
            std::uint64_t header_size = 4U;
            std::uint64_t content_length = short_length;
            if (short_length == 0xffffffffU) {
                if (section.size - position < 12U) {
                    add(ErrorCode::bad_eh_frame_record,
                        section.offset + position,
                        "truncated 64-bit .eh_frame length");
                    break;
                }
                content_length = read_u64(section.offset + position + 4U);
                header_size = 12U;
            }
            std::uint64_t record_end = 0;
            if (content_length > std::numeric_limits<std::uint64_t>::max()
                    - header_size
                || !add_u64(record_offset, header_size, record_end)
                || !add_u64(record_end, content_length, record_end)
                || record_end > section.size) {
                add(ErrorCode::bad_eh_frame_record,
                    section.offset + record_offset,
                    ".eh_frame record length overflows or exceeds the section");
                break;
            }
            if (content_length < 4U) {
                add(ErrorCode::bad_eh_frame_record,
                    section.offset + record_offset,
                    ".eh_frame record is too short for a CIE id/pointer");
                break;
            }

            const std::uint64_t content_offset = record_offset + header_size;
            const std::uint32_t cie_id_or_pointer =
                read_u32(section.offset + content_offset);
            if (cie_id_or_pointer == 0U) {
                CieState cie;
                if (!parse_cie(section, record_offset, content_offset + 4U,
                        record_end, data_vaddr, cie)) {
                    break;
                }
                if (!cies.emplace(record_offset, cie).second) {
                    add(ErrorCode::bad_cie,
                        section.offset + record_offset,
                        "duplicate CIE record offset");
                    break;
                }
                ++report_.stats.cie_count;
            } else {
                if (!parse_fde(image, section, record_offset, content_offset,
                        record_end, cie_id_or_pointer, data_vaddr, cies,
                        ranges)) {
                    break;
                }
            }
            position = record_end;
        }

        if (!terminated) {
            add(ErrorCode::bad_eh_frame_record, section.offset + position,
                ".eh_frame has no zero-length terminator");
        }
        audit_fde_overlaps(ranges, section);
    }

    struct SymbolName {
        std::string_view view;
    };

    static std::uint32_t gnu_hash(std::string_view name)
    {
        std::uint32_t hash = 5381U;
        for (char character : name) {
            hash = hash * 33U
                + static_cast<std::uint32_t>(
                    static_cast<unsigned char>(character));
        }
        return hash;
    }

    bool load_symbol_names(const ParsedImage& image,
        std::vector<SymbolName>& names)
    {
        const Section& dynsym = image.sections[*image.dynsym_index];
        const Section& dynstr = image.sections[*image.dynstr_index];
        names.reserve(static_cast<std::size_t>(image.dynsym_count));
        for (std::uint64_t i = 0; i < image.dynsym_count; ++i) {
            const std::uint64_t symbol_offset = dynsym.offset + i * 24U;
            const std::uint32_t name_offset = read_u32(symbol_offset);
            if (name_offset >= dynstr.size) {
                add(ErrorCode::invalid_dynstr, symbol_offset,
                    "dynamic symbol st_name is outside .dynstr");
                return false;
            }
            const std::uint64_t start = dynstr.offset + name_offset;
            const std::uint64_t limit = dynstr.offset + dynstr.size;
            std::uint64_t cursor = start;
            while (cursor < limit
                && data_[static_cast<std::size_t>(cursor)] != 0U) {
                ++cursor;
            }
            if (cursor == limit) {
                add(ErrorCode::invalid_dynstr, start,
                    "dynamic symbol name is not NUL-terminated");
                return false;
            }
            const auto length = static_cast<std::size_t>(cursor - start);
            names.push_back(SymbolName {
                std::string_view(
                    reinterpret_cast<const char*>(data_ + start), length)});
        }
        return true;
    }

    void audit_gnu_hash(const ParsedImage& image)
    {
        const Section& section = image.sections[*image.gnu_hash_index];
        if (section.size < 16U || !in_file(section.offset, section.size)) {
            add(ErrorCode::bad_gnu_hash_header, section.offset,
                ".gnu.hash is smaller than its header or outside the file");
            return;
        }
        const std::uint32_t bucket_count =
            read_u32(section.offset);
        const std::uint32_t symbol_offset =
            read_u32(section.offset + 4U);
        const std::uint32_t bloom_size =
            read_u32(section.offset + 8U);
        const std::uint32_t bloom_shift =
            read_u32(section.offset + 12U);

        if (bucket_count == 0U) {
            add(ErrorCode::bad_gnu_hash_header, section.offset,
                ".gnu.hash nbuckets is zero");
            return;
        }
        if (bloom_size == 0U || !is_power_of_two(bloom_size)) {
            add(ErrorCode::bad_gnu_hash_bloom, section.offset + 8U,
                ".gnu.hash bloom_size is not a non-zero power of two");
            return;
        }
        if (bloom_shift >= 64U) {
            add(ErrorCode::bad_gnu_hash_bloom, section.offset + 12U,
                ".gnu.hash bloom_shift is not smaller than 64");
            return;
        }
        if (image.dynsym_count == 0U) {
            add(ErrorCode::bad_gnu_hash_symoffset, section.offset + 4U,
                ".gnu.hash cannot be audited without dynamic symbols");
            return;
        }
        if (static_cast<std::uint64_t>(symbol_offset) >= image.dynsym_count) {
            add(ErrorCode::bad_gnu_hash_symoffset, section.offset + 4U,
                ".gnu.hash symoffset is outside .dynsym");
            return;
        }

        std::uint64_t bloom_bytes = 0;
        std::uint64_t bucket_bytes = 0;
        std::uint64_t prefix_bytes = 0;
        if (!mul_u64(bloom_size, 8U, bloom_bytes)
            || !mul_u64(bucket_count, 4U, bucket_bytes)
            || !add_u64(16U, bloom_bytes, prefix_bytes)
            || !add_u64(prefix_bytes, bucket_bytes, prefix_bytes)
            || prefix_bytes > section.size) {
            add(ErrorCode::bad_gnu_hash_layout, section.offset,
                ".gnu.hash bloom/bucket arrays exceed the section");
            return;
        }
        const std::uint64_t chain_bytes = section.size - prefix_bytes;
        if ((chain_bytes % 4U) != 0U) {
            add(ErrorCode::bad_gnu_hash_layout, section.offset + prefix_bytes,
                ".gnu.hash chain array is not 4-byte aligned in size");
            return;
        }
        const std::uint64_t chain_count = chain_bytes / 4U;
        const std::uint64_t expected_chain_count =
            image.dynsym_count - symbol_offset;
        if (chain_count != expected_chain_count) {
            add(ErrorCode::bad_gnu_hash_layout, section.offset + prefix_bytes,
                ".gnu.hash chain count does not match .dynsym - symoffset");
            return;
        }

        std::vector<SymbolName> names;
        if (!load_symbol_names(image, names)) {
            return;
        }
        const std::uint64_t bloom_offset = section.offset + 16U;
        const std::uint64_t bucket_offset = bloom_offset + bloom_bytes;
        const std::uint64_t chain_offset = bucket_offset + bucket_bytes;
        const std::uint64_t chain_count_size =
            static_cast<std::uint64_t>(chain_count);
        std::vector<bool> visited(static_cast<std::size_t>(chain_count), false);

        for (std::uint64_t bucket_index = 0; bucket_index < bucket_count;
             ++bucket_index) {
            const std::uint32_t bucket = read_u32(bucket_offset + bucket_index * 4U);
            if (bucket == 0U) {
                continue;
            }
            if (bucket < symbol_offset
                || static_cast<std::uint64_t>(bucket) >= image.dynsym_count) {
                add(ErrorCode::bad_gnu_hash_bucket,
                    bucket_offset + bucket_index * 4U,
                    "non-zero .gnu.hash bucket is outside [symoffset, dynsym_count)");
                continue;
            }
            std::uint64_t chain_index =
                static_cast<std::uint64_t>(bucket) - symbol_offset;
            while (true) {
                if (chain_index >= chain_count_size) {
                    add(ErrorCode::bad_gnu_hash_chain,
                        chain_offset + chain_index * 4U,
                        ".gnu.hash chain traverses beyond its chain array");
                    break;
                }
                const std::size_t visited_index =
                    static_cast<std::size_t>(chain_index);
                if (visited[visited_index]) {
                    add(ErrorCode::gnu_hash_chain_overlap,
                        chain_offset + chain_index * 4U,
                        "different .gnu.hash buckets overlap the same chain segment");
                    break;
                }
                visited[visited_index] = true;

                const std::uint64_t symbol_index = symbol_offset + chain_index;
                if (symbol_index >= image.dynsym_count
                    || symbol_index >= names.size()) {
                    add(ErrorCode::bad_gnu_hash_chain,
                        chain_offset + chain_index * 4U,
                        ".gnu.hash chain references a symbol outside .dynsym");
                    break;
                }
                const std::uint32_t chain_word =
                    read_u32(chain_offset + chain_index * 4U);
                const std::string_view name =
                    names[static_cast<std::size_t>(symbol_index)].view;
                const std::uint32_t hash = gnu_hash(name);
                if ((chain_word & 0xfffffffeU)
                    != (hash & 0xfffffffeU)) {
                    add(ErrorCode::gnu_hash_hash_mismatch,
                        chain_offset + chain_index * 4U,
                        "chain hash does not match the symbol name's GNU DJB hash");
                }
                if ((hash % bucket_count) != bucket_index) {
                    add(ErrorCode::bad_gnu_hash_bucket,
                        bucket_offset + bucket_index * 4U,
                        "chain symbol hash does not belong to its bucket");
                }

                const std::uint64_t bloom_index =
                    (static_cast<std::uint64_t>(hash) / 64U)
                    & (static_cast<std::uint64_t>(bloom_size) - 1U);
                const std::uint64_t bloom_word =
                    read_u64(bloom_offset + bloom_index * 8U);
                const unsigned int bit_a =
                    static_cast<unsigned int>(hash & 63U);
                const unsigned int bit_b = static_cast<unsigned int>(
                    (static_cast<std::uint64_t>(hash) >> bloom_shift)
                    & 63U);
                const std::uint64_t mask =
                    (std::uint64_t {1} << bit_a)
                    | (std::uint64_t {1} << bit_b);
                if ((bloom_word & mask) != mask) {
                    add(ErrorCode::gnu_hash_bloom_mismatch,
                        bloom_offset + bloom_index * 8U,
                        "Bloom filter bits are not set for the symbol hash");
                }
                ++report_.stats.gnu_hash_symbols;

                if ((chain_word & 1U) != 0U) {
                    break;
                }
                ++chain_index;
            }
        }
        report_.stats.gnu_hash_buckets = bucket_count;

        for (std::uint64_t i = 0; i < chain_count_size; ++i) {
            if (!visited[static_cast<std::size_t>(i)]) {
                add(ErrorCode::bad_gnu_hash_chain,
                    chain_offset + i * 4U,
                    ".gnu.hash chain entry is not reachable from any bucket");
            }
        }
    }

    const std::uint8_t* data_ = nullptr;
    std::uint64_t size_ = 0;
    std::uint64_t phoff_ = 0;
    std::uint64_t shoff_ = 0;
    std::uint16_t ehsize_ = 0;
    std::uint16_t phentsize_ = 0;
    std::uint16_t shentsize_ = 0;
    std::uint16_t phnum_ = 0;
    std::uint16_t shnum_ = 0;
    std::uint16_t shstrndx_ = 0;
    AuditReport report_;
};

} // namespace

AuditReport audit_elf64(const std::uint8_t* data, std::size_t size)
{
    Auditor auditor(data, size);
    return auditor.run();
}

} // namespace elf_guard
