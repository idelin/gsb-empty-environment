#pragma once

#include "aries/types.hpp"

#include <array>
#include <optional>
#include <vector>

namespace aries {

// A fixed-size (4096 byte) slotted page.
//
// Layout (little-endian):
//   [0, 32)   page header
//   [32, ...) slot directory: one 4-byte entry per slot
//             entry i lives at kPageHeaderSize + 4*i and stores
//             { uint16 data_offset; uint16 data_length }
//   [..., 4096) data area, growing backwards from kPageSize.
//
// Slot data is addressed through directory entries, so the directory is the
// authoritative mapping from slot id to physical bytes.
class SlottedPage {
public:
    static constexpr uint32_t kMagic = 0x47505241U;  // bytes 'A','R','P','G'

    SlottedPage() = default;
    explicit SlottedPage(std::vector<uint8_t> bytes);

    static SlottedPage empty(PageId page_id);
    static SlottedPage fromBytes(const std::vector<uint8_t>& bytes);

    const std::vector<uint8_t>& bytes() const { return bytes_; }
    std::vector<uint8_t>& mutableBytes() { return bytes_; }

    bool hasValidMagic() const;
    PageId pageId() const;
    void setPageId(PageId page_id);

    Lsn pageLsn() const;
    void setPageLsn(Lsn lsn);

    uint16_t slotCount() const;
    uint16_t dataStart() const;

    // Returns the slot image, or std::nullopt if slot_id is outside the
    // directory. A tombstoned slot (length == 0) is returned as an image with
    // an empty data vector.
    std::optional<SlotImage> slotImage(SlotId slot_id) const;
    bool isSlotLive(SlotId slot_id) const;

    // Allocates a new slot whose payload is copied at the tail of the data
    // area. Returns the new slot id. Throws AriesError when the page is full.
    SlotId insertSlot(const std::vector<uint8_t>& data);

    // Replaces a slot payload. In-place when the new payload fits the current
    // length; otherwise relocates the slot towards the tail. Returns the new
    // physical image.
    SlotImage updateSlot(SlotId slot_id, const std::vector<uint8_t>& data);

    // Marks a slot as a tombstone (directory entry zeroed).
    void eraseSlot(SlotId slot_id);

    // Physically installs a logged slot image (redo of UPDATE / CLR). The
    // image's offset/length are the exact physical locations recorded in the
    // log, which makes re-application idempotent.
    void putImage(SlotId slot_id, const SlotImage& image);

    // Removes a slot image (undo of an insert / redo of a deletion CLR).
    void removeImage(SlotId slot_id);

    // Recomputes the data-area watermark from live directory entries.
    void rebuildDataStart();

    std::string debugDump() const;

private:
    uint16_t readEntryOffset(SlotId slot_id) const;
    uint16_t readEntryLength(SlotId slot_id) const;
    void writeEntry(SlotId slot_id, uint16_t offset, uint16_t length);
    void setSlotCount(uint16_t count);
    void setDataStart(uint16_t offset);
    void writeRaw(size_t offset, const uint8_t* data, size_t length);
    void ensureCapacityForSlot(SlotId slot_id) const;
    void checkRange(size_t offset, size_t length) const;

    std::vector<uint8_t> bytes_;
};

}  // namespace aries
