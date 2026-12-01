#pragma once

#include "zns/zns.hpp"

#include <cstdint>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace zns_test {

inline int& failureCount() {
    static int count = 0;
    return count;
}

inline int& checkCount() {
    static int count = 0;
    return count;
}

inline void recordCheck(bool condition, const char* expression,
                        const char* file, int line) {
    ++checkCount();
    if (!condition) {
        ++failureCount();
        std::cerr << "CHECK FAILED " << file << ':' << line << ": "
                  << expression << '\n';
    }
}

inline zns::Geometry testGeometry(uint32_t zone_count = 4,
                                  uint32_t capacity_sectors = 8,
                                  uint32_t max_open = 2,
                                  uint32_t max_active = 2,
                                  uint32_t metadata_segments = 256) {
    zns::Geometry geometry;
    geometry.sector_size = 512;
    geometry.block_size = 512;
    geometry.zone_count = zone_count;
    geometry.zone_capacity_sectors = capacity_sectors;
    geometry.max_open_zones = max_open;
    geometry.max_active_zones = max_active;
    geometry.metadata_segment_sectors = metadata_segments;
    return geometry;
}

inline std::vector<uint8_t> testPattern(uint64_t lba, uint64_t tag,
                                        std::size_t size = 512) {
    std::vector<uint8_t> data(size, 0);
    for (std::size_t index = 0; index < size; ++index) {
        const uint64_t mixed =
            lba * 1315423911ULL ^ tag * 2654435761ULL ^
            static_cast<uint64_t>(index) * 97ULL;
        data[index] = static_cast<uint8_t>((mixed >> 24) & 0xFFU);
    }
    return data;
}

inline std::shared_ptr<zns::FaultInjectingBlockDevice> makeDataDevice(
    const zns::Geometry& geometry) {
    return std::make_shared<zns::FaultInjectingBlockDevice>(
        geometry.sector_size, geometry.data_sector_count());
}

inline std::shared_ptr<zns::FaultInjectingBlockDevice> makeMetadataDevice(
    const zns::Geometry& geometry) {
    return std::make_shared<zns::FaultInjectingBlockDevice>(
        geometry.sector_size, geometry.metadata_sector_count());
}

inline std::unique_ptr<zns::ZnsEngine> createEngine(
    const zns::Geometry& geometry,
    const std::shared_ptr<zns::BlockDevice>& data,
    const std::shared_ptr<zns::BlockDevice>& metadata) {
    return zns::ZnsEngine::create(geometry, data, metadata);
}

inline std::unique_ptr<zns::ZnsEngine> reopenEngine(
    const zns::Geometry& geometry,
    const std::shared_ptr<zns::BlockDevice>& data,
    const std::shared_ptr<zns::BlockDevice>& metadata) {
    return zns::ZnsEngine::open(geometry, data, metadata);
}

inline bool throwsErrorCode(const std::function<void()>& operation,
                           zns::ErrorCode expected) {
    try {
        operation();
    } catch (const zns::ZnsError& error) {
        return error.code() == expected;
    } catch (...) {
        return false;
    }
    return false;
}

class ReferenceKeyValueModel {
public:
    void write(uint64_t lba, const std::vector<uint8_t>& data) {
        values_[lba] = data;
    }

    bool erase(uint64_t lba) {
        return values_.erase(lba) != 0U;
    }

    std::optional<std::vector<uint8_t>> read(uint64_t lba) const {
        const auto iterator = values_.find(lba);
        if (iterator == values_.end()) {
            return std::nullopt;
        }
        return iterator->second;
    }

    std::size_t size() const noexcept { return values_.size(); }

    std::map<uint64_t, std::vector<uint8_t>> snapshot() const {
        return values_;
    }

private:
    std::map<uint64_t, std::vector<uint8_t>> values_;
};

}  // namespace zns_test

#define ZNS_CHECK(condition) \
    ::zns_test::recordCheck(static_cast<bool>(condition), #condition, \
                            __FILE__, __LINE__)

#define ZNS_CHECK_EQ(actual, expected)                                       \
    do {                                                                     \
        const auto zns_check_actual = (actual);                              \
        const auto zns_check_expected = (expected);                          \
        if (!(zns_check_actual == zns_check_expected)) {                      \
            ::zns_test::recordCheck(false, #actual " == " #expected,         \
                                    __FILE__, __LINE__);                     \
        } else {                                                             \
            ++::zns_test::checkCount();                                      \
        }                                                                    \
    } while (0)

#define ZNS_CHECK_THROWS_CODE(expression, code)                              \
    ZNS_CHECK(::zns_test::throwsErrorCode(                                   \
        [&]() { (void)(expression); }, zns::ErrorCode::code))
