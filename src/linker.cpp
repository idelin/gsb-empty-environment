#include "elf_linker/elf_linker.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "elf_internal.hpp"

namespace elf_linker {

using detail::align_up;
using detail::is_power_of_two;
using detail::write_le32;
using detail::write_le64;

namespace {

struct SymbolRef {
    std::size_t object;
    std::uint32_t symtab;
    std::uint32_t symbol;
};

struct GlobalEntry {
    std::string name;
    bool has_definition = false;
    bool has_undefined = false;
    bool strong_undefined = false;
    bool weak_undefined = false;
    SymbolRef undefined_ref{};
    SymbolRef winner{};
    std::uint8_t winner_binding = 0;
    bool winner_common = false;
    std::uint64_t size = 0;
    std::uint64_t common_size = 0;
    std::uint64_t common_alignment = 1;
    std::uint64_t common_offset = 0;
    std::size_t output_section = 0;
    std::uint64_t address = 0;
};

struct StringMapEntry {
    std::uint64_t input_start = 0;
    std::uint64_t input_end = 0;
    std::uint64_t output_start = 0;
};

struct Placement {
    std::size_t object_index = 0;
    std::uint32_t section_index = 0;
    std::size_t output_section = 0;
    std::uint64_t offset = 0;
    std::uint64_t size = 0;
    bool nobits = false;
    std::vector<StringMapEntry> strings;
};

struct OutSection {
    std::string name;
    std::uint32_t type = SHT_PROGBITS;
    std::uint64_t flags = SHF_ALLOC;
    std::uint64_t alignment = 1;
    std::uint64_t address = 0;
    std::uint64_t size = 0;
    std::vector<std::uint8_t> bytes;
};

struct Candidate {
    std::string source;
    ArchiveMember member;
    std::shared_ptr<Elf64Object> object;
    bool extracted = false;
};

struct GroupKey {
    std::string name;
    std::uint32_t type = SHT_PROGBITS;
    std::uint64_t flags = SHF_ALLOC;

    bool operator<(const GroupKey& other) const {
        if (name != other.name) {
            return name < other.name;
        }
        if (type != other.type) {
            return type < other.type;
        }
        return flags < other.flags;
    }
};

struct PoolOccurrence {
    std::uint64_t offset = 0;
    std::uint64_t alignment = 1;
};

std::string format_int128(__int128 value) {
    if (value == 0) {
        return "0";
    }
    bool negative = value < 0;
    unsigned __int128 magnitude =
        negative ? static_cast<unsigned __int128>(-value)
                 : static_cast<unsigned __int128>(value);
    std::string digits;
    while (magnitude != 0) {
        digits.push_back(static_cast<char>('0' + magnitude % 10U));
        magnitude /= 10U;
    }
    if (negative) {
        digits.push_back('-');
    }
    std::reverse(digits.begin(), digits.end());
    return digits;
}

const char* relocation_name(std::uint32_t type) {
    switch (type) {
        case R_X86_64_NONE:
            return "R_X86_64_NONE";
        case R_X86_64_64:
            return "R_X86_64_64";
        case R_X86_64_PC32:
            return "R_X86_64_PC32";
        case R_X86_64_PLT32:
            return "R_X86_64_PLT32";
        case R_X86_64_32:
            return "R_X86_64_32";
        case R_X86_64_32S:
            return "R_X86_64_32S";
        case R_X86_64_PC64:
            return "R_X86_64_PC64";
        default:
            return "R_X86_64_UNKNOWN";
    }
}

unsigned relocation_width(std::uint32_t type) {
    switch (type) {
        case R_X86_64_NONE:
            return 0;
        case R_X86_64_64:
        case R_X86_64_PC64:
            return 8;
        case R_X86_64_PC32:
        case R_X86_64_PLT32:
        case R_X86_64_32:
        case R_X86_64_32S:
            return 4;
        default:
            throw ElfLinkError(std::string("unsupported x86-64 relocation type ") +
                               std::to_string(type));
    }
}

bool is_strong_binding(std::uint8_t binding) {
    return binding == STB_GLOBAL || binding == STB_GNU_UNIQUE;
}

bool is_core_section(const std::string& name, const std::string& prefix) {
    return name == prefix || name.rfind(prefix + ".", 0) == 0;
}

class LinkEngine {
public:
    explicit LinkEngine(LinkOptions link_options) : options(std::move(link_options)) {}

    LinkResult run(const LinkInputs& inputs) {
        for (const LinkInputObject& input : inputs.objects) {
            addObject(parseElf64(input.bytes, input.name));
        }

        for (const LinkInputArchive& input : inputs.archives) {
            Archive archive = parseArArchive(input.bytes, input.name);
            for (ArchiveMember& member : archive.members) {
                Candidate candidate;
                candidate.source = input.name + "::" + member.name;
                candidate.member = std::move(member);
                candidates.push_back(std::move(candidate));
            }
        }

        extract_archives();
        finalize_undefined_symbols();
        layout_sections();
        resolve_global_addresses();
        apply_relocations();
        return build_result();
    }

private:
    LinkOptions options;
    std::vector<Elf64Object> objects;
    std::vector<Candidate> candidates;
    std::map<std::string, GlobalEntry> globals;
    std::vector<OutSection> out_sections;
    std::map<GroupKey, std::size_t> groups;
    std::map<std::string, std::size_t> output_by_name;
    std::vector<Placement> placements;
    std::map<std::pair<std::size_t, std::uint32_t>, std::size_t> placement_by_input;
    std::map<std::pair<std::size_t, std::vector<std::uint8_t>>,
             std::vector<PoolOccurrence>> string_pools;
    std::vector<std::size_t> address_order;
    std::uint64_t memory_size = 0;

    void addObject(Elf64Object object) {
        const std::size_t object_index = objects.size();
        objects.push_back(std::move(object));
        const Elf64Object& current = objects[object_index];

        for (std::uint32_t table_index = 0;
             table_index < current.symbol_tables.size(); ++table_index) {
            const Elf64SymbolTable& table = current.symbol_tables[table_index];
            for (std::uint32_t symbol_index = 0;
                 symbol_index < table.symbols.size(); ++symbol_index) {
                const Elf64Symbol& symbol = table.symbols[symbol_index];
                if (symbol.name.empty()) {
                    continue;
                }
                const std::uint8_t binding = symbol.binding();
                if (binding != STB_GLOBAL && binding != STB_WEAK &&
                    binding != STB_GNU_UNIQUE) {
                    continue;
                }

                SymbolRef ref{object_index, table_index, symbol_index};
                if (symbol.shndx == SHN_UNDEF) {
                    note_undefined(symbol.name, binding, ref);
                } else {
                    note_definition(symbol.name, symbol, binding, ref);
                }
            }
        }
    }

    void note_undefined(const std::string& name,
                        std::uint8_t binding,
                        const SymbolRef& ref) {
        GlobalEntry& entry = globals[name];
        entry.has_undefined = true;
        if (is_strong_binding(binding)) {
            entry.strong_undefined = true;
            entry.undefined_ref = ref;
        } else if (binding == STB_WEAK) {
            entry.weak_undefined = true;
        }
    }

    std::string describe_ref(const SymbolRef& ref) const {
        const Elf64Object& object = objects.at(ref.object);
        const Elf64SymbolTable& table = object.symbol_tables.at(ref.symtab);
        const Elf64Symbol& symbol = table.symbols.at(ref.symbol);
        std::ostringstream stream;
        stream << object.source << " symbol " << ref.symbol << " ('" << symbol.name << "')";
        if (symbol.shndx != SHN_UNDEF && symbol.shndx != SHN_ABS &&
            symbol.shndx != SHN_COMMON && symbol.shndx < SHN_LORESERVE) {
            stream << " in " << object.sections.at(symbol.shndx).name
                   << "+0x" << std::hex << symbol.value;
        } else if (symbol.shndx == SHN_ABS) {
            stream << " absolute 0x" << std::hex << symbol.value;
        } else if (symbol.shndx == SHN_COMMON) {
            stream << " common size=0x" << std::hex << symbol.size
                   << " align=0x" << symbol.value;
        }
        return stream.str();
    }

    std::uint64_t common_alignment(const Elf64Symbol& symbol) const {
        const std::uint64_t alignment = symbol.value == 0 ? 1 : symbol.value;
        if (!is_power_of_two(alignment)) {
            throw ElfLinkError("common symbol '" + symbol.name +
                               "' has invalid alignment " +
                               std::to_string(alignment));
        }
        return alignment;
    }

    void set_winner(GlobalEntry& entry,
                    const Elf64Symbol& symbol,
                    std::uint8_t binding,
                    const SymbolRef& ref,
                    bool common) {
        entry.has_definition = true;
        entry.winner = ref;
        entry.winner_binding = binding;
        entry.winner_common = common;
        entry.size = symbol.size;
        if (common) {
            entry.common_size = symbol.size;
            entry.common_alignment = common_alignment(symbol);
        }
    }

    void note_definition(const std::string& name,
                         const Elf64Symbol& symbol,
                         std::uint8_t binding,
                         const SymbolRef& ref) {
        GlobalEntry& entry = globals[name];
        const bool candidate_common = symbol.shndx == SHN_COMMON;
        const bool candidate_weak = binding == STB_WEAK;

        if (!entry.has_definition) {
            set_winner(entry, symbol, binding, ref, candidate_common);
            return;
        }

        if (entry.winner_common) {
            if (candidate_common) {
                entry.common_size = std::max(entry.common_size, symbol.size);
                entry.common_alignment =
                    std::max(entry.common_alignment, common_alignment(symbol));
                entry.size = entry.common_size;
                return;
            }
            set_winner(entry, symbol, binding, ref, false);
            return;
        }

        if (entry.winner_binding == STB_WEAK) {
            if (candidate_common || candidate_weak) {
                return;
            }
            set_winner(entry, symbol, binding, ref, false);
            return;
        }

        if (candidate_common || candidate_weak) {
            return;
        }

        throw ElfLinkError("multiple strong definitions for symbol '" + name +
                           "': " + describe_ref(entry.winner) + " and " +
                           describe_ref(ref));
    }

    std::set<std::string> needed_names() const {
        std::set<std::string> needed;
        for (const auto& entry : globals) {
            if (entry.second.has_undefined && !entry.second.has_definition) {
                needed.insert(entry.first);
            }
        }
        return needed;
    }

    bool candidate_provides_needed(const Elf64Object& object,
                                   const std::set<std::string>& needed) const {
        for (const Elf64SymbolTable& table : object.symbol_tables) {
            for (const Elf64Symbol& symbol : table.symbols) {
                if (symbol.name.empty() || symbol.shndx == SHN_UNDEF) {
                    continue;
                }
                const std::uint8_t binding = symbol.binding();
                if (binding != STB_GLOBAL && binding != STB_WEAK &&
                    binding != STB_GNU_UNIQUE) {
                    continue;
                }
                if (needed.find(symbol.name) != needed.end()) {
                    return true;
                }
            }
        }
        return false;
    }

    void extract_archives() {
        bool extracted_any = true;
        while (extracted_any) {
            extracted_any = false;
            for (Candidate& candidate : candidates) {
                if (candidate.extracted) {
                    continue;
                }
                if (!candidate.object) {
                    candidate.object = std::make_shared<Elf64Object>(
                        parseElf64(candidate.member.bytes, candidate.source));
                }
                const Elf64Object& object = *candidate.object;
                const std::set<std::string> needed = needed_names();
                if (!candidate_provides_needed(object, needed)) {
                    continue;
                }

                candidate.extracted = true;
                Elf64Object extracted_object = std::move(*candidate.object);
                candidate.object.reset();
                addObject(std::move(extracted_object));
                extracted_any = true;
            }
        }
    }

    void finalize_undefined_symbols() const {
        for (const auto& entry : globals) {
            if (entry.second.strong_undefined && !entry.second.has_definition) {
                throw ElfLinkError("undefined strong symbol '" + entry.first +
                                   "' referenced by " +
                                   describe_ref(entry.second.undefined_ref));
            }
        }
    }

    GroupKey classify_section(const Elf64Section& section) const {
        if (section.type == SHT_NOBITS) {
            if (is_core_section(section.name, ".bss")) {
                return GroupKey{".bss", SHT_NOBITS, SHF_ALLOC | SHF_WRITE};
            }
            return GroupKey{section.name, section.type, section.flags};
        }
        if ((section.flags & SHF_EXECINSTR) != 0) {
            if (is_core_section(section.name, ".text")) {
                return GroupKey{".text", SHT_PROGBITS,
                                 SHF_ALLOC | SHF_EXECINSTR};
            }
            return GroupKey{section.name, section.type, section.flags};
        }
        if ((section.flags & SHF_WRITE) != 0) {
            if (is_core_section(section.name, ".data")) {
                return GroupKey{".data", SHT_PROGBITS, SHF_ALLOC | SHF_WRITE};
            }
            return GroupKey{section.name, section.type, section.flags};
        }
        if (is_core_section(section.name, ".rodata") ||
            ((section.flags & SHF_MERGE) != 0 &&
             (section.flags & SHF_STRINGS) != 0)) {
            return GroupKey{".rodata", SHT_PROGBITS, SHF_ALLOC};
        }
        return GroupKey{section.name, section.type, section.flags};
    }

    std::size_t get_or_create_group(const GroupKey& key) {
        auto found = groups.find(key);
        if (found != groups.end()) {
            return found->second;
        }
        OutSection section;
        section.name = key.name;
        section.type = key.type;
        section.flags = key.flags;
        section.alignment = 1;
        const std::size_t id = out_sections.size();
        groups.emplace(key, id);
        output_by_name.emplace(key.name, id);
        out_sections.push_back(std::move(section));
        return id;
    }

    std::uint64_t append_block(OutSection& section,
                                std::uint64_t size,
                                std::uint64_t alignment) {
        const std::uint64_t effective_alignment = alignment == 0 ? 1 : alignment;
        if (!is_power_of_two(effective_alignment)) {
            throw ElfLinkError("section alignment is not a power of two");
        }
        section.alignment = std::max(section.alignment, effective_alignment);
        const std::uint64_t offset = align_up(section.size, effective_alignment);
        if (size > std::numeric_limits<std::uint64_t>::max() - offset) {
            throw ElfLinkError("output section size overflows");
        }
        const std::uint64_t new_size = offset + size;
        if (new_size > std::numeric_limits<std::size_t>::max()) {
            throw ElfLinkError("output section is too large for memory");
        }
        section.bytes.resize(static_cast<std::size_t>(new_size), 0);
        section.size = new_size;
        return offset;
    }

    std::uint64_t append_bytes(OutSection& section,
                               const std::uint8_t* data,
                               std::size_t length,
                               std::uint64_t alignment) {
        const std::uint64_t offset =
            append_block(section, static_cast<std::uint64_t>(length), alignment);
        if (length != 0) {
            std::memcpy(section.bytes.data() + static_cast<std::size_t>(offset),
                        data, length);
        }
        return offset;
    }

    std::uint64_t find_pool_string(
        std::size_t output_section,
        const std::vector<std::uint8_t>& key,
        std::uint64_t alignment) const {
        auto pool = string_pools.find({output_section, key});
        if (pool == string_pools.end()) {
            return std::numeric_limits<std::uint64_t>::max();
        }
        for (const PoolOccurrence& occurrence : pool->second) {
            if (occurrence.offset % alignment == 0) {
                return occurrence.offset;
            }
        }
        return std::numeric_limits<std::uint64_t>::max();
    }

    void layout_merge_strings(const Elf64Object& object,
                              const Elf64Section& input_section,
                              OutSection& output_section,
                              std::size_t output_section_id,
                              Placement& placement) {
        const std::uint64_t alignment =
            input_section.addralign == 0 ? 1 : input_section.addralign;
        output_section.alignment = std::max(output_section.alignment, alignment);

        std::size_t position = 0;
        while (position < input_section.contents.size()) {
            const std::size_t start = position;
            while (position < input_section.contents.size() &&
                   input_section.contents[position] != 0) {
                ++position;
            }
            if (position >= input_section.contents.size()) {
                throw ElfLinkError(object.source + ": unterminated merged string in " +
                                   input_section.name);
            }
            const std::size_t nul_position = position;
            std::vector<std::uint8_t> key(
                input_section.contents.begin() + static_cast<std::ptrdiff_t>(start),
                input_section.contents.begin() +
                    static_cast<std::ptrdiff_t>(nul_position + 1));

            std::uint64_t output_start =
                find_pool_string(output_section_id, key, alignment);
            if (output_start == std::numeric_limits<std::uint64_t>::max()) {
                output_start = append_bytes(output_section, key.data(), key.size(),
                                            alignment);
                string_pools[{output_section_id, key}].push_back(
                    PoolOccurrence{output_start, alignment});
            }
            placement.strings.push_back(StringMapEntry{
                static_cast<std::uint64_t>(start),
                static_cast<std::uint64_t>(nul_position + 1),
                output_start});
            position = nul_position + 1;
        }
    }

    void layout_sections() {
        for (std::size_t object_index = 0; object_index < objects.size();
             ++object_index) {
            const Elf64Object& object = objects[object_index];
            for (std::uint32_t section_index = 0;
                 section_index < object.sections.size(); ++section_index) {
                const Elf64Section& section = object.sections[section_index];
                if ((section.flags & SHF_ALLOC) == 0) {
                    continue;
                }

                const GroupKey key = classify_section(section);
                const std::size_t output_id = get_or_create_group(key);
                OutSection& output = out_sections[output_id];
                output.alignment = std::max(
                    output.alignment,
                    section.addralign == 0 ? 1 : section.addralign);

                Placement placement;
                placement.object_index = object_index;
                placement.section_index = section_index;
                placement.output_section = output_id;
                placement.size = section.size;
                placement.nobits = section.type == SHT_NOBITS;

                if (section.type == SHT_NOBITS) {
                    placement.offset =
                        append_block(output, section.size, section.addralign);
                } else if ((section.flags & SHF_MERGE) != 0 &&
                           (section.flags & SHF_STRINGS) != 0) {
                    layout_merge_strings(object, section, output, output_id,
                                         placement);
                } else {
                    placement.offset = append_bytes(
                        output, section.contents.data(), section.contents.size(),
                        section.addralign);
                }

                const std::size_t placement_id = placements.size();
                placements.push_back(std::move(placement));
                placement_by_input.emplace(
                    std::make_pair(object_index, section_index), placement_id);
            }
        }

        bool has_common = false;
        for (const auto& entry : globals) {
            if (entry.second.has_definition && entry.second.winner_common) {
                has_common = true;
                break;
            }
        }
        if (has_common) {
            std::size_t bss_id;
            auto bss = output_by_name.find(".bss");
            if (bss == output_by_name.end()) {
                bss_id = get_or_create_group(
                    GroupKey{".bss", SHT_NOBITS, SHF_ALLOC | SHF_WRITE});
            } else {
                bss_id = bss->second;
            }
            OutSection& bss_section = out_sections[bss_id];
            for (auto& entry : globals) {
                GlobalEntry& global = entry.second;
                if (!global.has_definition || !global.winner_common) {
                    continue;
                }
                global.output_section = bss_id;
                global.common_offset =
                    append_block(bss_section, global.common_size,
                                 global.common_alignment);
            }
        }

        address_order.resize(out_sections.size());
        for (std::size_t index = 0; index < out_sections.size(); ++index) {
            address_order[index] = index;
        }
        const auto section_rank = [](const std::string& name) {
            if (name == ".text") {
                return 0;
            }
            if (name == ".rodata") {
                return 1;
            }
            if (name == ".data") {
                return 2;
            }
            if (name == ".bss") {
                return 3;
            }
            return 4;
        };
        std::sort(address_order.begin(), address_order.end(),
                  [&](std::size_t left, std::size_t right) {
                      const OutSection& left_section = out_sections[left];
                      const OutSection& right_section = out_sections[right];
                      const int left_rank = section_rank(left_section.name);
                      const int right_rank = section_rank(right_section.name);
                      if (left_rank != right_rank) {
                          return left_rank < right_rank;
                      }
                      return left_section.name < right_section.name;
                  });

        std::uint64_t cursor = options.base_address;
        for (std::size_t id : address_order) {
            OutSection& section = out_sections[id];
            cursor = align_up(cursor, section.alignment);
            if (section.size > std::numeric_limits<std::uint64_t>::max() - cursor) {
                throw ElfLinkError("output address range overflows");
            }
            section.address = cursor;
            cursor += section.size;
        }
        memory_size = cursor - options.base_address;
    }

    std::uint64_t map_input_offset(const Placement& placement,
                                   std::uint64_t input_offset) const {
        if (!placement.strings.empty()) {
            for (const StringMapEntry& mapping : placement.strings) {
                if (input_offset >= mapping.input_start &&
                    input_offset < mapping.input_end) {
                    const std::uint64_t relative =
                        input_offset - mapping.input_start;
                    if (relative > std::numeric_limits<std::uint64_t>::max() -
                                      mapping.output_start) {
                        throw ElfLinkError("string offset mapping overflows");
                    }
                    return mapping.output_start + relative;
                }
            }
            throw ElfLinkError("merged string offset is not a mapped string");
        }
        if (input_offset > std::numeric_limits<std::uint64_t>::max() - placement.offset) {
            throw ElfLinkError("section offset mapping overflows");
        }
        return placement.offset + input_offset;
    }

    std::uint64_t section_address(std::size_t object_index,
                                  std::uint32_t section_index,
                                  std::uint64_t input_offset) const {
        auto placement_found = placement_by_input.find({object_index, section_index});
        if (placement_found == placement_by_input.end()) {
            throw ElfLinkError("symbol references section that was not placed");
        }
        const Placement& placement = placements[placement_found->second];
        const std::uint64_t output_offset =
            map_input_offset(placement, input_offset);
        const OutSection& section = out_sections[placement.output_section];
        if (output_offset > std::numeric_limits<std::uint64_t>::max() -
                               section.address) {
            throw ElfLinkError("symbol address overflows");
        }
        return section.address + output_offset;
    }

    std::uint64_t reference_address(const SymbolRef& ref) const {
        const Elf64Object& object = objects.at(ref.object);
        const Elf64SymbolTable& table = object.symbol_tables.at(ref.symtab);
        const Elf64Symbol& symbol = table.symbols.at(ref.symbol);
        if (symbol.shndx == SHN_ABS) {
            return symbol.value;
        }
        return section_address(ref.object, symbol.shndx, symbol.value);
    }

    std::uint64_t resolve_symbol_address(std::size_t object_index,
                                         std::uint32_t table_index,
                                         std::uint32_t symbol_index) const {
        if (symbol_index == 0) {
            return 0;
        }
        const Elf64Object& object = objects[object_index];
        const Elf64SymbolTable& table = object.symbol_tables[table_index];
        const Elf64Symbol& symbol = table.symbols[symbol_index];

        if (symbol.shndx == SHN_UNDEF) {
            if (symbol.binding() == STB_LOCAL) {
                throw ElfLinkError(object.source + ": relocation references local undefined symbol");
            }
            return globals.at(symbol.name).address;
        }
        if (symbol.shndx == SHN_ABS) {
            return symbol.value;
        }
        if (symbol.shndx == SHN_COMMON) {
            if (symbol.binding() == STB_LOCAL) {
                throw ElfLinkError(object.source + ": local common symbol is unsupported");
            }
            return globals.at(symbol.name).address;
        }
        if (symbol.binding() != STB_LOCAL && !symbol.name.empty()) {
            auto global = globals.find(symbol.name);
            if (global != globals.end() && global->second.has_definition) {
                return global->second.address;
            }
        }
        return section_address(object_index, symbol.shndx, symbol.value);
    }

    void resolve_global_addresses() {
        for (auto& entry : globals) {
            GlobalEntry& global = entry.second;
            if (!global.has_definition) {
                global.address = 0;
                continue;
            }
            if (global.winner_common) {
                const OutSection& section = out_sections[global.output_section];
                global.address = section.address + global.common_offset;
            } else {
                global.address = reference_address(global.winner);
            }
        }
    }

    void patch_relocation(const Elf64Rela& rela,
                          std::uint8_t* patch,
                          std::uint64_t place_address,
                          std::uint64_t symbol_address,
                          const std::string& context) const {
        const std::uint32_t type = rela.type;
        const __int128 addend = static_cast<__int128>(rela.addend);
        const __int128 symbol = static_cast<__int128>(symbol_address);
        const __int128 place = static_cast<__int128>(place_address);

        if (type == R_X86_64_64) {
            const std::uint64_t wrapped =
                symbol_address + static_cast<std::uint64_t>(rela.addend);
            write_le64(patch, wrapped);
            return;
        }
        if (type == R_X86_64_PC64) {
            const __int128 value = symbol + addend - place;
            write_le64(patch, static_cast<std::uint64_t>(value));
            return;
        }
        if (type == R_X86_64_PC32 || type == R_X86_64_PLT32) {
            const __int128 value = symbol + addend - place;
            if (value < static_cast<__int128>(-2147483648LL) ||
                value > static_cast<__int128>(2147483647LL)) {
                throw ElfLinkError(context + ": " + relocation_name(type) +
                                   " overflow: computed " + format_int128(value) +
                                   " is outside signed 32-bit range");
            }
            write_le32(patch,
                       static_cast<std::uint32_t>(static_cast<std::int32_t>(value)));
            return;
        }
        if (type == R_X86_64_32) {
            const __int128 value = symbol + addend;
            if (value < 0 || value > static_cast<__int128>(0xffffffffULL)) {
                throw ElfLinkError(context + ": " + relocation_name(type) +
                                   " overflow: computed " + format_int128(value) +
                                   " is outside unsigned 32-bit range");
            }
            write_le32(patch, static_cast<std::uint32_t>(value));
            return;
        }
        if (type == R_X86_64_32S) {
            const __int128 value = symbol + addend;
            if (value < static_cast<__int128>(-2147483648LL) ||
                value > static_cast<__int128>(2147483647LL)) {
                throw ElfLinkError(context + ": " + relocation_name(type) +
                                   " overflow: computed " + format_int128(value) +
                                   " is outside signed 32-bit range");
            }
            write_le32(patch,
                       static_cast<std::uint32_t>(static_cast<std::int32_t>(value)));
            return;
        }
        throw ElfLinkError(context + ": unsupported relocation type " +
                           std::to_string(type));
    }

    void apply_relocations() {
        for (std::size_t object_index = 0; object_index < objects.size();
             ++object_index) {
            const Elf64Object& object = objects[object_index];
            for (const Elf64RelocationTable& table : object.relocation_tables) {
                auto placement_found =
                    placement_by_input.find({object_index, table.target_section});
                if (placement_found == placement_by_input.end()) {
                    throw ElfLinkError(object.source +
                                       ": relocation target section is not allocated");
                }
                const Placement& placement = placements[placement_found->second];
                OutSection& output = out_sections[placement.output_section];
                const Elf64Section& target = object.sections[table.target_section];

                std::uint32_t symtab_index = 0;
                bool found_symtab = false;
                for (std::uint32_t index = 0;
                     index < object.symbol_tables.size(); ++index) {
                    if (object.symbol_tables[index].section_index ==
                        table.symbol_table_section) {
                        symtab_index = index;
                        found_symtab = true;
                        break;
                    }
                }
                if (!found_symtab) {
                    throw ElfLinkError(object.source + ": relocation symbol table missing");
                }

                for (const Elf64Rela& rela : table.entries) {
                    if (rela.type == R_X86_64_NONE) {
                        continue;
                    }
                    const unsigned width = relocation_width(rela.type);
                    if (rela.offset > target.size ||
                        target.size - rela.offset < static_cast<std::uint64_t>(width)) {
                        throw ElfLinkError(object.source + ": relocation at offset 0x" +
                                           std::to_string(rela.offset) +
                                           " is outside " + target.name);
                    }

                    const std::uint64_t output_offset =
                        map_input_offset(placement, rela.offset);
                    if (output_offset > output.size ||
                        output.size - output_offset < static_cast<std::uint64_t>(width)) {
                        throw ElfLinkError(object.source + ": relocation patch is outside output section");
                    }
                    const std::uint64_t place_address =
                        output.address + output_offset;
                    const std::uint64_t symbol_address =
                        resolve_symbol_address(object_index, symtab_index,
                                               rela.symbol);

                    std::ostringstream context;
                    context << object.source << ": " << target.name
                            << "+0x" << std::hex << rela.offset
                            << " (" << relocation_name(rela.type) << ")";
                    std::uint8_t* patch =
                        output.bytes.data() + static_cast<std::size_t>(output_offset);
                    patch_relocation(rela, patch, place_address, symbol_address,
                                     context.str());
                }
            }
        }
    }

    LinkResult build_result() {
        LinkResult result;
        result.base_address = options.base_address;
        result.memory_size = memory_size;
        if (memory_size > std::numeric_limits<std::size_t>::max()) {
            throw ElfLinkError("linked memory image is too large");
        }
        result.image.assign(static_cast<std::size_t>(memory_size), 0);

        for (std::size_t id : address_order) {
            OutSection& section = out_sections[id];
            if (section.address < options.base_address ||
                section.address - options.base_address > result.image.size() ||
                section.size > result.image.size() -
                                    (section.address - options.base_address)) {
                throw ElfLinkError("output section lies outside linked image");
            }
            const std::size_t image_offset =
                static_cast<std::size_t>(section.address - options.base_address);
            if (!section.bytes.empty()) {
                std::memcpy(result.image.data() + image_offset,
                            section.bytes.data(), section.bytes.size());
            }

            OutputSectionImage info;
            info.name = section.name;
            info.address = section.address;
            info.image_offset = image_offset;
            info.size = section.size;
            info.alignment = section.alignment;
            info.type = section.type;
            info.flags = section.flags;
            info.data = std::move(section.bytes);
            result.sections.push_back(std::move(info));
        }

        for (const auto& entry : globals) {
            const GlobalEntry& global = entry.second;
            ResolvedSymbolInfo info;
            info.name = entry.first;
            info.address = global.address;
            info.size = global.size;
            if (!global.has_definition) {
                info.kind = ResolvedSymbolKind::Weak;
            } else if (global.winner_common) {
                info.kind = ResolvedSymbolKind::Common;
            } else if (global.winner_binding == STB_WEAK) {
                info.kind = ResolvedSymbolKind::Weak;
            } else {
                info.kind = ResolvedSymbolKind::Strong;
            }
            result.symbols.push_back(std::move(info));
        }
        return result;
    }
};

}  // namespace

LinkResult linkInputs(const LinkInputs& inputs, const LinkOptions& options) {
    LinkEngine engine(options);
    return engine.run(inputs);
}

LinkResult linkObjects(const std::vector<std::vector<std::uint8_t>>& object_bytes,
                       const LinkOptions& options) {
    LinkInputs inputs;
    inputs.objects.reserve(object_bytes.size());
    for (std::size_t index = 0; index < object_bytes.size(); ++index) {
        LinkInputObject object;
        object.name = "object-" + std::to_string(index) + ".o";
        object.bytes = object_bytes[index];
        inputs.objects.push_back(std::move(object));
    }
    return linkInputs(inputs, options);
}

}  // namespace elf_linker
