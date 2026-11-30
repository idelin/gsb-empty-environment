#include "cetverify/elf_types.hpp"

#include <cstring>
#include <limits>

namespace cet {
namespace {

constexpr uint32_t SHT_NOBITS_LOCAL = 8;
constexpr uint16_t SHN_UNDEF_LOCAL = 0;

bool checkedAdd(uint64_t a, uint64_t b, uint64_t& result) {
    if (a > std::numeric_limits<uint64_t>::max() - b) {
        return false;
    }
    result = a + b;
    return true;
}

void require(bool condition, const std::string& message) {
    if (!condition) {
        throw ParseError(message);
    }
}

std::string readString(const unsigned char* base, uint64_t size,
                       uint32_t offset) {
    require(static_cast<uint64_t>(offset) < size,
            "string table offset out of bounds");
    const unsigned char* start = base + offset;
    const unsigned char* end = base + size;
    const unsigned char* cursor = start;
    while (cursor < end && *cursor != 0U) {
        ++cursor;
    }
    require(cursor < end, "unterminated string table entry");
    return std::string(reinterpret_cast<const char*>(start),
                       static_cast<std::size_t>(cursor - start));
}

}  // namespace

uint16_t readLe16(const unsigned char* p) {
    return static_cast<uint16_t>(
        static_cast<uint16_t>(p[0]) |
        static_cast<uint16_t>(static_cast<uint16_t>(p[1]) << 8U));
}

uint32_t readLe32(const unsigned char* p) {
    return static_cast<uint32_t>(p[0]) |
           static_cast<uint32_t>(static_cast<uint32_t>(p[1]) << 8U) |
           static_cast<uint32_t>(static_cast<uint32_t>(p[2]) << 16U) |
           static_cast<uint32_t>(static_cast<uint32_t>(p[3]) << 24U);
}

uint64_t readLe64(const unsigned char* p) {
    uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
        value |= static_cast<uint64_t>(p[i])
                 << static_cast<unsigned>(8U * static_cast<unsigned>(i));
    }
    return value;
}

Elf64Image::Elf64Image(std::vector<unsigned char> bytes)
    : bytes_(std::move(bytes)) {}

const Section* Elf64Image::sectionByName(const std::string& name) const {
    for (const Section& section : sections_) {
        if (section.name == name) {
            return &section;
        }
    }
    return nullptr;
}

const Section* Elf64Image::sectionByType(uint32_t type) const {
    for (const Section& section : sections_) {
        if (section.header->sh_type == type) {
            return &section;
        }
    }
    return nullptr;
}

const Segment* Elf64Image::segmentByType(uint32_t type) const {
    for (const Segment& segment : segments_) {
        if (segment.header->p_type == type) {
            return &segment;
        }
    }
    return nullptr;
}

bool Elf64Image::containsFileOffset(uint64_t offset, uint64_t size) const {
    uint64_t end = 0;
    if (!checkedAdd(offset, size, end)) {
        return false;
    }
    return end <= bytes_.size();
}

bool Elf64Image::containsVirtualAddress(uint64_t vaddr, uint64_t size) const {
    uint64_t offset = 0;
    return vaddrToOffset(vaddr, size, offset);
}

const unsigned char* Elf64Image::fileData(uint64_t offset, uint64_t size)
    const {
    if (!containsFileOffset(offset, size)) {
        return nullptr;
    }
    return bytes_.data() + offset;
}

const unsigned char* Elf64Image::virtualData(uint64_t vaddr, uint64_t size)
    const {
    uint64_t offset = 0;
    if (!vaddrToOffset(vaddr, size, offset)) {
        return nullptr;
    }
    return bytes_.data() + offset;
}

bool Elf64Image::vaddrToOffset(uint64_t vaddr, uint64_t size,
                               uint64_t& offset) const {
    for (const Segment& segment : segments_) {
        const Elf64_Phdr& phdr = *segment.header;
        if (phdr.p_type != PT_LOAD || phdr.p_filesz == 0) {
            continue;
        }
        uint64_t segment_end = 0;
        uint64_t requested_end = 0;
        if (!checkedAdd(phdr.p_vaddr, phdr.p_filesz, segment_end)) {
            continue;
        }
        if (vaddr < phdr.p_vaddr || vaddr >= segment_end) {
            continue;
        }
        if (!checkedAdd(vaddr, size, requested_end) ||
            requested_end > segment_end) {
            continue;
        }
        const uint64_t delta = vaddr - phdr.p_vaddr;
        if (delta > phdr.p_filesz) {
            return false;
        }
        uint64_t file_offset = 0;
        if (!checkedAdd(phdr.p_offset, delta, file_offset)) {
            return false;
        }
        if (!containsFileOffset(file_offset, size)) {
            return false;
        }
        offset = file_offset;
        return true;
    }
    return false;
}

bool Elf64Image::isExecutableAddress(uint64_t vaddr) const {
    for (const Segment& segment : segments_) {
        const Elf64_Phdr& phdr = *segment.header;
        if (phdr.p_type != PT_LOAD || (phdr.p_flags & PF_X) == 0) {
            continue;
        }
        uint64_t end = 0;
        if (!checkedAdd(phdr.p_vaddr, phdr.p_filesz, end)) {
            continue;
        }
        if (phdr.p_vaddr <= vaddr && vaddr < end) {
            return true;
        }
    }
    return false;
}

bool Elf64Image::isWritableExecutable(const Elf64_Phdr& phdr) const {
    return phdr.p_type == PT_LOAD && (phdr.p_flags & PF_W) != 0 &&
           (phdr.p_flags & PF_X) != 0;
}

Elf64Image parseElf64(const unsigned char* data, std::size_t size) {
    require(data != nullptr, "null image buffer");
    require(size >= sizeof(Elf64_Ehdr), "image smaller than ELF64 header");

    require(data[0] == ELF_MAG0 && data[1] == ELF_MAG1 &&
                data[2] == ELF_MAG2 && data[3] == ELF_MAG3,
            "bad ELF magic number");
    require(data[4] == ELFCLASS64, "not an ELF64 image");
    require(data[5] == ELFDATA2LSB, "not a little-endian ELF image");
    require(data[6] == EV_CURRENT, "unsupported ELF version");

    Elf64Image image(std::vector<unsigned char>(data, data + size));
    std::vector<unsigned char>& bytes = image.bytes_;
    const unsigned char* base = bytes.data();

    const auto* ehdr = reinterpret_cast<const Elf64_Ehdr*>(base);
    require(readLe16(base + offsetof(Elf64_Ehdr, e_type)) != ET_NONE,
            "ELF type is ET_NONE");
    const uint16_t type = ehdr->e_type;
    require(type == ET_EXEC || type == ET_DYN,
            "only ET_EXEC and ET_DYN images are supported");
    require(ehdr->e_machine == EM_X86_64, "not an x86-64 ELF image");
    require(ehdr->e_version == EV_CURRENT, "bad ELF e_version");
    require(ehdr->e_ehsize == sizeof(Elf64_Ehdr), "bad e_ehsize");
    require(ehdr->e_phentsize == sizeof(Elf64_Phdr) || ehdr->e_phnum == 0,
            "bad e_phentsize");
    require(ehdr->e_shentsize == sizeof(Elf64_Shdr) || ehdr->e_shnum == 0,
            "bad e_shentsize");

    uint64_t ph_table_end = 0;
    const uint64_t ph_table_size =
        static_cast<uint64_t>(ehdr->e_phnum) * sizeof(Elf64_Phdr);
    require(checkedAdd(ehdr->e_phoff, ph_table_size, ph_table_end) &&
                ph_table_end <= size,
            "program header table exceeds image bounds");

    uint64_t sh_table_end = 0;
    const uint64_t sh_table_size =
        static_cast<uint64_t>(ehdr->e_shnum) * sizeof(Elf64_Shdr);
    require(checkedAdd(ehdr->e_shoff, sh_table_size, sh_table_end) &&
                sh_table_end <= size,
            "section header table exceeds image bounds");
    require(ehdr->e_shnum > 0, "image has no section header table");
    require(ehdr->e_shstrndx != SHN_UNDEF_LOCAL,
            "image has no section name string table");
    require(ehdr->e_shstrndx < ehdr->e_shnum, "bad e_shstrndx");

    image.segments_.reserve(ehdr->e_phnum);
    for (uint16_t i = 0; i < ehdr->e_phnum; ++i) {
        const uint64_t offset =
            ehdr->e_phoff + static_cast<uint64_t>(i) * sizeof(Elf64_Phdr);
        const auto* phdr = reinterpret_cast<const Elf64_Phdr*>(base + offset);
        if (phdr->p_type == PT_LOAD) {
            uint64_t file_end = 0;
            require(checkedAdd(phdr->p_offset, phdr->p_filesz, file_end) &&
                        file_end <= size,
                    "PT_LOAD file range exceeds image bounds");
            require(phdr->p_filesz <= phdr->p_memsz,
                    "PT_LOAD p_filesz exceeds p_memsz");
            uint64_t mem_end = 0;
            require(checkedAdd(phdr->p_vaddr, phdr->p_memsz, mem_end),
                    "PT_LOAD virtual address range wraps");
        } else if (phdr->p_filesz != 0) {
            uint64_t file_end = 0;
            require(checkedAdd(phdr->p_offset, phdr->p_filesz, file_end) &&
                        file_end <= size,
                    "segment file range exceeds image bounds");
        }
        image.segments_.push_back(Segment{phdr, i});
    }

    const uint64_t shstr_offset =
        ehdr->e_shoff +
        static_cast<uint64_t>(ehdr->e_shstrndx) * sizeof(Elf64_Shdr);
    const auto* shstr_shdr =
        reinterpret_cast<const Elf64_Shdr*>(base + shstr_offset);
    require(shstr_shdr->sh_type == SHT_STRTAB,
            "e_shstrndx does not reference a string table");
    require(shstr_shdr->sh_type != SHT_NOBITS_LOCAL &&
                image.containsFileOffset(shstr_shdr->sh_offset,
                                         shstr_shdr->sh_size),
            "section name string table exceeds image bounds");
    const unsigned char* shstr_base = base + shstr_shdr->sh_offset;
    const uint64_t shstr_size = shstr_shdr->sh_size;

    image.sections_.reserve(ehdr->e_shnum);
    for (uint16_t i = 0; i < ehdr->e_shnum; ++i) {
        const uint64_t offset =
            ehdr->e_shoff + static_cast<uint64_t>(i) * sizeof(Elf64_Shdr);
        const auto* shdr = reinterpret_cast<const Elf64_Shdr*>(base + offset);
        if (i == 0) {
            require(shdr->sh_type == SHT_NULL,
                    "first section header must be SHT_NULL");
        }
        if (shdr->sh_type != SHT_NOBITS_LOCAL && shdr->sh_size != 0) {
            uint64_t section_end = 0;
            require(checkedAdd(shdr->sh_offset, shdr->sh_size, section_end) &&
                        section_end <= size,
                    "section file range exceeds image bounds");
        }
        std::string name;
        if (i != 0) {
            name = readString(shstr_base, shstr_size, shdr->sh_name);
        }
        image.sections_.push_back(Section{shdr, i, std::move(name)});
    }

    const Segment* dynamic_segment = image.segmentByType(PT_DYNAMIC);
    const Section* dynamic_section = image.sectionByType(SHT_DYNAMIC);
    uint64_t dyn_offset = 0;
    uint64_t dyn_size = 0;
    if (dynamic_segment != nullptr) {
        dyn_offset = dynamic_segment->header->p_offset;
        dyn_size = dynamic_segment->header->p_filesz;
    } else if (dynamic_section != nullptr &&
               dynamic_section->header->sh_type != SHT_NOBITS_LOCAL) {
        dyn_offset = dynamic_section->header->sh_offset;
        dyn_size = dynamic_section->header->sh_size;
    }
    if (dyn_size != 0) {
        require(dyn_size % sizeof(Elf64_Dyn) == 0,
                "malformed .dynamic entry size");
        require(image.containsFileOffset(dyn_offset, dyn_size),
                ".dynamic exceeds image bounds");
        const auto* entries =
            reinterpret_cast<const Elf64_Dyn*>(base + dyn_offset);
        const std::size_t count = dyn_size / sizeof(Elf64_Dyn);
        bool terminated = false;
        for (std::size_t i = 0; i < count; ++i) {
            image.dynamic_.push_back(
                DynamicEntry{entries[i].d_tag, entries[i].d_val});
            if (entries[i].d_tag == DT_NULL) {
                terminated = true;
                break;
            }
        }
        require(terminated, ".dynamic is not terminated by DT_NULL");
    }

    image.ehdr_ = ehdr;
    return image;
}

Elf64Image parseElf64(const std::vector<unsigned char>& bytes) {
    return parseElf64(bytes.data(), bytes.size());
}

}  // namespace cet
