#include "exfat/directory.hpp"

#include <algorithm>

#include "exfat/checksum.hpp"

namespace exfat {

namespace {

constexpr std::size_t kFileAttributesOffset = 4u;
constexpr std::size_t kStreamFlagsOffset = 1u;
constexpr std::size_t kStreamNameLengthOffset = 3u;
constexpr std::size_t kStreamNameHashOffset = 4u;
constexpr std::size_t kStreamValidDataLengthOffset = 8u;
constexpr std::size_t kStreamFirstClusterOffset = 20u;
constexpr std::size_t kStreamDataLengthOffset = 24u;

} // namespace

Error validate_file_name(const std::u16string& name) noexcept {
    if (name.empty()) {
        return Error::InvalidName;
    }
    if (name.size() > static_cast<std::size_t>(kMaxNameLength)) {
        return Error::NameTooLong;
    }
    if (name == u"." || name == u"..") {
        return Error::InvalidName;
    }
    for (const char16_t code_unit : name) {
        const std::uint16_t value = static_cast<std::uint16_t>(code_unit);
        if (value < 0x20u || value == 0x7Fu) {
            return Error::InvalidName;
        }
        switch (value) {
        case static_cast<std::uint16_t>(u'"'):
        case static_cast<std::uint16_t>(u'*'):
        case static_cast<std::uint16_t>(u'/'):
        case static_cast<std::uint16_t>(u':'):
        case static_cast<std::uint16_t>(u'<'):
        case static_cast<std::uint16_t>(u'>'):
        case static_cast<std::uint16_t>(u'?'):
        case static_cast<std::uint16_t>(u'\\'):
        case static_cast<std::uint16_t>(u'|'):
            return Error::InvalidName;
        default:
            break;
        }
    }
    return Error::None;
}

Result<DirectoryEntrySet> DirectoryEntrySet::create(
    const FileEntryInfo& info,
    const UpCaseTable& upcase) {
    const Error name_error = validate_file_name(info.name);
    if (name_error != Error::None) {
        return name_error;
    }
    if (info.valid_data_length > info.data_length) {
        return Error::ValidDataLengthExceedsDataLength;
    }
    if (info.data_length > 0u && info.first_cluster < kFirstCluster) {
        return Error::InvalidArgument;
    }
    if (info.data_length == 0u && info.first_cluster != 0u) {
        return Error::InvalidArgument;
    }

    const std::uint32_t name_length =
        static_cast<std::uint32_t>(info.name.size());
    const std::uint32_t name_entries =
        (name_length + static_cast<std::uint32_t>(kNameCharsPerEntry) - 1u) /
        static_cast<std::uint32_t>(kNameCharsPerEntry);
    const std::uint32_t secondary_count = 1u + name_entries;
    const std::size_t slots = 2u + static_cast<std::size_t>(name_entries);

    DirectoryEntrySet set;
    set.bytes_.assign(slots * kDirectoryEntrySize, 0u);
    std::uint8_t* const file = set.bytes_.data();
    std::uint8_t* const stream = set.bytes_.data() + kDirectoryEntrySize;

    file[0] = static_cast<std::uint8_t>(kEntryFile);
    file[1] = static_cast<std::uint8_t>(secondary_count);
    write_le16(file + kFileAttributesOffset, info.attributes);

    const std::uint16_t hash = name_hash(info.name, upcase);
    stream[0] = static_cast<std::uint8_t>(kEntryStream);
    const std::uint8_t flags = static_cast<std::uint8_t>(
        0x01u | (info.no_fat_chain ? 0x02u : 0x00u));
    stream[kStreamFlagsOffset] = flags;
    stream[kStreamNameLengthOffset] =
        static_cast<std::uint8_t>(name_length);
    write_le16(stream + kStreamNameHashOffset, hash);
    write_le64(stream + kStreamValidDataLengthOffset,
               info.valid_data_length);
    write_le32(stream + kStreamFirstClusterOffset, info.first_cluster);
    write_le64(stream + kStreamDataLengthOffset, info.data_length);

    for (std::uint32_t i = 0u; i < name_length; ++i) {
        const std::uint32_t entry = 2u + (i / 15u);
        const std::uint32_t unit = i % 15u;
        std::uint8_t* const name_entry =
            set.bytes_.data() +
            (static_cast<std::size_t>(entry) * kDirectoryEntrySize);
        if (unit == 0u) {
            name_entry[0] = static_cast<std::uint8_t>(kEntryName);
        }
        write_le16(name_entry + 2u + (static_cast<std::size_t>(unit) * 2u),
                   static_cast<std::uint16_t>(info.name[i]));
    }

    const std::uint16_t checksum =
        directory_set_checksum(set.bytes_.data(), set.slot_count());
    write_le16(file + 2u, checksum);

    set.info_ = info;
    set.info_.name_hash = hash;
    return set;
}

Result<DirectoryEntrySet> DirectoryEntrySet::decode(
    const std::uint8_t* data,
    std::size_t available,
    const UpCaseTable& upcase) {
    if (data == nullptr || available < kDirectoryEntrySize) {
        return Error::EntryLayoutMismatch;
    }
    if ((data[0] & kEntryInUse) == 0u) {
        return Error::EntryDeleted;
    }
    if ((data[0] & 0x7Fu) != 0x05u) {
        return Error::EntryTypeMismatch;
    }
    const std::uint8_t secondary_count = data[1];
    if (secondary_count < 2u) {
        return Error::EntryLayoutMismatch;
    }
    const std::size_t slots =
        1u + static_cast<std::size_t>(secondary_count);
    const std::size_t required = slots * kDirectoryEntrySize;
    if (available < required) {
        return Error::EntryLayoutMismatch;
    }
    if (directory_set_checksum(data, slots) != read_le16(data + 2u)) {
        return Error::ChecksumMismatch;
    }

    const std::uint8_t* const stream = data + kDirectoryEntrySize;
    if (stream[0] != static_cast<std::uint8_t>(kEntryStream)) {
        return Error::EntryTypeMismatch;
    }
    for (std::size_t i = 2u; i < slots; ++i) {
        const std::uint8_t* const name_entry =
            data + (i * kDirectoryEntrySize);
        if (name_entry[0] != static_cast<std::uint8_t>(kEntryName)) {
            return Error::EntryTypeMismatch;
        }
        if (name_entry[1] != 0u) {
            return Error::EntryLayoutMismatch;
        }
    }

    const std::uint16_t flags = stream[kStreamFlagsOffset];
    if ((flags & 0xFCu) != 0u) {
        return Error::EntryLayoutMismatch;
    }
    const std::uint32_t name_length =
        static_cast<std::uint32_t>(stream[kStreamNameLengthOffset]);
    if (name_length == 0u) {
        return Error::EntryLayoutMismatch;
    }
    const std::uint32_t name_entries =
        (name_length + static_cast<std::uint32_t>(kNameCharsPerEntry) - 1u) /
        static_cast<std::uint32_t>(kNameCharsPerEntry);
    if (secondary_count != static_cast<std::uint8_t>(1u + name_entries)) {
        return Error::EntryLayoutMismatch;
    }

    std::u16string name;
    name.reserve(static_cast<std::size_t>(name_length));
    for (std::uint32_t i = 0u; i < name_length; ++i) {
        const std::uint32_t entry = 2u + (i / 15u);
        const std::uint32_t unit = i % 15u;
        const std::uint8_t* const name_entry =
            data + (static_cast<std::size_t>(entry) * kDirectoryEntrySize);
        name.push_back(static_cast<char16_t>(
            read_le16(name_entry + 2u +
                      (static_cast<std::size_t>(unit) * 2u))));
    }
    for (std::uint32_t i = name_length; i < name_entries * 15u; ++i) {
        const std::uint32_t entry = 2u + (i / 15u);
        const std::uint32_t unit = i % 15u;
        const std::uint8_t* const name_entry =
            data + (static_cast<std::size_t>(entry) * kDirectoryEntrySize);
        if (read_le16(name_entry + 2u +
                      (static_cast<std::size_t>(unit) * 2u)) != 0u) {
            return Error::EntryLayoutMismatch;
        }
    }

    const std::uint16_t stored_hash =
        read_le16(stream + kStreamNameHashOffset);
    const std::uint16_t computed_hash = name_hash(name, upcase);
    if (stored_hash != computed_hash) {
        return Error::NameHashMismatch;
    }

    FileEntryInfo info;
    info.name = std::move(name);
    info.attributes = read_le16(data + kFileAttributesOffset);
    info.valid_data_length =
        read_le64(stream + kStreamValidDataLengthOffset);
    info.first_cluster =
        read_le32(stream + kStreamFirstClusterOffset);
    info.data_length = read_le64(stream + kStreamDataLengthOffset);
    info.no_fat_chain = (flags & 0x02u) != 0u;
    info.name_hash = stored_hash;
    if (info.valid_data_length > info.data_length) {
        return Error::ValidDataLengthExceedsDataLength;
    }
    if (info.data_length > 0u && info.first_cluster < kFirstCluster) {
        return Error::EntryLayoutMismatch;
    }
    if (info.data_length == 0u && info.first_cluster != 0u) {
        return Error::EntryLayoutMismatch;
    }

    DirectoryEntrySet set;
    set.info_ = info;
    set.bytes_.assign(data, data + required);
    return set;
}

std::uint16_t DirectoryEntrySet::compute_checksum() const noexcept {
    if (bytes_.empty()) {
        return 0u;
    }
    return directory_set_checksum(bytes_.data(), slot_count());
}

std::uint16_t DirectoryEntrySet::stored_checksum() const noexcept {
    if (bytes_.size() < 4u) {
        return 0u;
    }
    return read_le16(bytes_.data() + 2u);
}

bool DirectoryEntrySet::verify_checksum() const noexcept {
    return !bytes_.empty() && compute_checksum() == stored_checksum();
}

Error DirectoryEntrySet::refresh_checksum() {
    if (bytes_.size() < kDirectoryEntrySize) {
        return Error::EntryLayoutMismatch;
    }
    const std::uint16_t checksum = compute_checksum();
    write_le16(bytes_.data() + 2u, checksum);
    return Error::None;
}

Error DirectoryEntrySet::update_layout(std::uint32_t first_cluster,
                                       bool no_fat_chain,
                                       std::uint64_t data_length,
                                       std::uint64_t valid_data_length) {
    if (valid_data_length > data_length) {
        return Error::ValidDataLengthExceedsDataLength;
    }
    if (data_length > 0u && first_cluster < kFirstCluster) {
        return Error::InvalidArgument;
    }
    if (data_length == 0u && first_cluster != 0u) {
        return Error::InvalidArgument;
    }
    if (bytes_.size() < (2u * kDirectoryEntrySize)) {
        return Error::EntryLayoutMismatch;
    }
    std::uint8_t* const stream = bytes_.data() + kDirectoryEntrySize;
    const std::uint8_t flags = static_cast<std::uint8_t>(
        (stream[kStreamFlagsOffset] & 0xFDu) |
        (no_fat_chain ? 0x02u : 0x00u));
    stream[kStreamFlagsOffset] = flags;
    write_le64(stream + kStreamValidDataLengthOffset, valid_data_length);
    write_le32(stream + kStreamFirstClusterOffset, first_cluster);
    write_le64(stream + kStreamDataLengthOffset, data_length);
    const Error error = refresh_checksum();
    if (error != Error::None) {
        return error;
    }
    info_.first_cluster = first_cluster;
    info_.no_fat_chain = no_fat_chain;
    info_.data_length = data_length;
    info_.valid_data_length = valid_data_length;
    return Error::None;
}

void DirectoryEntrySet::mark_deleted() noexcept {
    for (std::size_t slot = 0; slot < slot_count(); ++slot) {
        bytes_[(slot * kDirectoryEntrySize)] = static_cast<std::uint8_t>(
            bytes_[(slot * kDirectoryEntrySize)] & 0x7Fu);
    }
}

bool DirectoryEntrySet::is_deleted() const noexcept {
    return bytes_.size() >= kDirectoryEntrySize &&
           (bytes_[0] & kEntryInUse) == 0u;
}

bool names_equal_ci(const std::u16string& lhs,
                    const std::u16string& rhs,
                    const UpCaseTable& upcase) noexcept {
    if (lhs.size() != rhs.size()) {
        return false;
    }
    for (std::size_t i = 0; i < lhs.size(); ++i) {
        if (upcase.to_upper(static_cast<std::uint16_t>(lhs[i])) !=
            upcase.to_upper(static_cast<std::uint16_t>(rhs[i]))) {
            return false;
        }
    }
    return true;
}

} // namespace exfat
