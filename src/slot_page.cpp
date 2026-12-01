#include "aries/slot_page.hpp"

#include <cstring>
#include <sstream>

namespace aries {

namespace {

constexpr size_t kOffMagic = 0;
constexpr size_t kOffPageId = 4;
constexpr size_t kOffPageLsn = 8;
constexpr size_t kOffSlotCount = 16;
constexpr size_t kOffDataStart = 18;
constexpr size_t kOffHeaderSize = 20;
constexpr size_t kOffFlags = 22;

size_t entryOffset(SlotId slot_id) {
    return static_cast<size_t>(kPageHeaderSize) +
           static_cast<size_t>(kSlotEntrySize) * static_cast<size_t>(slot_id);
}

}  // namespace

SlottedPage::SlottedPage(std::vector<uint8_t> bytes)
    : bytes_(std::move(bytes)) {
    if (bytes_.size() != kPageSize) {
        throw AriesError("SlottedPage requires exactly kPageSize bytes");
    }
}

SlottedPage SlottedPage::empty(PageId page_id) {
    SlottedPage page;
    page.bytes_.assign(static_cast<size_t>(kPageSize), 0);
    storeLeU32(page.bytes_.data() + kOffMagic, kMagic);
    storeLeU32(page.bytes_.data() + kOffPageId, page_id);
    storeLeU64(page.bytes_.data() + kOffPageLsn, kInvalidLsn);
    storeLeU16(page.bytes_.data() + kOffSlotCount, 0);
    storeLeU16(page.bytes_.data() + kOffDataStart,
               static_cast<uint16_t>(kPageSize));
    storeLeU16(page.bytes_.data() + kOffHeaderSize,
               static_cast<uint16_t>(kPageHeaderSize));
    storeLeU16(page.bytes_.data() + kOffFlags, 0);
    return page;
}

SlottedPage SlottedPage::fromBytes(const std::vector<uint8_t>& bytes) {
    return SlottedPage(bytes);
}

bool SlottedPage::hasValidMagic() const {
    return bytes_.size() == kPageSize &&
           loadLeU32(bytes_.data() + kOffMagic) == kMagic;
}

PageId SlottedPage::pageId() const {
    return loadLeU32(bytes_.data() + kOffPageId);
}

void SlottedPage::setPageId(PageId page_id) {
    storeLeU32(bytes_.data() + kOffPageId, page_id);
}

Lsn SlottedPage::pageLsn() const {
    return loadLeU64(bytes_.data() + kOffPageLsn);
}

void SlottedPage::setPageLsn(Lsn lsn) {
    storeLeU64(bytes_.data() + kOffPageLsn, lsn);
}

uint16_t SlottedPage::slotCount() const {
    return loadLeU16(bytes_.data() + kOffSlotCount);
}

uint16_t SlottedPage::dataStart() const {
    return loadLeU16(bytes_.data() + kOffDataStart);
}

uint16_t SlottedPage::readEntryOffset(SlotId slot_id) const {
    const size_t at = entryOffset(slot_id);
    if (at + 2 > bytes_.size()) {
        throw AriesError("slot directory entry out of bounds");
    }
    return loadLeU16(bytes_.data() + at);
}

uint16_t SlottedPage::readEntryLength(SlotId slot_id) const {
    const size_t at = entryOffset(slot_id) + 2;
    if (at + 2 > bytes_.size()) {
        throw AriesError("slot directory entry out of bounds");
    }
    return loadLeU16(bytes_.data() + at);
}

void SlottedPage::writeEntry(SlotId slot_id, uint16_t offset,
                            uint16_t length) {
    const size_t at = entryOffset(slot_id);
    if (at + kSlotEntrySize > bytes_.size()) {
        throw AriesError("slot directory entry out of bounds");
    }
    storeLeU16(bytes_.data() + at, offset);
    storeLeU16(bytes_.data() + at + 2, length);
}

void SlottedPage::setSlotCount(uint16_t count) {
    storeLeU16(bytes_.data() + kOffSlotCount, count);
}

void SlottedPage::setDataStart(uint16_t offset) {
    storeLeU16(bytes_.data() + kOffDataStart, offset);
}

void SlottedPage::checkRange(size_t offset, size_t length) const {
    if (offset > bytes_.size() || length > bytes_.size() - offset) {
        throw AriesError("slot data range outside page");
    }
}

void SlottedPage::writeRaw(size_t offset, const uint8_t* data,
                           size_t length) {
    checkRange(offset, length);
    if (length != 0) {
        std::memcpy(bytes_.data() + offset, data, length);
    }
}

void SlottedPage::ensureCapacityForSlot(SlotId slot_id) const {
    const size_t end = entryOffset(slot_id) + kSlotEntrySize;
    if (slot_id >= kMaxSlotsPerPage || end > kPageSize) {
        throw AriesError("slot id exceeds page slot capacity");
    }
}

std::optional<SlotImage> SlottedPage::slotImage(SlotId slot_id) const {
    if (slot_id >= static_cast<SlotId>(slotCount())) {
        return std::nullopt;
    }
    const uint16_t offset = readEntryOffset(slot_id);
    const uint16_t length = readEntryLength(slot_id);
    SlotImage image;
    image.offset = offset;
    image.length = length;
    if (length != 0) {
        checkRange(offset, length);
        image.data.assign(bytes_.begin() + static_cast<ptrdiff_t>(offset),
                          bytes_.begin() +
                              static_cast<ptrdiff_t>(offset) + length);
    }
    return image;
}

bool SlottedPage::isSlotLive(SlotId slot_id) const {
    if (slot_id >= static_cast<SlotId>(slotCount())) {
        return false;
    }
    return readEntryLength(slot_id) != 0;
}

SlotId SlottedPage::insertSlot(const std::vector<uint8_t>& data) {
    const SlotId new_id = static_cast<SlotId>(slotCount());
    ensureCapacityForSlot(new_id);

    const uint32_t directory_end =
        kPageHeaderSize +
        kSlotEntrySize * static_cast<uint32_t>(new_id + 1);
    const uint32_t current_start = static_cast<uint32_t>(dataStart());
    if (data.size() > current_start) {
        throw AriesError("slotted page is full");
    }
    const uint32_t new_start =
        current_start - static_cast<uint32_t>(data.size());
    if (new_start < directory_end) {
        throw AriesError("slotted page is full");
    }

    const uint16_t offset = checkedU16(new_start, "slot offset");
    const uint16_t length = checkedU16(data.size(), "slot length");
    writeRaw(static_cast<size_t>(offset), data.data(), data.size());
    writeEntry(new_id, offset, length);
    setSlotCount(static_cast<uint16_t>(new_id + 1U));
    setDataStart(offset);
    return new_id;
}

SlotImage SlottedPage::updateSlot(SlotId slot_id,
                                  const std::vector<uint8_t>& data) {
    if (slot_id >= static_cast<SlotId>(slotCount())) {
        throw AriesError("update of unknown slot");
    }
    const uint16_t old_offset = readEntryOffset(slot_id);
    const uint16_t old_length = readEntryLength(slot_id);
    const uint16_t new_length = checkedU16(data.size(), "slot length");

    uint16_t new_offset = old_offset;
    if (new_length <= old_length) {
        writeRaw(old_offset, data.data(), data.size());
        writeEntry(slot_id, old_offset, new_length);
    } else {
        const uint32_t directory_end =
            kPageHeaderSize +
            kSlotEntrySize * static_cast<uint32_t>(slotCount());
        const uint32_t current_start = static_cast<uint32_t>(dataStart());
        if (data.size() > current_start) {
            throw AriesError("slotted page is full after growth");
        }
        const uint32_t relocated =
            current_start - static_cast<uint32_t>(data.size());
        if (relocated < directory_end) {
            throw AriesError("slotted page is full after growth");
        }
        new_offset = checkedU16(relocated, "relocated slot offset");
        writeRaw(static_cast<size_t>(new_offset), data.data(), data.size());
        writeEntry(slot_id, new_offset, new_length);
        setDataStart(new_offset);
    }

    SlotImage image;
    image.offset = new_offset;
    image.length = new_length;
    image.data = data;
    return image;
}

void SlottedPage::eraseSlot(SlotId slot_id) {
    if (slot_id >= static_cast<SlotId>(slotCount())) {
        throw AriesError("erase of unknown slot");
    }
    writeEntry(slot_id, 0, 0);
}

void SlottedPage::putImage(SlotId slot_id, const SlotImage& image) {
    ensureCapacityForSlot(slot_id);
    if (image.data.size() != static_cast<size_t>(image.length)) {
        throw AriesError("slot image length/data mismatch");
    }
    checkRange(image.offset, image.length);

    if (slot_id >= static_cast<SlotId>(slotCount())) {
        setSlotCount(checkedU16(static_cast<size_t>(slot_id) + 1U,
                                 "slot count"));
    }
    if (image.length != 0) {
        writeRaw(image.offset, image.data.data(), image.data.size());
        const uint16_t watermark = dataStart();
        if (image.offset < watermark) {
            setDataStart(image.offset);
        }
    }
    writeEntry(slot_id, image.offset, image.length);
}

void SlottedPage::removeImage(SlotId slot_id) {
    ensureCapacityForSlot(slot_id);
    if (slot_id >= static_cast<SlotId>(slotCount())) {
        setSlotCount(checkedU16(static_cast<size_t>(slot_id) + 1U,
                                 "slot count"));
    }
    writeEntry(slot_id, 0, 0);
}

void SlottedPage::rebuildDataStart() {
    uint16_t watermark = static_cast<uint16_t>(kPageSize);
    const uint16_t count = slotCount();
    for (uint16_t i = 0; i < count; ++i) {
        const uint16_t length = readEntryLength(static_cast<SlotId>(i));
        if (length != 0) {
            const uint16_t offset = readEntryOffset(static_cast<SlotId>(i));
            if (offset < watermark) {
                watermark = offset;
            }
        }
    }
    setDataStart(watermark);
}

std::string SlottedPage::debugDump() const {
    std::ostringstream out;
    out << "page id=" << pageId() << " lsn=" << pageLsn()
        << " slots=" << slotCount() << " dataStart=" << dataStart() << '\n';
    for (uint16_t i = 0; i < slotCount(); ++i) {
        const SlotId id = static_cast<SlotId>(i);
        const uint16_t off = readEntryOffset(id);
        const uint16_t len = readEntryLength(id);
        out << "  slot " << i << " off=" << off << " len=" << len;
        if (len != 0) {
            out << " bytes=";
            const auto image = slotImage(id);
            if (image.has_value()) {
                for (uint8_t b : image->data) {
                    const char hex[] = "0123456789abcdef";
                    out << hex[(b >> 4) & 0xF] << hex[b & 0xF];
                }
            }
        }
        out << '\n';
    }
    return out.str();
}

}  // namespace aries
