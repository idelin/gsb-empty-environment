#include "writecache/writecache.hpp"

#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <random>
#include <string>
#include <system_error>
#include <vector>

namespace {

namespace wc = writecache;

using Sector = std::array<uint8_t, wc::kSectorSize>;

void putTestU64(uint8_t* destination, uint64_t value) {
    for (uint32_t i = 0; i < 8U; ++i) {
        destination[i] = static_cast<uint8_t>((value >> (8U * i)) & 0xFFU);
    }
}

uint64_t getTestU64(const uint8_t* source) {
    uint64_t value = 0;
    for (uint32_t i = 0; i < 8U; ++i) {
        value |= static_cast<uint64_t>(source[i]) << (8U * i);
    }
    return value;
}

int g_check_count = 0;
int g_failure_count = 0;

#define WC_CHECK(condition)                                                                   \
    do {                                                                                      \
        ++g_check_count;                                                                      \
        if (!(condition)) {                                                                  \
            std::fprintf(stderr, "CHECK failed %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            ++g_failure_count;                                                                \
        }                                                                                     \
    } while (0)

#define WC_REQUIRE(condition)                                                                 \
    do {                                                                                      \
        ++g_check_count;                                                                      \
        if (!(condition)) {                                                                  \
            std::fprintf(stderr, "REQUIRE failed %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            ++g_failure_count;                                                                \
            return;                                                                           \
        }                                                                                     \
    } while (0)

class TestMemoryDisk : public wc::IBlockDevice {
public:
    explicit TestMemoryDisk(uint64_t sector_count)
        : sector_count_(sector_count),
          image_(static_cast<size_t>(sector_count) * wc::kSectorSize, 0U) {}

    bool readSectors(uint64_t lba, void* buffer, uint32_t sector_count) override {
        if (sector_count == 0U || lba >= sector_count_ ||
            static_cast<uint64_t>(sector_count) > sector_count_ - lba) {
            return false;
        }
        const size_t offset = static_cast<size_t>(lba) * wc::kSectorSize;
        const size_t length = static_cast<size_t>(sector_count) * wc::kSectorSize;
        std::memcpy(buffer, image_.data() + offset, length);
        return true;
    }

    bool writeSectors(uint64_t lba, const void* buffer, uint32_t sector_count) override {
        if (sector_count == 0U || buffer == nullptr || lba >= sector_count_ ||
            static_cast<uint64_t>(sector_count) > sector_count_ - lba) {
            return false;
        }
        const size_t offset = static_cast<size_t>(lba) * wc::kSectorSize;
        const size_t length = static_cast<size_t>(sector_count) * wc::kSectorSize;
        std::memcpy(image_.data() + offset, buffer, length);
        return true;
    }

    bool flush() override {
        ++flush_count_;
        return true;
    }

    uint64_t sectorCount() const override { return sector_count_; }
    const std::vector<uint8_t>& image() const { return image_; }
    uint64_t flushCount() const { return flush_count_; }

private:
    uint64_t sector_count_;
    std::vector<uint8_t> image_;
    uint64_t flush_count_ = 0;
};

class RecordingDisk : public wc::IBlockDevice {
public:
    struct Event {
        std::string kind;
        uint64_t lba = 0;
        std::vector<uint8_t> data;
    };

    explicit RecordingDisk(std::shared_ptr<TestMemoryDisk> disk) : disk_(std::move(disk)) {}

    bool readSectors(uint64_t lba, void* buffer, uint32_t sector_count) override {
        return disk_->readSectors(lba, buffer, sector_count);
    }

    bool writeSectors(uint64_t lba, const void* buffer, uint32_t sector_count) override {
        Event event;
        event.kind = "write";
        event.lba = lba;
        const uint8_t* bytes = static_cast<const uint8_t*>(buffer);
        event.data.assign(bytes, bytes + static_cast<size_t>(sector_count) * wc::kSectorSize);
        events_.push_back(std::move(event));
        return disk_->writeSectors(lba, buffer, sector_count);
    }

    bool flush() override {
        events_.push_back(Event{"flush", 0, {}});
        return disk_->flush();
    }

    uint64_t sectorCount() const override { return disk_->sectorCount(); }

    const std::vector<Event>& events() const { return events_; }

private:
    std::shared_ptr<TestMemoryDisk> disk_;
    std::vector<Event> events_;
};

class TornCacheMedia : public wc::ICacheMedia {
public:
    TornCacheMedia(std::shared_ptr<wc::ICacheMedia> base, uint64_t seed, uint64_t delay)
        : base_(std::move(base)), rng_(seed), calls_until_crash_(delay) {}

    bool readBytes(uint64_t offset, void* buffer, size_t length) override {
        return base_->readBytes(offset, buffer, length);
    }

    bool writeBytes(uint64_t offset, const void* buffer, size_t length) override {
        ++write_calls_;
        if (!crashed_ && write_calls_ >= calls_until_crash_) {
            crashed_ = true;
            size_t prefix_length = length;
            if (length > 1U) {
                prefix_length = 1U + static_cast<size_t>(rng_() % (length - 1U));
            }
            if (prefix_length > 0U) {
                (void)base_->writeBytes(offset, buffer, prefix_length);
            }
            return false;
        }
        return base_->writeBytes(offset, buffer, length);
    }

    bool flush() override { return base_->flush(); }
    uint64_t size() const override { return base_->size(); }
    bool crashed() const { return crashed_; }

private:
    std::shared_ptr<wc::ICacheMedia> base_;
    std::mt19937_64 rng_;
    uint64_t calls_until_crash_;
    uint64_t write_calls_ = 0;
    bool crashed_ = false;
};

class TempDirectory {
public:
    TempDirectory() {
        const char* temporary = std::getenv("TMPDIR");
        std::filesystem::path root =
            (temporary != nullptr && *temporary != '\0') ? std::filesystem::path(temporary)
                                                         : std::filesystem::path(".");
        const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        path = root / ("writecache-test-" + std::to_string(::getpid()) + "-" +
                       std::to_string(now));
        std::filesystem::create_directories(path);
    }

    ~TempDirectory() {
        std::error_code error;
        std::filesystem::remove_all(path, error);
    }

    std::string child(const std::string& name) const { return (path / name).string(); }

    std::filesystem::path path;
};

Sector patternPayload(uint64_t seed, uint64_t lba) {
    Sector payload{};
    for (size_t i = 0; i < payload.size(); ++i) {
        uint64_t value = seed + lba * 0x9E3779B97F4A7C15ULL +
                         static_cast<uint64_t>(i) * 0xBF58476D1CE4E5B9ULL;
        value ^= value >> 30;
        value *= 0x94D049BB133111EBULL;
        value ^= value >> 31;
        value *= 0xBF58476D1CE4E5B9ULL;
        value ^= value >> 27;
        payload[i] = static_cast<uint8_t>(value & 0xFFU);
    }
    return payload;
}

Sector taggedPayload(uint64_t sequence_id, uint64_t lba, uint64_t seed) {
    Sector payload{};
    putTestU64(payload.data(), sequence_id);
    for (size_t i = 8; i < payload.size(); ++i) {
        const uint64_t mixed = sequence_id * 0x9E3779B97F4A7C15ULL +
                               lba * 0xBF58476D1CE4E5B9ULL +
                               static_cast<uint64_t>(i) * 131ULL + seed * 97ULL;
        const unsigned shift = static_cast<unsigned>(i % 8U) * 8U;
        payload[i] = static_cast<uint8_t>((mixed >> shift) & 0xFFU);
    }
    return payload;
}

uint64_t taggedSequenceId(const Sector& payload) {
    return getTestU64(payload.data());
}

bool readSector(wc::WriteCacheEngine& engine, uint64_t lba, Sector& output) {
    return engine.read(lba, output.data(), 1U) == wc::Status::Ok;
}

std::unique_ptr<wc::WriteCacheEngine> openEngine(
    const wc::Config& config,
    const std::shared_ptr<wc::IBlockDevice>& disk,
    const std::shared_ptr<wc::ICacheMedia>& cache) {
    auto engine = std::make_unique<wc::WriteCacheEngine>(config, disk, cache);
    if (engine->initialize() != wc::Status::Ok) {
        return nullptr;
    }
    return engine;
}

size_t findWriteEvent(const RecordingDisk& recorder, uint64_t lba, size_t after = 0) {
    const auto& events = recorder.events();
    for (size_t i = after; i < events.size(); ++i) {
        if (events[i].kind == "write" && events[i].lba == lba) {
            return i;
        }
    }
    return std::string::npos;
}

std::vector<uint64_t> writeLbas(const RecordingDisk& recorder) {
    std::vector<uint64_t> lbas;
    for (const auto& event : recorder.events()) {
        if (event.kind == "write") {
            lbas.push_back(event.lba);
        }
    }
    return lbas;
}

std::vector<size_t> flushEventIndices(const RecordingDisk& recorder) {
    std::vector<size_t> indices;
    const auto& events = recorder.events();
    for (size_t i = 0; i < events.size(); ++i) {
        if (events[i].kind == "flush") {
            indices.push_back(i);
        }
    }
    return indices;
}

void test_basic_sequence_and_read_through() {
    wc::Config config;
    config.slot_count = 16U;
    config.high_watermark = 12U;
    config.low_watermark = 4U;

    auto disk = std::make_shared<TestMemoryDisk>(64);
    auto cache = wc::makeMemoryCacheMedia(wc::cacheMediaSize(config));
    auto engine = openEngine(config, disk, cache);
    WC_REQUIRE(engine != nullptr);

    const Sector disk_payload = patternPayload(42, 20);
    WC_REQUIRE(disk->writeSectors(20, disk_payload.data(), 1U));

    const Sector first_payload = taggedPayload(1, 5, 1);
    wc::WriteResult first_write = engine->write(5, first_payload.data(), 1U);
    WC_REQUIRE(first_write.status == wc::Status::Ok);
    WC_CHECK(first_write.seq == 1U);
    WC_CHECK(first_write.epoch == 1U);
    WC_CHECK(first_write.slot_index < config.slot_count);

    constexpr uint32_t overwrite_count = 100U;
    Sector last_payload{};
    for (uint32_t i = 0; i < overwrite_count; ++i) {
        Sector payload = patternPayload(1000ULL + i, 5);
        last_payload = payload;
        wc::WriteResult result = engine->write(5, payload.data(), 1U);
        WC_REQUIRE(result.status == wc::Status::Ok);
        WC_CHECK(result.seq == static_cast<uint64_t>(i + 2U));

        wc::SlotInfo info = engine->inspect(5);
        WC_REQUIRE(info.found);
        WC_CHECK(info.seq == static_cast<uint64_t>(i + 2U));
    }

    Sector actual{};
    WC_REQUIRE(readSector(*engine, 5, actual));
    WC_CHECK(actual == last_payload);

    WC_REQUIRE(readSector(*engine, 20, actual));
    WC_CHECK(actual == disk_payload);
    WC_CHECK(engine->stats().read_misses >= 1U);

    std::vector<uint8_t> multi_sector_buffer(static_cast<size_t>(4) * wc::kSectorSize);
    std::vector<Sector> expected_multi(4);
    for (uint32_t i = 0; i < 4U; ++i) {
        expected_multi[i] = patternPayload(700ULL + i, 30ULL + i);
        std::memcpy(multi_sector_buffer.data() + static_cast<size_t>(i) * wc::kSectorSize,
                    expected_multi[i].data(), wc::kSectorSize);
    }
    wc::WriteResult multi_write = engine->write(30, multi_sector_buffer.data(), 4U);
    WC_REQUIRE(multi_write.status == wc::Status::Ok);
    WC_CHECK(multi_write.seq == 105U);
    for (uint32_t i = 0; i < 4U; ++i) {
        WC_REQUIRE(readSector(*engine, 30ULL + i, actual));
        WC_CHECK(actual == expected_multi[i]);
    }

    const wc::Stats stats = engine->stats();
    WC_CHECK(stats.obsolete_versions == overwrite_count);
    WC_CHECK(stats.host_writes == overwrite_count + 2U);
    WC_CHECK(stats.host_write_sectors == overwrite_count + 5U);

    WC_CHECK(engine->write(1000, first_payload.data(), 1U).status ==
            wc::Status::InvalidArgument);
}

void test_barrier_epoch_and_lba_ordering() {
    wc::Config config;
    config.slot_count = 64U;
    config.high_watermark = 64U;
    config.low_watermark = 1U;

    auto disk = std::make_shared<TestMemoryDisk>(128);
    auto recorder = std::make_shared<RecordingDisk>(disk);
    auto cache = wc::makeMemoryCacheMedia(wc::cacheMediaSize(config));
    auto engine = openEngine(config, recorder, cache);
    WC_REQUIRE(engine != nullptr);

    const Sector payload_lba30 = patternPayload(1, 30);
    const Sector payload_lba10_old = patternPayload(2, 10);
    const Sector payload_lba20 = patternPayload(3, 20);
    WC_REQUIRE(engine->write(30, payload_lba30.data(), 1U).status == wc::Status::Ok);
    WC_REQUIRE(engine->write(10, payload_lba10_old.data(), 1U).status == wc::Status::Ok);
    WC_REQUIRE(engine->write(20, payload_lba20.data(), 1U).status == wc::Status::Ok);

    WC_REQUIRE(engine->recordFlushBarrier() == wc::Status::Ok);
    WC_CHECK(engine->currentEpoch() == 2U);
    WC_CHECK(engine->inspect(10).state == wc::SlotState::Committed);

    const Sector payload_lba1 = patternPayload(4, 1);
    const Sector payload_lba40 = patternPayload(5, 40);
    const Sector payload_lba10_new = patternPayload(99, 10);
    WC_REQUIRE(engine->write(1, payload_lba1.data(), 1U).status == wc::Status::Ok);
    WC_REQUIRE(engine->write(40, payload_lba40.data(), 1U).status == wc::Status::Ok);
    wc::WriteResult overwrite = engine->write(10, payload_lba10_new.data(), 1U);
    WC_REQUIRE(overwrite.status == wc::Status::Ok);
    WC_CHECK(overwrite.epoch == 2U);
    WC_CHECK(overwrite.seq == 6U);

    WC_REQUIRE(engine->writeback() == wc::Status::Ok);

    const std::vector<uint64_t> expected_lbas = {20, 30, 1, 10, 40};
    WC_CHECK(writeLbas(*recorder) == expected_lbas);
    const std::vector<size_t> flush_indices = flushEventIndices(*recorder);
    WC_REQUIRE(flush_indices.size() == 2U);

    const size_t write_lba1 = findWriteEvent(*recorder, 1);
    const size_t write_lba20 = findWriteEvent(*recorder, 20);
    const size_t write_lba30 = findWriteEvent(*recorder, 30);
    const size_t write_lba10 = findWriteEvent(*recorder, 10);
    const size_t write_lba40 = findWriteEvent(*recorder, 40);
    WC_CHECK(write_lba20 < flush_indices[0]);
    WC_CHECK(write_lba30 < flush_indices[0]);
    WC_CHECK(write_lba1 > flush_indices[0]);
    WC_CHECK(write_lba10 > flush_indices[0]);
    WC_CHECK(write_lba10 < flush_indices[1]);
    WC_CHECK(write_lba40 > flush_indices[0]);
    WC_CHECK(write_lba40 < flush_indices[1]);
    WC_CHECK(write_lba1 < write_lba10);
    WC_CHECK(write_lba10 < write_lba40);

    const RecordingDisk::Event& lba10_event = recorder->events().at(write_lba10);
    Sector event_payload{};
    std::memcpy(event_payload.data(), lba10_event.data.data(), wc::kSectorSize);
    WC_CHECK(event_payload == payload_lba10_new);

    Sector actual{};
    const std::vector<std::pair<uint64_t, const Sector*>> expected = {
        {30, &payload_lba30}, {10, &payload_lba10_new}, {20, &payload_lba20},
        {1, &payload_lba1},   {40, &payload_lba40}};
    for (const auto& entry : expected) {
        WC_REQUIRE(readSector(*engine, entry.first, actual));
        WC_CHECK(actual == *entry.second);
    }

    const wc::Stats stats = engine->stats();
    WC_CHECK(engine->mappingCount() == 0U);
    WC_CHECK(stats.writeback_slots == 5U);
    WC_CHECK(stats.writeback_batches == 2U);
    WC_CHECK(stats.main_flushes == 2U);
    WC_CHECK(stats.obsolete_versions == 1U);
}

void test_epoch_budget_and_barrier_crossing() {
    wc::Config config;
    config.slot_count = 32U;
    config.high_watermark = 32U;
    config.low_watermark = 1U;

    auto disk = std::make_shared<TestMemoryDisk>(256);
    auto recorder = std::make_shared<RecordingDisk>(disk);
    auto cache = wc::makeMemoryCacheMedia(wc::cacheMediaSize(config));
    auto engine = openEngine(config, recorder, cache);
    WC_REQUIRE(engine != nullptr);

    const Sector low_lba100 = patternPayload(100, 100);
    const Sector low_lba200 = patternPayload(200, 200);
    WC_REQUIRE(engine->write(100, low_lba100.data(), 1U).status == wc::Status::Ok);
    WC_REQUIRE(engine->write(200, low_lba200.data(), 1U).status == wc::Status::Ok);
    WC_REQUIRE(engine->recordFlushBarrier() == wc::Status::Ok);

    uint32_t written = 0U;
    WC_REQUIRE(engine->writeback(1U, &written) == wc::Status::Ok);
    WC_CHECK(written == 1U);
    const std::vector<uint64_t> expected_partial_writes = {100};
    WC_CHECK(writeLbas(*recorder) == expected_partial_writes);
    WC_CHECK(recorder->events().back().kind == "flush");
    WC_CHECK(engine->mappingCount() == 1U);
    WC_CHECK(engine->inspect(200).found);

    WC_REQUIRE(engine->recordFlushBarrier() == wc::Status::Ok);
    WC_CHECK(engine->currentEpoch() == 3U);

    const Sector high_lba1 = patternPayload(7, 1);
    wc::WriteResult high_write = engine->write(1, high_lba1.data(), 1U);
    WC_REQUIRE(high_write.status == wc::Status::Ok);
    WC_CHECK(high_write.epoch == 3U);

    WC_REQUIRE(engine->writeback() == wc::Status::Ok);
    const std::vector<uint64_t> expected_epoch_writes = {100, 200, 1};
    const std::vector<size_t> expected_epoch_flushes = {1, 3, 5};
    WC_CHECK(writeLbas(*recorder) == expected_epoch_writes);
    WC_CHECK(flushEventIndices(*recorder) == expected_epoch_flushes);

    const size_t low_lba200_event = findWriteEvent(*recorder, 200);
    const size_t high_lba1_event = findWriteEvent(*recorder, 1);
    const auto flush_indices = flushEventIndices(*recorder);
    WC_CHECK(low_lba200_event < flush_indices[1]);
    WC_CHECK(high_lba1_event > flush_indices[1]);

    Sector actual{};
    WC_REQUIRE(readSector(*engine, 100, actual));
    WC_CHECK(actual == low_lba100);
    WC_REQUIRE(readSector(*engine, 200, actual));
    WC_CHECK(actual == low_lba200);
    WC_REQUIRE(readSector(*engine, 1, actual));
    WC_CHECK(actual == high_lba1);
}

void test_watermarks_and_cache_full_backpressure() {
    {
        wc::Config config;
        config.slot_count = 8U;
        config.high_watermark = 4U;
        config.low_watermark = 1U;

        auto disk = std::make_shared<TestMemoryDisk>(64);
        auto recorder = std::make_shared<RecordingDisk>(disk);
        auto cache = wc::makeMemoryCacheMedia(wc::cacheMediaSize(config));
        auto engine = openEngine(config, recorder, cache);
        WC_REQUIRE(engine != nullptr);

        std::vector<Sector> payloads(8);
        for (uint64_t lba = 0; lba < 8; ++lba) {
            payloads[static_cast<size_t>(lba)] = patternPayload(1000 + lba, lba);
            const uint64_t target_lba = lba < 4 ? lba : lba;
            WC_REQUIRE(engine->write(target_lba, payloads[static_cast<size_t>(lba)].data(), 1U)
                           .status == wc::Status::Ok);
        }

        const wc::Stats stats = engine->stats();
        WC_CHECK(stats.watermark_triggers == 2U);
        WC_CHECK(stats.writeback_slots == 8U);
        WC_CHECK(engine->mappingCount() == 0U);
        const std::vector<uint64_t> expected_watermark_writes = {0, 1, 2, 3, 4, 5, 6, 7};
        WC_CHECK(writeLbas(*recorder) == expected_watermark_writes);

        Sector actual{};
        for (uint64_t lba = 0; lba < 8; ++lba) {
            WC_REQUIRE(readSector(*engine, lba, actual));
            WC_CHECK(actual == payloads[static_cast<size_t>(lba)]);
        }
    }

    {
        wc::Config config;
        config.slot_count = 8U;
        config.high_watermark = 8U;
        config.low_watermark = 8U;

        auto disk = std::make_shared<TestMemoryDisk>(64);
        auto recorder = std::make_shared<RecordingDisk>(disk);
        auto cache = wc::makeMemoryCacheMedia(wc::cacheMediaSize(config));
        auto engine = openEngine(config, recorder, cache);
        WC_REQUIRE(engine != nullptr);

        std::vector<Sector> payloads(9);
        for (uint32_t lba = 0; lba < 8U; ++lba) {
            payloads[lba] = patternPayload(2000 + lba, lba);
            WC_REQUIRE(engine->write(lba, payloads[lba].data(), 1U).status == wc::Status::Ok);
        }
        WC_CHECK(engine->mappingCount() == 8U);

        payloads[8] = patternPayload(2008, 8);
        wc::WriteResult ninth = engine->write(8, payloads[8].data(), 1U);
        WC_REQUIRE(ninth.status == wc::Status::Ok);
        WC_CHECK(ninth.seq == 9U);
        WC_CHECK(engine->stats().full_reclaim_calls == 1U);
        WC_CHECK(engine->mappingCount() == 1U);

        const std::vector<uint64_t> expected_full_reclaim_writes = {0, 1, 2, 3, 4, 5, 6, 7};
        const std::vector<uint64_t> writes_before_final_flush = writeLbas(*recorder);
        WC_CHECK(writes_before_final_flush == expected_full_reclaim_writes);
        WC_CHECK(flushEventIndices(*recorder).size() == 1U);

        Sector actual{};
        for (uint32_t lba = 0; lba < 8U; ++lba) {
            WC_REQUIRE(readSector(*engine, lba, actual));
            WC_CHECK(actual == payloads[lba]);
        }
        WC_REQUIRE(readSector(*engine, 8, actual));
        WC_CHECK(actual == payloads[8]);

        WC_REQUIRE(engine->flush() == wc::Status::Ok);
        WC_CHECK(engine->mappingCount() == 0U);
        const std::vector<uint64_t> expected_full_flush_writes = {0, 1, 2, 3, 4, 5, 6, 7, 8};
        WC_CHECK(writeLbas(*recorder) == expected_full_flush_writes);
        for (uint32_t lba = 0; lba < 9U; ++lba) {
            WC_REQUIRE(readSector(*engine, lba, actual));
            WC_CHECK(actual == payloads[lba]);
        }
    }
}

void test_multiple_flush_rounds() {
    wc::Config config;
    config.slot_count = 16U;
    config.high_watermark = 16U;
    config.low_watermark = 1U;

    auto disk = std::make_shared<TestMemoryDisk>(64);
    auto recorder = std::make_shared<RecordingDisk>(disk);
    auto cache = wc::makeMemoryCacheMedia(wc::cacheMediaSize(config));
    auto engine = openEngine(config, recorder, cache);
    WC_REQUIRE(engine != nullptr);

    constexpr uint32_t rounds = 5U;
    for (uint32_t round = 0; round < rounds; ++round) {
        const size_t events_before = recorder->events().size();
        std::vector<Sector> expected(4);
        for (uint64_t lba = 0; lba < 4; ++lba) {
            expected[static_cast<size_t>(lba)] =
                patternPayload(3000ULL + round * 10ULL + lba, lba);
            WC_REQUIRE(engine->write(lba, expected[static_cast<size_t>(lba)].data(), 1U)
                           .status == wc::Status::Ok);
        }

        WC_REQUIRE(engine->flush() == wc::Status::Ok);
        WC_CHECK(engine->mappingCount() == 0U);
        WC_CHECK(engine->currentEpoch() == static_cast<uint64_t>(round + 2U));

        std::vector<uint64_t> round_writes;
        size_t round_flushes = 0;
        const auto& events = recorder->events();
        for (size_t i = events_before; i < events.size(); ++i) {
            if (events[i].kind == "write") {
                round_writes.push_back(events[i].lba);
            } else if (events[i].kind == "flush") {
                ++round_flushes;
            }
        }
        const std::vector<uint64_t> expected_round_writes = {0, 1, 2, 3};
        WC_CHECK(round_writes == expected_round_writes);
        WC_CHECK(round_flushes == 1U);

        Sector actual{};
        for (uint64_t lba = 0; lba < 4; ++lba) {
            WC_REQUIRE(readSector(*engine, lba, actual));
            WC_CHECK(actual == expected[static_cast<size_t>(lba)]);
        }
    }

    const wc::Stats stats = engine->stats();
    WC_CHECK(stats.flush_barriers == rounds);
    WC_CHECK(stats.writeback_slots == rounds * 4U);
}

void test_fua_drains_in_order() {
    wc::Config config;
    config.slot_count = 16U;
    config.high_watermark = 16U;
    config.low_watermark = 1U;

    auto disk = std::make_shared<TestMemoryDisk>(256);
    auto recorder = std::make_shared<RecordingDisk>(disk);
    auto cache = wc::makeMemoryCacheMedia(wc::cacheMediaSize(config));
    auto engine = openEngine(config, recorder, cache);
    WC_REQUIRE(engine != nullptr);

    const Sector payload_100 = patternPayload(100, 100);
    const Sector payload_1 = patternPayload(1, 1);
    const Sector payload_50 = patternPayload(50, 50);
    WC_REQUIRE(engine->write(100, payload_100.data(), 1U).status == wc::Status::Ok);
    WC_REQUIRE(engine->write(1, payload_1.data(), 1U).status == wc::Status::Ok);

    wc::WriteOptions options;
    options.fua = true;
    wc::WriteResult fua_result = engine->write(50, payload_50.data(), 1U, options);
    WC_REQUIRE(fua_result.status == wc::Status::Ok);
    const std::vector<uint64_t> expected_fua_writes = {1, 50, 100};
    WC_CHECK(writeLbas(*recorder) == expected_fua_writes);
    WC_CHECK(flushEventIndices(*recorder).size() == 1U);
    WC_CHECK(engine->mappingCount() == 0U);

    Sector actual{};
    WC_REQUIRE(readSector(*engine, 100, actual));
    WC_CHECK(actual == payload_100);
    WC_REQUIRE(readSector(*engine, 1, actual));
    WC_CHECK(actual == payload_1);
    WC_REQUIRE(readSector(*engine, 50, actual));
    WC_CHECK(actual == payload_50);
}

void test_torn_slot_is_discarded() {
    wc::Config config;
    config.slot_count = 8U;
    config.high_watermark = 6U;
    config.low_watermark = 2U;

    auto disk = std::make_shared<TestMemoryDisk>(64);
    auto cache = wc::makeMemoryCacheMedia(wc::cacheMediaSize(config));
    const Sector old_payload = taggedPayload(10, 7, 1);

    {
        auto good_engine = openEngine(config, disk, cache);
        WC_REQUIRE(good_engine != nullptr);
        WC_REQUIRE(good_engine->write(7, old_payload.data(), 1U).status == wc::Status::Ok);
    }

    auto torn_media = std::make_shared<TornCacheMedia>(cache, 0x12345678ULL, 2U);
    auto torn_engine = std::make_unique<wc::WriteCacheEngine>(config, disk, torn_media);
    WC_REQUIRE(torn_engine->initialize() == wc::Status::Ok);

    const Sector new_payload = taggedPayload(11, 7, 2);
    wc::WriteResult crashed_write = torn_engine->write(7, new_payload.data(), 1U);
    WC_CHECK(crashed_write.status != wc::Status::Ok);
    WC_CHECK(torn_media->crashed());
    torn_engine.reset();

    auto recovered = openEngine(config, disk, cache);
    WC_REQUIRE(recovered != nullptr);
    const wc::RecoveryInfo recovery = recovered->recoveryInfo();
    WC_CHECK(recovery.torn_discarded >= 1U);

    Sector actual{};
    WC_REQUIRE(readSector(*recovered, 7, actual));
    WC_CHECK(actual == old_payload);
    const wc::SlotInfo info = recovered->inspect(7);
    WC_REQUIRE(info.found);
    WC_CHECK(info.seq == 1U);
}

void test_recovery_rebuilds_by_sequence() {
    wc::Config config;
    config.slot_count = 8U;
    config.high_watermark = 8U;
    config.low_watermark = 1U;

    auto disk = std::make_shared<TestMemoryDisk>(64);
    auto cache = wc::makeMemoryCacheMedia(wc::cacheMediaSize(config));
    Sector last_payload{};

    {
        auto engine = openEngine(config, disk, cache);
        WC_REQUIRE(engine != nullptr);
        for (uint64_t sequence = 1; sequence <= 5; ++sequence) {
            last_payload = taggedPayload(100 + sequence, 0, sequence);
            WC_REQUIRE(engine->write(0, last_payload.data(), 1U).status == wc::Status::Ok);
        }
        WC_CHECK(engine->inspect(0).seq == 5U);
    }

    auto recovered = openEngine(config, disk, cache);
    WC_REQUIRE(recovered != nullptr);
    const wc::RecoveryInfo recovery = recovered->recoveryInfo();
    WC_CHECK(recovery.frames_valid >= 1U);
    WC_CHECK(recovery.superseded >= 1U);

    const wc::SlotInfo info = recovered->inspect(0);
    WC_REQUIRE(info.found);
    WC_CHECK(info.seq == 5U);
    Sector actual{};
    WC_REQUIRE(readSector(*recovered, 0, actual));
    WC_CHECK(actual == last_payload);
}

void test_file_backed_persistence() {
    TempDirectory temp;
    const std::string disk_path = temp.child("main-disk.img");
    const std::string cache_path = temp.child("writecache.bin");

    wc::Config config;
    config.slot_count = 32U;
    config.high_watermark = 24U;
    config.low_watermark = 8U;

    auto disk = wc::makeFileBlockDevice(disk_path, 128U, true);
    auto cache = wc::makeFileCacheMedia(cache_path, wc::cacheMediaSize(config), true);
    WC_REQUIRE(disk != nullptr);
    WC_REQUIRE(cache != nullptr);

    std::vector<Sector> payloads(32);
    {
        auto engine = std::make_unique<wc::WriteCacheEngine>(config, disk, cache);
        WC_REQUIRE(engine->initialize() == wc::Status::Ok);
        for (uint64_t lba = 0; lba < 32; ++lba) {
            payloads[static_cast<size_t>(lba)] = taggedPayload(2000 + lba, lba, 55);
            WC_REQUIRE(engine->write(lba, payloads[static_cast<size_t>(lba)].data(), 1U)
                           .status == wc::Status::Ok);
        }
        WC_REQUIRE(engine->flush() == wc::Status::Ok);
        WC_CHECK(engine->mappingCount() == 0U);
    }

    disk.reset();
    cache.reset();

    auto reopened_disk = wc::makeFileBlockDevice(disk_path, 128U, false);
    auto reopened_cache =
        wc::makeFileCacheMedia(cache_path, wc::cacheMediaSize(config), false);
    WC_REQUIRE(reopened_disk != nullptr);
    WC_REQUIRE(reopened_cache != nullptr);

    auto recovered = std::make_unique<wc::WriteCacheEngine>(config, reopened_disk,
                                                          reopened_cache);
    WC_REQUIRE(recovered->initialize() == wc::Status::Ok);
    for (uint64_t lba = 0; lba < 32; ++lba) {
        Sector actual{};
        WC_REQUIRE(readSector(*recovered, lba, actual));
        WC_CHECK(actual == payloads[static_cast<size_t>(lba)]);
    }
    WC_REQUIRE(recovered->flush() == wc::Status::Ok);
}

struct Intent {
    uint64_t id;
    uint64_t lba;
    Sector payload;
};

bool matchesPrefixView(const std::vector<Sector>& actual,
                      const std::vector<Intent>& intents,
                      uint64_t prefix_length,
                      uint32_t lba_count) {
    std::vector<Sector> expected(lba_count);
    std::vector<bool> present(lba_count, false);
    for (uint64_t i = 0; i < prefix_length && i < intents.size(); ++i) {
        const uint64_t lba = intents[static_cast<size_t>(i)].lba;
        if (lba < lba_count) {
            expected[static_cast<size_t>(lba)] =
                intents[static_cast<size_t>(i)].payload;
            present[static_cast<size_t>(lba)] = true;
        }
    }
    for (uint32_t lba = 0; lba < lba_count; ++lba) {
        if (present[lba]) {
            if (actual[lba] != expected[lba]) {
                return false;
            }
        } else {
            for (uint8_t byte : actual[lba]) {
                if (byte != 0U) {
                    return false;
                }
            }
        }
    }
    return true;
}

bool verifyLegalPrefix(wc::WriteCacheEngine& engine,
                      const std::vector<Intent>& intents,
                      uint32_t lba_count,
                      uint64_t& chosen_prefix) {
    std::vector<Sector> actual(lba_count);
    for (uint32_t lba = 0; lba < lba_count; ++lba) {
        if (engine.read(lba, actual[lba].data(), 1U) != wc::Status::Ok) {
            return false;
        }
    }

    uint64_t lower = 0;
    uint64_t upper = intents.size();
    for (uint32_t lba = 0; lba < lba_count; ++lba) {
        const uint64_t observed_id = taggedSequenceId(actual[lba]);
        if (observed_id == 0) {
            for (const Intent& intent : intents) {
                if (intent.lba == lba) {
                    upper = std::min(upper, intent.id - 1U);
                    break;
                }
            }
            continue;
        }
        if (observed_id > intents.size()) {
            return false;
        }
        const Intent& observed_intent = intents[static_cast<size_t>(observed_id - 1U)];
        if (observed_intent.id != observed_id || observed_intent.lba != lba ||
            observed_intent.payload != actual[lba]) {
            return false;
        }
        lower = std::max(lower, observed_id);
        for (uint64_t index = observed_id; index < intents.size(); ++index) {
            if (intents[static_cast<size_t>(index)].lba == lba) {
                upper = std::min(upper, intents[static_cast<size_t>(index)].id - 1U);
                break;
            }
        }
    }

    if (lower > upper) {
        return false;
    }
    for (uint64_t prefix = upper;; --prefix) {
        if (matchesPrefixView(actual, intents, prefix, lba_count)) {
            chosen_prefix = prefix;
            return true;
        }
        if (prefix == lower) {
            break;
        }
    }
    return false;
}

void run_contiguous_crash_recovery_seed(uint64_t seed) {
    constexpr uint32_t lba_count = 16U;
    wc::Config config;
    config.slot_count = 16U;
    config.high_watermark = 12U;
    config.low_watermark = 4U;

    auto disk = std::make_shared<TestMemoryDisk>(64);
    auto cache = wc::makeMemoryCacheMedia(wc::cacheMediaSize(config));
    std::mt19937_64 rng(seed * 0x9E3779B97F4A7C15ULL + 1ULL);
    std::vector<Intent> intents;

    auto append_write = [&](wc::WriteCacheEngine& engine, uint64_t lba) {
        const uint64_t id = intents.size() + 1U;
        Sector payload = taggedPayload(id, lba, seed + id * 3U);
        intents.push_back(Intent{id, lba, payload});
        return engine.write(lba, payload.data(), 1U);
    };
    auto random_lba = [&]() -> uint64_t {
        return static_cast<uint64_t>(rng() % lba_count);
    };
    auto random_operation = [&](wc::WriteCacheEngine& engine, uint32_t operation_count) {
        for (uint32_t op = 0; op < operation_count; ++op) {
            const uint32_t choice = static_cast<uint32_t>(rng() % 100U);
            if (choice < 55U) {
                WC_REQUIRE(append_write(engine, random_lba()).status == wc::Status::Ok);
            } else if (choice < 70U) {
                Sector output{};
                WC_REQUIRE(engine.read(random_lba(), output.data(), 1U) == wc::Status::Ok);
            } else if (choice < 80U) {
                WC_REQUIRE(engine.writeback() == wc::Status::Ok);
            } else if (choice < 90U) {
                WC_REQUIRE(engine.recordFlushBarrier() == wc::Status::Ok);
            } else {
                WC_REQUIRE(engine.flush() == wc::Status::Ok);
            }
        }
    };

    auto engine = openEngine(config, disk, cache);
    WC_REQUIRE(engine != nullptr);

    for (uint32_t cycle = 0; cycle < 3U; ++cycle) {
        const uint32_t operation_count = 8U + static_cast<uint32_t>(rng() % 8U);
        random_operation(*engine, operation_count);

        engine.reset();
        engine = openEngine(config, disk, cache);
        WC_REQUIRE(engine != nullptr);

        uint64_t prefix = 0;
        WC_CHECK(verifyLegalPrefix(*engine, intents, lba_count, prefix));
        WC_CHECK(prefix == intents.size());
    }

    const uint64_t crash_delay = 1ULL + static_cast<uint64_t>(rng() % 12U);
    auto torn_media = std::make_shared<TornCacheMedia>(
        cache, seed * 1000003ULL + 0x51A7ULL, crash_delay);
    auto chaos_engine = std::make_unique<wc::WriteCacheEngine>(config, disk, torn_media);
    const wc::Status chaos_init = chaos_engine->initialize();
    if (chaos_init != wc::Status::Ok) {
        WC_CHECK(chaos_init == wc::Status::IoError);
        chaos_engine.reset();
    } else {
        bool chaos_failed = false;
        for (uint32_t op = 0; op < 12U; ++op) {
            const uint32_t choice = static_cast<uint32_t>(rng() % 100U);
            if (choice < 55U) {
                const uint64_t lba = random_lba();
                if (append_write(*chaos_engine, lba).status != wc::Status::Ok) {
                    chaos_failed = true;
                    break;
                }
            } else if (choice < 70U) {
                Sector output{};
                if (chaos_engine->read(random_lba(), output.data(), 1U) != wc::Status::Ok) {
                    chaos_failed = true;
                    break;
                }
            } else if (choice < 82U) {
                if (chaos_engine->writeback() != wc::Status::Ok) {
                    chaos_failed = true;
                    break;
                }
            } else if (choice < 92U) {
                if (chaos_engine->recordFlushBarrier() != wc::Status::Ok) {
                    chaos_failed = true;
                    break;
                }
            } else {
                if (chaos_engine->flush() != wc::Status::Ok) {
                    chaos_failed = true;
                    break;
                }
            }
        }
        (void)chaos_failed;
        chaos_engine.reset();
    }

    auto recovered = openEngine(config, disk, cache);
    WC_REQUIRE(recovered != nullptr);
    uint64_t crash_prefix = 0;
    if (!verifyLegalPrefix(*recovered, intents, lba_count, crash_prefix)) {
        std::fprintf(stderr, "contiguous seed %llu crash recovery invalid, intents=%zu\n",
                     static_cast<unsigned long long>(seed), intents.size());
        WC_CHECK(false);
    }

    auto final_engine = std::move(recovered);
    WC_REQUIRE(final_engine->flush() == wc::Status::Ok);
    for (uint32_t round = 0; round < 2U; ++round) {
        for (uint64_t lba = 0; lba < lba_count; ++lba) {
            const uint64_t id = intents.size() + 1U;
            Sector payload = taggedPayload(
                id, lba, seed + 9000ULL + static_cast<uint64_t>(round) * 17ULL + lba);
            intents.push_back(Intent{id, lba, payload});
            WC_REQUIRE(final_engine->write(lba, payload.data(), 1U).status ==
                       wc::Status::Ok);
        }
        WC_REQUIRE(final_engine->flush() == wc::Status::Ok);
    }

    WC_CHECK(final_engine->mappingCount() == 0U);
    uint64_t final_prefix = 0;
    WC_CHECK(verifyLegalPrefix(*final_engine, intents, lba_count, final_prefix));
    WC_CHECK(final_prefix == intents.size());

    std::vector<Sector> expected_disk(lba_count);
    for (const Intent& intent : intents) {
        if (intent.lba < lba_count) {
            expected_disk[static_cast<size_t>(intent.lba)] = intent.payload;
        }
    }
    for (uint64_t lba = 0; lba < lba_count; ++lba) {
        Sector actual{};
        WC_REQUIRE(disk->readSectors(lba, actual.data(), 1U));
        WC_CHECK(actual == expected_disk[static_cast<size_t>(lba)]);
    }
}

} // namespace

int main() {
    std::printf("Running writecache test suite\n");

    test_basic_sequence_and_read_through();
    test_barrier_epoch_and_lba_ordering();
    test_epoch_budget_and_barrier_crossing();
    test_watermarks_and_cache_full_backpressure();
    test_multiple_flush_rounds();
    test_fua_drains_in_order();
    test_torn_slot_is_discarded();
    test_recovery_rebuilds_by_sequence();
    test_file_backed_persistence();

    uint64_t seed_count = 64U;
    if (const char* environment = std::getenv("WC_CHAOS_SEEDS"); environment != nullptr) {
        char* parse_end = nullptr;
        const unsigned long long parsed = std::strtoull(environment, &parse_end, 10);
        if (parse_end != environment && parsed > 0ULL) {
            seed_count = static_cast<uint64_t>(parsed);
        }
    }
    for (uint64_t seed = 1; seed <= seed_count; ++seed) {
        if ((seed % 16U) == 0U || seed == seed_count) {
            std::printf("Running contiguous crash recovery seeds through %llu/%llu\n",
                        static_cast<unsigned long long>(seed),
                        static_cast<unsigned long long>(seed_count));
            std::fflush(stdout);
        }
        run_contiguous_crash_recovery_seed(seed);
    }

    std::printf("Test checks: %d, failures: %d\n", g_check_count, g_failure_count);
    return g_failure_count == 0 ? 0 : 1;
}
