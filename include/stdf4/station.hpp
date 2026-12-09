#pragma once

#include "stdf4/stdf4.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <utility>

namespace stdf4 {

struct StationKey {
    std::uint8_t head = 255;
    std::uint8_t site = 255;

    bool operator<(const StationKey& other) const {
        return head != other.head ? head < other.head : site < other.site;
    }

    bool operator==(const StationKey& other) const {
        return head == other.head && site == other.site;
    }
};

struct WaferContext {
    StationKey key;
    std::string wafer_id;
    std::uint64_t start_offset = 0;
    std::uint64_t end_offset = 0;
    std::uint64_t part_count = 0;
    std::uint64_t good_count = 0;
};

struct PartVerdict {
    StationKey key;
    std::uint64_t start_offset = 0;
    std::uint64_t result_offset = 0;
    std::string part_id;
    std::uint8_t part_flags = 0;
    std::uint16_t hard_bin = 0;
    std::uint16_t soft_bin = 0;
    bool passed = false;
    bool aborted = false;
};

struct StationCounts {
    std::uint64_t parts_started = 0;
    std::uint64_t parts_completed = 0;
    std::uint64_t passed = 0;
    std::uint64_t failed = 0;
    std::uint64_t aborted = 0;
};

class StationTracker {
public:
    using PartCallback = std::function<void(const PartVerdict&)>;

    explicit StationTracker(PartCallback on_part = {}) : on_part_(std::move(on_part)) {}

    void observe(const Record& record) {
        if (record.name == "WIR" && record.has_head_num && record.has_site_group) {
            StationKey key{record.head_num, record.site_group};
            WaferContext& wafer = wafers_[key];
            wafer.key = key;
            wafer.start_offset = record.header.offset;
            if (const FieldEvent* id = find_field(record, "WAFER_ID")) {
                wafer.wafer_id = id->value.text;
            }
        } else if (record.name == "WRR" && record.has_head_num && record.has_site_group) {
            StationKey key{record.head_num, record.site_group};
            WaferContext& wafer = wafers_[key];
            wafer.key = key;
            wafer.end_offset = record.header.offset;
            if (const FieldEvent* id = find_field(record, "WAFER_ID")) {
                wafer.wafer_id = id->value.text;
            }
            if (const FieldEvent* count = find_field(record, "PART_CNT")) {
                wafer.part_count = field_as_uint(*count);
            }
            if (const FieldEvent* good = find_field(record, "GOOD_CNT")) {
                wafer.good_count = field_as_uint(*good);
            }
        } else if (record.name == "PIR" && record.has_head_num && record.has_site_num) {
            StationKey key{record.head_num, record.site_num};
            PartContext& part = parts_[key];
            part.key = key;
            part.open = true;
            part.start_offset = record.header.offset;
            ++counts_[key].parts_started;
        } else if (record.name == "PRR" && record.has_head_num && record.has_site_num) {
            StationKey key{record.head_num, record.site_num};
            PartContext& part = parts_[key];
            PartVerdict verdict;
            verdict.key = key;
            verdict.start_offset = part.open ? part.start_offset : record.header.offset;
            verdict.result_offset = record.header.offset;
            if (const FieldEvent* id = find_field(record, "PART_ID")) {
                verdict.part_id = id->value.text;
            }
            if (const FieldEvent* flags = find_field(record, "PART_FLG")) {
                verdict.part_flags = static_cast<std::uint8_t>(field_as_uint(*flags));
            }
            if (const FieldEvent* bin = find_field(record, "HARD_BIN")) {
                verdict.hard_bin = static_cast<std::uint16_t>(field_as_uint(*bin));
            }
            if (const FieldEvent* bin = find_field(record, "SOFT_BIN")) {
                verdict.soft_bin = static_cast<std::uint16_t>(field_as_uint(*bin));
            }
            verdict.aborted = (verdict.part_flags & 0x04u) != 0;
            verdict.passed = (verdict.part_flags & 0x08u) == 0;

            StationCounts& counts = counts_[key];
            ++counts.parts_completed;
            if (verdict.aborted) {
                ++counts.aborted;
            }
            if (verdict.passed) {
                ++counts.passed;
            } else {
                ++counts.failed;
            }

            part.open = false;
            if (on_part_) {
                on_part_(verdict);
            }
        }
    }

    const std::map<StationKey, WaferContext>& wafers() const noexcept { return wafers_; }
    const std::map<StationKey, StationCounts>& counts() const noexcept { return counts_; }

    bool has_open_part(const StationKey& key) const {
        auto it = parts_.find(key);
        return it != parts_.end() && it->second.open;
    }

private:
    struct PartContext {
        StationKey key{};
        bool open = false;
        std::uint64_t start_offset = 0;
    };

    PartCallback on_part_;
    std::map<StationKey, WaferContext> wafers_;
    std::map<StationKey, PartContext> parts_;
    std::map<StationKey, StationCounts> counts_;
};

}  // namespace stdf4
