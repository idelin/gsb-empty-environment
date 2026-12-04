#include "writecache/writecache.hpp"

#include <array>
#include <cstdint>
#include <iostream>

int main() {
    writecache::Config config;
    config.slot_count = 64U;
    config.high_watermark = 48U;
    config.low_watermark = 16U;
    config.ordering = writecache::OrderingMode::StrictEpoch;

    auto backing = writecache::makeMemoryBlockDevice(256U);
    auto cache = writecache::makeMemoryCacheMedia(writecache::cacheMediaSize(config));
    writecache::WriteCacheEngine engine(config, backing, cache);

    if (engine.initialize() != writecache::Status::Ok) {
        std::cerr << "writecache initialization failed\n";
        return 1;
    }

    std::array<uint8_t, writecache::kSectorSize> sector{};
    for (uint32_t i = 0; i < sector.size(); ++i) {
        sector[i] = static_cast<uint8_t>(i * 7U + 1U);
    }

    constexpr uint64_t lba = 10U;
    const writecache::WriteResult written = engine.write(lba, sector.data(), 1U);
    if (written.status != writecache::Status::Ok) {
        std::cerr << "write failed: " << writecache::statusName(written.status) << '\n';
        return 1;
    }

    if (engine.flush() != writecache::Status::Ok) {
        std::cerr << "flush failed\n";
        return 1;
    }

    std::array<uint8_t, writecache::kSectorSize> read_back{};
    if (engine.read(lba, read_back.data(), 1U) != writecache::Status::Ok ||
        read_back != sector) {
        std::cerr << "read-back verification failed\n";
        return 1;
    }

    std::cout << "writecache example ok: seq=" << written.seq
              << " epoch=" << written.epoch
              << " slots=" << config.slot_count << '\n';
    return 0;
}
