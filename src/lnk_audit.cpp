#include "lnk_audit/lnk_audit.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace lnk_audit {
namespace {

constexpr std::uint32_t kSupportedLinkFlags = 0x07FEF7FFU;
constexpr std::uint32_t kSupportedFileAttributes = 0x00FFFFF7U;

constexpr std::uint32_t kHasLinkTargetIdList = 0x00000001U;
constexpr std::uint32_t kHasLinkInfo = 0x00000002U;
constexpr std::uint32_t kHasName = 0x00000004U;
constexpr std::uint32_t kHasRelativePath = 0x00000008U;
constexpr std::uint32_t kHasWorkingDir = 0x00000010U;
constexpr std::uint32_t kHasArguments = 0x00000020U;
constexpr std::uint32_t kHasIconLocation = 0x00000040U;
constexpr std::uint32_t kIsUnicode = 0x00000080U;

constexpr std::uint32_t kVolumeIdAndLocalBasePath = 0x00000001U;
constexpr std::uint32_t kCommonNetworkRelativeLinkAndPathSuffix = 0x00000002U;

constexpr std::uint32_t kEnvironmentVariableDataBlock = 0xA0000001U;
constexpr std::uint32_t kIconEnvironmentDataBlock = 0xA0000007U;
constexpr std::uint32_t kTrackerDataBlock = 0xA0000003U;
constexpr std::uint32_t kPropertyStoreDataBlock = 0xA0000009U;

constexpr std::size_t kEnvironmentBlockSize = 0x314U;
constexpr std::size_t kTrackerBlockSize = 0x60U;

struct ParseFailure {
    ParseError error;
};

[[noreturn]] void Fail(ErrorCode code, std::size_t offset,
                       const char* field, std::string message) {
    throw ParseFailure{ParseError{code, offset, std::string(field),
                                  std::move(message)}};
}

bool IsAsciiWhitespace(unsigned char value) noexcept {
    switch (value) {
        case static_cast<unsigned char>(' '):
        case static_cast<unsigned char>('\t'):
        case static_cast<unsigned char>('\n'):
        case static_cast<unsigned char>('\v'):
        case static_cast<unsigned char>('\f'):
        case static_cast<unsigned char>('\r'):
            return true;
        default:
            return false;
    }
}

std::string AsciiLower(std::string value) {
    for (char& character : value) {
        const unsigned char byte = static_cast<unsigned char>(character);
        if (byte >= static_cast<unsigned char>('A') &&
            byte <= static_cast<unsigned char>('Z')) {
            character = static_cast<char>(byte + 32U);
        }
    }
    return value;
}

std::size_t FirstNonWhitespace(const std::string& value) noexcept {
    std::size_t index = 0U;
    while (index < value.size()) {
        const unsigned char byte = static_cast<unsigned char>(value[index]);
        if (!IsAsciiWhitespace(byte)) {
            break;
        }
        ++index;
    }
    return index;
}

std::string TrimAsciiWhitespace(std::string value) {
    const std::size_t first = FirstNonWhitespace(value);
    std::size_t last = value.size();
    while (last > first) {
        const unsigned char byte = static_cast<unsigned char>(value[last - 1U]);
        if (!IsAsciiWhitespace(byte)) {
            break;
        }
        --last;
    }
    return value.substr(first, last - first);
}

bool ContainsInsensitive(const std::string& lowered,
                         const char* token) noexcept {
    if (token == nullptr || *token == '\0') {
        return false;
    }
    return lowered.find(token) != std::string::npos;
}

std::string NormalizePath(const std::string& value) {
    std::string normalized = AsciiLower(TrimAsciiWhitespace(value));
    for (char& character : normalized) {
        if (character == '/') {
            character = '\\';
        }
    }
    return normalized;
}

bool PathsEquivalent(const std::string& left, const std::string& right) {
    return NormalizePath(left) == NormalizePath(right);
}

bool IsUncTarget(const std::string& value) {
    const std::size_t first = FirstNonWhitespace(value);
    if (value.size() - first < 2U) {
        return false;
    }
    const char first_character = value[first];
    const char second_character = value[first + 1U];
    if (!((first_character == '\\' && second_character == '\\') ||
          (first_character == '/' && second_character == '/'))) {
        return false;
    }
    std::string normalized = AsciiLower(value.substr(first));
    for (char& character : normalized) {
        if (character == '/') {
            character = '\\';
        }
    }
    if (normalized.rfind("\\\\?\\unc\\", 0U) == 0U) {
        return true;
    }
    if (normalized.rfind("\\\\?\\", 0U) == 0U ||
        normalized.rfind("\\\\.\\", 0U) == 0U) {
        return false;
    }
    return true;
}

bool IsRemoteUrl(const std::string& lowered) noexcept {
    return ContainsInsensitive(lowered, "http://") ||
           ContainsInsensitive(lowered, "https://") ||
           ContainsInsensitive(lowered, "webdav://") ||
           ContainsInsensitive(lowered, "webdavs://") ||
           ContainsInsensitive(lowered, "dav://") ||
           ContainsInsensitive(lowered, "davs://") ||
           ContainsInsensitive(lowered, "ftp://");
}

bool ContainsInterpreter(const std::string& lowered) noexcept {
    return ContainsInsensitive(lowered, "%comspec%") ||
           ContainsInsensitive(lowered, "powershell") ||
           ContainsInsensitive(lowered, "pwsh") ||
           ContainsInsensitive(lowered, "mshta") ||
           ContainsInsensitive(lowered, "rundll32") ||
           ContainsInsensitive(lowered, "cmd.exe") ||
           ContainsInsensitive(lowered, "wscript") ||
           ContainsInsensitive(lowered, "cscript");
}

bool IsSuspiciousTarget(const std::string& value) {
    const std::string lowered = AsciiLower(value);
    return IsUncTarget(value) || IsRemoteUrl(lowered) ||
           ContainsInterpreter(lowered);
}

void AppendUtf8(std::uint32_t code_point, std::string& output) {
    if (code_point <= 0x7FU) {
        output.push_back(static_cast<char>(code_point));
        return;
    }
    if (code_point <= 0x7FFU) {
        output.push_back(
            static_cast<char>(0xC0U | static_cast<unsigned char>(
                                          code_point >> 6U)));
        output.push_back(
            static_cast<char>(0x80U | static_cast<unsigned char>(
                                          code_point & 0x3FU)));
        return;
    }
    if (code_point <= 0xFFFFU) {
        output.push_back(
            static_cast<char>(0xE0U | static_cast<unsigned char>(
                                          code_point >> 12U)));
        output.push_back(
            static_cast<char>(0x80U | static_cast<unsigned char>(
                                          (code_point >> 6U) & 0x3FU)));
        output.push_back(
            static_cast<char>(0x80U | static_cast<unsigned char>(
                                          code_point & 0x3FU)));
        return;
    }
    output.push_back(
        static_cast<char>(0xF0U |
                          static_cast<unsigned char>(code_point >> 18U)));
    output.push_back(
        static_cast<char>(0x80U |
                          static_cast<unsigned char>((code_point >> 12U) & 0x3FU)));
    output.push_back(
        static_cast<char>(0x80U |
                          static_cast<unsigned char>((code_point >> 6U) & 0x3FU)));
    output.push_back(
        static_cast<char>(0x80U |
                          static_cast<unsigned char>(code_point & 0x3FU)));
}

bool DecodeUtf16Le(const std::uint8_t* data, std::size_t size,
                   std::string& output) {
    if ((size % 2U) != 0U) {
        return false;
    }
    output.clear();
    std::size_t offset = 0U;
    while (offset < size) {
        const std::uint16_t first =
            static_cast<std::uint16_t>(data[offset]) |
            static_cast<std::uint16_t>(
                static_cast<std::uint16_t>(data[offset + 1U]) << 8U);
        offset += 2U;
        std::uint32_t code_point = static_cast<std::uint32_t>(first);
        if (first >= 0xD800U && first <= 0xDBFFU) {
            if (offset + 2U > size) {
                return false;
            }
            const std::uint16_t second =
                static_cast<std::uint16_t>(data[offset]) |
                static_cast<std::uint16_t>(
                    static_cast<std::uint16_t>(data[offset + 1U]) << 8U);
            if (second < 0xDC00U || second > 0xDFFFU) {
                return false;
            }
            offset += 2U;
            code_point =
                0x10000U +
                ((static_cast<std::uint32_t>(first) - 0xD800U) << 10U) +
                (static_cast<std::uint32_t>(second) - 0xDC00U);
        } else if (first >= 0xDC00U && first <= 0xDFFFU) {
            return false;
        }
        if (code_point == 0U) {
            return false;
        }
        AppendUtf8(code_point, output);
    }
    return true;
}

std::string DecodeLatin1(const std::string& raw) {
    std::string output;
    output.reserve(raw.size());
    for (const char character : raw) {
        const unsigned char byte = static_cast<unsigned char>(character);
        if (byte < 0x80U) {
            output.push_back(static_cast<char>(byte));
        } else {
            AppendUtf8(static_cast<std::uint32_t>(byte), output);
        }
    }
    return output;
}

class LinkParser {
public:
    LinkParser(const std::uint8_t* data, std::size_t size)
        : data_(data), size_(size) {}

    ParsedShellLink Run() {
        ParsedShellLink link;
        ParseHeader(link);
        std::size_t position = kShellLinkHeaderSize;
        if ((link.header.link_flags & kHasLinkTargetIdList) != 0U) {
            ParseIdList(link, position);
        }
        if ((link.header.link_flags & kHasLinkInfo) != 0U) {
            ParseLinkInfo(link, position);
        }
        if ((link.header.link_flags & kHasName) != 0U) {
            ParseString(link, position, FieldKind::NameString);
        }
        if ((link.header.link_flags & kHasRelativePath) != 0U) {
            ParseString(link, position, FieldKind::RelativePathString);
        }
        if ((link.header.link_flags & kHasWorkingDir) != 0U) {
            ParseString(link, position, FieldKind::WorkingDirectoryString);
        }
        if ((link.header.link_flags & kHasArguments) != 0U) {
            ParseString(link, position, FieldKind::ArgumentsString);
        }
        if ((link.header.link_flags & kHasIconLocation) != 0U) {
            ParseString(link, position, FieldKind::IconLocationString);
        }
        ParseExtraData(link, position);
        return link;
    }

private:
    bool Has(std::size_t offset, std::size_t length) const noexcept {
        return offset <= size_ && length <= size_ - offset;
    }

    void Require(std::size_t offset, std::size_t length, ErrorCode code,
                 const char* field) const {
        if (!Has(offset, length)) {
            Fail(code, offset, field, "declared structure exceeds input");
        }
    }

    std::uint8_t ReadU8(std::size_t offset, ErrorCode code,
                        const char* field) const {
        Require(offset, 1U, code, field);
        return data_[offset];
    }

    std::uint16_t ReadU16(std::size_t offset, ErrorCode code,
                          const char* field) const {
        Require(offset, 2U, code, field);
        return static_cast<std::uint16_t>(data_[offset]) |
               static_cast<std::uint16_t>(
                   static_cast<std::uint16_t>(data_[offset + 1U]) << 8U);
    }

    std::uint32_t ReadU32(std::size_t offset, ErrorCode code,
                          const char* field) const {
        Require(offset, 4U, code, field);
        return static_cast<std::uint32_t>(data_[offset]) |
               (static_cast<std::uint32_t>(data_[offset + 1U]) << 8U) |
               (static_cast<std::uint32_t>(data_[offset + 2U]) << 16U) |
               (static_cast<std::uint32_t>(data_[offset + 3U]) << 24U);
    }

    std::uint64_t ReadU64(std::size_t offset, ErrorCode code,
                          const char* field) const {
        Require(offset, 8U, code, field);
        std::uint64_t value = 0U;
        for (std::size_t index = 0U; index < 8U; ++index) {
            value |= static_cast<std::uint64_t>(data_[offset + index])
                     << static_cast<unsigned int>(index * 8U);
        }
        return value;
    }

    void ParseHeader(ParsedShellLink& link) const {
        if (data_ == nullptr && size_ > 0U) {
            Fail(ErrorCode::TruncatedHeader, 0U, "ShellLinkHeader",
                 "input pointer is null");
        }
        if (size_ < kShellLinkHeaderSize) {
            Fail(ErrorCode::TruncatedHeader, 0U, "ShellLinkHeader",
                 "input is shorter than 76 bytes");
        }
        ShellLinkHeader& header = link.header;
        header.header_size =
            ReadU32(0U, ErrorCode::TruncatedHeader, "HeaderSize");
        std::copy(data_ + 4U, data_ + 20U, header.link_clsid.begin());
        header.link_flags =
            ReadU32(20U, ErrorCode::TruncatedHeader, "LinkFlags");
        header.file_attributes =
            ReadU32(24U, ErrorCode::TruncatedHeader, "FileAttributes");
        header.creation_time =
            ReadU64(28U, ErrorCode::TruncatedHeader, "CreationTime");
        header.access_time =
            ReadU64(36U, ErrorCode::TruncatedHeader, "AccessTime");
        header.write_time =
            ReadU64(44U, ErrorCode::TruncatedHeader, "WriteTime");
        header.file_size =
            ReadU32(52U, ErrorCode::TruncatedHeader, "FileSize");
        header.icon_index = static_cast<std::int32_t>(
            ReadU32(56U, ErrorCode::TruncatedHeader, "IconIndex"));
        header.show_command =
            ReadU32(60U, ErrorCode::TruncatedHeader, "ShowCommand");
        header.hot_key =
            ReadU16(64U, ErrorCode::TruncatedHeader, "HotKey");
        header.reserved1 =
            ReadU16(66U, ErrorCode::TruncatedHeader, "Reserved1");
        header.reserved2 =
            ReadU32(68U, ErrorCode::TruncatedHeader, "Reserved2");
        header.reserved3 =
            ReadU32(72U, ErrorCode::TruncatedHeader, "Reserved3");

        if (header.header_size != kShellLinkHeaderSize) {
            Fail(ErrorCode::InvalidHeaderSize, 0U, "HeaderSize",
                 "HeaderSize must be 0x0000004C");
        }
        if (header.link_clsid != kShellLinkClsid) {
            Fail(ErrorCode::InvalidClsid, 4U, "LinkCLSID",
                 "LinkCLSID is not {00021401-0000-0000-C000-000000000046}");
        }
        if ((header.link_flags & ~kSupportedLinkFlags) != 0U) {
            Fail(ErrorCode::InvalidLinkFlags, 20U, "LinkFlags",
                 "LinkFlags contains reserved or undefined bits");
        }
        if ((header.file_attributes & ~kSupportedFileAttributes) != 0U) {
            Fail(ErrorCode::InvalidFileAttributes, 24U, "FileAttributes",
                 "FileAttributes contains reserved or undefined bits");
        }
        if (header.show_command != 1U && header.show_command != 3U &&
            header.show_command != 7U) {
            Fail(ErrorCode::InvalidShowCommand, 60U, "ShowCommand",
                 "ShowCommand must be 1, 3, or 7");
        }
        if (header.reserved1 != 0U) {
            Fail(ErrorCode::NonZeroReservedField, 66U, "Reserved1",
                 "Reserved1 must be zero");
        }
        if (header.reserved2 != 0U) {
            Fail(ErrorCode::NonZeroReservedField, 68U, "Reserved2",
                 "Reserved2 must be zero");
        }
        if (header.reserved3 != 0U) {
            Fail(ErrorCode::NonZeroReservedField, 72U, "Reserved3",
                 "Reserved3 must be zero");
        }
    }

    void ParseIdList(ParsedShellLink& link, std::size_t& position) const {
        Require(position, 2U, ErrorCode::TruncatedIdList, "IDListSize");
        const std::uint16_t id_list_size =
            ReadU16(position, ErrorCode::TruncatedIdList, "IDListSize");
        if (id_list_size < 2U) {
            Fail(ErrorCode::InvalidIdListSize, position, "IDListSize",
                 "IDListSize must include a two-byte terminal");
        }
        const std::size_t list_start = position + 2U;
        if (static_cast<std::size_t>(id_list_size) > size_ - list_start) {
            Fail(ErrorCode::TruncatedIdList, position, "IDListSize",
                 "IDListSize exceeds the remaining input");
        }
        const std::size_t list_end =
            list_start + static_cast<std::size_t>(id_list_size);
        LinkTargetIdList list;
        list.id_list_size = id_list_size;
        list.offset = position;

        std::size_t cursor = list_start;
        bool terminated = false;
        while (cursor < list_end) {
            if (list_end - cursor < 2U) {
                Fail(ErrorCode::IdListOutOfBounds, cursor, "ItemIDSize",
                     "truncated ItemID size");
            }
            const std::uint16_t item_size =
                ReadU16(cursor, ErrorCode::IdListOutOfBounds, "ItemIDSize");
            if (item_size == 0U) {
                if (cursor + 2U != list_end) {
                    Fail(ErrorCode::IdListSizeMismatch, cursor, "ItemID",
                         "bytes remain after the ItemID terminal");
                }
                cursor += 2U;
                terminated = true;
                break;
            }
            if (item_size < 2U) {
                Fail(ErrorCode::InvalidItemIdSize, cursor, "ItemIDSize",
                     "ItemIDSize must be at least two");
            }
            if (static_cast<std::size_t>(item_size) > list_end - cursor) {
                Fail(ErrorCode::IdListOutOfBounds, cursor, "ItemIDSize",
                     "ItemID exceeds IDListSize");
            }
            ItemId item;
            item.item_id_size = item_size;
            item.offset = cursor;
            const std::size_t content_size =
                static_cast<std::size_t>(item_size) - 2U;
            item.data.assign(data_ + cursor + 2U,
                             data_ + cursor + 2U + content_size);
            list.items.push_back(std::move(item));
            cursor += static_cast<std::size_t>(item_size);
        }
        if (!terminated) {
            Fail(ErrorCode::MissingIdListTerminator, cursor, "ItemID",
                 "IDList does not contain a terminal ItemID");
        }
        if (cursor != list_end) {
            Fail(ErrorCode::IdListSizeMismatch, cursor, "IDListSize",
                 "ItemIDs do not exactly consume IDListSize");
        }
        link.id_list = std::move(list);
        position = list_end;
    }

    DecodedString ParseAnsiTerminated(std::size_t offset,
                                      std::size_t limit,
                                      FieldKind field) const {
        if (offset >= limit) {
            Fail(ErrorCode::StringMissingTerminator, offset,
                 ToString(field), "string offset is outside its container");
        }
        std::size_t cursor = offset;
        while (cursor < limit && data_[cursor] != 0U) {
            ++cursor;
        }
        if (cursor == limit) {
            Fail(ErrorCode::StringMissingTerminator, offset, ToString(field),
                 "ANSI string is not NUL-terminated");
        }
        DecodedString result;
        result.raw.assign(reinterpret_cast<const char*>(data_ + offset),
                          cursor - offset);
        result.utf8 = DecodeLatin1(result.raw);
        result.unicode = false;
        result.offset = offset;
        return result;
    }

    DecodedString ParseUtf16Terminated(std::size_t offset,
                                       std::size_t limit,
                                       FieldKind field) const {
        if (offset >= limit || (limit - offset) < 2U) {
            Fail(ErrorCode::StringMissingTerminator, offset,
                 ToString(field), "UTF-16 string offset is outside its container");
        }
        std::size_t cursor = offset;
        bool terminated = false;
        while (cursor + 2U <= limit) {
            const std::uint16_t code_unit =
                static_cast<std::uint16_t>(data_[cursor]) |
                static_cast<std::uint16_t>(
                    static_cast<std::uint16_t>(data_[cursor + 1U]) << 8U);
            if (code_unit == 0U) {
                terminated = true;
                break;
            }
            cursor += 2U;
        }
        if (!terminated) {
            Fail(ErrorCode::StringMissingTerminator, offset, ToString(field),
                 "UTF-16 string is not NUL-terminated");
        }
        DecodedString result;
        const std::size_t content_size = cursor - offset;
        result.raw.assign(reinterpret_cast<const char*>(data_ + offset),
                          content_size);
        if (!DecodeUtf16Le(data_ + offset, content_size, result.utf8)) {
            Fail(ErrorCode::InvalidUtf16, offset, ToString(field),
                 "UTF-16 string contains invalid surrogate data");
        }
        result.unicode = true;
        result.offset = offset;
        return result;
    }

    DecodedString ParseAnsiFixed(std::size_t offset, std::size_t length,
                                 FieldKind field) const {
        Require(offset, length, ErrorCode::TruncatedExtraData, ToString(field));
        std::size_t cursor = 0U;
        while (cursor < length && data_[offset + cursor] != 0U) {
            ++cursor;
        }
        if (cursor == length) {
            Fail(ErrorCode::StringMissingTerminator, offset, ToString(field),
                 "fixed ANSI buffer is not NUL-terminated");
        }
        DecodedString result;
        result.raw.assign(reinterpret_cast<const char*>(data_ + offset),
                          cursor);
        result.utf8 = DecodeLatin1(result.raw);
        result.unicode = false;
        result.offset = offset;
        return result;
    }

    DecodedString ParseUtf16Fixed(std::size_t offset, std::size_t length,
                                  FieldKind field) const {
        Require(offset, length, ErrorCode::TruncatedExtraData, ToString(field));
        std::size_t cursor = 0U;
        bool terminated = false;
        while (cursor + 2U <= length) {
            const std::uint16_t code_unit =
                static_cast<std::uint16_t>(data_[offset + cursor]) |
                static_cast<std::uint16_t>(
                    static_cast<std::uint16_t>(data_[offset + cursor + 1U])
                    << 8U);
            if (code_unit == 0U) {
                terminated = true;
                break;
            }
            cursor += 2U;
        }
        if (!terminated) {
            Fail(ErrorCode::StringMissingTerminator, offset, ToString(field),
                 "fixed UTF-16 buffer is not NUL-terminated");
        }
        DecodedString result;
        result.raw.assign(reinterpret_cast<const char*>(data_ + offset),
                          cursor);
        if (!DecodeUtf16Le(data_ + offset, cursor, result.utf8)) {
            Fail(ErrorCode::InvalidUtf16, offset, ToString(field),
                 "UTF-16 string contains invalid surrogate data");
        }
        result.unicode = true;
        result.offset = offset;
        return result;
    }

    void ValidateLinkInfoOffset(std::uint32_t relative_offset,
                                std::uint32_t header_size,
                                std::uint32_t link_info_size,
                                std::size_t absolute_field_offset,
                                const char* field, bool required) const {
        if (relative_offset == 0U) {
            if (required) {
                Fail(ErrorCode::LinkInfoOffsetOutOfBounds,
                     absolute_field_offset, field,
                     "required LinkInfo offset is zero");
            }
            return;
        }
        if (relative_offset < header_size ||
            relative_offset >= link_info_size) {
            Fail(ErrorCode::LinkInfoOffsetOutOfBounds, absolute_field_offset,
                 field, "LinkInfo offset is outside LinkInfoSize");
        }
    }

    VolumeId ParseVolumeId(std::size_t volume_offset,
                           std::size_t link_info_end) const {
        Require(volume_offset, 4U, ErrorCode::InvalidVolumeId,
                "VolumeIDSize");
        const std::uint32_t volume_size =
            ReadU32(volume_offset, ErrorCode::InvalidVolumeId,
                    "VolumeIDSize");
        if (volume_size < 0x10U ||
            static_cast<std::size_t>(volume_size) >
                link_info_end - volume_offset) {
            Fail(ErrorCode::InvalidVolumeId, volume_offset, "VolumeIDSize",
                 "VolumeIDSize is invalid or exceeds LinkInfoSize");
        }
        VolumeId volume;
        volume.volume_id_size = volume_size;
        volume.drive_type =
            ReadU32(volume_offset + 4U, ErrorCode::InvalidVolumeId,
                    "DriveType");
        volume.drive_serial_number =
            ReadU32(volume_offset + 8U, ErrorCode::InvalidVolumeId,
                    "DriveSerialNumber");
        const std::uint32_t label_offset =
            ReadU32(volume_offset + 12U, ErrorCode::InvalidVolumeId,
                    "VolumeLabelOffset");
        const std::size_t volume_end =
            volume_offset + static_cast<std::size_t>(volume_size);
        if (label_offset == 0x14U) {
            if (volume_size < 0x14U) {
                Fail(ErrorCode::InvalidVolumeId, volume_offset,
                     "VolumeIDSize",
                     "Unicode VolumeLabel requires at least 0x14 bytes");
            }
            const std::uint32_t unicode_offset =
                ReadU32(volume_offset + 16U, ErrorCode::InvalidVolumeId,
                        "VolumeLabelOffsetUnicode");
            if (unicode_offset < 0x14U ||
                unicode_offset >= volume_size) {
                Fail(ErrorCode::InvalidVolumeId, volume_offset + 16U,
                     "VolumeLabelOffsetUnicode",
                     "Unicode volume label offset is out of bounds");
            }
            volume.label_unicode = ParseUtf16Terminated(
                volume_offset + static_cast<std::size_t>(unicode_offset),
                volume_end, FieldKind::VolumeId);
        } else if (label_offset != 0U) {
            if (label_offset < 0x10U || label_offset >= volume_size) {
                Fail(ErrorCode::InvalidVolumeId, volume_offset + 12U,
                     "VolumeLabelOffset",
                     "volume label offset is out of bounds");
            }
            volume.label_ansi = ParseAnsiTerminated(
                volume_offset + static_cast<std::size_t>(label_offset),
                volume_end, FieldKind::VolumeId);
        }
        return volume;
    }

    CommonNetworkRelativeLink ParseNetworkLink(
        std::size_t link_offset, std::size_t link_info_end) const {
        Require(link_offset, 4U, ErrorCode::InvalidNetworkLink,
                "CommonNetworkRelativeLinkSize");
        const std::uint32_t link_size =
            ReadU32(link_offset, ErrorCode::InvalidNetworkLink,
                    "CommonNetworkRelativeLinkSize");
        if (link_size < 0x14U ||
            static_cast<std::size_t>(link_size) >
                link_info_end - link_offset) {
            Fail(ErrorCode::InvalidNetworkLink, link_offset,
                 "CommonNetworkRelativeLinkSize",
                 "CommonNetworkRelativeLinkSize is invalid");
        }
        CommonNetworkRelativeLink result;
        result.link_size = link_size;
        result.flags =
            ReadU32(link_offset + 4U, ErrorCode::InvalidNetworkLink,
                    "CommonNetworkRelativeLinkFlags");
        if ((result.flags & ~0x00000003U) != 0U) {
            Fail(ErrorCode::InvalidNetworkLink, link_offset + 4U,
                 "CommonNetworkRelativeLinkFlags",
                 "network-link flags contain reserved bits");
        }
        const std::uint32_t net_name_offset =
            ReadU32(link_offset + 8U, ErrorCode::InvalidNetworkLink,
                    "NetNameOffset");
        const std::uint32_t device_name_offset =
            ReadU32(link_offset + 12U, ErrorCode::InvalidNetworkLink,
                    "DeviceNameOffset");
        result.network_provider_type =
            ReadU32(link_offset + 16U, ErrorCode::InvalidNetworkLink,
                    "NetworkProviderType");
        const std::size_t link_end =
            link_offset + static_cast<std::size_t>(link_size);
        if (net_name_offset < 0x14U || net_name_offset >= link_size) {
            Fail(ErrorCode::InvalidNetworkLink, link_offset + 8U,
                 "NetNameOffset", "NetNameOffset is out of bounds");
        }
        result.net_name_ansi = ParseAnsiTerminated(
            link_offset + static_cast<std::size_t>(net_name_offset), link_end,
            FieldKind::CommonNetName);

        if (net_name_offset > 0x14U) {
            if (link_size < 0x18U) {
                Fail(ErrorCode::InvalidNetworkLink, link_offset,
                     "CommonNetworkRelativeLinkSize",
                     "Unicode NetName offset field is truncated");
            }
            const std::uint32_t unicode_net_name_offset =
                ReadU32(link_offset + 20U, ErrorCode::InvalidNetworkLink,
                        "NetNameOffsetUnicode");
            if (unicode_net_name_offset != 0U) {
                if (unicode_net_name_offset < 0x18U ||
                    unicode_net_name_offset >= link_size) {
                    Fail(ErrorCode::InvalidNetworkLink, link_offset + 20U,
                         "NetNameOffsetUnicode",
                         "Unicode NetName offset is out of bounds");
                }
                result.net_name_unicode = ParseUtf16Terminated(
                    link_offset +
                        static_cast<std::size_t>(unicode_net_name_offset),
                    link_end, FieldKind::CommonNetName);
            }
        }
        if (device_name_offset != 0U) {
            if (device_name_offset < 0x14U ||
                device_name_offset >= link_size) {
                Fail(ErrorCode::InvalidNetworkLink, link_offset + 12U,
                     "DeviceNameOffset",
                     "DeviceNameOffset is out of bounds");
            }
            result.device_name_ansi = ParseAnsiTerminated(
                link_offset + static_cast<std::size_t>(device_name_offset),
                link_end, FieldKind::CommonDeviceName);
            if (device_name_offset > 0x1CU) {
                if (link_size < 0x1CU) {
                    Fail(ErrorCode::InvalidNetworkLink, link_offset,
                         "CommonNetworkRelativeLinkSize",
                         "Unicode DeviceName offset field is truncated");
                }
                const std::uint32_t unicode_device_name_offset =
                    ReadU32(link_offset + 24U, ErrorCode::InvalidNetworkLink,
                            "DeviceNameOffsetUnicode");
                if (unicode_device_name_offset != 0U) {
                    if (unicode_device_name_offset < 0x1CU ||
                        unicode_device_name_offset >= link_size) {
                        Fail(ErrorCode::InvalidNetworkLink,
                             link_offset + 24U,
                             "DeviceNameOffsetUnicode",
                             "Unicode DeviceName offset is out of bounds");
                    }
                    result.device_name_unicode = ParseUtf16Terminated(
                        link_offset +
                            static_cast<std::size_t>(
                                unicode_device_name_offset),
                        link_end, FieldKind::CommonDeviceName);
                }
            }
        }
        return result;
    }

    void ParseLinkInfo(ParsedShellLink& link,
                       std::size_t& position) const {
        Require(position, 4U, ErrorCode::TruncatedLinkInfo, "LinkInfoSize");
        const std::uint32_t link_info_size =
            ReadU32(position, ErrorCode::TruncatedLinkInfo, "LinkInfoSize");
        if (link_info_size < 0x1CU ||
            static_cast<std::size_t>(link_info_size) > size_ - position) {
            Fail(ErrorCode::InvalidLinkInfoSize, position, "LinkInfoSize",
                 "LinkInfoSize is invalid or exceeds the input");
        }
        const std::size_t link_info_end =
            position + static_cast<std::size_t>(link_info_size);
        const std::uint32_t header_size =
            ReadU32(position + 4U, ErrorCode::InvalidLinkInfoHeaderSize,
                    "LinkInfoHeaderSize");
        if (header_size < 0x1CU || header_size > link_info_size ||
            (header_size != 0x1CU && header_size < 0x24U)) {
            Fail(ErrorCode::InvalidLinkInfoHeaderSize, position + 4U,
                 "LinkInfoHeaderSize",
                 "LinkInfoHeaderSize must be 0x1C or at least 0x24");
        }
        const std::uint32_t flags =
            ReadU32(position + 8U, ErrorCode::InvalidLinkInfoFlags,
                    "LinkInfoFlags");
        if ((flags & ~0x00000003U) != 0U) {
            Fail(ErrorCode::InvalidLinkInfoFlags, position + 8U,
                 "LinkInfoFlags", "LinkInfoFlags contains reserved bits");
        }
        const std::uint32_t volume_offset =
            ReadU32(position + 12U, ErrorCode::TruncatedLinkInfo,
                    "VolumeIDOffset");
        const std::uint32_t local_path_offset =
            ReadU32(position + 16U, ErrorCode::TruncatedLinkInfo,
                    "LocalBasePathOffset");
        const std::uint32_t network_offset =
            ReadU32(position + 20U, ErrorCode::TruncatedLinkInfo,
                    "CommonNetworkRelativeLinkOffset");
        const std::uint32_t suffix_offset =
            ReadU32(position + 24U, ErrorCode::TruncatedLinkInfo,
                    "CommonPathSuffixOffset");
        const bool has_volume =
            (flags & kVolumeIdAndLocalBasePath) != 0U;
        const bool has_network =
            (flags & kCommonNetworkRelativeLinkAndPathSuffix) != 0U;
        if (!has_volume &&
            (volume_offset != 0U || local_path_offset != 0U)) {
            Fail(ErrorCode::InvalidLinkInfoFlags, position + 8U,
                 "LinkInfoFlags",
                 "VolumeID and LocalBasePath offsets must be zero when the "
                 "corresponding flag is clear");
        }
        if (!has_network &&
            (network_offset != 0U || suffix_offset != 0U)) {
            Fail(ErrorCode::InvalidLinkInfoFlags, position + 8U,
                 "LinkInfoFlags",
                 "network-link and CommonPathSuffix offsets must be zero "
                 "when the corresponding flag is clear");
        }

        ValidateLinkInfoOffset(volume_offset, header_size, link_info_size,
                               position + 12U, "VolumeIDOffset", has_volume);
        ValidateLinkInfoOffset(local_path_offset, header_size,
                               link_info_size, position + 16U,
                               "LocalBasePathOffset", has_volume);
        ValidateLinkInfoOffset(network_offset, header_size, link_info_size,
                               position + 20U,
                               "CommonNetworkRelativeLinkOffset",
                               has_network);
        ValidateLinkInfoOffset(suffix_offset, header_size, link_info_size,
                               position + 24U,
                               "CommonPathSuffixOffset", has_network);

        std::uint32_t local_path_unicode_offset = 0U;
        std::uint32_t suffix_unicode_offset = 0U;
        if (header_size >= 0x24U) {
            local_path_unicode_offset =
                ReadU32(position + 28U, ErrorCode::InvalidLinkInfoHeaderSize,
                        "LocalBasePathOffsetUnicode");
            suffix_unicode_offset =
                ReadU32(position + 32U, ErrorCode::InvalidLinkInfoHeaderSize,
                        "CommonPathSuffixOffsetUnicode");
            ValidateLinkInfoOffset(local_path_unicode_offset, header_size,
                                   link_info_size, position + 28U,
                                   "LocalBasePathOffsetUnicode", false);
            ValidateLinkInfoOffset(suffix_unicode_offset, header_size,
                                   link_info_size, position + 32U,
                                   "CommonPathSuffixOffsetUnicode", false);
        }

        LinkInfo info;
        info.link_info_size = link_info_size;
        info.link_info_header_size = header_size;
        info.flags = flags;

        if (has_volume) {
            info.volume_id = ParseVolumeId(
                position + static_cast<std::size_t>(volume_offset),
                link_info_end);
            info.local_base_path_ansi = ParseAnsiTerminated(
                position + static_cast<std::size_t>(local_path_offset),
                link_info_end, FieldKind::LinkInfoLocalBasePath);
            if (local_path_unicode_offset != 0U) {
                info.local_base_path_unicode = ParseUtf16Terminated(
                    position +
                        static_cast<std::size_t>(local_path_unicode_offset),
                    link_info_end, FieldKind::LinkInfoLocalBasePath);
            }
        }
        if (has_network) {
            info.network_link = ParseNetworkLink(
                position + static_cast<std::size_t>(network_offset),
                link_info_end);
            info.common_path_suffix_ansi = ParseAnsiTerminated(
                position + static_cast<std::size_t>(suffix_offset),
                link_info_end, FieldKind::LinkInfoCommonPathSuffix);
            if (suffix_unicode_offset != 0U) {
                info.common_path_suffix_unicode = ParseUtf16Terminated(
                    position +
                        static_cast<std::size_t>(suffix_unicode_offset),
                    link_info_end, FieldKind::LinkInfoCommonPathSuffix);
            }
        }
        link.link_info = std::move(info);
        position = link_info_end;
    }

    void ParseString(ParsedShellLink& link, std::size_t& position,
                     FieldKind field) const {
        const bool unicode =
            (link.header.link_flags & kIsUnicode) != 0U;
        const std::size_t unit_size = unicode ? 2U : 1U;
        Require(position, 2U, ErrorCode::TruncatedString, "Count");
        const std::uint16_t count =
            ReadU16(position, ErrorCode::TruncatedString, "Count");
        const std::size_t data_offset = position + 2U;
        const std::size_t remaining = size_ - data_offset;
        if (static_cast<std::size_t>(count) > remaining / unit_size) {
            Fail(ErrorCode::TruncatedString, position, "Count",
                 "StringData Count exceeds the remaining input");
        }
        const std::size_t content_size =
            static_cast<std::size_t>(count) * unit_size;
        const std::size_t data_end = data_offset + content_size;

        DecodedString decoded;
        decoded.unicode = unicode;
        decoded.offset = data_offset;
        if (unicode) {
            for (std::size_t cursor = data_offset; cursor + 2U <= data_end;
                 cursor += 2U) {
                if (data_[cursor] == 0U && data_[cursor + 1U] == 0U) {
                    Fail(ErrorCode::StringEmbeddedNul, cursor,
                         ToString(field),
                         "UTF-16 StringData contains an embedded NUL");
                }
            }
            const std::size_t raw_size = content_size;
            decoded.raw.assign(
                reinterpret_cast<const char*>(data_ + data_offset), raw_size);
            if (!DecodeUtf16Le(data_ + data_offset, raw_size,
                               decoded.utf8)) {
                Fail(ErrorCode::InvalidUtf16, data_offset, ToString(field),
                     "UTF-16 StringData contains invalid surrogate data");
            }
        } else {
            for (std::size_t cursor = data_offset; cursor < data_end;
                 ++cursor) {
                if (data_[cursor] == 0U) {
                    Fail(ErrorCode::StringEmbeddedNul, cursor,
                         ToString(field),
                         "ANSI StringData contains an embedded NUL");
                }
            }
            const std::size_t raw_size = content_size;
            decoded.raw.assign(
                reinterpret_cast<const char*>(data_ + data_offset), raw_size);
            decoded.utf8 = DecodeLatin1(decoded.raw);
        }

        StringData string_data;
        string_data.field = field;
        string_data.character_count = count;
        string_data.unicode = unicode;
        string_data.offset = position;
        string_data.value = std::move(decoded);
        link.strings.push_back(std::move(string_data));
        position = data_end;
    }

    void ParseExtraData(ParsedShellLink& link,
                        std::size_t& position) const {
        ExtraData extra;
        while (position < size_) {
            Require(position, 4U, ErrorCode::TruncatedExtraData,
                    "ExtraData.BlockSize");
            const std::uint32_t block_size =
                ReadU32(position, ErrorCode::TruncatedExtraData,
                        "ExtraData.BlockSize");
            if (block_size < 4U) {
                extra.has_terminator = true;
                extra.terminator_value = block_size;
                extra.terminator_offset = position;
                extra.trailing_offset = position + 4U;
                extra.trailing_size = size_ - extra.trailing_offset;
                position = size_;
                break;
            }
            if (block_size < 8U) {
                Fail(ErrorCode::InvalidExtraDataBlockSize, position,
                     "ExtraData.BlockSize",
                     "ExtraData block must contain BlockSize and BlockSignature");
            }
            if (static_cast<std::size_t>(block_size) > size_ - position) {
                Fail(ErrorCode::TruncatedExtraData, position,
                     "ExtraData.BlockSize",
                     "ExtraData block exceeds the input");
            }
            const std::size_t block_end =
                position + static_cast<std::size_t>(block_size);
            ExtraDataBlock block;
            block.block_size = block_size;
            block.offset = position;
            block.signature =
                ReadU32(position + 4U, ErrorCode::TruncatedExtraData,
                        "ExtraData.BlockSignature");
            block.payload.assign(data_ + position + 8U, data_ + block_end);

            switch (block.signature) {
                case kEnvironmentVariableDataBlock:
                case kIconEnvironmentDataBlock: {
                    const bool is_icon =
                        block.signature == kIconEnvironmentDataBlock;
                    block.kind = is_icon
                                     ? ExtraBlockKind::IconEnvironment
                                     : ExtraBlockKind::EnvironmentVariable;
                    if (block_size < kEnvironmentBlockSize) {
                        Fail(ErrorCode::InvalidExtraDataBlockSize, position,
                             is_icon ? "IconEnvironmentDataBlock"
                                     : "EnvironmentVariableDataBlock",
                             "environment block is shorter than 0x314 bytes");
                    }
                    EnvironmentDataBlock environment;
                    environment.target_ansi = ParseAnsiFixed(
                        position + 8U, 260U,
                        is_icon ? FieldKind::IconEnvironmentTargetAnsi
                                : FieldKind::EnvironmentTargetAnsi);
                    environment.target_unicode = ParseUtf16Fixed(
                        position + 268U, 520U,
                        is_icon ? FieldKind::IconEnvironmentTargetUnicode
                                : FieldKind::EnvironmentTargetUnicode);
                    block.environment = std::move(environment);
                    break;
                }
                case kTrackerDataBlock: {
                    block.kind = ExtraBlockKind::Tracker;
                    if (block_size < kTrackerBlockSize) {
                        Fail(ErrorCode::InvalidExtraDataBlockSize, position,
                             "TrackerDataBlock",
                             "TrackerDataBlock is shorter than 0x60 bytes");
                    }
                    TrackerDataBlock tracker;
                    tracker.length =
                        ReadU32(position + 8U,
                                ErrorCode::TruncatedExtraData,
                                "TrackerDataBlock.Length");
                    tracker.version =
                        ReadU32(position + 12U,
                                ErrorCode::TruncatedExtraData,
                                "TrackerDataBlock.Version");
                    std::copy(data_ + position + 16U,
                              data_ + position + 32U,
                              tracker.machine_id.begin());
                    tracker.machine_id_name =
                        ParseAnsiFixed(position + 16U, 16U,
                                       FieldKind::TrackerMachineId)
                            .utf8;
                    tracker.droid.assign(data_ + position + 32U,
                                         data_ + position + 64U);
                    tracker.droid_birth.assign(data_ + position + 64U,
                                               data_ + position + 96U);
                    block.tracker = std::move(tracker);
                    break;
                }
                case kPropertyStoreDataBlock:
                    block.kind = ExtraBlockKind::PropertyStore;
                    break;
                default:
                    block.kind = ExtraBlockKind::Unknown;
                    break;
            }

            extra.blocks.push_back(std::move(block));
            position = block_end;
            if (position == size_) {
                Fail(ErrorCode::MissingExtraDataTerminator, position,
                     "ExtraData",
                     "ExtraData blocks are not followed by a terminator");
            }
        }
        link.extra_data = std::move(extra);
    }

    const std::uint8_t* data_;
    std::size_t size_;
};

struct AuditField {
    FieldKind kind{FieldKind::None};
    const DecodedString* value{nullptr};
};

void AddFinding(AuditReport& report, FindingCode code, Severity severity,
                FieldKind field, std::size_t offset, std::size_t length,
                std::string detail) {
    report.findings.push_back(
        Finding{code, severity, field, offset, length, std::move(detail)});
}

void AuditFieldPolicy(AuditReport& report, const AuditField& field) {
    if (field.value == nullptr) {
        return;
    }
    const std::string& text = field.value->utf8;
    if (text.empty()) {
        return;
    }
    const std::string lowered = AsciiLower(text);
    if (IsUncTarget(text)) {
        AddFinding(report, FindingCode::RemoteUncTarget, Severity::High,
                   field.kind, field.value->offset,
                   field.value->raw.size(),
                   std::string("remote UNC target in ") +
                       ToString(field.kind));
    } else if (IsRemoteUrl(lowered)) {
        AddFinding(report, FindingCode::RemoteUrlTarget, Severity::High,
                   field.kind, field.value->offset,
                   field.value->raw.size(),
                   std::string("remote HTTP/WebDAV URL in ") +
                       ToString(field.kind));
    }
    if (ContainsInterpreter(lowered)) {
        AddFinding(report, FindingCode::InterpreterInvocation,
                   Severity::High, field.kind, field.value->offset,
                   field.value->raw.size(),
                   std::string("suspicious interpreter invocation in ") +
                       ToString(field.kind));
    }
}

void AuditArgumentsPadding(AuditReport& report, const StringData& string_data,
                           std::size_t threshold) {
    if (string_data.field != FieldKind::ArgumentsString) {
        return;
    }
    const std::size_t unit_size = string_data.unicode ? 2U : 1U;
    const std::string& raw = string_data.value.raw;
    if (raw.size() < unit_size) {
        return;
    }
    const std::size_t effective_threshold = threshold == 0U ? 1U : threshold;
    std::size_t run_start = 0U;
    std::size_t run_length = 0U;
    bool have_run = false;
    std::size_t cursor = 0U;
    while (cursor + unit_size <= raw.size()) {
        bool whitespace = false;
        if (string_data.unicode) {
            const std::uint16_t code_unit =
                static_cast<std::uint16_t>(raw[cursor]) |
                static_cast<std::uint16_t>(
                    static_cast<std::uint16_t>(raw[cursor + 1U]) << 8U);
            whitespace = code_unit <= 0x7FU &&
                         IsAsciiWhitespace(
                             static_cast<unsigned char>(code_unit));
        } else {
            whitespace = IsAsciiWhitespace(
                static_cast<unsigned char>(raw[cursor]));
        }
        if (whitespace) {
            if (!have_run) {
                run_start = cursor;
                have_run = true;
            }
            ++run_length;
        } else if (have_run) {
            if (run_length >= effective_threshold) {
                AddFinding(
                    report, FindingCode::WhitespacePadding, Severity::High,
                    FieldKind::ArgumentsString,
                    string_data.value.offset + run_start,
                    run_length * unit_size,
                    "arguments contain a long whitespace run that can hide a "
                    "payload after UI truncation");
            }
            have_run = false;
            run_length = 0U;
        }
        cursor += unit_size;
    }
    if (have_run && run_length >= effective_threshold) {
        AddFinding(
            report, FindingCode::WhitespacePadding, Severity::High,
            FieldKind::ArgumentsString,
            string_data.value.offset + run_start, run_length * unit_size,
            "arguments contain a long whitespace run that can hide a payload "
            "after UI truncation");
    }
}

void AuditExtraDataConsistency(AuditReport& report,
                               const ParsedShellLink& link) {
    std::vector<AuditField> comparison_fields;
    if (link.link_info.has_value()) {
        const LinkInfo& info = *link.link_info;
        if (info.local_base_path() != nullptr) {
            comparison_fields.push_back(
                AuditField{FieldKind::LinkInfoLocalBasePath,
                           info.local_base_path()});
        }
        if (info.common_path_suffix() != nullptr) {
            comparison_fields.push_back(
                AuditField{FieldKind::LinkInfoCommonPathSuffix,
                           info.common_path_suffix()});
        }
        if (info.network_link.has_value()) {
            const DecodedString* net_name = info.network_link->net_name();
            if (net_name != nullptr) {
                comparison_fields.push_back(
                    AuditField{FieldKind::CommonNetName, net_name});
            }
        }
    }
    for (const StringData& string_data : link.strings) {
        if (string_data.field == FieldKind::RelativePathString ||
            string_data.field == FieldKind::WorkingDirectoryString ||
            string_data.field == FieldKind::IconLocationString) {
            comparison_fields.push_back(
                AuditField{string_data.field, &string_data.value});
        }
    }

    for (const ExtraDataBlock& block : link.extra_data.blocks) {
        if (!block.environment.has_value()) {
            continue;
        }
        const EnvironmentDataBlock& environment = *block.environment;
        const DecodedString& ansi = environment.target_ansi;
        const DecodedString& unicode = environment.target_unicode;
        const bool is_icon =
            block.kind == ExtraBlockKind::IconEnvironment;
        const FieldKind ansi_field =
            is_icon ? FieldKind::IconEnvironmentTargetAnsi
                    : FieldKind::EnvironmentTargetAnsi;
        const FieldKind unicode_field =
            is_icon ? FieldKind::IconEnvironmentTargetUnicode
                    : FieldKind::EnvironmentTargetUnicode;
        const bool ansi_suspicious = IsSuspiciousTarget(ansi.utf8);
        const bool unicode_suspicious = IsSuspiciousTarget(unicode.utf8);

        if (!ansi.utf8.empty() && !unicode.utf8.empty() &&
            !PathsEquivalent(ansi.utf8, unicode.utf8)) {
            AddFinding(
                report, FindingCode::ExtraTargetEncodingMismatch,
                Severity::High, unicode_field, unicode.offset,
                unicode.raw.size(),
                "EnvironmentVariableDataBlock ANSI and Unicode targets "
                "disagree");
        }

        bool deception_reported = false;
        const DecodedString* suspicious = nullptr;
        const DecodedString* alternate = nullptr;
        if (unicode_suspicious) {
            suspicious = &unicode;
            alternate = &ansi;
        } else if (ansi_suspicious) {
            suspicious = &ansi;
            alternate = &unicode;
        }
        if (suspicious == nullptr) {
            continue;
        }
        const FieldKind suspicious_field =
            suspicious == &unicode ? unicode_field : ansi_field;
        if (!alternate->utf8.empty() &&
            !PathsEquivalent(suspicious->utf8, alternate->utf8)) {
            AddFinding(
                report, FindingCode::DoubleSidedDeception, Severity::Critical,
                suspicious_field,
                suspicious->offset, suspicious->raw.size(),
                "ExtraData presents different ANSI and Unicode targets");
            deception_reported = true;
        }
        if (!deception_reported) {
            for (const AuditField& candidate : comparison_fields) {
                if (candidate.value == nullptr ||
                    candidate.value->utf8.empty()) {
                    continue;
                }
                if (!PathsEquivalent(suspicious->utf8,
                                     candidate.value->utf8)) {
                    AddFinding(
                        report, FindingCode::DoubleSidedDeception,
                        Severity::Critical, suspicious_field,
                        suspicious->offset,
                        suspicious->raw.size(),
                        std::string("ExtraData target contradicts ") +
                            ToString(candidate.kind));
                    deception_reported = true;
                    break;
                }
            }
        }
    }
}

}  // namespace

const char* ToString(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::None:
            return "None";
        case ErrorCode::TruncatedHeader:
            return "TruncatedHeader";
        case ErrorCode::InvalidHeaderSize:
            return "InvalidHeaderSize";
        case ErrorCode::InvalidClsid:
            return "InvalidClsid";
        case ErrorCode::InvalidLinkFlags:
            return "InvalidLinkFlags";
        case ErrorCode::InvalidFileAttributes:
            return "InvalidFileAttributes";
        case ErrorCode::InvalidShowCommand:
            return "InvalidShowCommand";
        case ErrorCode::NonZeroReservedField:
            return "NonZeroReservedField";
        case ErrorCode::TruncatedIdList:
            return "TruncatedIdList";
        case ErrorCode::InvalidIdListSize:
            return "InvalidIdListSize";
        case ErrorCode::InvalidItemIdSize:
            return "InvalidItemIdSize";
        case ErrorCode::IdListOutOfBounds:
            return "IdListOutOfBounds";
        case ErrorCode::MissingIdListTerminator:
            return "MissingIdListTerminator";
        case ErrorCode::IdListSizeMismatch:
            return "IdListSizeMismatch";
        case ErrorCode::TruncatedLinkInfo:
            return "TruncatedLinkInfo";
        case ErrorCode::InvalidLinkInfoSize:
            return "InvalidLinkInfoSize";
        case ErrorCode::InvalidLinkInfoHeaderSize:
            return "InvalidLinkInfoHeaderSize";
        case ErrorCode::InvalidLinkInfoFlags:
            return "InvalidLinkInfoFlags";
        case ErrorCode::LinkInfoOffsetOutOfBounds:
            return "LinkInfoOffsetOutOfBounds";
        case ErrorCode::InvalidVolumeId:
            return "InvalidVolumeId";
        case ErrorCode::InvalidNetworkLink:
            return "InvalidNetworkLink";
        case ErrorCode::TruncatedString:
            return "TruncatedString";
        case ErrorCode::StringMissingTerminator:
            return "StringMissingTerminator";
        case ErrorCode::StringEmbeddedNul:
            return "StringEmbeddedNul";
        case ErrorCode::InvalidUtf16:
            return "InvalidUtf16";
        case ErrorCode::TruncatedExtraData:
            return "TruncatedExtraData";
        case ErrorCode::InvalidExtraDataBlockSize:
            return "InvalidExtraDataBlockSize";
        case ErrorCode::MissingExtraDataTerminator:
            return "MissingExtraDataTerminator";
    }
    return "Unknown";
}

const char* ToString(Severity severity) noexcept {
    switch (severity) {
        case Severity::Info:
            return "Info";
        case Severity::Warning:
            return "Warning";
        case Severity::High:
            return "High";
        case Severity::Critical:
            return "Critical";
    }
    return "Unknown";
}

const char* ToString(FieldKind field) noexcept {
    switch (field) {
        case FieldKind::None:
            return "None";
        case FieldKind::LinkTargetIdList:
            return "LinkTargetIDList";
        case FieldKind::ItemId:
            return "ItemID";
        case FieldKind::LinkInfo:
            return "LinkInfo";
        case FieldKind::VolumeId:
            return "VolumeID";
        case FieldKind::LinkInfoLocalBasePath:
            return "LinkInfo.LocalBasePath";
        case FieldKind::LinkInfoCommonPathSuffix:
            return "LinkInfo.CommonPathSuffix";
        case FieldKind::CommonNetworkRelativeLink:
            return "CommonNetworkRelativeLink";
        case FieldKind::CommonNetName:
            return "CommonNetworkRelativeLink.NetName";
        case FieldKind::CommonDeviceName:
            return "CommonNetworkRelativeLink.DeviceName";
        case FieldKind::NameString:
            return "NAME_STRING";
        case FieldKind::RelativePathString:
            return "RELATIVE_PATH";
        case FieldKind::WorkingDirectoryString:
            return "WORKING_DIR";
        case FieldKind::ArgumentsString:
            return "COMMAND_LINE_ARGUMENTS";
        case FieldKind::IconLocationString:
            return "ICON_LOCATION";
        case FieldKind::EnvironmentTargetAnsi:
            return "EnvironmentVariableDataBlock.TargetAnsi";
        case FieldKind::EnvironmentTargetUnicode:
            return "EnvironmentVariableDataBlock.TargetUnicode";
        case FieldKind::IconEnvironmentTargetAnsi:
            return "IconEnvironmentDataBlock.TargetAnsi";
        case FieldKind::IconEnvironmentTargetUnicode:
            return "IconEnvironmentDataBlock.TargetUnicode";
        case FieldKind::TrackerMachineId:
            return "TrackerDataBlock.MachineID";
        case FieldKind::PropertyStore:
            return "PropertyStoreDataBlock";
        case FieldKind::ExtraDataTerminator:
            return "ExtraData.Terminator";
        case FieldKind::TrailingData:
            return "ExtraData.TrailingData";
    }
    return "Unknown";
}

const char* ToString(FindingCode code) noexcept {
    switch (code) {
        case FindingCode::RemoteUncTarget:
            return "RemoteUncTarget";
        case FindingCode::RemoteUrlTarget:
            return "RemoteUrlTarget";
        case FindingCode::InterpreterInvocation:
            return "InterpreterInvocation";
        case FindingCode::WhitespacePadding:
            return "WhitespacePadding";
        case FindingCode::ExtraTargetEncodingMismatch:
            return "ExtraTargetEncodingMismatch";
        case FindingCode::DoubleSidedDeception:
            return "DoubleSidedDeception";
        case FindingCode::TrailingPolyglot:
            return "TrailingPolyglot";
        case FindingCode::NonCanonicalExtraDataTerminator:
            return "NonCanonicalExtraDataTerminator";
    }
    return "Unknown";
}

const char* ToString(ExtraBlockKind kind) noexcept {
    switch (kind) {
        case ExtraBlockKind::EnvironmentVariable:
            return "EnvironmentVariableDataBlock";
        case ExtraBlockKind::IconEnvironment:
            return "IconEnvironmentDataBlock";
        case ExtraBlockKind::Tracker:
            return "TrackerDataBlock";
        case ExtraBlockKind::PropertyStore:
            return "PropertyStoreDataBlock";
        case ExtraBlockKind::Unknown:
            return "Unknown";
    }
    return "Unknown";
}

bool AuditReport::has_finding(FindingCode code) const noexcept {
    return std::any_of(findings.begin(), findings.end(),
                       [code](const Finding& finding) {
                           return finding.code == code;
                       });
}

bool AuditReport::requires_blocking() const noexcept {
    return std::any_of(findings.begin(), findings.end(),
                       [](const Finding& finding) {
                           return finding.severity == Severity::High ||
                                  finding.severity == Severity::Critical;
                       });
}

const DecodedString* CommonNetworkRelativeLink::net_name() const noexcept {
    if (net_name_unicode.has_value()) {
        return &*net_name_unicode;
    }
    if (net_name_ansi.has_value()) {
        return &*net_name_ansi;
    }
    return nullptr;
}

const DecodedString* LinkInfo::local_base_path() const noexcept {
    if (local_base_path_unicode.has_value()) {
        return &*local_base_path_unicode;
    }
    if (local_base_path_ansi.has_value()) {
        return &*local_base_path_ansi;
    }
    return nullptr;
}

const DecodedString* LinkInfo::common_path_suffix() const noexcept {
    if (common_path_suffix_unicode.has_value()) {
        return &*common_path_suffix_unicode;
    }
    if (common_path_suffix_ansi.has_value()) {
        return &*common_path_suffix_ansi;
    }
    return nullptr;
}

const StringData* ParsedShellLink::find_string(FieldKind field) const noexcept {
    for (const StringData& string_data : strings) {
        if (string_data.field == field) {
            return &string_data;
        }
    }
    return nullptr;
}

ParseResult Parse(const std::uint8_t* data, std::size_t size) {
    ParseResult result;
    try {
        LinkParser parser(data, size);
        result.link = parser.Run();
        result.ok = true;
    } catch (const ParseFailure& failure) {
        result.error = failure.error;
        result.ok = false;
    }
    return result;
}

ParseResult Parse(const std::vector<std::uint8_t>& data) {
    return Parse(data.data(), data.size());
}

AuditReport Audit(const ParsedShellLink& link,
                  const AuditOptions& options) {
    AuditReport report;
    std::vector<AuditField> fields;
    if (link.link_info.has_value()) {
        const LinkInfo& info = *link.link_info;
        if (info.local_base_path() != nullptr) {
            fields.push_back(AuditField{FieldKind::LinkInfoLocalBasePath,
                                        info.local_base_path()});
        }
        if (info.common_path_suffix() != nullptr) {
            fields.push_back(AuditField{FieldKind::LinkInfoCommonPathSuffix,
                                        info.common_path_suffix()});
        }
        if (info.network_link.has_value()) {
            const DecodedString* net_name = info.network_link->net_name();
            if (net_name != nullptr) {
                fields.push_back(AuditField{FieldKind::CommonNetName,
                                            net_name});
            }
            if (info.network_link->device_name_unicode.has_value()) {
                fields.push_back(
                    AuditField{FieldKind::CommonDeviceName,
                               &*info.network_link->device_name_unicode});
            } else if (info.network_link->device_name_ansi.has_value()) {
                fields.push_back(
                    AuditField{FieldKind::CommonDeviceName,
                               &*info.network_link->device_name_ansi});
            }
        }
    }
    for (const StringData& string_data : link.strings) {
        fields.push_back(AuditField{string_data.field, &string_data.value});
    }
    for (const ExtraDataBlock& block : link.extra_data.blocks) {
        if (!block.environment.has_value()) {
            continue;
        }
        const EnvironmentDataBlock& environment = *block.environment;
        fields.push_back(
            AuditField{block.kind == ExtraBlockKind::IconEnvironment
                           ? FieldKind::IconEnvironmentTargetAnsi
                           : FieldKind::EnvironmentTargetAnsi,
                       &environment.target_ansi});
        fields.push_back(
            AuditField{block.kind == ExtraBlockKind::IconEnvironment
                           ? FieldKind::IconEnvironmentTargetUnicode
                           : FieldKind::EnvironmentTargetUnicode,
                       &environment.target_unicode});
    }
    for (const AuditField& field : fields) {
        AuditFieldPolicy(report, field);
    }
    for (const StringData& string_data : link.strings) {
        AuditArgumentsPadding(report, string_data,
                              options.whitespace_run_threshold);
    }
    AuditExtraDataConsistency(report, link);
    if (link.extra_data.trailing_size > 0U) {
        AddFinding(report, FindingCode::TrailingPolyglot, Severity::Critical,
                   FieldKind::TrailingData, link.extra_data.trailing_offset,
                   link.extra_data.trailing_size,
                   "bytes follow the ExtraData terminator and are not covered "
                   "by any declared structure");
    }
    if (link.extra_data.has_terminator &&
        link.extra_data.terminator_value != 0U) {
        AddFinding(report,
                   FindingCode::NonCanonicalExtraDataTerminator,
                   Severity::Warning, FieldKind::ExtraDataTerminator,
                   link.extra_data.terminator_offset, 4U,
                   "ExtraData terminator BlockSize is non-zero but below four");
    }
    return report;
}

bool AnalysisResult::should_block() const noexcept {
    if (!parse.ok) {
        return true;
    }
    return audit.requires_blocking();
}

AnalysisResult Analyze(const std::uint8_t* data, std::size_t size,
                       const AuditOptions& options) {
    AnalysisResult result;
    result.parse = Parse(data, size);
    if (result.parse.ok && result.parse.link.has_value()) {
        result.audit = Audit(*result.parse.link, options);
    }
    return result;
}

AnalysisResult Analyze(const std::vector<std::uint8_t>& data,
                       const AuditOptions& options) {
    return Analyze(data.data(), data.size(), options);
}

}  // namespace lnk_audit
