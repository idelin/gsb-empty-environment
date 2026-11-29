#include "lnk_audit/lnk_audit.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <utility>

namespace lnk_audit {
namespace {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

constexpr u64 kShellLinkHeaderSize = 76U;
constexpr u64 kIdListSizeField = 4U;
constexpr u64 kMinIdListItemSize = 2U;
constexpr u64 kMinLinkInfoHeaderSize = 0x1CU;
constexpr u64 kUnicodeLinkInfoHeaderSize = 0x24U;
constexpr u64 kMinVolumeIdSize = 0x11U;
constexpr u64 kMinNetworkLinkSize = 0x14U;

constexpr u32 kHasLinkTargetIdList = 0x00000001U;
constexpr u32 kHasLinkInfo = 0x00000002U;
constexpr u32 kHasName = 0x00000004U;
constexpr u32 kHasRelativePath = 0x00000008U;
constexpr u32 kHasWorkingDir = 0x00000010U;
constexpr u32 kHasArguments = 0x00000020U;
constexpr u32 kHasIconLocation = 0x00000040U;
constexpr u32 kIsUnicode = 0x00000080U;

constexpr u32 kLinkInfoVolumeAndLocalBasePath = 0x00000001U;
constexpr u32 kLinkInfoNetworkAndSuffix = 0x00000002U;

constexpr u32 kEnvironmentVariableDataBlock = 0xA0000001U;
constexpr u32 kConsoleDataBlock = 0xA0000002U;
constexpr u32 kTrackerDataBlock = 0xA0000003U;
constexpr u32 kConsoleFeDataBlock = 0xA0000004U;
constexpr u32 kSpecialFolderDataBlock = 0xA0000005U;
constexpr u32 kDarwinDataBlock = 0xA0000006U;
constexpr u32 kIconEnvironmentDataBlock = 0xA0000007U;
constexpr u32 kShimDataBlock = 0xA0000008U;
constexpr u32 kKnownFolderDataBlock = 0xA000000BU;
constexpr u32 kVistaAndAboveIdListDataBlock = 0xA000000CU;

constexpr u32 kEnvironmentDataBlockSize = 0x314U;
constexpr u32 kTrackerDataBlockSize = 0x60U;
constexpr u32 kDarwinDataBlockSize = 0x314U;
constexpr u32 kIconEnvironmentDataBlockSize = 0x314U;

constexpr u64 kEnvironmentAnsiOffset = 8U;
constexpr u64 kEnvironmentAnsiLength = 260U;
constexpr u64 kEnvironmentUnicodeOffset = 268U;
constexpr u64 kEnvironmentUnicodeLength = 520U;

class ByteView {
public:
    ByteView(const u8* data, u64 size) noexcept : data_(data), size_(size) {}

    u64 size() const noexcept { return size_; }

    bool in_range(u64 offset, u64 length) const noexcept {
        return offset <= size_ && length <= size_ - offset;
    }

    bool read_u16(u64 offset, u16& value) const noexcept {
        if (!in_range(offset, 2U)) {
            return false;
        }
        const auto* bytes = data_ + static_cast<std::size_t>(offset);
        value = static_cast<u16>(static_cast<u16>(bytes[0]) |
                                 static_cast<u16>(static_cast<u16>(bytes[1]) << 8U));
        return true;
    }

    bool read_u32(u64 offset, u32& value) const noexcept {
        if (!in_range(offset, 4U)) {
            return false;
        }
        const auto* bytes = data_ + static_cast<std::size_t>(offset);
        value = static_cast<u32>(static_cast<u32>(bytes[0]) |
                                 (static_cast<u32>(bytes[1]) << 8U) |
                                 (static_cast<u32>(bytes[2]) << 16U) |
                                 (static_cast<u32>(bytes[3]) << 24U));
        return true;
    }

    u8 byte_at(u64 offset) const noexcept {
        return data_[static_cast<std::size_t>(offset)];
    }

private:
    const u8* data_;
    u64 size_;
};

struct StringValue {
    std::string text;
    std::size_t leading_padding = 0U;
};

struct ShellStrings {
    StringValue name;
    StringValue relative_path;
    StringValue working_dir;
    StringValue arguments;
    StringValue icon_location;
};

struct LinkInfoData {
    std::string local_base_ansi;
    std::string local_base_unicode;
    std::string common_suffix_ansi;
    std::string common_suffix_unicode;
    std::string network_name_ansi;
    std::string network_name_unicode;
    std::string target;
};

struct EnvironmentData {
    bool present = false;
    u64 offset = 0U;
    std::string ansi;
    std::string unicode;
};

enum class UnicodeReadStatus {
    Ok,
    NotTerminated,
    Invalid,
};

char ascii_lower(char value) noexcept {
    const auto code = static_cast<unsigned int>(static_cast<unsigned char>(value));
    if (code >= static_cast<unsigned int>('A') &&
        code <= static_cast<unsigned int>('Z')) {
        return static_cast<char>(code + static_cast<unsigned int>('a' - 'A'));
    }
    return value;
}

bool is_ascii_visual_padding(char value) noexcept {
    const auto code = static_cast<unsigned int>(static_cast<unsigned char>(value));
    return code <= 0x20U || code == 0x7FU;
}

std::string ascii_lower_copy(std::string value) {
    for (char& character : value) {
        character = ascii_lower(character);
    }
    return value;
}

void append_utf8(u32 code_point, std::string& output) {
    if (code_point <= 0x7FU) {
        output.push_back(static_cast<char>(code_point));
    } else if (code_point <= 0x7FFU) {
        output.push_back(static_cast<char>(0xC0U | (code_point >> 6U)));
        output.push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
    } else if (code_point <= 0xFFFFU) {
        output.push_back(static_cast<char>(0xE0U | (code_point >> 12U)));
        output.push_back(static_cast<char>(0x80U | ((code_point >> 6U) & 0x3FU)));
        output.push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
    } else {
        output.push_back(static_cast<char>(0xF0U | (code_point >> 18U)));
        output.push_back(static_cast<char>(0x80U | ((code_point >> 12U) & 0x3FU)));
        output.push_back(static_cast<char>(0x80U | ((code_point >> 6U) & 0x3FU)));
        output.push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
    }
}

bool is_high_surrogate(u16 value) noexcept {
    return value >= 0xD800U && value <= 0xDBFFU;
}

bool is_low_surrogate(u16 value) noexcept {
    return value >= 0xDC00U && value <= 0xDFFFU;
}

UnicodeReadStatus decode_utf16_range(const ByteView& view, u64 begin, u64 end,
                                     std::string& output) {
    output.clear();
    u64 cursor = begin;
    while (cursor < end) {
        u16 unit = 0U;
        if (!view.read_u16(cursor, unit) || cursor + 2U > end) {
            return UnicodeReadStatus::NotTerminated;
        }
        if (is_high_surrogate(unit)) {
            if (cursor + 4U > end) {
                return UnicodeReadStatus::Invalid;
            }
            u16 low = 0U;
            if (!view.read_u16(cursor + 2U, low) || !is_low_surrogate(low)) {
                return UnicodeReadStatus::Invalid;
            }
            const u32 code_point =
                0x10000U + (static_cast<u32>(unit - 0xD800U) << 10U) +
                static_cast<u32>(low - 0xDC00U);
            append_utf8(code_point, output);
            cursor += 4U;
        } else if (is_low_surrogate(unit)) {
            return UnicodeReadStatus::Invalid;
        } else {
            append_utf8(static_cast<u32>(unit), output);
            cursor += 2U;
        }
    }
    return UnicodeReadStatus::Ok;
}

UnicodeReadStatus decode_utf16z(const ByteView& view, u64 begin, u64 limit,
                                std::string& output) {
    output.clear();
    u64 cursor = begin;
    while (cursor + 2U <= limit) {
        u16 unit = 0U;
        if (!view.read_u16(cursor, unit)) {
            return UnicodeReadStatus::NotTerminated;
        }
        if (unit == 0U) {
            return UnicodeReadStatus::Ok;
        }
        if (is_high_surrogate(unit)) {
            if (cursor + 4U > limit) {
                return UnicodeReadStatus::Invalid;
            }
            u16 low = 0U;
            if (!view.read_u16(cursor + 2U, low) || !is_low_surrogate(low)) {
                return UnicodeReadStatus::Invalid;
            }
            const u32 code_point =
                0x10000U + (static_cast<u32>(unit - 0xD800U) << 10U) +
                static_cast<u32>(low - 0xDC00U);
            append_utf8(code_point, output);
            cursor += 4U;
        } else if (is_low_surrogate(unit)) {
            return UnicodeReadStatus::Invalid;
        } else {
            append_utf8(static_cast<u32>(unit), output);
            cursor += 2U;
        }
    }
    return UnicodeReadStatus::NotTerminated;
}

bool decode_ansi_z(const ByteView& view, u64 begin, u64 limit, std::string& output) {
    output.clear();
    for (u64 cursor = begin; cursor < limit; ++cursor) {
        const u8 value = view.byte_at(cursor);
        if (value == 0U) {
            return true;
        }
        output.push_back(static_cast<char>(value));
    }
    return false;
}

bool extract_fixed_ansi(const ByteView& view, u64 begin, u64 length,
                        std::string& output) {
    output.clear();
    for (u64 index = 0U; index < length; ++index) {
        const u8 value = view.byte_at(begin + index);
        if (value == 0U) {
            return true;
        }
        output.push_back(static_cast<char>(value));
    }
    return false;
}

bool extract_fixed_utf16z(const ByteView& view, u64 begin, u64 length,
                          std::string& output) {
    const UnicodeReadStatus status = decode_utf16z(view, begin, begin + length, output);
    return status == UnicodeReadStatus::Ok;
}

std::size_t count_leading_padding(const std::string& text) {
    std::size_t count = 0U;
    for (const char character : text) {
        if (!is_ascii_visual_padding(character)) {
            break;
        }
        ++count;
    }
    return count;
}

std::string trim_visual_padding(std::string value) {
    std::size_t begin = 0U;
    while (begin < value.size() && is_ascii_visual_padding(value[begin])) {
        ++begin;
    }
    std::size_t end = value.size();
    while (end > begin && is_ascii_visual_padding(value[end - 1U])) {
        --end;
    }
    return value.substr(begin, end - begin);
}

std::string normalize_path(std::string value) {
    value = trim_visual_padding(std::move(value));
    if (value.size() >= 2U) {
        const char first = value.front();
        const char last = value.back();
        if ((first == '"' && last == '"') || (first == '\'' && last == '\'')) {
            value = trim_visual_padding(value.substr(1U, value.size() - 2U));
        }
    }
    for (char& character : value) {
        if (character == '/') {
            character = '\\';
        }
        character = ascii_lower(character);
    }
    return value;
}

std::string path_basename(const std::string& value) {
    const std::size_t separator = value.find_last_of("\\/");
    if (separator == std::string::npos) {
        return value;
    }
    return value.substr(separator + 1U);
}

bool contains_env_variable(const std::string& value) {
    const std::string lowered = ascii_lower_copy(value);
    const std::size_t first = lowered.find('%');
    return first != std::string::npos &&
           lowered.find('%', first + 1U) != std::string::npos;
}

bool looks_like_unc(const std::string& value) {
    const std::string trimmed = trim_visual_padding(value);
    return trimmed.size() >= 2U &&
           trimmed[0] == '\\' && trimmed[1] == '\\';
}

bool contains_comspec(const std::string& value) {
    return ascii_lower_copy(value).find("%comspec%") != std::string::npos;
}

bool has_executable_extension(const std::string& value) {
    const std::string lowered = ascii_lower_copy(trim_visual_padding(value));
    static constexpr std::array<const char*, 18> kExtensions = {
        ".exe", ".com", ".bat", ".cmd", ".scr", ".pif", ".msi", ".msp",
        ".cpl", ".dll", ".ps1", ".psm1", ".vbs", ".vbe", ".js", ".jse",
        ".wsf", ".hta",
    };
    for (const char* extension : kExtensions) {
        const std::size_t length = std::char_traits<char>::length(extension);
        if (lowered.size() >= length &&
            lowered.compare(lowered.size() - length, length, extension) == 0) {
            return true;
        }
    }
    return false;
}

bool fixed_block_size(u32 signature, u32& size) noexcept {
    switch (signature) {
        case kEnvironmentVariableDataBlock:
            size = kEnvironmentDataBlockSize;
            return true;
        case kConsoleDataBlock:
            size = 0xCCU;
            return true;
        case kTrackerDataBlock:
            size = kTrackerDataBlockSize;
            return true;
        case kConsoleFeDataBlock:
            size = 0x0CU;
            return true;
        case kSpecialFolderDataBlock:
            size = 0x10U;
            return true;
        case kDarwinDataBlock:
            size = kDarwinDataBlockSize;
            return true;
        case kIconEnvironmentDataBlock:
            size = kIconEnvironmentDataBlockSize;
            return true;
        case kKnownFolderDataBlock:
            size = 0x1CU;
            return true;
        default:
            return false;
    }
}

bool variable_block_minimum(u32 signature, u32& minimum) noexcept {
    switch (signature) {
        case kShimDataBlock:
            minimum = 0x88U;
            return true;
        case kVistaAndAboveIdListDataBlock:
            minimum = 0x0AU;
            return true;
        default:
            return false;
    }
}

class AuditorImpl {
public:
    AuditorImpl(const ByteView& view, const AuditOptions& options)
        : view_(view), options_(options) {}

    AuditResult run() {
        if (!parse_header()) {
            return std::move(result_);
        }

        u64 cursor = kShellLinkHeaderSize;
        if ((flags_ & kHasLinkTargetIdList) != 0U) {
            if (!parse_id_list(cursor)) {
                return std::move(result_);
            }
        }
        if ((flags_ & kHasLinkInfo) != 0U) {
            if (!parse_link_info(cursor)) {
                return std::move(result_);
            }
        }

        if ((flags_ & kHasName) != 0U) {
            if (!parse_string_data("NAME_STRING", cursor, strings_.name)) {
                return std::move(result_);
            }
        }
        if ((flags_ & kHasRelativePath) != 0U) {
            if (!parse_string_data("RELATIVE_PATH", cursor, strings_.relative_path)) {
                return std::move(result_);
            }
        }
        if ((flags_ & kHasWorkingDir) != 0U) {
            if (!parse_string_data("WORKING_DIR", cursor, strings_.working_dir)) {
                return std::move(result_);
            }
        }
        if ((flags_ & kHasArguments) != 0U) {
            if (!parse_string_data("COMMAND_LINE_ARGUMENTS", cursor,
                                   strings_.arguments)) {
                return std::move(result_);
            }
        }
        if ((flags_ & kHasIconLocation) != 0U) {
            if (!parse_string_data("ICON_LOCATION", cursor, strings_.icon_location)) {
                return std::move(result_);
            }
        }

        parse_extra_data(cursor);
        analyze_target_paths();
        return std::move(result_);
    }

private:
    void add_finding(AuditCode code, u64 offset, u64 length, std::string message) {
        result_.findings.push_back(Finding{code,
                                           static_cast<std::size_t>(offset),
                                           static_cast<std::size_t>(length),
                                           std::move(message)});
    }

    bool parse_header() {
        if (view_.size() < kShellLinkHeaderSize) {
            add_finding(AuditCode::FileTooSmall, 0U, view_.size(),
                        "file is smaller than the 76-byte ShellLinkHeader");
            return false;
        }

        u32 header_size = 0U;
        if (!view_.read_u32(0U, header_size)) {
            add_finding(AuditCode::FileTooSmall, 0U, 4U,
                        "unable to read HeaderSize");
            return false;
        }
        if (header_size != 0x4CU) {
            add_finding(AuditCode::HeaderSizeMismatch, 0U, 4U,
                        "HeaderSize must be 0x0000004C");
            return false;
        }

        static constexpr std::array<u8, 16> kShellLinkClsid = {
            0x01U, 0x02U, 0x14U, 0x00U, 0x00U, 0x00U, 0x00U,
            0x00U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
            0x00U, 0x46U,
        };
        for (std::size_t index = 0U; index < kShellLinkClsid.size(); ++index) {
            if (view_.byte_at(4U + static_cast<u64>(index)) !=
                kShellLinkClsid[index]) {
                add_finding(AuditCode::ClsidMismatch, 4U, 16U,
                            "LinkCLSID is not 00021401-0000-0000-C000-000000000046");
                return false;
            }
        }

        if (!view_.read_u32(20U, flags_)) {
            add_finding(AuditCode::FileTooSmall, 20U, 4U,
                        "unable to read LinkFlags");
            return false;
        }

        u16 reserved1 = 0U;
        u32 reserved2 = 0U;
        u32 reserved3 = 0U;
        if (!view_.read_u16(66U, reserved1) || !view_.read_u32(68U, reserved2) ||
            !view_.read_u32(72U, reserved3)) {
            add_finding(AuditCode::FileTooSmall, 66U, 10U,
                        "unable to read reserved header fields");
            return false;
        }
        if (reserved1 != 0U || reserved2 != 0U || reserved3 != 0U) {
            add_finding(AuditCode::ReservedHeaderFieldNonZero, 66U, 10U,
                        "Reserved1, Reserved2, and Reserved3 must be zero");
            return false;
        }
        return true;
    }

    bool parse_id_list(u64& cursor) {
        const u64 base = cursor;
        u32 id_list_size = 0U;
        if (!view_.read_u32(base, id_list_size)) {
            add_finding(AuditCode::IdListSizeInvalid, base, 4U,
                        "truncated IDListSize field");
            return false;
        }
        const u64 size = static_cast<u64>(id_list_size);
        if (size < kIdListSizeField + 2U ||
            !view_.in_range(base, size)) {
            add_finding(AuditCode::IdListSizeInvalid, base, size,
                        "IDListSize is too small or exceeds the file");
            return false;
        }

        const u64 end = base + size;
        u64 item_cursor = base + kIdListSizeField;
        bool terminated = false;
        while (item_cursor < end) {
            if (end - item_cursor < 2U) {
                add_finding(AuditCode::IdListItemTruncated, item_cursor,
                            end - item_cursor, "incomplete ItemIDSize field");
                break;
            }

            u16 item_size = 0U;
            if (!view_.read_u16(item_cursor, item_size)) {
                add_finding(AuditCode::IdListItemTruncated, item_cursor, 2U,
                            "unable to read ItemIDSize");
                break;
            }
            if (item_size == 0U) {
                if (item_cursor + 2U != end) {
                    add_finding(AuditCode::IdListTrailingData, item_cursor + 2U,
                                end - (item_cursor + 2U),
                                "bytes follow the IDList terminal item");
                }
                item_cursor = end;
                terminated = true;
                break;
            }
            if (item_size < kMinIdListItemSize) {
                add_finding(AuditCode::IdListItemSizeInvalid, item_cursor,
                            static_cast<u64>(item_size),
                            "ItemIDSize must be at least 2");
                item_cursor = end;
                break;
            }
            const u64 item_size64 = static_cast<u64>(item_size);
            if (item_size64 > end - item_cursor) {
                add_finding(AuditCode::IdListItemTruncated, item_cursor,
                            end - item_cursor,
                            "ItemID extends beyond IDListSize");
                item_cursor = end;
                break;
            }
            item_cursor += item_size64;
        }

        if (!terminated && result_.findings.empty()) {
            add_finding(AuditCode::IdListMissingTerminator, end, 0U,
                        "IDList does not end with a 0x0000 terminal item");
        } else if (!terminated) {
            const bool has_idlist_error =
                result_.has(AuditCode::IdListItemTruncated) ||
                result_.has(AuditCode::IdListItemSizeInvalid);
            if (!has_idlist_error) {
                add_finding(AuditCode::IdListMissingTerminator, end, 0U,
                            "IDList does not end with a 0x0000 terminal item");
            }
        }

        cursor = end;
        return true;
    }

    bool parse_link_info(u64& cursor) {
        const u64 base = cursor;
        u32 link_info_size = 0U;
        if (!view_.read_u32(base, link_info_size)) {
            add_finding(AuditCode::LinkInfoSizeInvalid, base, 4U,
                        "truncated LinkInfoSize field");
            return false;
        }
        const u64 size = static_cast<u64>(link_info_size);
        if (size < kMinLinkInfoHeaderSize || !view_.in_range(base, size)) {
            add_finding(AuditCode::LinkInfoSizeInvalid, base, size,
                        "LinkInfoSize is too small or exceeds the file");
            return false;
        }

        const u64 end = base + size;
        const u64 next_cursor = end;

        u32 header_size = 0U;
        if (!view_.read_u32(base + 4U, header_size)) {
            add_finding(AuditCode::LinkInfoHeaderSizeInvalid, base + 4U, 4U,
                        "truncated LinkInfoHeaderSize field");
            cursor = next_cursor;
            return true;
        }
        const u64 header_size64 = static_cast<u64>(header_size);
        if (header_size64 != kMinLinkInfoHeaderSize &&
            header_size64 < kUnicodeLinkInfoHeaderSize) {
            add_finding(AuditCode::LinkInfoHeaderSizeInvalid, base + 4U, 4U,
                        "LinkInfoHeaderSize must be 0x1C or at least 0x24");
        }
        if (header_size64 > size) {
            add_finding(AuditCode::LinkInfoHeaderSizeInvalid, base + 4U, 4U,
                        "LinkInfoHeaderSize exceeds LinkInfoSize");
        }

        u32 flags = 0U;
        u32 volume_offset = 0U;
        u32 local_base_offset = 0U;
        u32 network_offset = 0U;
        u32 suffix_offset = 0U;
        if (!view_.read_u32(base + 8U, flags) ||
            !view_.read_u32(base + 12U, volume_offset) ||
            !view_.read_u32(base + 16U, local_base_offset) ||
            !view_.read_u32(base + 20U, network_offset) ||
            !view_.read_u32(base + 24U, suffix_offset)) {
            add_finding(AuditCode::LinkInfoSizeInvalid, base + 8U, 20U,
                        "truncated fixed LinkInfo header fields");
            cursor = next_cursor;
            return true;
        }

        if ((flags & ~(kLinkInfoVolumeAndLocalBasePath |
                       kLinkInfoNetworkAndSuffix)) != 0U ||
            flags == 0U) {
            add_finding(AuditCode::LinkInfoFlagsInvalid, base + 8U, 4U,
                        "LinkInfoFlags contains unknown or missing type bits");
        }

        u32 local_base_unicode_offset = 0U;
        u32 suffix_unicode_offset = 0U;
        if (header_size64 >= kUnicodeLinkInfoHeaderSize && size >= 0x24U) {
            if (!view_.read_u32(base + 28U, local_base_unicode_offset) ||
                !view_.read_u32(base + 32U, suffix_unicode_offset)) {
                add_finding(AuditCode::LinkInfoOffsetOutOfRange, base + 28U, 8U,
                            "truncated optional Unicode LinkInfo offsets");
            }
        }

        const auto validate_offset = [this, base, size, header_size64](
                                         u32 offset, const char* name) {
            if (offset == 0U) {
                return true;
            }
            const u64 relative = static_cast<u64>(offset);
            if (relative < header_size64 || relative >= size) {
                add_finding(AuditCode::LinkInfoOffsetOutOfRange, base, size,
                            std::string(name) + " lies outside LinkInfo");
                return false;
            }
            return true;
        };

        const bool has_local =
            (flags & kLinkInfoVolumeAndLocalBasePath) != 0U;
        const bool has_network = (flags & kLinkInfoNetworkAndSuffix) != 0U;
        if (has_local && (volume_offset == 0U || local_base_offset == 0U)) {
            add_finding(AuditCode::LinkInfoOffsetOutOfRange, base + 12U, 8U,
                        "VolumeIDOffset and LocalBasePathOffset are required");
        }
        if (!has_local && (volume_offset != 0U || local_base_offset != 0U)) {
            add_finding(AuditCode::LinkInfoOffsetOutOfRange, base + 12U, 8U,
                        "VolumeIDOffset/LocalBasePathOffset must be zero");
        }
        if (has_network && network_offset == 0U) {
            add_finding(AuditCode::LinkInfoOffsetOutOfRange, base + 20U, 4U,
                        "CommonNetworkRelativeLinkOffset is required");
        }
        if (!has_network && network_offset != 0U) {
            add_finding(AuditCode::LinkInfoOffsetOutOfRange, base + 20U, 4U,
                        "CommonNetworkRelativeLinkOffset must be zero");
        }
        if (suffix_offset == 0U) {
            add_finding(AuditCode::LinkInfoOffsetOutOfRange, base + 24U, 4U,
                        "CommonPathSuffixOffset is required");
        }

        validate_offset(volume_offset, "VolumeIDOffset");
        validate_offset(local_base_offset, "LocalBasePathOffset");
        validate_offset(network_offset, "CommonNetworkRelativeLinkOffset");
        validate_offset(suffix_offset, "CommonPathSuffixOffset");
        validate_offset(local_base_unicode_offset, "LocalBasePathOffsetUnicode");
        validate_offset(suffix_unicode_offset, "CommonPathSuffixOffsetUnicode");

        const auto offset_is_valid = [size, header_size64](u32 offset) {
            const u64 relative = static_cast<u64>(offset);
            return relative >= header_size64 && relative < size;
        };

        if (has_local && volume_offset != 0U &&
            offset_is_valid(volume_offset)) {
            parse_volume_id(base, end, volume_offset);
        }
        if (has_local && local_base_offset != 0U &&
            offset_is_valid(local_base_offset)) {
            parse_link_info_ansi_string(base, end, local_base_offset,
                                        "LocalBasePath", link_info_.local_base_ansi);
        }
        if (has_local && local_base_unicode_offset != 0U &&
            offset_is_valid(local_base_unicode_offset)) {
            parse_link_info_unicode_string(base, end, local_base_unicode_offset,
                                           "LocalBasePathUnicode",
                                           link_info_.local_base_unicode);
        }
        if (has_network && network_offset != 0U &&
            offset_is_valid(network_offset)) {
            parse_common_network_link(base, end, network_offset);
        }
        if (suffix_offset != 0U && offset_is_valid(suffix_offset)) {
            parse_link_info_ansi_string(base, end, suffix_offset,
                                        "CommonPathSuffix",
                                        link_info_.common_suffix_ansi);
        }
        if (suffix_unicode_offset != 0U &&
            offset_is_valid(suffix_unicode_offset)) {
            parse_link_info_unicode_string(base, end, suffix_unicode_offset,
                                           "CommonPathSuffixUnicode",
                                           link_info_.common_suffix_unicode);
        }

        if (has_local && !link_info_.local_base_ansi.empty()) {
            link_info_.target =
                link_info_.local_base_ansi + link_info_.common_suffix_ansi;
        } else if (has_local && !link_info_.local_base_unicode.empty()) {
            link_info_.target =
                link_info_.local_base_unicode + link_info_.common_suffix_unicode;
        } else if (has_network && !link_info_.network_name_ansi.empty()) {
            link_info_.target =
                link_info_.network_name_ansi + link_info_.common_suffix_ansi;
        } else if (has_network && !link_info_.network_name_unicode.empty()) {
            link_info_.target =
                link_info_.network_name_unicode + link_info_.common_suffix_unicode;
        }

        cursor = next_cursor;
        return true;
    }

    bool parse_link_info_ansi_string(u64 base, u64 end, u32 relative_offset,
                                     const char* name, std::string& output) {
        const u64 absolute = base + static_cast<u64>(relative_offset);
        if (absolute >= end) {
            add_finding(AuditCode::LinkInfoOffsetOutOfRange, absolute, 0U,
                        std::string(name) + " points outside LinkInfo");
            return false;
        }
        if (!decode_ansi_z(view_, absolute, end, output)) {
            add_finding(AuditCode::StringNotTerminated, absolute, end - absolute,
                        std::string(name) + " is not NUL-terminated");
            return false;
        }
        return true;
    }

    bool parse_link_info_unicode_string(u64 base, u64 end, u32 relative_offset,
                                        const char* name, std::string& output) {
        const u64 absolute = base + static_cast<u64>(relative_offset);
        if (absolute >= end) {
            add_finding(AuditCode::LinkInfoOffsetOutOfRange, absolute, 0U,
                        std::string(name) + " points outside LinkInfo");
            return false;
        }
        const UnicodeReadStatus status = decode_utf16z(view_, absolute, end, output);
        if (status == UnicodeReadStatus::Ok) {
            return true;
        }
        const AuditCode code = status == UnicodeReadStatus::Invalid
                                   ? AuditCode::InvalidUnicodeString
                                   : AuditCode::StringNotTerminated;
        add_finding(code, absolute, end - absolute,
                    std::string(name) + " is malformed or not NUL-terminated");
        return false;
    }

    bool parse_volume_id(u64 link_base, u64 link_end, u32 relative_offset) {
        const u64 base = link_base + static_cast<u64>(relative_offset);
        if (link_end - base < 4U) {
            add_finding(AuditCode::VolumeIdInvalid, base, link_end - base,
                        "truncated VolumeID");
            return false;
        }
        u32 volume_size = 0U;
        if (!view_.read_u32(base, volume_size)) {
            add_finding(AuditCode::VolumeIdInvalid, base, 4U,
                        "unable to read VolumeIDSize");
            return false;
        }
        const u64 volume_size64 = static_cast<u64>(volume_size);
        if (volume_size64 < kMinVolumeIdSize || volume_size64 > link_end - base) {
            add_finding(AuditCode::VolumeIdInvalid, base, volume_size64,
                        "VolumeIDSize is below the minimum or exceeds LinkInfo");
            return false;
        }
        const u64 volume_end = base + volume_size64;
        u32 label_offset = 0U;
        if (!view_.read_u32(base + 12U, label_offset)) {
            add_finding(AuditCode::VolumeIdInvalid, base + 12U, 4U,
                        "unable to read VolumeLabelOffset");
            return false;
        }

        if (label_offset != 0U) {
            const u64 relative_label = static_cast<u64>(label_offset);
            if (relative_label >= volume_size64) {
                add_finding(AuditCode::VolumeIdInvalid, base, volume_size64,
                            "VolumeLabelOffset lies outside VolumeID");
            } else if (label_offset == 0x14U) {
                u32 unicode_label_offset = 0U;
                if (volume_size64 < 0x18U ||
                    !view_.read_u32(base + 16U, unicode_label_offset)) {
                    add_finding(AuditCode::VolumeIdInvalid, base, volume_size64,
                                "truncated VolumeLabelOffsetUnicode");
                } else {
                    const u64 unicode_relative =
                        static_cast<u64>(unicode_label_offset);
                    if (unicode_relative >= volume_size64) {
                        add_finding(AuditCode::VolumeIdInvalid, base, volume_size64,
                                    "VolumeLabelOffsetUnicode lies outside VolumeID");
                    } else {
                        std::string ignored;
                        const UnicodeReadStatus status =
                            decode_utf16z(view_, base + unicode_relative,
                                          volume_end, ignored);
                        if (status != UnicodeReadStatus::Ok) {
                            add_finding(
                                status == UnicodeReadStatus::Invalid
                                    ? AuditCode::InvalidUnicodeString
                                    : AuditCode::StringNotTerminated,
                                base, volume_size64,
                                "VolumeID Unicode label is malformed");
                        }
                    }
                }
            } else {
                std::string ignored;
                if (!decode_ansi_z(view_, base + relative_label, volume_end,
                                   ignored)) {
                    add_finding(AuditCode::StringNotTerminated, base, volume_size64,
                                "VolumeID label is not NUL-terminated");
                }
            }
        }
        return true;
    }

    bool parse_common_network_link(u64 link_base, u64 link_end,
                                   u32 relative_offset) {
        const u64 base = link_base + static_cast<u64>(relative_offset);
        if (link_end - base < 4U) {
            add_finding(AuditCode::CommonNetworkRelativeLinkInvalid, base,
                        link_end - base, "truncated CommonNetworkRelativeLink");
            return false;
        }
        u32 network_size = 0U;
        if (!view_.read_u32(base, network_size)) {
            add_finding(AuditCode::CommonNetworkRelativeLinkInvalid, base, 4U,
                        "unable to read CommonNetworkRelativeLinkSize");
            return false;
        }
        const u64 network_size64 = static_cast<u64>(network_size);
        if (network_size64 < kMinNetworkLinkSize ||
            network_size64 > link_end - base) {
            add_finding(AuditCode::CommonNetworkRelativeLinkInvalid, base,
                        network_size64,
                        "CommonNetworkRelativeLinkSize is invalid");
            return false;
        }

        const u64 end = base + network_size64;
        u32 flags = 0U;
        u32 net_name_offset = 0U;
        u32 device_name_offset = 0U;
        u32 provider_type = 0U;
        if (!view_.read_u32(base + 4U, flags) ||
            !view_.read_u32(base + 8U, net_name_offset) ||
            !view_.read_u32(base + 12U, device_name_offset) ||
            !view_.read_u32(base + 16U, provider_type)) {
            add_finding(AuditCode::CommonNetworkRelativeLinkInvalid, base,
                        network_size64, "truncated network link header");
            return false;
        }
        (void)provider_type;

        if ((flags & ~0x00000003U) != 0U) {
            add_finding(AuditCode::CommonNetworkRelativeLinkInvalid, base + 4U,
                        4U, "unknown CommonNetworkRelativeLinkFlags");
        }
        const u64 net_offset64 = static_cast<u64>(net_name_offset);
        if (net_offset64 >= network_size64 || net_offset64 < 0x14U) {
            add_finding(AuditCode::CommonNetworkRelativeLinkInvalid, base,
                        network_size64, "NetNameOffset lies outside network link");
            return false;
        }
        if (!decode_ansi_z(view_, base + net_offset64, end,
                           link_info_.network_name_ansi)) {
            add_finding(AuditCode::StringNotTerminated, base + net_offset64,
                        end - (base + net_offset64),
                        "NetName is not NUL-terminated");
        }

        const u64 device_offset64 = static_cast<u64>(device_name_offset);
        const bool has_device = (flags & 0x00000001U) != 0U;
        if (has_device && (device_offset64 == 0U ||
                           device_offset64 >= network_size64)) {
            add_finding(AuditCode::CommonNetworkRelativeLinkInvalid, base,
                        network_size64,
                        "DeviceNameOffset lies outside network link");
        } else if (!has_device && device_name_offset != 0U) {
            add_finding(AuditCode::CommonNetworkRelativeLinkInvalid, base,
                        network_size64,
                        "DeviceNameOffset must be zero without ValidDevice");
        } else if (has_device) {
            std::string ignored;
            if (!decode_ansi_z(view_, base + device_offset64, end, ignored)) {
                add_finding(AuditCode::StringNotTerminated,
                            base + device_offset64,
                            end - (base + device_offset64),
                            "DeviceName is not NUL-terminated");
            }
        }

        if (net_name_offset > 0x14U) {
            if (network_size64 < 0x18U) {
                add_finding(AuditCode::CommonNetworkRelativeLinkInvalid, base,
                            network_size64,
                            "missing NetNameOffsetUnicode field");
            } else {
                u32 unicode_net_offset = 0U;
                if (!view_.read_u32(base + 0x14U, unicode_net_offset)) {
                    add_finding(AuditCode::CommonNetworkRelativeLinkInvalid, base,
                                network_size64,
                                "truncated NetNameOffsetUnicode");
                } else {
                    const u64 unicode_relative =
                        static_cast<u64>(unicode_net_offset);
                    if (unicode_relative >= network_size64) {
                        add_finding(
                            AuditCode::CommonNetworkRelativeLinkInvalid, base,
                            network_size64,
                            "NetNameOffsetUnicode lies outside network link");
                    } else {
                        const UnicodeReadStatus status =
                            decode_utf16z(view_, base + unicode_relative, end,
                                          link_info_.network_name_unicode);
                        if (status != UnicodeReadStatus::Ok) {
                            add_finding(
                                status == UnicodeReadStatus::Invalid
                                    ? AuditCode::InvalidUnicodeString
                                    : AuditCode::StringNotTerminated,
                                base, network_size64,
                                "NetNameUnicode is malformed");
                        }
                    }
                }
            }
        }
        return true;
    }

    bool parse_string_data(const char* field_name, u64& cursor,
                           StringValue& output) {
        const u64 field_offset = cursor;
        u16 count = 0U;
        if (!view_.read_u16(cursor, count)) {
            add_finding(AuditCode::StringDataTruncated, cursor, 2U,
                        std::string(field_name) + " has no CountCharacters");
            return false;
        }
        const bool unicode = (flags_ & kIsUnicode) != 0U;
        const u64 character_count = static_cast<u64>(count);
        const u64 byte_count = unicode ? character_count * 2U : character_count;
        const u64 data_offset = cursor + 2U;
        if (!view_.in_range(data_offset, byte_count)) {
            add_finding(AuditCode::StringDataTruncated, field_offset, 2U,
                        std::string(field_name) + " length exceeds the file");
            return false;
        }

        std::string text;
        if (unicode) {
            const UnicodeReadStatus status =
                decode_utf16_range(view_, data_offset, data_offset + byte_count,
                                   text);
            if (status == UnicodeReadStatus::Invalid) {
                add_finding(AuditCode::InvalidUnicodeString, field_offset,
                            byte_count,
                            std::string(field_name) + " contains invalid UTF-16");
            }
        } else {
            text.reserve(static_cast<std::size_t>(byte_count));
            for (u64 index = 0U; index < byte_count; ++index) {
                text.push_back(static_cast<char>(view_.byte_at(data_offset + index)));
            }
        }

        const bool embedded_nul =
            unicode
                ? text.find(std::string(1U, static_cast<char>(0))) != std::string::npos
                : text.find(static_cast<char>(0)) != std::string::npos;
        if (embedded_nul) {
            add_finding(AuditCode::StringDataEmbeddedNul, field_offset, byte_count,
                        std::string(field_name) + " contains an embedded NUL");
        }

        output.leading_padding = count_leading_padding(text);
        output.text = std::move(text);
        if (options_.obfuscation_prefix_threshold != 0U &&
            output.leading_padding >= options_.obfuscation_prefix_threshold) {
            add_finding(AuditCode::StringDataObfuscation, field_offset, byte_count,
                        std::string(field_name) +
                            " begins with excessive whitespace/control characters");
        }

        cursor = data_offset + byte_count;
        return true;
    }

    void parse_extra_data(u64 cursor) {
        bool terminated = false;
        std::set<u32> seen_signatures;

        while (!terminated) {
            if (cursor == view_.size()) {
                add_finding(AuditCode::ExtraDataMissingTerminator, cursor, 0U,
                            "ExtraData has no 4-byte terminal block");
                return;
            }
            if (view_.size() - cursor < 4U) {
                add_finding(AuditCode::ExtraDataBlockTruncated, cursor,
                            view_.size() - cursor,
                            "incomplete ExtraData BlockSize field");
                return;
            }

            u32 block_size = 0U;
            if (!view_.read_u32(cursor, block_size)) {
                add_finding(AuditCode::ExtraDataBlockTruncated, cursor, 4U,
                            "unable to read ExtraData BlockSize");
                return;
            }
            if (block_size == 0U) {
                if (cursor + 4U != view_.size()) {
                    add_finding(
                        AuditCode::OverlayPayloadDetected, cursor + 4U,
                        view_.size() - (cursor + 4U),
                        "bytes follow the 0x00000000 terminal block");
                }
                cursor = view_.size();
                terminated = true;
                break;
            }
            if (block_size < 8U) {
                add_finding(AuditCode::ExtraDataBlockSizeInvalid, cursor,
                            static_cast<u64>(block_size),
                            "non-terminal ExtraData block is smaller than its header");
                return;
            }

            const u64 block_size64 = static_cast<u64>(block_size);
            const u64 end = cursor + block_size64;
            if (end > view_.size()) {
                add_finding(AuditCode::ExtraDataBlockTruncated, cursor,
                            view_.size() - cursor,
                            "ExtraData BlockSize extends beyond the file");
                return;
            }

            u32 signature = 0U;
            if (!view_.read_u32(cursor + 4U, signature)) {
                add_finding(AuditCode::ExtraDataBlockTruncated, cursor, 4U,
                            "unable to read ExtraData BlockSignature");
                return;
            }

            const std::pair<std::set<u32>::iterator, bool> inserted =
                seen_signatures.insert(signature);
            if (!inserted.second) {
                add_finding(AuditCode::ExtraDataDuplicateBlock, cursor,
                            block_size64,
                            "duplicate ExtraData block signature");
            }

            u32 expected_size = 0U;
            if (fixed_block_size(signature, expected_size) &&
                block_size != expected_size) {
                add_finding(AuditCode::ExtraDataKnownBlockLengthMismatch, cursor,
                            block_size64,
                            "fixed-size ExtraData block has an invalid length");
            }
            u32 minimum_size = 0U;
            if (variable_block_minimum(signature, minimum_size) &&
                block_size < minimum_size) {
                add_finding(AuditCode::ExtraDataKnownBlockLengthMismatch, cursor,
                            block_size64,
                            "variable-size ExtraData block is below its minimum");
            }

            if (signature == kEnvironmentVariableDataBlock &&
                block_size == kEnvironmentDataBlockSize && !environment_.present) {
                parse_environment_data(cursor);
            }

            cursor = end;
        }
    }

    void parse_environment_data(u64 block_offset) {
        environment_.present = true;
        environment_.offset = block_offset;

        const u64 ansi_begin = block_offset + kEnvironmentAnsiOffset;
        if (!extract_fixed_ansi(view_, ansi_begin, kEnvironmentAnsiLength,
                                environment_.ansi)) {
            add_finding(AuditCode::StringNotTerminated, ansi_begin,
                        kEnvironmentAnsiLength,
                        "EnvironmentVariableDataBlock TargetAnsi is not NUL-terminated");
        }

        const u64 unicode_begin = block_offset + kEnvironmentUnicodeOffset;
        const bool has_unicode_data =
            view_.in_range(unicode_begin, kEnvironmentUnicodeLength) &&
            view_.byte_at(unicode_begin) != 0U;
        if (has_unicode_data &&
            !extract_fixed_utf16z(view_, unicode_begin,
                                  kEnvironmentUnicodeLength,
                                  environment_.unicode)) {
            add_finding(AuditCode::StringNotTerminated, unicode_begin,
                        kEnvironmentUnicodeLength,
                        "EnvironmentVariableDataBlock TargetUnicode is malformed");
        }
    }

    void analyze_target_paths() {
        if (!environment_.present) {
            return;
        }

        const std::string env_ansi = normalize_path(environment_.ansi);
        const std::string env_unicode = normalize_path(environment_.unicode);
        if (!env_ansi.empty() && !env_unicode.empty() &&
            env_ansi != env_unicode) {
            add_finding(AuditCode::EnvironmentAnsiUnicodeMismatch,
                        environment_.offset, kEnvironmentDataBlockSize,
                        "EnvironmentVariableDataBlock ANSI and Unicode targets differ");
        }

        const std::string env_target =
            !env_unicode.empty() ? env_unicode : env_ansi;
        if (env_target.empty()) {
            return;
        }

        const bool unc = looks_like_unc(env_target);
        const bool comspec = contains_comspec(env_target);
        if (unc || comspec) {
            add_finding(AuditCode::SuspiciousEnvironmentTarget,
                        environment_.offset, kEnvironmentDataBlockSize,
                        unc
                            ? "environment target resolves to a remote UNC path"
                            : "environment target refers to %COMSPEC%");
        }

        const std::string link_target = normalize_path(link_info_.target);
        const std::string relative_path =
            normalize_path(strings_.relative_path.text);
        bool conflict = false;

        if (!link_target.empty() && env_target != link_target) {
            const std::string env_base = path_basename(env_target);
            const std::string link_base = path_basename(link_target);
            if (!contains_env_variable(env_target) || env_base != link_base) {
                conflict = true;
            }
        }
        if (!relative_path.empty()) {
            const std::string relative_base = path_basename(relative_path);
            const std::string env_base = path_basename(env_target);
            if (!env_base.empty() && !relative_base.empty() &&
                env_base != relative_base) {
                conflict = true;
            }
            if (!link_target.empty()) {
                const std::string link_base = path_basename(link_target);
                if (!link_base.empty() && !relative_base.empty() &&
                    link_base != relative_base) {
                    conflict = true;
                }
            }
        }

        if (conflict) {
            add_finding(AuditCode::TargetPathConflict, environment_.offset,
                        kEnvironmentDataBlockSize,
                        "EnvironmentVariableDataBlock target conflicts with "
                        "LinkInfo or RELATIVE_PATH");
            if (has_executable_extension(env_target)) {
                add_finding(AuditCode::SuspiciousEnvironmentTarget,
                            environment_.offset, kEnvironmentDataBlockSize,
                            "conflicting environment target has an executable extension");
            }
        }
    }

    const ByteView& view_;
    const AuditOptions& options_;
    AuditResult result_;
    u32 flags_ = 0U;
    ShellStrings strings_;
    LinkInfoData link_info_;
    EnvironmentData environment_;
};

}  // namespace

const char* to_string(AuditCode code) noexcept {
    switch (code) {
        case AuditCode::InvalidArgument:
            return "INVALID_ARGUMENT";
        case AuditCode::FileTooSmall:
            return "FILE_TOO_SMALL";
        case AuditCode::HeaderSizeMismatch:
            return "HEADER_SIZE_MISMATCH";
        case AuditCode::ClsidMismatch:
            return "CLSID_MISMATCH";
        case AuditCode::ReservedHeaderFieldNonZero:
            return "RESERVED_HEADER_FIELD_NON_ZERO";
        case AuditCode::IdListSizeInvalid:
            return "IDLIST_SIZE_INVALID";
        case AuditCode::IdListItemSizeInvalid:
            return "IDLIST_ITEM_SIZE_INVALID";
        case AuditCode::IdListItemTruncated:
            return "IDLIST_ITEM_TRUNCATED";
        case AuditCode::IdListMissingTerminator:
            return "IDLIST_MISSING_TERMINATOR";
        case AuditCode::IdListTrailingData:
            return "IDLIST_TRAILING_DATA";
        case AuditCode::LinkInfoSizeInvalid:
            return "LINKINFO_SIZE_INVALID";
        case AuditCode::LinkInfoHeaderSizeInvalid:
            return "LINKINFO_HEADER_SIZE_INVALID";
        case AuditCode::LinkInfoFlagsInvalid:
            return "LINKINFO_FLAGS_INVALID";
        case AuditCode::LinkInfoOffsetOutOfRange:
            return "LINKINFO_OFFSET_OUT_OF_RANGE";
        case AuditCode::VolumeIdInvalid:
            return "VOLUME_ID_INVALID";
        case AuditCode::CommonNetworkRelativeLinkInvalid:
            return "COMMON_NETWORK_RELATIVE_LINK_INVALID";
        case AuditCode::StringNotTerminated:
            return "STRING_NOT_TERMINATED";
        case AuditCode::InvalidUnicodeString:
            return "INVALID_UNICODE_STRING";
        case AuditCode::StringDataTruncated:
            return "STRING_DATA_TRUNCATED";
        case AuditCode::StringDataEmbeddedNul:
            return "STRING_DATA_EMBEDDED_NUL";
        case AuditCode::StringDataObfuscation:
            return "STRING_DATA_OBFUSCATION";
        case AuditCode::ExtraDataBlockTruncated:
            return "EXTRA_DATA_BLOCK_TRUNCATED";
        case AuditCode::ExtraDataBlockSizeInvalid:
            return "EXTRA_DATA_BLOCK_SIZE_INVALID";
        case AuditCode::ExtraDataKnownBlockLengthMismatch:
            return "EXTRA_DATA_KNOWN_BLOCK_LENGTH_MISMATCH";
        case AuditCode::ExtraDataDuplicateBlock:
            return "EXTRA_DATA_DUPLICATE_BLOCK";
        case AuditCode::ExtraDataMissingTerminator:
            return "EXTRA_DATA_MISSING_TERMINATOR";
        case AuditCode::OverlayPayloadDetected:
            return "OVERLAY_PAYLOAD_DETECTED";
        case AuditCode::EnvironmentAnsiUnicodeMismatch:
            return "ENVIRONMENT_ANSI_UNICODE_MISMATCH";
        case AuditCode::TargetPathConflict:
            return "TARGET_PATH_CONFLICT";
        case AuditCode::SuspiciousEnvironmentTarget:
            return "SUSPICIOUS_ENVIRONMENT_TARGET";
    }
    return "UNKNOWN_AUDIT_CODE";
}

bool AuditResult::ok() const noexcept {
    return findings.empty();
}

bool AuditResult::has(AuditCode code) const noexcept {
    return first(code) != nullptr;
}

const Finding* AuditResult::first(AuditCode code) const noexcept {
    for (const Finding& finding : findings) {
        if (finding.code == code) {
            return &finding;
        }
    }
    return nullptr;
}

AuditResult audit(const u8* data, std::size_t size,
                  const AuditOptions& options) {
    if (data == nullptr && size != 0U) {
        AuditResult result;
        result.findings.push_back(
            Finding{AuditCode::InvalidArgument, 0U, 0U,
                    "data is null but size is non-zero"});
        return result;
    }

    const ByteView view(data, static_cast<u64>(size));
    AuditorImpl auditor(view, options);
    return auditor.run();
}

AuditResult audit(const std::vector<u8>& data, const AuditOptions& options) {
    return audit(data.data(), data.size(), options);
}

}  // namespace lnk_audit
