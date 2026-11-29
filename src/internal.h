#ifndef VDEV_AUDIT_INTERNAL_H
#define VDEV_AUDIT_INTERNAL_H

#include "vdev_audit.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace vdev_audit::internal {

struct Checksum256 {
    std::array<std::uint8_t, 32> bytes{};
    ChecksumAlgorithm algorithm = ChecksumAlgorithm::None;
};

[[nodiscard]] Checksum256 compute_checksum(
    const void* data, std::size_t size, ChecksumAlgorithm algorithm,
    ByteOrder byte_order);

[[nodiscard]] bool checksum_equals(
    const std::array<std::uint8_t, 32>& computed,
    const std::array<std::uint8_t, 32>& stored,
    ChecksumAlgorithm algorithm, ByteOrder byte_order) noexcept;

[[nodiscard]] std::uint16_t read_u16(
    const std::uint8_t* data, ByteOrder order) noexcept;
[[nodiscard]] std::uint32_t read_u32(
    const std::uint8_t* data, ByteOrder order) noexcept;
[[nodiscard]] std::uint64_t read_u64(
    const std::uint8_t* data, ByteOrder order) noexcept;
void write_u16(
    std::uint8_t* data, std::uint16_t value, ByteOrder order) noexcept;
void write_u32(
    std::uint8_t* data, std::uint32_t value, ByteOrder order) noexcept;
void write_u64(
    std::uint8_t* data, std::uint64_t value, ByteOrder order) noexcept;

[[nodiscard]] std::array<std::uint8_t, 32> checksum_to_bytes(
    const std::array<std::uint64_t, 4>& words,
    ByteOrder byte_order) noexcept;

[[nodiscard]] std::array<std::uint8_t, 32> digest_to_word_order(
    const std::array<std::uint8_t, 32>& digest,
    ByteOrder byte_order) noexcept;

struct Range {
    std::uint64_t start = 0;
    std::uint64_t end = 0;
    std::uint64_t owner = 0;
};

class RangeSet {
public:
    struct Conflict {
        bool found = false;
        bool exact_match = false;
        Range existing{};
    };

    [[nodiscard]] Conflict find_conflict(
        std::uint64_t start, std::uint64_t end) const;
    void add(std::uint64_t start, std::uint64_t end, std::uint64_t owner);
    [[nodiscard]] std::size_t size() const noexcept;

private:
    std::map<std::uint64_t, Range> ranges_;
};

class Auditor {
public:
    Auditor(const std::uint8_t* image, std::size_t size,
            const AuditOptions& options);
    [[nodiscard]] AuditReport run();

private:
    struct BlockReadResult {
        bool ok = false;
        std::vector<std::uint8_t> payload;
        std::size_t copies = 0;
    };

    void add_finding(Severity severity, FindingCode code,
                     std::string message, std::uint64_t image_offset = 0,
                     std::uint32_t label = UINT32_MAX,
                     std::uint32_t slot = UINT32_MAX,
                     std::uint32_t dva = UINT32_MAX,
                     std::uint64_t txg = 0);

    void scan_labels();
    void elect_uberblock();
    void report_invalid_candidates();

    [[nodiscard]] std::array<std::uint8_t, kUberblockSlotSize> read_slot(
        std::uint64_t offset) const;
    [[nodiscard]] bool slot_magic(
        const std::array<std::uint8_t, kUberblockSlotSize>& slot,
        ByteOrder* order) const noexcept;
    [[nodiscard]] std::optional<ChecksumAlgorithm> verify_slot_eck(
        const std::array<std::uint8_t, kUberblockSlotSize>& slot,
        ByteOrder order) const;
    [[nodiscard]] UberblockInfo parse_uberblock(
        const std::array<std::uint8_t, kUberblockSlotSize>& slot,
        ByteOrder order, ChecksumAlgorithm checksum, std::uint32_t label,
        std::uint32_t slot_index, std::uint64_t image_offset) const;

    [[nodiscard]] BlockPointer parse_blkptr(
        const std::uint8_t* data, ByteOrder order,
        std::uint64_t image_offset) const;
    [[nodiscard]] bool validate_blkptr(
        const BlockPointer& bp, ByteOrder expected_order,
        std::uint64_t image_offset, std::uint32_t label,
        std::uint32_t slot, const std::string& context);
    [[nodiscard]] bool reserve_blkptr_ranges(
        const BlockPointer& bp, std::uint64_t owner,
        std::uint64_t image_offset, const std::string& context);
    [[nodiscard]] BlockReadResult read_blkptr(
        const BlockPointer& bp, std::uint64_t image_offset,
        const std::string& context);

    void audit_mos(const UberblockInfo& uberblock);
    void audit_tree(
        const BlockPointer& bp, std::uint64_t parent_phys_birth,
        std::uint8_t expected_level, std::size_t depth,
        ByteOrder expected_order, std::uint64_t image_offset,
        const std::string& path);

    [[nodiscard]] bool parse_objset_dnode(
        const std::vector<std::uint8_t>& payload, ByteOrder order,
        std::uint64_t image_offset, std::uint8_t* dn_type,
        std::uint8_t* dn_indblkshift, std::uint8_t* dn_nlevels,
        std::uint8_t* dn_nblkptr) const;

    [[nodiscard]] bool labels_overlap(std::uint64_t start,
                                      std::uint64_t end) const noexcept;

    const std::uint8_t* image_;
    std::size_t image_size_;
    AuditOptions options_;
    AuditReport report_;
    RangeSet ranges_;
    std::uint64_t range_owner_ = 0;
    std::size_t blocks_seen_ = 0;
    bool block_limit_reported_ = false;
};

}  // namespace vdev_audit::internal

#endif  // VDEV_AUDIT_INTERNAL_H
