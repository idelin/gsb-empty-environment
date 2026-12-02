#ifndef REISERFS_AUDIT_H
#define REISERFS_AUDIT_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace reiserfs {

constexpr std::uint64_t kSuperblockOffset = 64ULL * 1024ULL;

enum class DiagnosticCode : std::uint32_t {
    IoError = 1,
    ImageTooSmall,
    SuperblockOutOfRange,
    BadMagic,
    BadBlockSize,
    BadBlockCount,
    BadRootBlock,
    BadTreeHeight,
    BadBitmapCount,
    BadFreeBlockCount,
    BitmapBlockOutOfRange,
    BitmapReadError,
    BitmapBlockNotAllocated,
    JournalOverflow,
    JournalOutOfRange,
    JournalOverlapsReserved,
    NodeBlockOutOfRange,
    NodeBlockReserved,
    NodeReadError,
    NodeCycle,
    NodeAlreadyVisited,
    NodeLimitExceeded,
    BadNodeLevel,
    BadNodeItemCount,
    BadNodeFreeSpace,
    InternalKeyOrder,
    InternalKeyOutOfBounds,
    InternalChildOutOfRange,
    InternalLayout,
    LeafKeyOrder,
    LeafKeyOutOfBounds,
    LeafItemHeaderOverflow,
    LeafItemOutOfBounds,
    LeafItemOverlap,
    LeafFreeSpaceMismatch,
    LeafBodyNotPacked,
    TreeNodeMarkedFree,
    TreeNodeOverlapsData,
    IndirectBadLength,
    IndirectBlockOutOfRange,
    IndirectBlockFree,
    IndirectBlockReserved,
    IndirectBlockIsMetadata,
    DuplicateBlockWithinObject,
    DuplicateBlockAcrossObjects
};

struct Diagnostic {
    DiagnosticCode code = DiagnosticCode::IoError;
    std::uint64_t block = UINT64_MAX;
    std::uint64_t offset = UINT64_MAX;
    std::string message;
};

struct AuditOptions {
    std::uint64_t max_tree_nodes = UINT64_MAX;
    std::size_t max_diagnostics = 10000ULL;
    bool require_tree_blocks_allocated = true;
    bool require_contiguous_leaf_bodies = true;
};

struct AuditStats {
    std::uint32_t block_size = 0;
    std::uint32_t block_count = 0;
    std::uint32_t root_block = 0;
    std::uint32_t tree_height = 0;
    std::uint32_t journal_start = 0;
    std::uint32_t journal_blocks = 0;
    std::uint32_t bitmap_blocks = 0;
    std::uint64_t tree_nodes_visited = 0;
    std::uint64_t leaf_items = 0;
    std::uint64_t indirect_items = 0;
    std::uint64_t indirect_blocks = 0;
};

struct AuditReport {
    std::vector<Diagnostic> diagnostics;
    AuditStats stats;

    bool ok() const noexcept { return diagnostics.empty(); }
    std::string summary() const;
};

class ImageReader {
public:
    virtual ~ImageReader() = default;
    virtual std::uint64_t size() const noexcept = 0;
    virtual bool read(std::uint64_t offset, void *destination,
                      std::size_t length) const noexcept = 0;
};

AuditReport audit_image(ImageReader &image, const AuditOptions &options = {});
AuditReport audit_image_file(const std::string &path,
                             const AuditOptions &options = {});
AuditReport audit_image_bytes(const void *data, std::size_t size,
                              const AuditOptions &options = {});

std::string diagnostic_code_name(DiagnosticCode code);

} // namespace reiserfs

#endif
