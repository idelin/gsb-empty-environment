#include "hammer2_audit/hammer2_audit.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <limits>
#include <set>
#include <sstream>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace h2audit {

namespace {

std::uint16_t loadLe16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(p[0] | (static_cast<std::uint16_t>(p[1]) << 8));
}

std::uint32_t loadLe32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

std::uint64_t loadLe64(const std::uint8_t* p) {
    return static_cast<std::uint64_t>(loadLe32(p)) |
           (static_cast<std::uint64_t>(loadLe32(p + 4)) << 32);
}

BlockRefView decodeBlockRef(const std::uint8_t* p) {
    BlockRefView ref;
    ref.type_raw = p[kBlockRefTypeOffset];
    ref.type = static_cast<BlockType>(ref.type_raw);
    ref.methods = p[kBlockRefMethodsOffset];
    ref.flags = loadLe16(p + kBlockRefFlagsOffset);
    ref.key = loadLe64(p + kBlockRefKeyOffset);
    ref.keybits = loadLe64(p + kBlockRefKeyBitsOffset);
    ref.mirror_tid = loadLe64(p + kBlockRefMirrorTidOffset);
    ref.data_off = loadLe64(p + kBlockRefDataOffOffset);
    ref.data_crc = loadLe32(p + kBlockRefDataCrcOffset);
    ref.radix = static_cast<std::uint8_t>(ref.data_off & 0x3FULL);
    ref.physical_offset = ref.data_off & ~0x3FULL;
    return ref;
}

std::string hexValue(std::uint64_t value) {
    std::ostringstream stream;
    stream << "0x" << std::hex << value;
    return stream.str();
}

Severity severityForCode(Code code) {
    switch (code) {
        case Code::ImageEmpty:
        case Code::ImageReadFailed:
        case Code::NoValidVolumeHeader:
        case Code::VolumeSizeConflict:
            return Severity::Critical;
        default:
            return Severity::High;
    }
}

struct KeyInterval {
    std::uint64_t begin = 0;
    std::uint64_t last = 0;
    bool valid = false;
};

KeyInterval makeKeyInterval(const BlockRefView& ref) {
    if (ref.keybits > 63U) {
        return {};
    }
    const std::uint64_t span = 1ULL << ref.keybits;
    if (ref.key > std::numeric_limits<std::uint64_t>::max() - (span - 1U)) {
        return {};
    }
    return {ref.key, ref.key + span - 1U, true};
}

bool intervalsOverlap(const KeyInterval& left, const KeyInterval& right) {
    return left.valid && right.valid && left.begin <= right.last &&
           right.begin <= left.last;
}

struct Geometry {
    bool radix_valid = false;
    bool size_available = false;
    bool overflow = true;
    bool alignment_valid = false;
    bool within_volume = false;
    bool within_file = false;
    std::uint64_t size = 0;
    std::uint64_t end = 0;
};

Geometry inspectGeometry(const BlockRefView& ref, std::uint64_t volume_size,
                        std::size_t file_size) {
    Geometry geometry;
    geometry.radix_valid = ref.radix >= kMinBlockRadix && ref.radix <= kMaxBlockRadix;

    if (ref.radix <= 63U) {
        geometry.size = 1ULL << ref.radix;
        geometry.size_available = true;
        geometry.alignment_valid =
            (ref.physical_offset % geometry.size) == 0;
        if (ref.physical_offset <=
            std::numeric_limits<std::uint64_t>::max() - geometry.size) {
            geometry.end = ref.physical_offset + geometry.size;
            geometry.overflow = false;
            geometry.within_volume = geometry.end <= volume_size;
            geometry.within_file =
                geometry.end <= static_cast<std::uint64_t>(file_size);
        }
    }
    return geometry;
}

bool isContainerType(BlockType type) {
    return type == BlockType::Inode || type == BlockType::Indirect ||
           type == BlockType::FreemapNode;
}

enum class BlocksetId : std::uint8_t {
    Sroot = 0,
    Freemap = 1,
};

struct HeaderCandidate {
    std::uint32_t slot = 0;
    std::uint64_t mirror_tid = 0;
    std::uint64_t volume_size = 0;
    std::uint32_t version = 0;
};

struct OccupancyRecord {
    std::uint64_t begin = 0;
    std::uint64_t end = 0;
    std::string path;
    bool header_reserved = false;
    bool radix_valid = false;
    std::uint32_t slot = 0xFFFFFFFFU;
    BlocksetId blockset = BlocksetId::Sroot;
    BlockType type = BlockType::Empty;
};

struct FreemapLeafData {
    std::uint64_t base_slot = 0;
    std::uint64_t entry_count = 0;
    std::vector<std::uint8_t> bitmap;
};

struct ChildEntry {
    BlockRefView ref;
    std::uint32_t entry_index = 0;
    std::string path;
};

struct Frame {
    std::string path;
    BlockRefView owner;
    bool synthetic = false;
    BlocksetId blockset = BlocksetId::Sroot;
    std::uint64_t offset = 0;
    std::uint64_t size = 0;
    std::vector<ChildEntry> children;
    std::size_t next_child = 0;
};

class Auditor {
public:
    Auditor(const std::uint8_t* image, std::size_t image_size,
            const AuditOptions& options)
        : image_(image), image_size_(image_size), options_(options) {}

    AuditResult run() {
        result_.stats.image_bytes = image_size_;
        if (image_ == nullptr || image_size_ == 0) {
            addFinding(Code::ImageEmpty, "image is empty");
            return finish();
        }

        if (!scanVolumeHeaders()) {
            return finish();
        }

        std::array<BlockRefView, kBlockSetCount> sroot{};
        std::array<BlockRefView, kBlockSetCount> freemap{};
        const std::size_t header_base =
            static_cast<std::size_t>(active_header_.slot) * kVolumeHeaderSize;
        for (std::uint32_t index = 0; index < kBlockSetCount; ++index) {
            const std::size_t sroot_offset =
                header_base + kSrootBlockSetOffset + index * kBlockRefSize;
            const std::size_t freemap_offset =
                header_base + kFreemapBlockSetOffset + index * kBlockRefSize;
            sroot[index] = decodeBlockRef(image_ + sroot_offset);
            freemap[index] = decodeBlockRef(image_ + freemap_offset);
        }

        checkRootBlockSets(sroot, freemap);
        addHeaderReservations();

        std::vector<Frame> frames;
        frames.push_back(makeRootFrame(BlocksetId::Sroot, sroot));
        frames.push_back(makeRootFrame(BlocksetId::Freemap, freemap));
        runTraversal(frames);
        if (!budget_abort_) {
            detectPhysicalOverlaps();
            checkFreemapAliases();
        }

        result_.stats.physical_intervals_indexed = occupancy_.size();
        result_.stats.freemap_leaves = freemap_leaves_.size();
        return finish();
    }

private:
    const std::uint8_t* image_;
    std::size_t image_size_;
    AuditOptions options_;
    AuditResult result_;

    HeaderCandidate active_header_{};
    std::vector<OccupancyRecord> occupancy_;
    std::vector<FreemapLeafData> freemap_leaves_;
    std::unordered_set<std::uint64_t> active_offsets_;
    std::unordered_set<std::uint64_t> expanded_offsets_;
    bool budget_abort_ = false;

    AuditResult finish() {
        result_.clean = result_.findings.empty();
        return std::move(result_);
    }

    void addFinding(Code code, std::string message,
                     const BlockRefView* ref = nullptr,
                     const std::string& path = std::string(),
                     std::uint32_t volume_slot = 0xFFFFFFFFU,
                     std::uint64_t offset = 0,
                     std::uint64_t block_size = 0) {
        if (result_.findings.size() >= options_.max_findings) {
            return;
        }
        Finding finding;
        finding.code = code;
        finding.severity = severityForCode(code);
        finding.code_name = codeName(code);
        finding.message = std::move(message);
        finding.path = path;
        finding.volume_slot = volume_slot;
        if (ref != nullptr) {
            finding.ref_index = 0xFFFFFFFFU;
            finding.physical_offset = ref->physical_offset;
            finding.block_size =
                ref->radix <= kMaxBlockRadix ? (1ULL << ref->radix) : 0;
            finding.key = ref->key;
            finding.keybits = ref->keybits;
            finding.data_crc = ref->data_crc;
        } else {
            finding.physical_offset = offset;
            finding.block_size = block_size;
        }
        result_.findings.push_back(std::move(finding));
    }

    bool scanVolumeHeaders() {
        std::vector<HeaderCandidate> candidates;
        std::vector<std::uint32_t> magic_mismatch_slots;

        for (std::uint32_t slot = 0; slot < kMaxVolumeSlots; ++slot) {
            const std::uint64_t base64 =
                static_cast<std::uint64_t>(slot) * kVolumeHeaderSize;
            const std::size_t base = static_cast<std::size_t>(base64);
            if (base64 + kVolumeHeaderSize > image_size_) {
                if (slot == 0 && image_size_ > 0) {
                    addFinding(Code::VolumeHeaderTruncated,
                               "volume header slot 0 is shorter than 64KiB",
                               nullptr, "volume-header[0]", slot, base64,
                               kVolumeHeaderSize);
                }
                continue;
            }

            ++result_.stats.header_slots_present;
            const std::uint8_t* header = image_ + base;
            if (loadLe64(header) != kVolumeHeaderMagic) {
                magic_mismatch_slots.push_back(slot);
                continue;
            }

            const std::uint32_t stored_crc =
                loadLe32(header + kVolumeHeaderCrcOffset);
            const std::uint32_t calculated_crc =
                crc32Ieee(header, kVolumeHeaderCrcDataSize);
            if (stored_crc != calculated_crc) {
                addFinding(Code::VolumeHeaderCrcInvalid,
                           "CRC32 mismatch: stored " +
                               hexValue(stored_crc) + ", calculated " +
                               hexValue(calculated_crc),
                           nullptr, "volume-header[" + std::to_string(slot) + "]",
                           slot, base64, kVolumeHeaderSize);
                continue;
            }

            HeaderCandidate candidate;
            candidate.slot = slot;
            candidate.version = loadLe32(header + kVolumeHeaderVersionOffset);
            candidate.mirror_tid =
                loadLe64(header + kVolumeHeaderMirrorTidOffset);
            candidate.volume_size =
                loadLe64(header + kVolumeHeaderVolumeSizeOffset);
            candidates.push_back(candidate);
        }

        if (candidates.empty()) {
            for (std::uint32_t slot : magic_mismatch_slots) {
                addFinding(Code::VolumeMagicMismatch,
                           "8-byte volume header magic does not match " +
                               hexValue(kVolumeHeaderMagic),
                           nullptr, "volume-header[" + std::to_string(slot) + "]",
                           slot, static_cast<std::uint64_t>(slot) *
                                     kVolumeHeaderSize,
                           kVolumeHeaderSize);
            }
            addFinding(Code::NoValidVolumeHeader,
                       "no CRC-valid volume header with matching magic exists");
            return false;
        }

        std::sort(candidates.begin(), candidates.end(),
                  [](const HeaderCandidate& left,
                     const HeaderCandidate& right) {
                      if (left.mirror_tid != right.mirror_tid) {
                          return left.mirror_tid < right.mirror_tid;
                      }
                      return left.slot < right.slot;
                  });
        active_header_ = candidates.back();

        result_.stats.valid_volume_headers =
            static_cast<std::uint32_t>(candidates.size());
        result_.stats.active_volume_slot = active_header_.slot;
        result_.stats.active_version = active_header_.version;
        result_.stats.mirror_tid = active_header_.mirror_tid;
        result_.stats.volume_size = active_header_.volume_size;

        if (active_header_.version != kSupportedVolumeVersion) {
            addFinding(Code::VolumeVersionUnsupported,
                       "unsupported volume version " +
                           std::to_string(active_header_.version) +
                           ", expected " +
                           std::to_string(kSupportedVolumeVersion),
                       nullptr,
                       "volume-header[" + std::to_string(active_header_.slot) +
                           "]",
                       active_header_.slot);
        }

        if (active_header_.volume_size != image_size_) {
            addFinding(Code::VolumeSizeConflict,
                       "volu_size " +
                           std::to_string(active_header_.volume_size) +
                           " conflicts with image length " +
                           std::to_string(image_size_),
                       nullptr,
                       "volume-header[" + std::to_string(active_header_.slot) +
                           "]",
                       active_header_.slot,
                       static_cast<std::uint64_t>(active_header_.slot) *
                           kVolumeHeaderSize);
        }
        return true;
    }

    void checkRootBlockSets(const std::array<BlockRefView, kBlockSetCount>& sroot,
                            const std::array<BlockRefView, kBlockSetCount>& freemap) {
        bool sroot_nonempty = false;
        bool freemap_nonempty = false;
        for (const BlockRefView& ref : sroot) {
            sroot_nonempty = sroot_nonempty || ref.type != BlockType::Empty;
        }
        for (const BlockRefView& ref : freemap) {
            freemap_nonempty = freemap_nonempty || ref.type != BlockType::Empty;
        }
        if (!sroot_nonempty) {
            addFinding(Code::RootBlockSetEmpty,
                       "sroot_blockset has no non-empty blockref", nullptr,
                       "sroot_blockset", active_header_.slot);
        }
        if (!freemap_nonempty) {
            addFinding(Code::RootBlockSetEmpty,
                       "freemap_blockset has no non-empty blockref", nullptr,
                       "freemap_blockset", active_header_.slot);
        }
    }

    void addHeaderReservations() {
        for (std::uint32_t slot = 0; slot < kMaxVolumeSlots; ++slot) {
            OccupancyRecord record;
            record.begin = static_cast<std::uint64_t>(slot) * kVolumeHeaderSize;
            record.end = record.begin + kVolumeHeaderSize;
            record.path = "volume-header-slot[" + std::to_string(slot) + "]";
            record.header_reserved = true;
            record.radix_valid = true;
            record.slot = slot;
            occupancy_.push_back(std::move(record));
        }
    }

    Frame makeRootFrame(BlocksetId blockset,
                        const std::array<BlockRefView, kBlockSetCount>& roots) {
        Frame frame;
        frame.synthetic = true;
        frame.blockset = blockset;
        frame.path = blockset == BlocksetId::Sroot ? "sroot_blockset"
                                                   : "freemap_blockset";
        for (std::uint32_t index = 0; index < kBlockSetCount; ++index) {
            if (roots[index].type == BlockType::Empty) {
                continue;
            }
            ChildEntry entry;
            entry.ref = roots[index];
            entry.entry_index = index;
            entry.path = (blockset == BlocksetId::Sroot ? "sroot[" : "freemap[") +
                          std::to_string(index) + "]";
            frame.children.push_back(std::move(entry));
        }
        validateSiblingOverlap(frame);
        return frame;
    }

    void validateKey(const BlockRefView& ref, const std::string& path) {
        if (ref.keybits > 63U) {
            addFinding(Code::InvalidKeyBits,
                       "keybits " + std::to_string(ref.keybits) +
                           " is outside the representable 64-bit radix range",
                       &ref, path);
            return;
        }
        const std::uint64_t span = 1ULL << ref.keybits;
        if (ref.key > std::numeric_limits<std::uint64_t>::max() - (span - 1U)) {
            addFinding(Code::KeyIntervalOverflow,
                       "key interval [key, key + 2^keybits - 1] overflows uint64",
                       &ref, path);
        }
    }

    void scanReference(const BlockRefView& ref, const std::string& path,
                       BlocksetId blockset) {
        if (ref.type_raw > static_cast<std::uint8_t>(BlockType::FreemapLeaf)) {
            addFinding(Code::UnknownBlockType,
                       "unknown blockref type " + std::to_string(ref.type_raw),
                       &ref, path);
        }

        validateKey(ref, path);
        const Geometry geometry =
            inspectGeometry(ref, result_.stats.volume_size, image_size_);

        if (!geometry.radix_valid) {
            addFinding(Code::InvalidRadix,
                       "radix " + std::to_string(ref.radix) +
                           " is outside the legal range [6, 16]",
                       &ref, path);
        } else {
            if (!geometry.alignment_valid) {
                addFinding(Code::PhysicalOffsetUnaligned,
                           "physical offset " + hexValue(ref.physical_offset) +
                               " is not aligned to block size " +
                               hexValue(geometry.size),
                           &ref, path);
            }
            if (geometry.overflow) {
                addFinding(Code::PhysicalRangeOverflow,
                           "offset + block size overflows uint64", &ref, path);
            } else {
                if (!geometry.within_volume) {
                    addFinding(Code::BlockOutsideVolume,
                               "block range [" + hexValue(ref.physical_offset) +
                                   ", " + hexValue(geometry.end) +
                                   ") is outside volu_size " +
                                   std::to_string(result_.stats.volume_size),
                               &ref, path);
                }
                if (!geometry.within_file) {
                    addFinding(Code::BlockOutsideFile,
                               "block range [" + hexValue(ref.physical_offset) +
                                   ", " + hexValue(geometry.end) +
                                   ") is outside image length " +
                                   std::to_string(image_size_),
                               &ref, path);
                }
            }
        }

        if (geometry.size_available && !geometry.overflow) {
            OccupancyRecord record;
            record.begin = ref.physical_offset;
            record.end = geometry.end;
            record.path = path;
            record.radix_valid = geometry.radix_valid;
            record.blockset = blockset;
            record.type = ref.type;
            occupancy_.push_back(std::move(record));
        }

        if (ref.type == BlockType::FreemapLeaf && geometry.radix_valid &&
            !geometry.overflow && geometry.end <= image_size_) {
            FreemapLeafData leaf;
            leaf.base_slot = ref.key;
            leaf.entry_count = geometry.size * 4U;
            leaf.bitmap.assign(image_ + ref.physical_offset,
                               image_ + geometry.end);
            freemap_leaves_.push_back(std::move(leaf));
            ++result_.stats.freemap_leaves;
        }
    }

    void parseContainerChildren(Frame& frame) {
        std::uint64_t entry_count = frame.size / kBlockRefSize;
        if (frame.owner.type == BlockType::Inode) {
            entry_count = std::min<std::uint64_t>(entry_count, kBlockSetCount);
        }

        for (std::uint64_t index = 0; index < entry_count; ++index) {
            const std::size_t position =
                static_cast<std::size_t>(frame.offset + index * kBlockRefSize);
            BlockRefView child = decodeBlockRef(image_ + position);
            if (child.type == BlockType::Empty) {
                continue;
            }
            ChildEntry entry;
            entry.ref = child;
            entry.entry_index = static_cast<std::uint32_t>(index);
            entry.path = frame.path + "/entry[" + std::to_string(index) + "]";
            frame.children.push_back(std::move(entry));
        }
    }

    void validateParentKeys(const Frame& frame) {
        const KeyInterval parent = makeKeyInterval(frame.owner);
        for (const ChildEntry& child : frame.children) {
            if (child.ref.keybits >= frame.owner.keybits) {
                addFinding(Code::KeyBitsNotDecreasing,
                           "child keybits " +
                               std::to_string(child.ref.keybits) +
                               " is not smaller than parent keybits " +
                               std::to_string(frame.owner.keybits),
                           &child.ref, child.path);
            }

            const KeyInterval child_interval = makeKeyInterval(child.ref);
            if (parent.valid && child_interval.valid &&
                !intervalsOverlap(parent, child_interval) &&
                (child_interval.begin < parent.begin ||
                 child_interval.last > parent.last)) {
                addFinding(Code::KeyIntervalOutOfParent,
                           "child key interval [" +
                               hexValue(child_interval.begin) + ", " +
                               hexValue(child_interval.last) +
                               "] is outside parent interval [" +
                               hexValue(parent.begin) + ", " +
                               hexValue(parent.last) + "]",
                           &child.ref, child.path);
            }
        }
    }

    void validateSiblingOverlap(const Frame& frame) {
        for (std::size_t left = 0; left < frame.children.size(); ++left) {
            const KeyInterval left_interval =
                makeKeyInterval(frame.children[left].ref);
            if (!left_interval.valid) {
                continue;
            }
            for (std::size_t right = left + 1;
                 right < frame.children.size(); ++right) {
                const KeyInterval right_interval =
                    makeKeyInterval(frame.children[right].ref);
                if (intervalsOverlap(left_interval, right_interval)) {
                    const ChildEntry& right_entry = frame.children[right];
                    addFinding(Code::SiblingKeyOverlap,
                              "sibling key interval overlaps " +
                                  frame.children[left].path +
                                  " and " + right_entry.path,
                              &right_entry.ref, right_entry.path);
                }
            }
        }
    }

    void runTraversal(std::vector<Frame>& frames) {
        while (!frames.empty()) {
            Frame& frame = frames.back();
            if (frame.next_child >= frame.children.size()) {
                if (!frame.synthetic) {
                    active_offsets_.erase(frame.offset);
                }
                frames.pop_back();
                continue;
            }

            ChildEntry entry = frame.children[frame.next_child];
            ++frame.next_child;
            const BlocksetId blockset = frame.blockset;
            const std::string path = entry.path;
            const BlockRefView ref = entry.ref;

            ++result_.stats.blockrefs_visited;
            if (result_.stats.blockrefs_visited >
                options_.max_reference_occurrences) {
                addFinding(Code::TraversalBudgetExceeded,
                           "controlled traversal exceeded max reference count " +
                               std::to_string(options_.max_reference_occurrences));
                budget_abort_ = true;
                return;
            }

            scanReference(ref, path, blockset);
            if (budget_abort_) {
                return;
            }

            if (!isContainerType(ref.type)) {
                continue;
            }

            const std::uint64_t physical_offset = ref.physical_offset;
            if (active_offsets_.count(physical_offset) != 0) {
                addFinding(Code::RadixCycle,
                           "child blockref points to ancestor physical block " +
                               hexValue(physical_offset),
                           &ref, path);
                continue;
            }
            if (expanded_offsets_.count(physical_offset) != 0) {
                addFinding(Code::SharedNodeDagBomb,
                           "container block " + hexValue(physical_offset) +
                               " is shared by multiple parent references",
                           &ref, path);
                continue;
            }

            const Geometry geometry =
                inspectGeometry(ref, result_.stats.volume_size, image_size_);
            if (!geometry.radix_valid || geometry.overflow ||
                geometry.end > image_size_) {
                continue;
            }
            if (geometry.size < kBlockRefSize) {
                addFinding(Code::ContainerPayloadTruncated,
                           "container block size " +
                               std::to_string(geometry.size) +
                               " is smaller than one 128-byte blockref",
                           &ref, path);
            }

            Frame child_frame;
            child_frame.path = path;
            child_frame.owner = ref;
            child_frame.synthetic = false;
            child_frame.blockset = blockset;
            child_frame.offset = physical_offset;
            child_frame.size = geometry.size;
            parseContainerChildren(child_frame);
            validateParentKeys(child_frame);
            validateSiblingOverlap(child_frame);

            active_offsets_.insert(physical_offset);
            expanded_offsets_.insert(physical_offset);
            frames.push_back(std::move(child_frame));
        }
    }

    void detectPhysicalOverlaps() {
        std::vector<std::size_t> order(occupancy_.size());
        for (std::size_t index = 0; index < order.size(); ++index) {
            order[index] = index;
        }
        std::sort(order.begin(), order.end(), [&](std::size_t left,
                                                 std::size_t right) {
            const OccupancyRecord& left_record = occupancy_[left];
            const OccupancyRecord& right_record = occupancy_[right];
            if (left_record.begin != right_record.begin) {
                return left_record.begin < right_record.begin;
            }
            if (left_record.end != right_record.end) {
                return left_record.end < right_record.end;
            }
            return left < right;
        });

        std::multiset<std::pair<std::uint64_t, std::size_t>> active;
        for (std::size_t order_index : order) {
            const OccupancyRecord& current = occupancy_[order_index];
            while (!active.empty() && active.begin()->first <= current.begin) {
                active.erase(active.begin());
            }

            std::size_t reported = 0;
            for (auto it = active.begin(); it != active.end() && reported < 8;
                 ++it, ++reported) {
                const OccupancyRecord& previous = occupancy_[it->second];
                const bool header_alias =
                    current.header_reserved || previous.header_reserved;
                const Code code = header_alias
                                      ? Code::VolumeHeaderRegionOverlap
                                      : Code::PhysicalIntervalOverlap;
                const std::uint32_t slot = current.header_reserved
                                                ? current.slot
                                                : previous.header_reserved
                                                      ? previous.slot
                                                      : 0xFFFFFFFFU;
                addFinding(code,
                           "physical intervals overlap: " + current.path +
                               " [" + hexValue(current.begin) + ", " +
                               hexValue(current.end) + ") and " +
                               previous.path + " [" +
                               hexValue(previous.begin) + ", " +
                               hexValue(previous.end) + ")",
                           nullptr, current.path, slot, current.begin,
                           current.end - current.begin);
            }
            active.insert({current.end, order_index});
        }
    }

    const FreemapLeafData* findFreemapLeaf(std::uint64_t slot) const {
        for (const FreemapLeafData& leaf : freemap_leaves_) {
            if (slot >= leaf.base_slot &&
                slot - leaf.base_slot < leaf.entry_count) {
                return &leaf;
            }
        }
        return nullptr;
    }

    void checkFreemapAliases() {
        for (const OccupancyRecord& record : occupancy_) {
            if (record.header_reserved ||
                record.blockset != BlocksetId::Sroot || !record.radix_valid) {
                continue;
            }

            const std::uint64_t first_slot =
                record.begin / kFreemapSlotSize;
            const std::uint64_t last_slot =
                (record.end - 1U) / kFreemapSlotSize;
            for (std::uint64_t slot = first_slot; slot <= last_slot; ++slot) {
                const FreemapLeafData* leaf = findFreemapLeaf(slot);
                if (leaf == nullptr) {
                    addFinding(Code::FreemapLeafMissing,
                               "active sroot block " + record.path +
                                   " maps to 16KiB slot " +
                                   std::to_string(slot) +
                                   " with no valid FREEMAP_LEAF coverage",
                               nullptr, record.path, active_header_.slot,
                               slot * kFreemapSlotSize, kFreemapSlotSize);
                    continue;
                }

                const std::uint64_t relative = slot - leaf->base_slot;
                const std::size_t byte_index =
                    static_cast<std::size_t>(relative / 4U);
                if (byte_index >= leaf->bitmap.size()) {
                    addFinding(Code::FreemapLeafMissing,
                               "FREEMAP_LEAF bitmap is too short for slot " +
                                   std::to_string(slot),
                               nullptr, record.path, active_header_.slot,
                               slot * kFreemapSlotSize, kFreemapSlotSize);
                    continue;
                }
                const unsigned shift =
                    static_cast<unsigned>((relative % 4U) * 2U);
                const std::uint8_t state =
                    static_cast<std::uint8_t>((leaf->bitmap[byte_index] >> shift) &
                                              0x3U);
                if (state == static_cast<std::uint8_t>(FreemapState::Unallocated)) {
                    addFinding(Code::FreemapUnallocatedAlias,
                               "active sroot block " + record.path +
                                   " occupies 16KiB slot " +
                                   std::to_string(slot) +
                                   " marked unallocated (00) by Freemap",
                               nullptr, record.path, active_header_.slot,
                               slot * kFreemapSlotSize, kFreemapSlotSize);
                }
            }
        }
    }
};

}  // namespace

std::uint32_t crc32Ieee(const std::uint8_t* data, std::size_t size) {
    std::uint32_t table[256];
    for (std::uint32_t index = 0; index < 256U; ++index) {
        std::uint32_t value = index;
        for (unsigned bit = 0; bit < 8U; ++bit) {
            value = (value & 1U) != 0U ? (0xEDB88320U ^ (value >> 1))
                                      : (value >> 1);
        }
        table[index] = value;
    }

    std::uint32_t crc = 0xFFFFFFFFU;
    for (std::size_t index = 0; index < size; ++index) {
        crc = table[(crc ^ data[index]) & 0xFFU] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFU;
}

std::string codeName(Code code) {
    switch (code) {
        case Code::None:
            return "CLEAN";
        case Code::ImageEmpty:
            return "IMAGE_EMPTY";
        case Code::ImageReadFailed:
            return "IMAGE_READ_FAILED";
        case Code::VolumeHeaderTruncated:
            return "VOLUME_HEADER_TRUNCATED";
        case Code::VolumeMagicMismatch:
            return "VOLUME_MAGIC_MISMATCH";
        case Code::VolumeHeaderCrcInvalid:
            return "VOLUME_HEADER_CRC_INVALID";
        case Code::VolumeVersionUnsupported:
            return "VOLUME_VERSION_UNSUPPORTED";
        case Code::NoValidVolumeHeader:
            return "NO_VALID_VOLUME_HEADER";
        case Code::VolumeSizeConflict:
            return "VOLUME_SIZE_CONFLICT";
        case Code::RootBlockSetEmpty:
            return "ROOT_BLOCKSET_EMPTY";
        case Code::UnknownBlockType:
            return "UNKNOWN_BLOCK_TYPE";
        case Code::InvalidKeyBits:
            return "INVALID_KEYBITS";
        case Code::KeyIntervalOverflow:
            return "KEY_INTERVAL_OVERFLOW";
        case Code::InvalidRadix:
            return "INVALID_RADIX";
        case Code::PhysicalOffsetUnaligned:
            return "PHYSICAL_OFFSET_UNALIGNED";
        case Code::PhysicalRangeOverflow:
            return "PHYSICAL_RANGE_OVERFLOW";
        case Code::BlockOutsideVolume:
            return "BLOCK_OUTSIDE_VOLUME";
        case Code::BlockOutsideFile:
            return "BLOCK_OUTSIDE_FILE";
        case Code::VolumeHeaderRegionOverlap:
            return "VOLUME_HEADER_REGION_OVERLAP";
        case Code::PhysicalIntervalOverlap:
            return "PHYSICAL_INTERVAL_OVERLAP";
        case Code::ContainerPayloadTruncated:
            return "CONTAINER_PAYLOAD_TRUNCATED";
        case Code::RadixCycle:
            return "RADIX_TREE_CYCLE";
        case Code::SharedNodeDagBomb:
            return "SHARED_NODE_DAG_BOMB";
        case Code::KeyBitsNotDecreasing:
            return "KEYBITS_NOT_DECREASING";
        case Code::KeyIntervalOutOfParent:
            return "KEY_INTERVAL_OUT_OF_PARENT";
        case Code::SiblingKeyOverlap:
            return "SIBLING_KEY_OVERLAP";
        case Code::FreemapLeafMissing:
            return "FREEMAP_LEAF_MISSING";
        case Code::FreemapUnallocatedAlias:
            return "FREEMAP_UNALLOCATED_ALIAS";
        case Code::TraversalBudgetExceeded:
            return "TRAVERSAL_BUDGET_EXCEEDED";
    }
    return "UNKNOWN_CODE";
}

std::string severityName(Severity severity) {
    return severity == Severity::Critical ? "CRITICAL" : "HIGH";
}

bool AuditResult::hasCode(Code code) const {
    return find(code) != nullptr;
}

const Finding* AuditResult::find(Code code) const {
    for (const Finding& finding : findings) {
        if (finding.code == code) {
            return &finding;
        }
    }
    return nullptr;
}

std::string AuditResult::report() const {
    std::ostringstream output;
    output << (clean ? "HAMMER2 image audit: CLEAN"
                     : "HAMMER2 image audit: REJECTED")
           << '\n';
    output << "image_bytes=" << stats.image_bytes
           << " valid_headers=" << stats.valid_volume_headers
           << " active_slot=" << stats.active_volume_slot
           << " mirror_tid=" << stats.mirror_tid
           << " volu_size=" << stats.volume_size
           << " refs=" << stats.blockrefs_visited
           << " intervals=" << stats.physical_intervals_indexed
           << " freemap_leaves=" << stats.freemap_leaves << '\n';
    for (const Finding& finding : findings) {
        output << '[' << severityName(finding.severity) << "] "
               << finding.code_name;
        if (!finding.path.empty()) {
            output << " @ " << finding.path;
        }
        output << ": " << finding.message << '\n';
    }
    return output.str();
}

AuditResult auditBytes(const std::uint8_t* image, std::size_t size,
                       const AuditOptions& options) {
    Auditor auditor(image, size, options);
    return auditor.run();
}

AuditResult auditVector(const std::vector<std::uint8_t>& image,
                        const AuditOptions& options) {
    return auditBytes(image.data(), image.size(), options);
}

AuditResult auditFile(const std::string& path, const AuditOptions& options) {
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    if (!stream.is_open()) {
        AuditResult result;
        result.clean = false;
        Finding finding;
        finding.code = Code::ImageReadFailed;
        finding.severity = Severity::Critical;
        finding.code_name = codeName(Code::ImageReadFailed);
        finding.message = "cannot open image file: " + path;
        result.findings.push_back(std::move(finding));
        return result;
    }

    const std::streamoff length = stream.tellg();
    if (length < 0) {
        AuditResult result;
        result.clean = false;
        Finding finding;
        finding.code = Code::ImageReadFailed;
        finding.severity = Severity::Critical;
        finding.code_name = codeName(Code::ImageReadFailed);
        finding.message = "cannot determine image file size: " + path;
        result.findings.push_back(std::move(finding));
        return result;
    }

    std::vector<std::uint8_t> image(static_cast<std::size_t>(length));
    stream.seekg(0, std::ios::beg);
    if (length > 0) {
        stream.read(reinterpret_cast<char*>(image.data()), length);
    }
    if (!stream) {
        AuditResult result;
        result.clean = false;
        Finding finding;
        finding.code = Code::ImageReadFailed;
        finding.severity = Severity::Critical;
        finding.code_name = codeName(Code::ImageReadFailed);
        finding.message = "cannot read complete image file: " + path;
        result.findings.push_back(std::move(finding));
        return result;
    }
    return auditVector(image, options);
}

}  // namespace h2audit
