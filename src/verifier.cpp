#include "cetverify/verifier.hpp"

#include "cetverify/decoder.hpp"

#include <array>
#include <cstring>
#include <limits>
#include <set>

namespace cet {
namespace {

constexpr uint32_t SHT_NOBITS_LOCAL = 8;
constexpr uint16_t SHN_UNDEF_LOCAL = 0;
constexpr uint16_t SHN_ABS_LOCAL = 0xfff1;
constexpr uint16_t SHN_COMMON_LOCAL = 0xfff2;

bool add64(uint64_t a, uint64_t b, uint64_t& result) {
    if (a > std::numeric_limits<uint64_t>::max() - b) {
        return false;
    }
    result = a + b;
    return true;
}

void pushIssue(std::vector<VerifyIssue>& issues, IssueCode code,
               const std::string& detail, uint64_t address = 0) {
    issues.push_back(VerifyIssue{code, detail, address});
}

struct NoteCheck {
    bool found_gnu_property = false;
    bool feature_present = false;
    bool ibt = false;
    bool shstk = false;
};

struct ExecRange {
    uint64_t base_vaddr;
    const unsigned char* data;
    uint64_t size;
};

bool isEndbr64(const unsigned char* p, uint64_t remaining) {
    static constexpr std::array<unsigned char, 4> kEndbr64 = {
        0xF3, 0x0F, 0x1E, 0xFA};
    if (remaining < kEndbr64.size()) {
        return false;
    }
    return std::memcmp(p, kEndbr64.data(), kEndbr64.size()) == 0;
}

bool parseNoteChain(const unsigned char* data, uint64_t size,
                    std::vector<VerifyIssue>& issues, NoteCheck& state) {
    uint64_t cursor = 0;
    while (cursor < size) {
        if ((cursor % 8U) != 0U) {
            pushIssue(issues, IssueCode::NoteMisaligned,
                      "PT_NOTE entry is not 8-byte aligned");
            return false;
        }
        constexpr uint64_t header_size = 12;
        uint64_t header_end = 0;
        if (!add64(cursor, header_size, header_end) || header_end > size) {
            pushIssue(issues, IssueCode::TruncatedNote,
                      "truncated note header in .note.gnu.property");
            return false;
        }
        const uint32_t namesz = readLe32(data + cursor);
        const uint32_t descsz = readLe32(data + cursor + 4);
        const uint32_t note_type = readLe32(data + cursor + 8);

        const uint64_t name_padded =
            (static_cast<uint64_t>(namesz) + 3ULL) & ~3ULL;
        const uint64_t desc_padded =
            (static_cast<uint64_t>(descsz) + 7ULL) & ~7ULL;

        uint64_t name_end = 0;
        uint64_t desc_end = 0;
        uint64_t total = 0;
        if (!add64(header_size, name_padded, name_end) ||
            !add64(name_end, desc_padded, desc_end) ||
            !add64(cursor, desc_end, total) || total > size) {
            pushIssue(issues, IssueCode::NoteLengthOverflow,
                      "note name/descriptor length wraps or overflows");
            return false;
        }

        const uint64_t desc_offset = cursor + header_size + name_padded;
        if (note_type == NT_GNU_PROPERTY_TYPE_0) {
            state.found_gnu_property = true;
            const unsigned char* desc = data + desc_offset;
            uint64_t prop_cursor = 0;
            while (prop_cursor < descsz) {
                if ((prop_cursor % 8U) != 0U) {
                    pushIssue(issues, IssueCode::NoteMisaligned,
                              "GNU property entry is not 8-byte aligned");
                    return false;
                }
                uint64_t prop_header_end = 0;
                if (!add64(prop_cursor, 8, prop_header_end) ||
                    prop_header_end > descsz) {
                    pushIssue(issues, IssueCode::TruncatedNote,
                              "truncated GNU property header");
                    return false;
                }
                const uint32_t pr_type = readLe32(desc + prop_cursor);
                const uint32_t pr_datasz = readLe32(desc + prop_cursor + 4);
                const uint64_t pr_data_padded =
                    (static_cast<uint64_t>(pr_datasz) + 7ULL) & ~7ULL;
                uint64_t data_end = 0;
                if (!add64(prop_cursor, 8 + pr_data_padded, data_end) ||
                    data_end > descsz) {
                    pushIssue(issues, IssueCode::NoteLengthOverflow,
                              "GNU property data length wraps or overflows");
                    return false;
                }
                if (pr_type == GNU_PROPERTY_X86_FEATURE_1_AND) {
                    if (pr_datasz < 4) {
                        pushIssue(issues, IssueCode::TruncatedNote,
                                  "x86 feature word is shorter than 4 bytes");
                        return false;
                    }
                    state.feature_present = true;
                    const uint32_t features =
                        readLe32(desc + prop_cursor + 8);
                    state.ibt =
                        (features & GNU_PROPERTY_X86_FEATURE_1_IBT) != 0;
                    state.shstk =
                        (features & GNU_PROPERTY_X86_FEATURE_1_SHSTK) != 0;
                }
                prop_cursor = data_end;
            }
            if (prop_cursor != descsz) {
                pushIssue(issues, IssueCode::NoteLengthOverflow,
                          "trailing malformed bytes in GNU property descriptor");
                return false;
            }
        }
        cursor = total;
    }
    return true;
}

struct RelocationTable {
    const unsigned char* data = nullptr;
    uint64_t size = 0;
};

RelocationTable findRelaSection(const Elf64Image& image,
                                const std::string& name) {
    const Section* section = image.sectionByName(name);
    if (section == nullptr ||
        section->header->sh_type == SHT_NOBITS_LOCAL ||
        section->header->sh_size == 0) {
        return {};
    }
    const unsigned char* data = image.fileData(section->header->sh_offset,
                                               section->header->sh_size);
    return {data, section->header->sh_size};
}

void collectRelocationTargets(const Elf64Image& image,
                              std::set<uint64_t>& targets,
                              std::vector<VerifyIssue>& issues) {
    static constexpr const char* tables[] = {".rela.plt", ".rela.dyn"};
    for (const char* table_name : tables) {
        RelocationTable table = findRelaSection(image, table_name);
        if (table.data == nullptr) {
            continue;
        }
        if (table.size % sizeof(Elf64_Rela) != 0) {
            pushIssue(issues, IssueCode::MalformedElf,
                      "rela table size is not a multiple of Elf64_Rela");
            continue;
        }
        const std::size_t count = table.size / sizeof(Elf64_Rela);
        for (std::size_t i = 0; i < count; ++i) {
            const auto* rela = reinterpret_cast<const Elf64_Rela*>(
                table.data + i * sizeof(Elf64_Rela));
            const uint32_t type = elf64_r_type(rela->r_info);
            if (type == R_X86_64_RELATIVE ||
                type == R_X86_64_IRELATIVE) {
                if (rela->r_addend != 0) {
                    targets.insert(static_cast<uint64_t>(rela->r_addend));
                }
            }
        }
    }
}

void collectSymbolTargets(const Elf64Image& image,
                          std::set<uint64_t>& targets) {
    static constexpr const char* tables[] = {".dynsym", ".symtab"};
    for (const char* table_name : tables) {
        const Section* section = image.sectionByName(table_name);
        if (section == nullptr ||
            section->header->sh_type == SHT_NOBITS_LOCAL ||
            section->header->sh_size < sizeof(Elf64_Sym)) {
            continue;
        }
        const unsigned char* data = image.fileData(
            section->header->sh_offset, section->header->sh_size);
        if (data == nullptr) {
            continue;
        }
        const std::size_t count =
            section->header->sh_size / sizeof(Elf64_Sym);
        for (std::size_t i = 0; i < count; ++i) {
            const auto* sym = reinterpret_cast<const Elf64_Sym*>(
                data + i * sizeof(Elf64_Sym));
            const unsigned char type = elf64_st_type(sym->st_info);
            if ((type == STT_FUNC || type == STT_GNU_IFUNC) &&
                sym->st_value != 0 && sym->st_shndx != SHN_UNDEF_LOCAL &&
                sym->st_shndx != SHN_ABS_LOCAL &&
                sym->st_shndx != SHN_COMMON_LOCAL) {
                targets.insert(sym->st_value);
            }
        }
    }
}

void collectPltTargets(const Elf64Image& image,
                       std::set<uint64_t>& targets) {
    const Section* plt = image.sectionByName(".plt");
    if (plt == nullptr || plt->header->sh_size == 0) {
        return;
    }
    constexpr uint64_t plt_entry_size = 16;
    const uint64_t entries = plt->header->sh_size / plt_entry_size;
    for (uint64_t i = 0; i < entries; ++i) {
        targets.insert(plt->header->sh_addr + i * plt_entry_size);
    }
}

}  // namespace

std::string issueCodeToString(IssueCode code) {
    switch (code) {
        case IssueCode::NotElf64:
            return "not-elf64";
        case IssueCode::MalformedElf:
            return "malformed-elf";
        case IssueCode::MissingGnuPropertyNote:
            return "missing-gnu-property-note";
        case IssueCode::TruncatedNote:
            return "truncated-note";
        case IssueCode::NoteLengthOverflow:
            return "note-length-overflow";
        case IssueCode::NoteMisaligned:
            return "note-misaligned";
        case IssueCode::MissingIbt:
            return "missing-ibt";
        case IssueCode::MissingShstk:
            return "missing-shstk";
        case IssueCode::WritableExecutableSegment:
            return "writable-executable-segment";
        case IssueCode::TargetNotInExecutableSegment:
            return "target-not-in-executable-segment";
        case IssueCode::TargetNotEndbr64:
            return "target-not-endbr64";
        case IssueCode::EndbrInsideInstruction:
            return "endbr-inside-instruction";
        case IssueCode::IllegalNotrack:
            return "illegal-notrack";
        case IssueCode::IllegalShadowStackWrite:
            return "illegal-shadow-stack-write";
        case IssueCode::DecodeFailure:
            return "decode-failure";
    }
    return "unknown";
}

VerifyResult verifyCetImage(const Elf64Image& image,
                            const VerifyOptions& options) {
    VerifyResult result;
    std::vector<VerifyIssue>& issues = result.issues;

    for (const Segment& segment : image.segments()) {
        const Elf64_Phdr& phdr = *segment.header;
        if (phdr.p_type == PT_LOAD && image.isWritableExecutable(phdr) &&
            !options.allowWritableExecutable) {
            pushIssue(issues, IssueCode::WritableExecutableSegment,
                      "PT_LOAD segment is both writable and executable",
                      phdr.p_vaddr);
        }
    }

    NoteCheck note_state;
    bool note_checked = false;
    for (const Segment& segment : image.segments()) {
        const Elf64_Phdr& phdr = *segment.header;
        if (phdr.p_type != PT_NOTE || phdr.p_filesz == 0) {
            continue;
        }
        const unsigned char* data =
            image.fileData(phdr.p_offset, phdr.p_filesz);
        if (data == nullptr) {
            pushIssue(issues, IssueCode::TruncatedNote,
                      "PT_NOTE range exceeds image bounds");
            note_checked = true;
            continue;
        }
        parseNoteChain(data, phdr.p_filesz, issues, note_state);
        note_checked = true;
    }

    if (!note_checked) {
        const Section* note_section =
            image.sectionByName(".note.gnu.property");
        if (note_section != nullptr &&
            note_section->header->sh_type != SHT_NOBITS_LOCAL) {
            const unsigned char* data = image.fileData(
                note_section->header->sh_offset,
                note_section->header->sh_size);
            if (data != nullptr) {
                parseNoteChain(data, note_section->header->sh_size,
                               issues, note_state);
            }
        }
    }

    if (!note_state.found_gnu_property) {
        pushIssue(issues, IssueCode::MissingGnuPropertyNote,
                  "NT_GNU_PROPERTY_TYPE_0 note is absent");
    } else if (!note_state.feature_present) {
        pushIssue(issues, IssueCode::MissingGnuPropertyNote,
                  "x86 feature_1 AND property is absent");
    } else {
        if (!note_state.ibt) {
            pushIssue(issues, IssueCode::MissingIbt,
                      "GNU_PROPERTY_X86_FEATURE_1_IBT is not declared");
        }
        if (!note_state.shstk) {
            pushIssue(issues, IssueCode::MissingShstk,
                      "GNU_PROPERTY_X86_FEATURE_1_SHSTK is not declared");
        }
    }

    std::set<uint64_t> targets = options.indirectTargets;
    collectSymbolTargets(image, targets);
    collectPltTargets(image, targets);
    collectRelocationTargets(image, targets, issues);

    std::vector<ExecRange> exec_ranges;
    for (const Segment& segment : image.segments()) {
        const Elf64_Phdr& phdr = *segment.header;
        if (phdr.p_type != PT_LOAD || (phdr.p_flags & PF_X) == 0 ||
            phdr.p_filesz == 0) {
            continue;
        }
        const unsigned char* data =
            image.fileData(phdr.p_offset, phdr.p_filesz);
        if (data != nullptr) {
            exec_ranges.push_back(
                ExecRange{phdr.p_vaddr, data, phdr.p_filesz});
        }
    }

    std::set<uint64_t> instruction_bounds;
    for (const ExecRange& range : exec_ranges) {
        uint64_t offset = 0;
        while (offset < range.size) {
            instruction_bounds.insert(range.base_vaddr + offset);
            DecodedInsn insn;
            const DecodeStatus status = decodeInstruction(
                range.data + offset,
                static_cast<std::size_t>(range.size - offset), insn);
            if (status != DecodeStatus::Ok) {
                pushIssue(issues, IssueCode::DecodeFailure,
                          "linear sweep failed to decode instruction",
                          range.base_vaddr + offset);
                break;
            }
            if (insn.notrack_indirect) {
                pushIssue(issues, IssueCode::IllegalNotrack,
                          "bare NOTRACK prefix on indirect CALL/JMP",
                          range.base_vaddr + offset);
            }
            if (!options.allowShadowStackWrites &&
                (insn.rstor_ssp ||
                 (insn.wrss) || (insn.wruss))) {
                pushIssue(issues, IssueCode::IllegalShadowStackWrite,
                          "unauthorized shadow stack write instruction",
                          range.base_vaddr + offset);
            }
            offset += insn.length;
        }
    }

    for (uint64_t target : targets) {
        if (target == 0 || !image.isExecutableAddress(target)) {
            pushIssue(issues,
                      IssueCode::TargetNotInExecutableSegment,
                      "indirect target is outside an executable segment",
                      target);
            continue;
        }
        if (instruction_bounds.count(target) == 0) {
            pushIssue(issues, IssueCode::EndbrInsideInstruction,
                      "indirect target lands inside another instruction",
                      target);
            continue;
        }
        uint64_t file_offset = 0;
        if (!image.vaddrToOffset(target, 4, file_offset)) {
            pushIssue(issues, IssueCode::TargetNotInExecutableSegment,
                      "indirect target cannot be mapped to a file offset",
                      target);
            continue;
        }
        const unsigned char* target_data =
            image.bytes().data() + file_offset;
        if (!isEndbr64(target_data, image.bytes().size() - file_offset)) {
            pushIssue(issues, IssueCode::TargetNotEndbr64,
                      "indirect target does not begin with ENDBR64", target);
        }
    }

    return result;
}

}  // namespace cet
