#pragma once

#include <cassert>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

#include "capsule_audit/types.hpp"
#include "test_support.hpp"
#include "test_support_builders.hpp"

namespace test_support {

struct SgLayout {
    PhysAddr root_address = 0;
    std::vector<PhysAddr> data_addresses;
};

// Writes a raw descriptor array. Each entry is a {length, address} pair.
inline void write_descriptor_array(
    SimMemory& memory,
    PhysAddr address,
    const std::vector<std::pair<std::uint64_t, std::uint64_t>>& entries) {
    std::vector<std::uint8_t> bytes(
        entries.size() * static_cast<std::size_t>(SG_DESCRIPTOR_SIZE), 0u);
    for (std::size_t index = 0; index < entries.size(); ++index) {
        auto descriptor = make_descriptor(entries[index].first,
                                          entries[index].second);
        std::memcpy(bytes.data() +
                        (index * static_cast<std::size_t>(SG_DESCRIPTOR_SIZE)),
                    descriptor.data(),
                    static_cast<std::size_t>(SG_DESCRIPTOR_SIZE));
    }
    memory.allocate(address, std::move(bytes));
}

// Splits a contiguous capsule across physical data blocks and builds one or
// more descriptor arrays, using a continuation when split_count > 1 only when
// explicitly requested by the caller via continuation_index.
inline SgLayout place_capsule_sg(
    SimMemory& memory,
    const std::vector<std::uint8_t>& capsule,
    const std::vector<std::size_t>& split_sizes,
    PhysAddr data_base = 0x2000000ull,
    PhysAddr descriptor_base = 0x1000000ull,
    PhysAddr continuation_base = 0x1800000ull,
    std::size_t continuation_after = 0) {
    std::size_t total = 0;
    for (std::size_t split : split_sizes) {
        total += split;
    }
    assert(total == capsule.size());

    SgLayout layout;
    PhysAddr data_cursor = data_base;
    std::size_t stream_offset = 0;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> data_descriptors;

    for (std::size_t split : split_sizes) {
        std::vector<std::uint8_t> block(
            capsule.begin() +
                static_cast<std::ptrdiff_t>(stream_offset),
            capsule.begin() +
                static_cast<std::ptrdiff_t>(stream_offset + split));
        memory.allocate(data_cursor, std::move(block));
        layout.data_addresses.push_back(data_cursor);
        data_descriptors.emplace_back(
            static_cast<std::uint64_t>(split), data_cursor);
        data_cursor += static_cast<PhysAddr>(split);
        stream_offset += split;
    }

    layout.root_address = descriptor_base;

    if (continuation_after == 0 || continuation_after >= data_descriptors.size()) {
        auto entries = data_descriptors;
        entries.emplace_back(0ull, 0ull);
        write_descriptor_array(memory, descriptor_base, entries);
        return layout;
    }

    std::vector<std::pair<std::uint64_t, std::uint64_t>> first_array(
        data_descriptors.begin(),
        data_descriptors.begin() +
            static_cast<std::ptrdiff_t>(continuation_after));
    first_array.emplace_back(0ull, continuation_base);
    write_descriptor_array(memory, descriptor_base, first_array);

    std::vector<std::pair<std::uint64_t, std::uint64_t>> second_array(
        data_descriptors.begin() +
            static_cast<std::ptrdiff_t>(continuation_after),
        data_descriptors.end());
    second_array.emplace_back(0ull, 0ull);
    write_descriptor_array(memory, continuation_base, second_array);

    return layout;
}

}  // namespace test_support
