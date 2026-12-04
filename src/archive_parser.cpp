#include "elf_linker/elf_linker.hpp"

#include <cctype>
#include <cstring>
#include <limits>

#include "elf_internal.hpp"

namespace elf_linker {

using detail::require_range;

namespace {

constexpr std::size_t AR_MAGIC_SIZE = 8;
constexpr std::size_t AR_HEADER_SIZE = 60;

std::string trim_field(const char* data, std::size_t length) {
    std::string result(data, length);
    while (!result.empty() &&
           (result.back() == ' ' || result.back() == '\0' || result.back() == '\n')) {
        result.pop_back();
    }
    return result;
}

std::uint64_t parse_decimal_field(const std::uint8_t* field, std::size_t length,
                                  const std::string& what) {
    std::uint64_t value = 0;
    bool seen_digit = false;
    for (std::size_t index = 0; index < length; ++index) {
        const char character = static_cast<char>(field[index]);
        if (character == ' ' || character == '\0') {
            continue;
        }
        if (character < '0' || character > '9') {
            throw ElfLinkError("invalid ar " + what + " field");
        }
        seen_digit = true;
        const unsigned digit = static_cast<unsigned>(character - '0');
        if (value > (std::numeric_limits<std::uint64_t>::max() - digit) / 10U) {
            throw ElfLinkError("ar " + what + " value overflows");
        }
        value = value * 10U + digit;
    }
    if (!seen_digit) {
        throw ElfLinkError("missing ar " + what + " value");
    }
    return value;
}

bool is_special_member_name(const std::string& name) {
    return name == "/" || name == "//" || name == "/SYM64/" ||
           name == "__.SYMDEF" || name == "__.SYMDEF SORTED";
}

std::string gnu_long_name(const std::vector<std::uint8_t>& long_names,
                          std::uint64_t offset) {
    if (offset > long_names.size()) {
        throw ElfLinkError("ar long name offset is out of bounds");
    }
    const std::size_t start = static_cast<std::size_t>(offset);
    std::size_t end = start;
    while (end < long_names.size() && long_names[end] != '/' &&
           long_names[end] != '\n' && long_names[end] != '\0') {
        ++end;
    }
    if (end == start) {
        throw ElfLinkError("empty ar long name");
    }
    return std::string(reinterpret_cast<const char*>(long_names.data() + start),
                       end - start);
}

std::string decode_member_name(const std::string& header_name,
                               const std::vector<std::uint8_t>& payload,
                               const std::vector<std::uint8_t>& long_names,
                               std::size_t& content_offset) {
    content_offset = 0;
    if (header_name.rfind("#1/", 0) == 0) {
        const std::string length_text = header_name.substr(3);
        std::uint64_t name_length = 0;
        for (char character : length_text) {
            if (character < '0' || character > '9') {
                throw ElfLinkError("invalid BSD ar member name length");
            }
            name_length = name_length * 10U +
                          static_cast<std::uint64_t>(character - '0');
        }
        if (name_length > payload.size()) {
            throw ElfLinkError("BSD ar member name is out of bounds");
        }
        const std::size_t stored_length = static_cast<std::size_t>(name_length);
        std::string name(reinterpret_cast<const char*>(payload.data()), stored_length);
        while (!name.empty() && (name.back() == '\0' || name.back() == ' ')) {
            name.pop_back();
        }
        content_offset = stored_length;
        return name;
    }

    if (!header_name.empty() && header_name[0] == '/' && header_name.size() > 1 &&
        std::all_of(header_name.begin() + 1, header_name.end(),
                    [](char character) { return character >= '0' && character <= '9'; })) {
        return gnu_long_name(long_names,
                             static_cast<std::uint64_t>(
                                 std::stoull(header_name.substr(1))));
    }

    std::string name = header_name;
    if (!name.empty() && name.back() == '/') {
        name.pop_back();
    }
    return name;
}

struct RawArchiveMember {
    std::string header_name;
    std::vector<std::uint8_t> payload;
};

}  // namespace

Archive parseArArchive(const std::vector<std::uint8_t>& bytes,
                       const std::string& source) {
    static const char AR_MAGIC[AR_MAGIC_SIZE] = {
        '!', '<', 'a', 'r', 'c', 'h', '>', '\n'};
    if (bytes.size() < AR_MAGIC_SIZE ||
        std::memcmp(bytes.data(), AR_MAGIC, AR_MAGIC_SIZE) != 0) {
        throw ElfLinkError(source + ": bad ar archive magic");
    }

    std::vector<RawArchiveMember> raw_members;
    std::size_t position = 8;
    while (position < bytes.size()) {
        require_range(position, AR_HEADER_SIZE, bytes.size(), "ar member header");
        const std::uint8_t* header = bytes.data() + position;
        if (header[58] != '`' || header[59] != '\n') {
            throw ElfLinkError(source + ": invalid ar member header terminator");
        }

        const std::string header_name =
            trim_field(reinterpret_cast<const char*>(header), 16);
        const std::uint64_t member_size = parse_decimal_field(header + 48, 10, "size");
        const std::size_t data_start = position + AR_HEADER_SIZE;
        if (member_size > bytes.size() - data_start) {
            throw ElfLinkError(source + ": ar member data is truncated");
        }
        const std::size_t data_size = static_cast<std::size_t>(member_size);

        RawArchiveMember member;
        member.header_name = header_name;
        member.payload.assign(bytes.begin() + static_cast<std::ptrdiff_t>(data_start),
                              bytes.begin() +
                                  static_cast<std::ptrdiff_t>(data_start + data_size));
        raw_members.push_back(std::move(member));

        position = data_start + data_size;
        if ((data_size & 1U) != 0) {
            if (position >= bytes.size()) {
                throw ElfLinkError(source + ": missing ar padding byte");
            }
            if (bytes[position] != '\n') {
                throw ElfLinkError(source + ": invalid ar padding byte");
            }
            ++position;
        }
    }

    std::vector<std::uint8_t> long_names;
    for (const RawArchiveMember& member : raw_members) {
        if (member.header_name == "//") {
            long_names = member.payload;
            break;
        }
    }

    Archive archive;
    for (const RawArchiveMember& member : raw_members) {
        if (is_special_member_name(member.header_name) ||
            member.header_name == "//") {
            continue;
        }
        std::size_t content_offset = 0;
        const std::string name = decode_member_name(
            member.header_name, member.payload, long_names, content_offset);
        if (name.empty()) {
            throw ElfLinkError(source + ": archive member has an empty name");
        }
        if (content_offset > member.payload.size()) {
            throw ElfLinkError(source + ": invalid BSD archive content offset");
        }
        ArchiveMember decoded;
        decoded.name = name;
        decoded.bytes.assign(member.payload.begin() +
                                 static_cast<std::ptrdiff_t>(content_offset),
                             member.payload.end());
        archive.members.push_back(std::move(decoded));
    }
    return archive;
}

}  // namespace elf_linker
