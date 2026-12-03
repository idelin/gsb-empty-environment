#include "vbtree/vbtree.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iostream>
#include <limits>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

void fail(const std::string& message, int line) {
    ++g_failures;
    std::cerr << "FAIL line " << line << ": " << message << '\n';
}

void check(bool condition, const std::string& message, int line) {
    ++g_checks;
    if (!condition) {
        fail(message, line);
    }
}

template <typename A, typename B>
void checkEqual(const A& actual, const B& expected,
                const std::string& message, int line) {
    ++g_checks;
    if (!(actual == expected)) {
        std::cerr << "FAIL line " << line << ": " << message
                  << " (actual=" << actual << ", expected=" << expected
                  << ")\n";
        ++g_failures;
    }
}

template <typename Exception, typename Fn>
void checkThrow(Fn&& fn, const std::string& message, int line) {
    ++g_checks;
    try {
        fn();
    } catch (const Exception&) {
        return;
    } catch (const std::exception& ex) {
        fail(message + " (wrong exception: " + ex.what() + ")", line);
        return;
    }
    fail(message + " (no exception)", line);
}

#define CHECK(condition) check((condition), #condition, __LINE__)
#define CHECK_EQ(actual, expected) \
    checkEqual((actual), (expected), #actual " == " #expected, __LINE__)
#define CHECK_THROW(type, expression) \
    checkThrow<type>([&]() { expression; }, #expression, __LINE__)

std::vector<std::uint8_t> makeBytes(std::size_t size, std::uint32_t seed) {
    std::vector<std::uint8_t> out(size);
    for (std::size_t i = 0; i < out.size(); ++i) {
        out[i] = static_cast<std::uint8_t>(
            (seed * 131u + static_cast<std::uint32_t>(i) * 17u +
             (static_cast<std::uint32_t>(i) >> 3)) &
            0xffu);
    }
    return out;
}

class FailingPageStore : public vbtree::PageStore {
public:
    FailingPageStore(std::uint32_t pageSize, std::size_t allocationLimit)
        : inner_(pageSize), allocationLimit_(allocationLimit) {}

    std::uint32_t pageSize() const noexcept override {
        return inner_.pageSize();
    }
    std::uint32_t usableSize() const noexcept override {
        return inner_.usableSize();
    }
    std::uint32_t allocatePage() override {
        if (inner_.allocatedPageCount() >= allocationLimit_) {
            throw vbtree::OverflowError("injected allocation failure");
        }
        return inner_.allocatePage();
    }
    void freePage(std::uint32_t pageNumber) override {
        inner_.freePage(pageNumber);
    }
    std::uint8_t* pageData(std::uint32_t pageNumber) override {
        return inner_.pageData(pageNumber);
    }
    const std::uint8_t* pageData(std::uint32_t pageNumber) const override {
        return inner_.pageData(pageNumber);
    }
    bool isAllocated(std::uint32_t pageNumber) const override {
        return inner_.isAllocated(pageNumber);
    }
    std::size_t allocatedPageCount() const override {
        return inner_.allocatedPageCount();
    }
    std::size_t reusablePageCount() const {
        return inner_.reusablePageCount();
    }

private:
    vbtree::MemoryPageStore inner_;
    std::size_t allocationLimit_;
};

void testHeadersAndBoundary() {
    vbtree::PageConfig leaf;
    leaf.pageSize = 512;
    leaf.type = vbtree::PageType::LeafTable;
    vbtree::BTreePage page(leaf);
    CHECK_EQ(page.header().cellContentStart, 512u);
    CHECK_EQ(page.header().headerSize, 8u);
    CHECK_EQ(page.pointerArrayOffset(), 8u);
    CHECK_EQ(page.data()[0], 0x0du);
    CHECK_EQ(vbtree::readBe16(page.data().data() + 1), 0u);
    CHECK_EQ(vbtree::readBe16(page.data().data() + 3), 0u);
    CHECK_EQ(vbtree::readBe16(page.data().data() + 5), 512u);
    CHECK_EQ(page.data()[7], 0u);
    std::string error;
    CHECK(page.validate(&error));

    vbtree::PageConfig interior;
    interior.pageSize = 1024;
    interior.headerOffset = 100;
    interior.type = vbtree::PageType::InteriorTable;
    vbtree::BTreePage interiorPage(interior);
    CHECK_EQ(interiorPage.header().headerSize, 12u);
    CHECK_EQ(interiorPage.pointerArrayOffset(), 112u);
    CHECK_EQ(interiorPage.header().cellContentStart, 1024u);
    CHECK_EQ(interiorPage.data()[100], 0x05u);
    CHECK(interiorPage.validate(&error));

    vbtree::PageConfig giant;
    giant.pageSize = 65536;
    giant.type = vbtree::PageType::LeafTable;
    vbtree::BTreePage giantPage(giant);
    CHECK_EQ(giantPage.header().cellContentStart, 65536u);
    CHECK_EQ(vbtree::readBe16(giantPage.data().data() + 5), 0u);

    auto rawCell = makeBytes(65000, 11);
    auto inserted = giantPage.insertCell(0, rawCell);
    CHECK_EQ(inserted.cellOffset, 536u);
    CHECK_EQ(giantPage.header().cellContentStart, 536u);
    CHECK_EQ(giantPage.cellOffset(0), 536u);
    CHECK_EQ(vbtree::readBe16(giantPage.data().data() + 5), 536u);
    CHECK(giantPage.cellBytes(0) == rawCell);
    giantPage.eraseCell(0);
    CHECK_EQ(giantPage.cellCount(), 0u);
    const auto blocks = giantPage.freeblocks();
    CHECK_EQ(blocks.size(), std::size_t{1});
    CHECK_EQ(blocks[0].offset, 536u);
    CHECK_EQ(blocks[0].size, 65000u);
    giantPage.defragment();
    CHECK_EQ(giantPage.header().cellContentStart, 65536u);
    CHECK_EQ(vbtree::readBe16(giantPage.data().data() + 5), 0u);
    CHECK(giantPage.validate(&error));

    vbtree::PageConfig giantWithDatabaseHeader = giant;
    giantWithDatabaseHeader.headerOffset = 100;
    vbtree::BTreePage giantOffsetPage(giantWithDatabaseHeader);
    CHECK_EQ(giantOffsetPage.header().cellContentStart, 65536u);
    CHECK_EQ(vbtree::readBe16(giantOffsetPage.data().data() + 105), 0u);
    CHECK_EQ(giantOffsetPage.pointerArrayOffset(), 108u);
    CHECK(giantOffsetPage.validate(&error));

    vbtree::BTreePage maximumOffsetPage(giant);
    auto oneByteCell = makeBytes(1, 123);
    auto maxOffsetInsert = maximumOffsetPage.insertCell(0, oneByteCell);
    CHECK_EQ(maxOffsetInsert.cellOffset, 65535u);
    CHECK_EQ(vbtree::readBe16(maximumOffsetPage.data().data() + 8), 0xffffu);
    CHECK_EQ(vbtree::readBe16(maximumOffsetPage.data().data() + 5), 0xffffu);
    CHECK(maximumOffsetPage.cellBytes(0) == oneByteCell);
    maximumOffsetPage.eraseCell(0);
    CHECK_EQ(maximumOffsetPage.header().fragmentedFreeBytes, 1u);
    maximumOffsetPage.defragment();
    CHECK_EQ(maximumOffsetPage.header().cellContentStart, 65536u);

    std::vector<std::uint8_t> image(1024, 0);
    vbtree::PageHeader header;
    header.type = vbtree::PageType::InteriorIndex;
    header.headerOffset = 100;
    header.headerSize = 12;
    header.cellContentStart = 1024;
    header.rightChildPage = 77;
    vbtree::writePageHeader(image.data(), 1024, header);
    const auto parsed = vbtree::readPageHeader(image.data(), 1024, 100);
    CHECK_EQ(static_cast<int>(parsed.type), 0x02);
    CHECK_EQ(parsed.rightChildPage, 77u);
    CHECK_EQ(parsed.headerSize, 12u);
}

void testFreeblockOrderAndCoalescing() {
    vbtree::PageConfig config;
    config.pageSize = 512;
    vbtree::BTreePage page(config);
    auto a = makeBytes(10, 1);
    auto b = makeBytes(10, 2);
    auto c = makeBytes(10, 3);
    page.insertCell(0, a);
    page.insertCell(1, b);
    page.insertCell(2, c);
    CHECK_EQ(page.cellOffset(0), 502u);
    CHECK_EQ(page.cellOffset(1), 492u);
    CHECK_EQ(page.cellOffset(2), 482u);

    page.eraseCell(1);
    auto blocks = page.freeblocks();
    CHECK_EQ(blocks.size(), std::size_t{1});
    CHECK_EQ(blocks[0].offset, 492u);
    CHECK_EQ(blocks[0].size, 10u);
    CHECK_EQ(page.header().fragmentedFreeBytes, 0u);

    page.eraseCell(1);
    blocks = page.freeblocks();
    CHECK_EQ(blocks.size(), std::size_t{1});
    CHECK_EQ(blocks[0].offset, 482u);
    CHECK_EQ(blocks[0].size, 20u);

    page.eraseCell(0);
    blocks = page.freeblocks();
    CHECK_EQ(blocks.size(), std::size_t{1});
    CHECK_EQ(blocks[0].offset, 482u);
    CHECK_EQ(blocks[0].size, 30u);
    CHECK_EQ(page.stats().fragmentedFreeBytes, 0u);
    CHECK_EQ(page.header().cellContentStart, 482u);

    auto extra = makeBytes(22, 4);
    page.insertCell(0, extra);
    blocks = page.freeblocks();
    CHECK_EQ(blocks.size(), std::size_t{1});
    CHECK_EQ(blocks[0].offset, 504u);
    CHECK_EQ(blocks[0].size, 8u);
    CHECK_EQ(page.cellOffset(0), 482u);
    CHECK(page.cellBytes(0) == extra);
    std::string error;
    CHECK(page.validate(&error));
}

void testTinyFragmentationAndDefrag() {
    vbtree::PageConfig config;
    config.pageSize = 512;
    vbtree::BTreePage page(config);
    std::vector<std::vector<std::uint8_t>> expected;
    for (int i = 0; i < 42; ++i) {
        expected.push_back(makeBytes(10, static_cast<std::uint32_t>(i + 20)));
        page.insertCell(page.cellCount(), expected.back());
    }
    CHECK_EQ(page.stats().unallocatedBytes, 0u);
    CHECK_EQ(page.stats().cellContentStart, 92u);

    page.eraseCell(5);
    page.eraseCell(3);
    page.eraseCell(1);
    CHECK_EQ(page.stats().unallocatedBytes, 6u);
    auto blocks = page.freeblocks();
    CHECK_EQ(blocks.size(), std::size_t{3});
    CHECK_EQ(blocks[0].offset, 452u);
    CHECK_EQ(blocks[1].offset, 472u);
    CHECK_EQ(blocks[2].offset, 492u);
    CHECK_EQ(page.stats().unallocatedBytes, 6u);
    CHECK_EQ(page.stats().totalFreeBytes, 36u);

    auto snapshot = [&]() {
        std::vector<std::vector<std::uint8_t>> cells;
        for (std::size_t i = 0; i < page.cellCount(); ++i) {
            cells.push_back(page.cellBytes(i));
        }
        return cells;
    };
    const auto before = snapshot();
    auto incoming = makeBytes(16, 99);
    const auto result = page.insertCell(0, incoming);
    CHECK(result.defragmented);
    CHECK_EQ(page.header().firstFreeblock, 0u);
    CHECK_EQ(page.header().fragmentedFreeBytes, 0u);
    CHECK_EQ(page.freeblocks().size(), std::size_t{0});
    CHECK(page.cellBytes(0) == incoming);
    for (std::size_t i = 0; i < before.size(); ++i) {
        CHECK(page.cellBytes(i + 1) == before[i]);
    }
    std::string error;
    CHECK(page.validate(&error));

    // Split a 30-byte freeblock with a 7-byte cell: the 3-byte tail must be
    // counted as fragmentation, not represented as an invalid freeblock.
    vbtree::BTreePage tiny(config);
    std::vector<std::vector<std::uint8_t>> tinyCells;
    for (int i = 0; i < 42; ++i) {
        tinyCells.push_back(
            makeBytes(10, static_cast<std::uint32_t>(i + 40)));
        tiny.insertCell(tiny.cellCount(), tinyCells.back());
    }
    tiny.eraseCell(1);
    CHECK_EQ(tiny.freeblocks().size(), std::size_t{1});
    CHECK_EQ(tiny.freeblocks()[0].size, 10u);
    auto seven = makeBytes(7, 7);
    auto insertResult = tiny.insertCell(1, seven);
    CHECK(insertResult.usedFreeblock);
    CHECK_EQ(tiny.stats().fragmentedFreeBytes, 3u);
    CHECK_EQ(tiny.data()[tiny.header().headerOffset + 7], 3u);
    CHECK_EQ(tiny.freeblocks().size(), std::size_t{0});
    CHECK(tiny.validate(&error));
}

void testExtremeFill() {
    for (std::uint32_t pageSize : {512u, 1024u, 4096u, 65536u}) {
        vbtree::PageConfig config;
        config.pageSize = pageSize;
        vbtree::BTreePage page(config);
        std::vector<std::vector<std::uint8_t>> cells;
        std::uint32_t seed = 1;
        while (true) {
            const std::uint32_t size =
                5u + (seed * 37u) % std::min<std::uint32_t>(120u,
                                                            pageSize / 8u);
            if (!page.canInsert(size)) {
                break;
            }
            auto bytes = makeBytes(size, seed++);
            const std::size_t index = cells.size() / 2u;
            page.insertCell(index, bytes);
            cells.insert(cells.begin() + static_cast<std::ptrdiff_t>(index),
                         bytes);
        }
        while (page.canInsert(5)) {
            auto bytes = makeBytes(5, seed++);
            const std::size_t index = cells.size() / 2u;
            page.insertCell(index, bytes);
            cells.insert(cells.begin() + static_cast<std::ptrdiff_t>(index),
                         bytes);
        }
        CHECK(!cells.empty());
        CHECK(!page.canInsert(5));
        for (std::size_t i = 0; i < cells.size(); ++i) {
            CHECK(page.cellBytes(i) == cells[i]);
        }
        CHECK_EQ(page.cellCount(), cells.size());
        CHECK_EQ(page.stats().totalFreeBytes, page.stats().unallocatedBytes +
                                                   page.stats().freeblockBytes +
                                                   page.stats().fragmentedFreeBytes);
        std::string error;
        CHECK(page.validate(&error));
        const std::uint32_t tooLarge = pageSize;
        CHECK(!page.canInsert(tooLarge));
        CHECK_THROW(vbtree::PageCapacityError,
                    page.insertCell(page.cellCount(), makeBytes(tooLarge, 1)));
    }
}

void testRandomPageChurn() {
    std::mt19937 rng(0x51a7u);
    for (std::uint32_t pageSize : {512u, 1024u, 4096u}) {
        vbtree::PageConfig config;
        config.pageSize = pageSize;
        vbtree::BTreePage page(config);
        std::vector<std::vector<std::uint8_t>> expected;
        for (int warmup = 0; warmup < 50; ++warmup) {
            const std::uint32_t size =
                4u + rng() % std::min<std::uint32_t>(100u, pageSize / 6u);
            if (!page.canInsert(size)) {
                break;
            }
            auto bytes = makeBytes(size, rng());
            const std::size_t index = rng() % (expected.size() + 1u);
            page.insertCell(index, bytes);
            expected.insert(
                expected.begin() + static_cast<std::ptrdiff_t>(index), bytes);
        }

        for (int step = 0; step < 1400; ++step) {
            const bool wantInsert = (rng() % 100u) < 58u;
            if (wantInsert) {
                const std::uint32_t size =
                    4u + rng() % std::min<std::uint32_t>(
                                     pageSize / 3u, 180u);
                if (page.canInsert(size)) {
                    auto bytes = makeBytes(size, rng());
                    const std::size_t index =
                        rng() % (expected.size() + 1u);
                    const auto result = page.insertCell(index, bytes);
                    (void)result;
                    expected.insert(expected.begin() +
                                        static_cast<std::ptrdiff_t>(index),
                                    bytes);
                }
            } else if (!expected.empty()) {
                const std::size_t index = rng() % expected.size();
                page.eraseCell(index);
                expected.erase(expected.begin() +
                               static_cast<std::ptrdiff_t>(index));
            }

            if ((step % 97) == 0) {
                page.defragment();
                for (std::size_t i = 0; i < expected.size(); ++i) {
                    CHECK(page.cellBytes(i) == expected[i]);
                }
            }
            std::string error;
            if (!page.validate(&error)) {
                fail("random page validation step " + std::to_string(step) +
                         ": " + error,
                     __LINE__);
                break;
            }
            CHECK_EQ(page.cellCount(), expected.size());
        }
        for (std::size_t i = 0; i < expected.size(); ++i) {
            CHECK(page.cellBytes(i) == expected[i]);
        }
    }
}

void testVarintsAndPayloadLayout() {
    const std::vector<std::uint64_t> values = {
        0u,
        1u,
        127u,
        128u,
        129u,
        16383u,
        16384u,
        (std::uint64_t{1} << 21) - 1u,
        std::uint64_t{1} << 21,
        (std::uint64_t{1} << 56) - 1u,
        std::uint64_t{1} << 56,
        std::numeric_limits<std::uint64_t>::max(),
    };
    for (std::uint64_t value : values) {
        const auto encoded = vbtree::encodeVarint(value);
        CHECK_EQ(encoded.size(), vbtree::varintLength(value));
        std::size_t consumed = 0;
        CHECK_EQ(vbtree::decodeVarint(encoded.data(), encoded.size(), &consumed),
                 value);
        CHECK_EQ(consumed, encoded.size());
    }
    std::vector<std::uint8_t> bad = {0x80};
    CHECK_THROW(vbtree::PageCorruption,
                vbtree::decodeVarint(bad.data(), bad.size()));

    vbtree::PageConfig config;
    config.pageSize = 512;
    config.type = vbtree::PageType::LeafTable;
    const auto layout477 =
        vbtree::calculatePayloadLayout(477, 512, vbtree::PageType::LeafTable);
    CHECK_EQ(layout477.minLocal, 39u);
    CHECK_EQ(layout477.maxLocal, 477u);
    CHECK_EQ(layout477.localSize, 477u);
    CHECK(!layout477.hasOverflow());
    const auto layout478 =
        vbtree::calculatePayloadLayout(478, 512, vbtree::PageType::LeafTable);
    CHECK_EQ(layout478.localSize, 39u);
    CHECK_EQ(layout478.overflowSize, 439u);
    CHECK_EQ(layout478.overflowPageCount, 1u);
    const auto layout1000 =
        vbtree::calculatePayloadLayout(1000, 512, vbtree::PageType::LeafTable);
    CHECK_EQ(layout1000.localSize, 39u);
    CHECK_EQ(layout1000.overflowSize, 961u);
    CHECK_EQ(layout1000.overflowPageCount, 2u);
    const auto indexLayout =
        vbtree::calculatePayloadLayout(103, 512, vbtree::PageType::LeafIndex);
    CHECK_EQ(indexLayout.maxLocal, 102u);
    CHECK_EQ(indexLayout.localSize, 39u);
    CHECK_EQ(indexLayout.overflowSize, 64u);
}

void testOverflowChain() {
    vbtree::MemoryPageStore store(512);
    auto payload = makeBytes(5000, 33);
    const auto writeResult =
        vbtree::OverflowChain::write(store, payload.data(), payload.size());
    CHECK_EQ(writeResult.pageCount, 10u);
    CHECK_EQ(store.allocatedPageCount(), std::size_t{10});
    const auto restored = vbtree::OverflowChain::read(
        store, writeResult.firstPage, payload.size());
    CHECK(restored == payload);
    const auto info = vbtree::OverflowChain::inspect(
        store, writeResult.firstPage);
    CHECK_EQ(info.pageCount, 10u);
    CHECK_EQ(info.dataCapacityPerPage, 508u);
    const std::uint32_t released =
        vbtree::OverflowChain::release(store, writeResult.firstPage);
    CHECK_EQ(released, 10u);
    CHECK_EQ(store.allocatedPageCount(), std::size_t{0});

    auto a = makeBytes(5000, 44);
    auto b = makeBytes(1000, 55);
    auto c = makeBytes(1000, 66);
    auto wa = vbtree::OverflowChain::write(store, a.data(), a.size());
    auto wb = vbtree::OverflowChain::write(store, b.data(), b.size());
    CHECK_EQ(store.allocatedPageCount(), std::size_t{12});
    vbtree::OverflowChain::release(store, wb.firstPage);
    CHECK_EQ(store.allocatedPageCount(), std::size_t{10});
    auto wc = vbtree::OverflowChain::write(store, c.data(), c.size());
    CHECK_EQ(store.allocatedPageCount(), std::size_t{12});
    CHECK(store.totalPageSlots() == 12u);
    CHECK(vbtree::OverflowChain::read(store, wa.firstPage, a.size()) == a);
    CHECK(vbtree::OverflowChain::read(store, wc.firstPage, c.size()) == c);
    vbtree::OverflowChain::release(store, wa.firstPage);
    vbtree::OverflowChain::release(store, wc.firstPage);
    CHECK_EQ(store.allocatedPageCount(), std::size_t{0});

    auto d = makeBytes(3000, 77);
    auto wd = vbtree::OverflowChain::write(store, d.data(), d.size());
    CHECK_EQ(wd.pageCount, 6u);
    CHECK_EQ(store.allocatedPageCount(), std::size_t{6});
    CHECK(vbtree::OverflowChain::read(store, wd.firstPage, d.size()) == d);

    const std::uint32_t p1 = store.allocatePage();
    const std::uint32_t p2 = store.allocatePage();
    std::uint8_t* page1 = store.pageData(p1);
    std::uint8_t* page2 = store.pageData(p2);
    vbtree::writeBe32(page1, p2);
    vbtree::writeBe32(page2, p1);
    CHECK_THROW(vbtree::OverflowError,
                vbtree::OverflowChain::release(store, p1));
    CHECK_EQ(store.allocatedPageCount(), std::size_t{8});
    vbtree::writeBe32(page2, 0);
    vbtree::OverflowChain::release(store, p1);
    CHECK_EQ(store.allocatedPageCount(), std::size_t{6});
    vbtree::OverflowChain::release(store, wd.firstPage);
    CHECK_EQ(store.allocatedPageCount(), std::size_t{0});

    auto shortPayload = makeBytes(100, 88);
    auto shortWrite = vbtree::OverflowChain::write(
        store, shortPayload.data(), shortPayload.size());
    CHECK_EQ(shortWrite.pageCount, 1u);
    const std::uint32_t extra = store.allocatePage();
    vbtree::writeBe32(store.pageData(shortWrite.firstPage), extra);
    vbtree::writeBe32(store.pageData(extra), 0);
    CHECK_THROW(vbtree::OverflowError,
                vbtree::OverflowChain::read(
                    store, shortWrite.firstPage, shortPayload.size()));
    CHECK_EQ(store.allocatedPageCount(), std::size_t{2});
    vbtree::writeBe32(store.pageData(shortWrite.firstPage), 0);
    vbtree::OverflowChain::release(store, shortWrite.firstPage);
    store.freePage(extra);
    CHECK_EQ(store.allocatedPageCount(), std::size_t{0});

    FailingPageStore failing(512, 3);
    auto tooMany = makeBytes(5000, 99);
    CHECK_THROW(vbtree::OverflowError,
                vbtree::OverflowChain::write(
                    failing, tooMany.data(), tooMany.size()));
    CHECK_EQ(failing.allocatedPageCount(), std::size_t{0});
    CHECK_EQ(failing.reusablePageCount(), std::size_t{3});
}

void testLeafPageAndOverflowReclaim() {
    vbtree::PageConfig config;
    config.pageSize = 512;
    config.type = vbtree::PageType::LeafTable;
    vbtree::MemoryPageStore store(512);
    vbtree::LeafTablePage page(config, &store);

    auto small1 = makeBytes(10, 100);
    auto small2 = makeBytes(5, 101);
    auto huge = makeBytes(1000, 102);
    auto r1 = page.insert(0, 1, small1);
    auto r2 = page.insert(1, 2, huge);
    auto r3 = page.insert(0, 3, small2);
    CHECK_EQ(r1.firstOverflowPage, 0u);
    CHECK_EQ(r3.firstOverflowPage, 0u);
    CHECK(r2.firstOverflowPage != 0);
    CHECK_EQ(r2.overflowPageCount, 2u);
    CHECK_EQ(store.allocatedPageCount(), std::size_t{2});

    CHECK_EQ(page.record(0).rowid, int64_t{3});
    CHECK(page.record(0).payload == small2);
    CHECK_EQ(page.record(1).rowid, int64_t{1});
    CHECK(page.record(1).payload == small1);
    CHECK_EQ(page.record(2).rowid, int64_t{2});
    CHECK(page.record(2).payload == huge);
    std::string error;
    CHECK(page.validate(&error));

    page.defragment();
    CHECK(page.record(0).payload == small2);
    CHECK(page.record(1).payload == small1);
    CHECK(page.record(2).payload == huge);
    CHECK(page.validate(&error));

    page.erase(2);
    CHECK_EQ(store.allocatedPageCount(), std::size_t{0});
    CHECK_EQ(page.cellCount(), std::size_t{2});
    CHECK(page.validate(&error));
}

void testLeafRecordChurnAndReopen() {
    vbtree::PageConfig config;
    config.pageSize = 512;
    config.type = vbtree::PageType::LeafTable;
    vbtree::MemoryPageStore store(512);
    std::string error;

    struct Expected {
        std::int64_t rowid;
        std::vector<std::uint8_t> payload;
    };
    std::vector<Expected> expected;
    {
        vbtree::LeafTablePage page(config, &store);
        std::mt19937 rng(0xbeefu);
        const std::vector<std::uint32_t> fixedSizes = {
            0, 1, 5, 100, 400, 477, 478, 479, 500, 900};
        for (int step = 0; step < 500; ++step) {
            const bool insertWanted = (rng() % 100u) < 62u;
            if (insertWanted) {
                std::uint32_t size = 0;
                if ((rng() % 3u) == 0) {
                    size = rng() % 1000u;
                } else {
                    size = fixedSizes[rng() % fixedSizes.size()];
                }
                const std::int64_t rowid =
                    static_cast<std::int64_t>(step) *
                        ((step % 2) ? -1 : 1);
                if (page.canInsertPayload(size, rowid)) {
                    auto payload = makeBytes(size, rng());
                    const std::size_t index =
                        rng() % (expected.size() + 1u);
                    const auto result =
                        page.insert(index, rowid, payload);
                    if (result.payloadLayout.hasOverflow()) {
                        CHECK(result.firstOverflowPage != 0);
                        CHECK_EQ(result.overflowPageCount,
                                 result.payloadLayout.overflowPageCount);
                    }
                    expected.insert(
                        expected.begin() +
                            static_cast<std::ptrdiff_t>(index),
                        Expected{rowid, payload});
                }
            } else if (!expected.empty()) {
                const std::size_t index = rng() % expected.size();
                page.erase(index);
                expected.erase(expected.begin() +
                               static_cast<std::ptrdiff_t>(index));
            }

            if ((step % 41) == 0) {
                page.defragment();
                CHECK(page.validate(&error));
            }
        }
        CHECK_EQ(page.cellCount(), expected.size());
        for (std::size_t i = 0; i < expected.size(); ++i) {
            const auto record = page.record(i);
            CHECK_EQ(record.rowid, expected[i].rowid);
            CHECK(record.payload == expected[i].payload);
        }
        CHECK(page.validate(&error));

        const auto image = page.page().data();
        const auto sizes = page.page().cellSizes();
        vbtree::LeafTablePage reopened(image, config, &store, sizes);
        CHECK_EQ(reopened.cellCount(), expected.size());
        for (std::size_t i = 0; i < expected.size(); ++i) {
            const auto record = reopened.record(i);
            CHECK_EQ(record.rowid, expected[i].rowid);
            CHECK(record.payload == expected[i].payload);
        }
        CHECK(reopened.validate(&error));
        while (reopened.cellCount() != 0) {
            reopened.erase(0);
        }
        CHECK_EQ(store.allocatedPageCount(), std::size_t{0});
    }
}

void testLeafOverflowReclaimAll() {
    vbtree::PageConfig config;
    config.pageSize = 512;
    config.type = vbtree::PageType::LeafTable;
    vbtree::MemoryPageStore store(512);
    vbtree::LeafTablePage page(config, &store);

    std::vector<std::vector<std::uint8_t>> payloads;
    for (int i = 0; i < 10; ++i) {
        auto payload = makeBytes(
            1000u + static_cast<std::size_t>(i) * 508u,
            static_cast<std::uint32_t>(i + 300));
        if (!page.canInsertPayload(payload.size(), i)) {
            break;
        }
        page.insert(page.cellCount(), i, payload);
        payloads.push_back(std::move(payload));
    }
    CHECK(payloads.size() >= 5u);
    CHECK(store.allocatedPageCount() > 0u);
    for (std::size_t i = 0; i < payloads.size(); ++i) {
        CHECK(page.record(i).payload == payloads[i]);
    }
    while (!payloads.empty()) {
        page.erase(payloads.size() - 1u);
        payloads.pop_back();
    }
    CHECK_EQ(page.cellCount(), std::size_t{0});
    CHECK_EQ(store.allocatedPageCount(), std::size_t{0});
    CHECK_EQ(store.reusablePageCount(), store.totalPageSlots());
    page.defragment();
    CHECK_EQ(page.header().cellContentStart, 512u);
}

void testChecksumStyleZeroByteSafety() {
    // Repeatedly serialize the page image, re-open it with known cell sizes,
    // and compare every returned cell byte. This catches stale-offset and
    // overwritten-neighbor bugs that would otherwise only appear as corruption.
    vbtree::PageConfig config;
    config.pageSize = 1024;
    vbtree::BTreePage page(config);
    std::vector<std::vector<std::uint8_t>> expected;
    std::mt19937 rng(0x12345678u);
    for (int step = 0; step < 600; ++step) {
        if ((rng() % 2u) == 0) {
            const std::uint32_t size = 4u + rng() % 90u;
            if (page.canInsert(size)) {
                auto bytes = makeBytes(size, rng());
                const std::size_t index = rng() % (expected.size() + 1u);
                page.insertCell(index, bytes);
                expected.insert(
                    expected.begin() + static_cast<std::ptrdiff_t>(index),
                    bytes);
            }
        } else if (!expected.empty()) {
            const std::size_t index = rng() % expected.size();
            page.eraseCell(index);
            expected.erase(expected.begin() +
                           static_cast<std::ptrdiff_t>(index));
        }
        if (step % 13 == 0) {
            auto bytes = page.data();
            const auto sizes = page.cellSizes();
            vbtree::BTreePage reopened(std::move(bytes), config, sizes);
            for (std::size_t i = 0; i < expected.size(); ++i) {
                CHECK(reopened.cellBytes(i) == expected[i]);
            }
            std::string error;
            CHECK(reopened.validate(&error));
            page = std::move(reopened);
        }
    }
}

}  // namespace

int main() {
    struct Test {
        const char* name;
        void (*fn)();
    };
    const Test tests[] = {
        {"headers_and_boundary", testHeadersAndBoundary},
        {"freeblock_order_and_coalescing", testFreeblockOrderAndCoalescing},
        {"tiny_fragmentation_and_defrag", testTinyFragmentationAndDefrag},
        {"extreme_fill", testExtremeFill},
        {"random_page_churn", testRandomPageChurn},
        {"varints_and_payload_layout", testVarintsAndPayloadLayout},
        {"overflow_chain", testOverflowChain},
        {"leaf_page_and_overflow", testLeafPageAndOverflowReclaim},
        {"leaf_record_churn_and_reopen", testLeafRecordChurnAndReopen},
        {"leaf_overflow_reclaim_all", testLeafOverflowReclaimAll},
        {"checksum_style_zero_byte_safety", testChecksumStyleZeroByteSafety},
    };

    for (const auto& test : tests) {
        const int before = g_failures;
        try {
            test.fn();
        } catch (const std::exception& ex) {
            fail(std::string("unhandled exception: ") + ex.what(), __LINE__);
        }
        std::cout << (g_failures == before ? "[PASS] " : "[FAIL] ")
                  << test.name << '\n';
    }

    std::cout << g_checks << " checks, " << g_failures << " failures\n";
    return g_failures == 0 ? 0 : 1;
}
