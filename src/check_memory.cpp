#include "detail/checks.hpp"

#include <sstream>

namespace arinc653::detail {

namespace {

std::string formatHex(U64 value) {
    std::ostringstream out;
    out << "0x" << std::hex << value;
    return out.str();
}

struct SafeRange {
    U64 base;
    U64 end;
    bool valid;
};

SafeRange safeRange(const MemoryRegion& region) {
    U64 end = 0;
    bool valid = checkedEnd(region.base, region.size, end);
    return {region.base, end, valid};
}

} // namespace

void checkMemory(const SystemConfig& config, const ValidationOptions& options,
                 ValidationReport& report) {
    if (!options.check_memory) return;

    const U64 alignment = config.platform.alignment != 0 ? config.platform.alignment
                                                         : options.default_alignment;

    // Platform physical memory map integrity.
    for (std::size_t i = 0; i < config.platform.memory.size(); ++i) {
        const MemoryRegion& region = config.platform.memory[i];
        const std::string path = "platform.memory[" + std::to_string(i) + "]";
        if (region.size == 0) {
            report.addError("PLATFORM_MEMORY_EMPTY",
                            "Platform memory region '" + region.id + "' has zero size", path);
        }
        if (!safeRange(region).valid) {
            report.addError("MEMORY_RANGE_OVERFLOW",
                            "Platform memory region '" + region.id + "' address range overflows u64",
                            path);
        }
    }
    for (std::size_t i = 0; i < config.platform.memory.size(); ++i) {
        const SafeRange a = safeRange(config.platform.memory[i]);
        if (!a.valid) continue;
        for (std::size_t j = i + 1; j < config.platform.memory.size(); ++j) {
            const SafeRange b = safeRange(config.platform.memory[j]);
            if (!b.valid) continue;
            if (intervalsOverlap(a.base, a.end, b.base, b.end)) {
                report.addError(
                    "PLATFORM_MEMORY_OVERLAP",
                    "Platform memory regions overlap: " + formatHex(a.base) + "-" +
                        formatHex(a.end) + " ('" + config.platform.memory[i].id + "') vs " +
                        formatHex(b.base) + "-" + formatHex(b.end) + " ('" +
                        config.platform.memory[j].id + "')",
                    "platform.memory",
                    {config.platform.memory[i].id, config.platform.memory[j].id});
            }
        }
    }

    struct PartitionRange {
        const Partition* partition;
        std::size_t index;
        SafeRange range;
    };
    std::vector<PartitionRange> allRanges;

    for (const Partition& partition : config.partitions) {
        const std::string partitionPath = "partitions." + partition.id + ".memory";
        if (partition.memory.empty()) {
            report.addError("PARTITION_NO_MEMORY",
                            "Partition '" + partition.id + "' declares no memory regions",
                            partitionPath);
            continue;
        }

        std::vector<SafeRange> ownRanges;
        for (std::size_t i = 0; i < partition.memory.size(); ++i) {
            const MemoryRegion& region = partition.memory[i];
            const std::string path = partitionPath + "[" + std::to_string(i) + "]";
            const SafeRange range = safeRange(region);
            ownRanges.push_back(range);
            allRanges.push_back({&partition, i, range});

            if (region.size == 0) {
                report.addError("PARTITION_MEMORY_EMPTY",
                                "Partition '" + partition.id + "' memory region '" + region.id +
                                    "' has zero size",
                                path, {partition.id});
            }
            if (!range.valid) {
                report.addError("MEMORY_RANGE_OVERFLOW",
                                "Partition '" + partition.id + "' memory region '" + region.id +
                                    "' range " + formatHex(region.base) + " + " +
                                    std::to_string(region.size) + " overflows u64",
                                path, {partition.id});
                continue;
            }

            if (options.check_alignment && alignment > 0) {
                if (region.base % alignment != 0) {
                    report.addError(
                        "MEMORY_BASE_ALIGNMENT",
                        "Partition '" + partition.id + "' region '" + region.id + "' base " +
                            formatHex(region.base) + " is not aligned to " +
                            std::to_string(alignment) + " bytes",
                        path, {partition.id});
                }
                if (region.size % alignment != 0) {
                    report.addWarning(
                        "MEMORY_SIZE_ALIGNMENT",
                        "Partition '" + partition.id + "' region '" + region.id + "' size " +
                            std::to_string(region.size) + " is not a multiple of " +
                            std::to_string(alignment) + " bytes",
                        path, {partition.id});
                }
            }

            bool contained = false;
            for (const MemoryRegion& platformRegion : config.platform.memory) {
                const SafeRange platformRange = safeRange(platformRegion);
                if (!platformRange.valid) continue;
                if (platformRange.base <= range.base && range.end <= platformRange.end) {
                    contained = true;
                    break;
                }
            }
            if (!contained) {
                report.addError(
                    "PARTITION_MEMORY_OUT_OF_PLATFORM",
                    "Partition '" + partition.id + "' region '" + region.id + "' range " +
                        formatHex(range.base) + "-" + formatHex(range.end) +
                        " is not fully contained in any platform memory region",
                    path, {partition.id});
            }
        }

        // Intra-partition range overlap.
        for (std::size_t i = 0; i < ownRanges.size(); ++i) {
            if (!ownRanges[i].valid) continue;
            for (std::size_t j = i + 1; j < ownRanges.size(); ++j) {
                if (!ownRanges[j].valid) continue;
                if (intervalsOverlap(ownRanges[i].base, ownRanges[i].end,
                                     ownRanges[j].base, ownRanges[j].end)) {
                    report.addError(
                        "PARTITION_MEMORY_INTERNAL_OVERLAP",
                        "Partition '" + partition.id + "' declares overlapping memory ranges " +
                            formatHex(ownRanges[i].base) + "-" + formatHex(ownRanges[i].end) +
                            " and " + formatHex(ownRanges[j].base) + "-" +
                            formatHex(ownRanges[j].end),
                        partitionPath, {partition.id});
                }
            }
        }
    }

    // Cross-partition memory overlap: the core spatial isolation invariant.
    for (std::size_t i = 0; i < allRanges.size(); ++i) {
        const PartitionRange& left = allRanges[i];
        if (!left.range.valid) continue;
        for (std::size_t j = i + 1; j < allRanges.size(); ++j) {
            const PartitionRange& right = allRanges[j];
            if (!right.range.valid) continue;
            if (left.partition == right.partition) continue;
            if (intervalsOverlap(left.range.base, left.range.end,
                                 right.range.base, right.range.end)) {
                report.addError(
                    "PARTITION_MEMORY_OVERLAP",
                    "Partition memory overlap between '" + left.partition->id + "' [" +
                        formatHex(left.range.base) + "-" + formatHex(left.range.end) +
                        "] and '" + right.partition->id + "' [" +
                        formatHex(right.range.base) + "-" + formatHex(right.range.end) +
                        "] — spatial partition isolation violated",
                    "partitions",
                    {left.partition->id, right.partition->id});
            }
        }
    }
}

} // namespace arinc653::detail
