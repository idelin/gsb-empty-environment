#include "zns/zns.hpp"

#include <cstddef>
#include <iostream>
#include <memory>
#include <vector>

int main() {
    zns::Geometry geometry;
    geometry.zone_count = 2;
    geometry.zone_capacity_sectors = 16;
    geometry.max_open_zones = 2;
    geometry.max_active_zones = 2;
    geometry.metadata_segment_sectors = 256;
    geometry.validate();

    auto data_device = std::make_shared<zns::MemoryBlockDevice>(
        geometry.sector_size, geometry.data_sector_count());
    auto metadata_device = std::make_shared<zns::MemoryBlockDevice>(
        geometry.sector_size, geometry.metadata_sector_count());

    auto engine = zns::ZnsEngine::create(geometry, data_device,
                                         metadata_device);

    std::vector<uint8_t> block(geometry.block_size, 0);
    for (std::size_t index = 0; index < block.size(); ++index) {
        block[index] = static_cast<uint8_t>((index * 7U + 1U) & 0xFFU);
    }

    constexpr uint64_t logical_block = 123;
    engine->writeBlock(logical_block, block);
    engine->sync();

    const auto mapping = engine->mappingInfo(logical_block);
    if (!mapping.has_value()) {
        std::cerr << "mapping was not created\n";
        return 1;
    }
    std::cout << "wrote LBA " << logical_block << " to zone "
              << mapping->location.zone_id << " sector "
              << mapping->location.sector << '\n';

    engine.reset();
    auto recovered = zns::ZnsEngine::open(geometry, data_device,
                                          metadata_device);
    const auto read_back = recovered->readBlock(logical_block);
    if (!read_back.has_value() || *read_back != block) {
        std::cerr << "recovery mismatch\n";
        return 1;
    }

    recovered->checkInvariants();
    std::cout << "recovered " << read_back->size()
              << " bytes and zone invariants are valid\n";
    return 0;
}
