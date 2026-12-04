#ifndef UBIFS_AUDIT_UBIFS_AUDIT_HPP
#define UBIFS_AUDIT_UBIFS_AUDIT_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ubifs_audit {

inline constexpr std::uint32_t UBIFS_NODE_MAGIC = 0x06101831U;
inline constexpr std::uint32_t UBIFS_CRC32_INIT = 0xFFFFFFFFU;

// On-flash ch_node_type values from fs/ubifs/ubifs-media.h.
enum class NodeType : std::uint8_t {
    Inode = 0,
    Data = 1,
    Dent = 2,
    Xent = 3,
    Trun = 4,
    Pad = 5,
    Superblock = 6,
    Master = 7,
    Reference = 8,
    Index = 9,
    CommitStart = 10,
    Orphan = 11,
    Auth = 12,
};

// Key type encoded in the low three bits of the first simple-key word.
enum class KeyType : std::uint8_t {
    Inode = 0,
    Data = 1,
    Dent = 2,
    Xent = 3,
    Trun = 4,
};

enum class Severity : std::uint8_t {
    Info = 0,
    Low = 1,
    Medium = 2,
    High = 3,
    Critical = 4,
};

enum class AlertCode : std::uint32_t {
    EmptyImage = 1,
    ImageBufferTooSmall = 2,
    GeometryInvalid = 3,
    GeometryMismatch = 4,
    ImageTruncated = 5,
    SuperblockMissing = 6,
    SuperblockMagic = 7,
    SuperblockChecksum = 8,
    SuperblockTruncated = 9,
    SuperblockFields = 10,
    MasterMissing = 11,
    MasterMagic = 12,
    MasterChecksum = 13,
    MasterTruncated = 14,
    MasterLocation = 15,
    MasterFields = 16,
    IndexRootOutOfRange = 17,
    IndexRootHeader = 18,
    IndexRootChecksum = 19,
    CommonHeaderMagic = 20,
    CommonHeaderChecksum = 21,
    NodeLengthTooSmall = 22,
    NodeLengthOverflow = 23,
    NodeCrossesLeb = 24,
    NodeBeyondImage = 25,
    UnknownNodeType = 26,
    IndexNodeTruncated = 27,
    IndexBranchTruncated = 28,
    IndexChildCountInvalid = 29,
    IndexKeyOrder = 30,
    IndexPointerOutOfRange = 31,
    IndexPointerTarget = 32,
    IndexLevelMismatch = 33,
    IndexAncestorCycle = 34,
    IndexTraversalLimit = 35,
    NodeIntervalOverlap = 36,
    InodeKeyInvalid = 37,
    DataSizeInvalid = 38,
    DentNameLength = 39,
    DentNameEmpty = 40,
    DentNameSeparator = 41,
    DentNameNul = 42,
    DentNameReserved = 43,
    DentParentCycle = 44,
    DentKeyMismatch = 45,
};

struct Location {
    std::uint32_t leb = 0;
    std::uint64_t offset = 0;

    bool operator<(const Location& other) const {
        if (leb != other.leb) {
            return leb < other.leb;
        }
        return offset < other.offset;
    }

    bool operator==(const Location& other) const {
        return leb == other.leb && offset == other.offset;
    }
};

struct Alert {
    Severity severity = Severity::Info;
    AlertCode code = AlertCode::EmptyImage;
    std::string code_name;
    std::string message;
    Location location;
    std::uint64_t end_offset = 0;
    Location related_location;
    std::string detail;
};

struct NodeInfo {
    Location location;
    std::uint32_t length = 0;
    std::uint32_t stored_crc = 0;
    std::uint32_t calculated_crc = 0;
    std::uint64_t sequence = 0;
    std::uint8_t node_type = 0;
    std::uint8_t group_type = 0;
    bool magic_ok = false;
    bool header_ok = false;
    bool bounds_ok = false;
    bool crc_ok = false;
};

struct BranchInfo {
    Location index_location;
    std::uint32_t branch_index = 0;
    Location target;
    std::uint32_t target_length = 0;
    std::array<std::uint8_t, 8> key{};
    std::uint16_t child_count = 0;
    std::uint16_t level = 0;
};

struct Options {
    // Zero means derive LEB geometry from the superblock. Set these for a
    // standalone LEB buffer or to override an untrusted/missing superblock.
    std::uint32_t leb_size = 0;
    std::uint32_t leb_count = 0;

    bool verify_crc = true;
    bool exhaustive_magic_scan = true;
    std::uint32_t max_index_depth = 256;
    std::size_t max_index_nodes = 100000;
    std::size_t max_alerts = 20000;
    bool collect_nodes = true;
};

struct Report {
    std::vector<Alert> alerts;
    std::vector<NodeInfo> nodes;
    std::vector<BranchInfo> branches;

    std::uint32_t leb_size = 0;
    std::uint32_t leb_count = 0;
    std::size_t scanned_nodes = 0;
    std::size_t crc_failures = 0;
    std::size_t index_node_count = 0;
    std::size_t dent_node_count = 0;

    Location superblock_location;
    bool superblock_valid = false;

    Location master_location;
    std::uint64_t commit_number = 0;
    bool master_valid = false;

    Location index_root_location;
    std::uint32_t index_root_length = 0;
    bool index_root_valid = false;

    bool clean() const;
    std::size_t alertCount(Severity severity) const;
    void sortAlerts();
    std::string toText() const;
    std::string toJson() const;
};

// Analyze a concatenated UBIFS LEB image. The pointer remains owned by the
// caller and is only read during the call.
Report analyzeImage(const std::uint8_t* image, std::size_t size,
                    const Options& options = {});

Report analyzeImage(const std::vector<std::uint8_t>& image,
                    const Options& options = {});

// UBIFS node CRC: reflected CRC-32 table, seed 0xFFFFFFFF, no final XOR.
std::uint32_t crc32Ubifs(const std::uint8_t* data, std::size_t size,
                        std::uint32_t initial = UBIFS_CRC32_INIT);

const char* severityName(Severity severity);
const char* severityJsonName(Severity severity);
const char* alertCodeName(AlertCode code);
const char* nodeTypeName(std::uint8_t node_type);

}  // namespace ubifs_audit

#endif
