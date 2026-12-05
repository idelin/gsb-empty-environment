#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "exfat/common.hpp"
#include "exfat/upcase.hpp"

namespace exfat {

constexpr std::uint8_t kEntryFile = 0x85u;
constexpr std::uint8_t kEntryStream = 0xC0u;
constexpr std::uint8_t kEntryName = 0xC1u;
constexpr std::uint8_t kEntryInUse = 0x80u;
constexpr std::size_t kDirectoryEntrySize = 32u;
constexpr std::uint8_t kNameCharsPerEntry = 15u;
constexpr std::uint32_t kMaxNameLength = 255u;

struct FileEntryInfo {
    std::u16string name;
    std::uint16_t attributes = 0x20u;
    std::uint64_t data_length = 0u;
    std::uint64_t valid_data_length = 0u;
    std::uint32_t first_cluster = 0u;
    bool no_fat_chain = true;
    std::uint16_t name_hash = 0u;
};

class DirectoryEntrySet {
public:
    DirectoryEntrySet() = default;

    static Result<DirectoryEntrySet> create(const FileEntryInfo& info,
                                            const UpCaseTable& upcase);

    // Decodes exactly one set. available may cover more entries, but the
    // SecondaryCount field determines the set boundary. A checksum is
    // verified before any field is returned.
    static Result<DirectoryEntrySet> decode(const std::uint8_t* data,
                                            std::size_t available,
                                            const UpCaseTable& upcase);

    const FileEntryInfo& info() const noexcept { return info_; }
    const std::vector<std::uint8_t>& bytes() const noexcept { return bytes_; }

    std::size_t slot_count() const noexcept {
        return bytes_.size() / kDirectoryEntrySize;
    }
    std::size_t byte_size() const noexcept { return bytes_.size(); }

    std::uint16_t compute_checksum() const noexcept;
    std::uint16_t stored_checksum() const noexcept;
    bool verify_checksum() const noexcept;
    Error refresh_checksum();

    Error update_layout(std::uint32_t first_cluster,
                        bool no_fat_chain,
                        std::uint64_t data_length,
                        std::uint64_t valid_data_length);

    void mark_deleted() noexcept;
    bool is_deleted() const noexcept;

private:
    FileEntryInfo info_{};
    std::vector<std::uint8_t> bytes_;
};

Error validate_file_name(const std::u16string& name) noexcept;
bool names_equal_ci(const std::u16string& lhs,
                    const std::u16string& rhs,
                    const UpCaseTable& upcase) noexcept;

} // namespace exfat
