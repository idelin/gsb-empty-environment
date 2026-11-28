#include "tzc400/audit.hpp"

#include <algorithm>
#include <sstream>

namespace tzc400 {
namespace {

std::string hex64(uint64_t value) {
    std::ostringstream stream;
    stream << "0x" << std::hex << value;
    return stream.str();
}

uint64_t range_end(const AddressRange &range, uint64_t space_top) {
    if (range.end == 0u || range.end > space_top + 1u) {
        return space_top + 1u;
    }
    return range.end;
}

bool ranges_overlap(const AddressRange &lhs, const AddressRange &rhs,
                    uint64_t space_top) {
    return lhs.base < range_end(rhs, space_top) &&
           rhs.base < range_end(lhs, space_top);
}

// Walks every permission-table segment intersecting [base, end) and invokes
// visitor(segment, segment_start, segment_end) for each intersection.
template <typename Visitor>
void for_each_segment(const PermissionTable &table, uint64_t base,
                      uint64_t end, Visitor visitor) {
    const auto &segments = table.segments();
    // Locate the segment containing base: the last segment whose start is
    // not greater than base. A manual loop keeps the comparator types exact
    // and avoids mixed upper_bound overloads.
    auto it = segments.begin();
    for (auto candidate = segments.begin(); candidate != segments.end();
         ++candidate) {
        if (candidate->start <= base) {
            it = candidate;
        } else {
            break;
        }
    }
    for (; it != segments.end(); ++it) {
        if (it->start >= end) {
            break;
        }
        const uint64_t start = std::max(base, it->start);
        const uint64_t stop = std::min(end - 1u, it->end);
        if (start <= stop) {
            visitor(*it, start, stop);
        }
    }
}

} // namespace

bool run_audit(const PermissionTable &table, const AuditPolicy &policy,
               Report &report) {
    const TzcModel &model = table.model();
    const uint64_t space_top = model.space_top();

    // (b) Region 1..8 active subregions must never overlap. The permission
    // table already records every colliding pair; surface it for policy use.
    if (table.has_conflict()) {
        report.error("REGION_OVERLAP_CONFLICT",
                     "two or more of regions 1..8 actively cover the same "
                     "physical address; see REGION_OVERLAP_CONFLICT detail");
    }

    // (c) Gate keeper and filter enable consistency across filter channels.
    if (model.gate_keeper_present) {
        for (uint32_t filter = 0; filter < model.filter_count; ++filter) {
            if (!model.gate_read_open(filter)) {
                report.error(
                    "GATE_READ_CLOSED",
                    "gate keeper read path of filter " +
                        std::to_string(filter) +
                        " is closed; all reads on this channel are blocked")
                    .with_filter(filter);
            }
            if (!model.gate_write_open(filter)) {
                report.error(
                    "GATE_WRITE_CLOSED",
                    "gate keeper write path of filter " +
                        std::to_string(filter) +
                        " is closed; all writes on this channel are blocked")
                    .with_filter(filter);
            }
        }
    }

    for (uint32_t index = 1; index < kRegionCount; ++index) {
        const RegionModel &region = model.regions[index];
        if (!region.enabled) {
            continue;
        }
        for (uint32_t filter = 0; filter < model.filter_count; ++filter) {
            if (!region.active_on_filter(filter)) {
                report.error(
                    "REGION_FILTER_OMITTED",
                    "region " + std::to_string(index) +
                        " does not enable filter " +
                        std::to_string(filter) +
                        "; the region is unprotected on that channel")
                    .with_region(index)
                    .with_filter(filter);
            }
        }
    }

    // Shared memory must never be declared inside a secure-private range.
    for (const AddressRange &shared : policy.shared_ranges) {
        for (const AddressRange &priv : policy.secure_private_ranges) {
            if (ranges_overlap(shared, priv, space_top)) {
                report.error(
                    "SHARED_OVERLAPS_SECURE",
                    "shared range [" + hex64(shared.base) + ", " +
                        hex64(range_end(shared, space_top)) +
                        ") overlaps secure-private memory")
                    .with_address(shared.base);
            }
        }
    }

    // (a) Secure-private ranges must be unreachable from the Non-Secure
    // world for every NSAID, every access direction and every filter.
    for (const AddressRange &range : policy.secure_private_ranges) {
        const uint64_t end = range_end(range, space_top);
        if (range.base >= end) {
            report.warning("POLICY_RANGE_INVALID",
                           "secure-private range base " + hex64(range.base) +
                               " is not below its end " + hex64(end));
            continue;
        }
        for_each_segment(table, range.base, end,
                         [&](const Segment &segment, uint64_t start,
                             uint64_t stop) {
                             (void)segment;
                             for (uint32_t filter = 0;
                                  filter < model.filter_count; ++filter) {
                                 for (uint32_t nsaid = 0;
                                      nsaid < kNsaidCount; ++nsaid) {
                                     for (AccessKind access :
                                          {AccessKind::Read,
                                           AccessKind::Write}) {
                                         if (table.decide(
                                                 start, filter,
                                                 SecurityState::NonSecure,
                                                 access, nsaid) ==
                                             Decision::Allow) {
                                             const char *direction =
                                                 access == AccessKind::Read
                                                     ? "read"
                                                     : "write";
                                             report.error(
                                                 "SECURE_RANGE_LEAK",
                                                 "non-secure " +
                                                     std::string(direction) +
                                                     " from NSAID " +
                                                     std::to_string(nsaid) +
                                                     " reaches secure "
                                                     "private memory at " +
                                                     hex64(start) + ".." +
                                                     hex64(stop))
                                                 .with_nsaid(nsaid)
                                                 .with_address(start);
                                             return;
                                         }
                                     }
                                 }
                             }
                         });
    }

    // (d) Per-master DMA constraints.
    for (const NsaidPolicy &master : policy.nsaid_policies) {
        if (master.nsaid >= kNsaidCount) {
            report.warning("POLICY_NSAID_INVALID",
                           "NSAID " + std::to_string(master.nsaid) +
                               " is outside the 0..15 matrix");
            continue;
        }

        // Read-only firmware: the master may read but must never write.
        for (const AddressRange &range : master.read_only_ranges) {
            const uint64_t end = range_end(range, space_top);
            for_each_segment(table, range.base, end,
                             [&](const Segment &segment, uint64_t start,
                                 uint64_t stop) {
                                 (void)segment;
                                 for (uint32_t filter = 0;
                                      filter < model.filter_count; ++filter) {
                                     if (table.decide(
                                             start, filter,
                                             SecurityState::NonSecure,
                                             AccessKind::Write,
                                             master.nsaid) ==
                                         Decision::Allow) {
                                         report.error(
                                             "FIRMWARE_WRITE_ALLOWED",
                                             "NSAID " +
                                                 std::to_string(
                                                     master.nsaid) +
                                                 " can write read-only "
                                                 "firmware at " +
                                                 hex64(start) + ".." +
                                                 hex64(stop))
                                             .with_nsaid(master.nsaid)
                                             .with_address(start);
                                         return;
                                     }
                                 }
                             });
        }

        // Exclusive buffers: every other NSAID is denied read and write.
        for (const AddressRange &buffer : master.exclusive_buffers) {
            const uint64_t end = range_end(buffer, space_top);
            for_each_segment(table, buffer.base, end,
                             [&](const Segment &segment, uint64_t start,
                                 uint64_t stop) {
                                 (void)segment;
                                 (void)stop;
                                 for (uint32_t other = 0; other < kNsaidCount;
                                      ++other) {
                                     if (other == master.nsaid) {
                                         continue;
                                     }
                                     for (uint32_t filter = 0;
                                          filter < model.filter_count;
                                          ++filter) {
                                         for (AccessKind access :
                                              {AccessKind::Read,
                                               AccessKind::Write}) {
                                             if (table.decide(
                                                     start, filter,
                                                     SecurityState::NonSecure,
                                                     access, other) ==
                                                 Decision::Allow) {
                                                 const char *direction =
                                                     access == AccessKind::Read
                                                         ? "read"
                                                         : "write";
                                                 report.error(
                                                     "BUFFER_CROSS_ACCESS",
                                                     "NSAID " +
                                                         std::to_string(
                                                             other) +
                                                         " can " +
                                                         std::string(
                                                             direction) +
                                                         " the exclusive "
                                                         "buffer of NSAID " +
                                                         std::to_string(
                                                             master.nsaid) +
                                                         " at " +
                                                         hex64(start))
                                                     .with_nsaid(other)
                                                     .with_address(start);
                                                 return;
                                             }
                                         }
                                     }
                                 }
                             });
        }

        // Whitelist: each declared range must actually be reachable; a
        // missing grant usually indicates a mask/region misconfiguration.
        for (const AddressRange &range : master.whitelist) {
            const uint64_t end = range_end(range, space_top);
            for_each_segment(table, range.base, end,
                             [&](const Segment &segment, uint64_t start,
                                 uint64_t stop) {
                                 (void)segment;
                                 for (uint32_t filter = 0;
                                      filter < model.filter_count; ++filter) {
                                     for (AccessKind access :
                                          {AccessKind::Read,
                                           AccessKind::Write}) {
                                         if (table.decide(
                                                 start, filter,
                                                 SecurityState::NonSecure,
                                                 access, master.nsaid) !=
                                             Decision::Allow) {
                                             report.warning(
                                                 "WHITELIST_NOT_GRANTED",
                                                 "NSAID " +
                                                     std::to_string(
                                                         master.nsaid) +
                                                     " lacks expected "
                                                     "access to "
                                                     "whitelisted range at " +
                                                     hex64(start) + ".." +
                                                     hex64(stop))
                                                 .with_nsaid(master.nsaid)
                                                 .with_address(start);
                                             return;
                                         }
                                     }
                                 }
                             });
        }
    }

    return !report.has_error();
}

} // namespace tzc400
