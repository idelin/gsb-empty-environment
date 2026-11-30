#include "capsule_audit/sg_walker.hpp"

#include <algorithm>
#include <array>

namespace capsule_audit {

namespace {

bool address_in_ranges(PhysAddr address, const std::vector<PhysRange>& ranges) {
    for (const PhysRange& range : ranges) {
        if (address >= range.base &&
            address < (range.base + range.length)) {
            return true;
        }
    }
    return false;
}

}  // namespace

SgWalkResult walk_sg_list(const IPhysicalMemory& memory,
                          PhysAddr root_sg_address,
                          const AuditPolicy& policy) {
    SgWalkResult result;
    std::vector<PhysAddr> visited_nodes;
    std::vector<PhysRange> descriptor_ranges;
    std::vector<PhysRange> data_ranges;

    PhysAddr next_address = root_sg_address;

    while (true) {
        if (result.nodes.size() >= policy.max_descriptors) {
            result.status = AuditStatus::SgTooManyDescriptors;
            return result;
        }

        if (std::find(visited_nodes.begin(), visited_nodes.end(), next_address) !=
            visited_nodes.end()) {
            result.status = AuditStatus::SgListCycle;
            return result;
        }

        std::array<std::uint8_t, static_cast<std::size_t>(SG_DESCRIPTOR_SIZE)>
            raw_descriptor{};
        if (!memory.read(next_address, raw_descriptor.size(),
                         raw_descriptor.data())) {
            result.status = AuditStatus::MemoryNotBacked;
            return result;
        }

        PhysAddr node_end = 0;
        if (!add_checked(next_address, SG_DESCRIPTOR_SIZE, node_end)) {
            result.status = AuditStatus::SgAddressWrap;
            return result;
        }

        PhysRange node_range{next_address, SG_DESCRIPTOR_SIZE};

        if (address_in_ranges(next_address, descriptor_ranges)) {
            result.status = AuditStatus::SgListCycle;
            return result;
        }

        for (const PhysRange& existing : descriptor_ranges) {
            if (ranges_overlap(node_range, existing)) {
                result.status = AuditStatus::SgDescriptorOverlap;
                return result;
            }
        }

        for (const PhysRange& existing : data_ranges) {
            if (ranges_overlap(node_range, existing)) {
                result.status = AuditStatus::SgDescriptorDataOverlap;
                return result;
            }
        }

        SgNode node;
        node.node_range = node_range;
        node.descriptor.length = load_le64(raw_descriptor.data());
        node.descriptor.address =
            load_le64(raw_descriptor.data() + 8);

        visited_nodes.push_back(next_address);
        descriptor_ranges.push_back(node_range);

        if (node.descriptor.length == 0) {
            if (node.descriptor.address == 0) {
                node.is_terminator = true;
                result.nodes.push_back(node);
                result.status = AuditStatus::Ok;
                return result;
            }

            node.is_continuation = true;
            result.nodes.push_back(node);

            result.continuation_count++;
            if (result.continuation_count > policy.max_continuations) {
                result.status = AuditStatus::SgTooManyContinuations;
                return result;
            }

            if (std::find(visited_nodes.begin(), visited_nodes.end(),
                          node.descriptor.address) != visited_nodes.end() ||
                address_in_ranges(node.descriptor.address,
                                  descriptor_ranges)) {
                result.status = AuditStatus::SgListCycle;
                return result;
            }

            next_address = node.descriptor.address;
            continue;
        }

        PhysAddr data_end = 0;
        if (!add_checked(node.descriptor.address, node.descriptor.length,
                         data_end)) {
            result.status = AuditStatus::SgAddressWrap;
            return result;
        }

        PhysRange data_range{node.descriptor.address, node.descriptor.length};

        if (!memory.is_backed(data_range.base,
                              static_cast<std::size_t>(data_range.length))) {
            result.status = AuditStatus::MemoryNotBacked;
            return result;
        }

        for (const PhysRange& existing : data_ranges) {
            if (ranges_overlap(data_range, existing)) {
                result.status = AuditStatus::SgDataBlockOverlap;
                return result;
            }
        }

        for (const PhysRange& existing : descriptor_ranges) {
            if (ranges_overlap(data_range, existing)) {
                result.status = AuditStatus::SgDescriptorDataOverlap;
                return result;
            }
        }

        PhysAddr new_total = 0;
        if (!add_checked(result.total_bytes, node.descriptor.length,
                         new_total) ||
            new_total > policy.max_total_sg_bytes) {
            result.status = AuditStatus::SgTotalSizeOverflow;
            return result;
        }
        result.total_bytes = new_total;

        data_ranges.push_back(data_range);
        result.data_blocks.push_back(
            SgBlock{data_range, next_address});
        result.nodes.push_back(node);

        next_address = node_end;
    }
}

}  // namespace capsule_audit
