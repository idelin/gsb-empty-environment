#include "test_framework.hpp"
#include "test_util.hpp"

#include <vector>

using namespace aries;
using namespace aries_test;

TEST_CASE("slot_page", "insert_read_update_erase") {
    SlottedPage page = SlottedPage::empty(3);
    REQUIRE(page.hasValidMagic());
    REQUIRE_EQ(page.pageId(), PageId{3});
    REQUIRE_EQ(page.slotCount(), uint16_t{0});
    REQUIRE_EQ(page.dataStart(), static_cast<uint16_t>(kPageSize));

    const std::vector<uint8_t> a = {1, 2, 3, 4};
    const std::vector<uint8_t> b(100, 0xAB);
    const std::vector<uint8_t> c = patternPayload(7, 37);

    const SlotId s0 = page.insertSlot(a);
    const SlotId s1 = page.insertSlot(b);
    const SlotId s2 = page.insertSlot(c);
    REQUIRE_EQ(s0, SlotId{0});
    REQUIRE_EQ(s1, SlotId{1});
    REQUIRE_EQ(s2, SlotId{2});
    REQUIRE_EQ(page.slotCount(), uint16_t{3});

    auto img0 = page.slotImage(s0);
    REQUIRE(img0.has_value());
    REQUIRE(img0->data == a);
    REQUIRE_EQ(img0->length, static_cast<uint16_t>(a.size()));
    REQUIRE(page.isSlotLive(s1));
    REQUIRE(page.slotImage(99) == std::nullopt);

    // In-place shrink keeps the same offset.
    const uint16_t off0 = page.slotImage(s0)->offset;
    const std::vector<uint8_t> short_a = {9, 9};
    SlotImage updated = page.updateSlot(s0, short_a);
    REQUIRE_EQ(updated.offset, off0);
    REQUIRE_EQ(updated.length, uint16_t{2});
    REQUIRE(page.slotImage(s0)->data == short_a);

    // Growth relocates the slot toward the tail.
    const std::vector<uint8_t> big(300, 0xCD);
    SlotImage grown = page.updateSlot(s1, big);
    REQUIRE_EQ(grown.length, static_cast<uint16_t>(big.size()));
    REQUIRE(page.slotImage(s1)->data == big);

    // Erase tombstones the slot.
    page.eraseSlot(s2);
    REQUIRE(!page.isSlotLive(s2));
    auto tomb = page.slotImage(s2);
    REQUIRE(tomb.has_value());
    REQUIRE_EQ(tomb->length, uint16_t{0});

    // Bytes survive a serialize/parse round trip.
    SlottedPage restored = SlottedPage::fromBytes(page.bytes());
    REQUIRE(restored.bytes() == page.bytes());
    REQUIRE(restored.slotImage(s1)->data == big);
    REQUIRE(!restored.isSlotLive(s2));
}

TEST_CASE("slot_page", "physical_image_application_is_idempotent") {
    SlottedPage original = SlottedPage::empty(0);
    const SlotId id = original.insertSlot(patternPayload(42, 64));
    const SlotImage image = *original.slotImage(id);

    SlottedPage target = SlottedPage::empty(0);
    target.putImage(id, image);
    target.setPageLsn(100);
    const std::vector<uint8_t> first = target.bytes();

    // Re-applying the same logged image (e.g. redo after a nested crash)
    // must reproduce the exact same page bytes.
    target.putImage(id, image);
    target.setPageLsn(100);
    REQUIRE(target.bytes() == first);
    REQUIRE(target.slotImage(id)->data == image.data);

    // Removing the image is also stable.
    target.removeImage(id);
    const std::vector<uint8_t> removed = target.bytes();
    target.removeImage(id);
    REQUIRE(target.bytes() == removed);
    REQUIRE(!target.isSlotLive(id));
}

TEST_CASE("slot_page", "capacity_limit_is_enforced") {
    SlottedPage page = SlottedPage::empty(0);
    // Zero-length slots consume one 4-byte directory entry each.
    for (uint32_t i = 0; i < kMaxSlotsPerPage; ++i) {
        SlotId id = page.insertSlot({});
        REQUIRE_EQ(id, static_cast<SlotId>(i));
    }
    REQUIRE_EQ(page.slotCount(), static_cast<uint16_t>(kMaxSlotsPerPage));
    REQUIRE_THROWS(page.insertSlot({1}), AriesError);
}

TEST_CASE("slot_page", "rebuild_data_start_after_restores") {
    SlottedPage page = SlottedPage::empty(1);
    const SlotId s0 = page.insertSlot(std::vector<uint8_t>(16, 0x11));
    const SlotId s1 = page.insertSlot(std::vector<uint8_t>(32, 0x22));
    const uint16_t watermark_before = page.dataStart();
    REQUIRE(watermark_before < static_cast<uint16_t>(kPageSize));

    // Restore s0 to an older, higher-offset image (undo of a relocation).
    SlotImage old_image;
    old_image.offset = static_cast<uint16_t>(kPageSize - 16);
    old_image.length = 16;
    old_image.data.assign(16, 0x01);
    page.putImage(s0, old_image);
    page.rebuildDataStart();

    // The live s1 data is at the lowest offset; watermark must not move above
    // it and reads remain authoritative via directory entries.
    REQUIRE(page.slotImage(s1)->data == std::vector<uint8_t>(32, 0x22));
    REQUIRE(page.slotImage(s0)->data == std::vector<uint8_t>(16, 0x01));
    REQUIRE(page.dataStart() <= page.slotImage(s1)->offset);
    (void)s0;
}
