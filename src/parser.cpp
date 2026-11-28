#include "tzc400/parser.hpp"

#include <sstream>

namespace tzc400 {
namespace {

using u128 = __uint128_t;

uint64_t combine(uint32_t low, uint32_t high) {
    return static_cast<uint64_t>(low) |
           (static_cast<uint64_t>(high) << 32);
}

std::string hex64(uint64_t value) {
    std::ostringstream stream;
    stream << "0x" << std::hex << value;
    return stream.str();
}

std::string hex32(uint32_t value) {
    std::ostringstream stream;
    stream << "0x" << std::hex << value;
    return stream.str();
}

uint64_t region_size_bytes(uint64_t base, uint64_t top) {
    return static_cast<uint64_t>(static_cast<u128>(top) - base + 1u);
}

void decode_region(const RawRegionRegisters &raw, uint32_t index,
                   RegionModel &region) {
    region.index = index;
    region.base = combine(raw.base_low, raw.base_high);
    region.top = combine(raw.top_low, raw.top_high);
    region.secure_read_enable =
        (raw.attributes & kAttrSecureReadEnableBit) != 0u;
    region.secure_write_enable =
        (raw.attributes & kAttrSecureWriteEnableBit) != 0u;
    region.filter_enable_mask =
        (raw.attributes >> kAttrFilterEnableShift) & kAttrFilterEnableMask;
    region.subregion_disable_mask = static_cast<uint8_t>(
        (raw.attributes >> kAttrSubregionDisableShift) &
        kAttrSubregionDisableMask);
    region.nsaid_read_enable = static_cast<uint16_t>(
        (raw.id_access >> kIdAccessNsaidReadShift) & kIdAccessNsaidMask);
    region.nsaid_write_enable = static_cast<uint16_t>(
        (raw.id_access >> kIdAccessNsaidWriteShift) & kIdAccessNsaidMask);
    region.enabled = region.filter_enable_mask != 0u || index == 0u;
}

} // namespace

TzcModel parse_snapshot(const RegisterSnapshot &snapshot, Report &report) {
    TzcModel model;

    model.gate_keeper_present =
        (snapshot.build_config & kBuildConfigGateKeeperPresentBit) != 0u;
    model.speculation_ctrl_present =
        (snapshot.build_config & kBuildConfigSpeculationPresentBit) != 0u;

    const uint32_t raw_width =
        (snapshot.build_config >> kBuildConfigAddressWidthShift) &
        kBuildConfigAddressWidthMask;
    // BUILD_CONFIG encodes the implemented address width minus one.
    model.address_width = raw_width + 1u;
    if (model.address_width < 12u || model.address_width > 64u) {
        report.error("BUILD_CONFIG_INVALID",
                     "address width " +
                         std::to_string(model.address_width) +
                         " is outside the supported 12..64 bit range");
        model.address_width = 32u;
    }

    const uint32_t raw_filters =
        (snapshot.build_config >> kBuildConfigFilterShift) &
        kBuildConfigFilterMask;
    // BUILD_CONFIG encodes the filter count minus one.
    model.filter_count = raw_filters + 1u;
    if (model.filter_count < 1u || model.filter_count > kMaxFilters) {
        report.error("BUILD_CONFIG_INVALID",
                     "filter count " +
                         std::to_string(model.filter_count) +
                         " is outside the supported 1..4 range");
        model.filter_count = 1u;
    }

    model.gate_keeper = snapshot.gate_keeper;
    model.speculation_ctrl = snapshot.speculation_ctrl;

    if (model.gate_keeper_present) {
        uint32_t reserved = 0u;
        for (uint32_t filter = model.filter_count; filter < kMaxFilters;
             ++filter) {
            reserved |= uint32_t{1u} << (kGateOpenReadShift + filter);
            reserved |= uint32_t{1u} << (kGateOpenWriteShift + filter);
        }
        if ((snapshot.gate_keeper & reserved) != 0u) {
            report.warning(
                "GATE_RESERVED_BITS",
                "GATE_KEEPER enables filters that are not implemented");
        }
    }

    for (uint32_t index = 0; index < kRegionCount; ++index) {
        decode_region(snapshot.regions[index], index, model.regions[index]);
    }

    const uint64_t space_top = model.space_top();
    const uint32_t all_filters_mask =
        (uint32_t{1u} << model.filter_count) - 1u;

    // ---- Region 0: mandatory default region covering the whole space. ----
    {
        RegionModel &default_region = model.regions[0];
        if (default_region.base != 0u || default_region.top != space_top) {
            report.error(
                "REGION0_FULL_SPACE",
                "region 0 must span the entire physical address space "
                "[0, " +
                    hex64(space_top) + "] but programs [" +
                    hex64(default_region.base) + ", " +
                    hex64(default_region.top) + "]");
        }
        if (default_region.subregion_disable_mask != 0u) {
            report.error(
                "REGION0_SUBREGION_USED",
                "region 0 cannot disable subregions; subregion_dis=0x" +
                    hex32(static_cast<uint32_t>(
                        default_region.subregion_disable_mask)));
        }
        if (default_region.filter_enable_mask != all_filters_mask) {
            report.error(
                "REGION0_FILTER_ENABLE",
                "region 0 must enable every implemented filter; mask=0x" +
                    hex32(default_region.filter_enable_mask) +
                    " expected " + hex32(all_filters_mask));
        }
        default_region.enabled = true;
    }

    // ---- Regions 1..8: alignment, sizing and subregion constraints. ----
    for (uint32_t index = 1; index < kRegionCount; ++index) {
        RegionModel &region = model.regions[index];
        if (!region.enabled) {
            continue; // unused region: only the enable word is meaningful
        }

        if ((region.filter_enable_mask & ~all_filters_mask) != 0u) {
            report.error("REGION_FILTER_INVALID",
                         "region enables unimplemented filter(s); mask=0x" +
                             hex32(region.filter_enable_mask))
                .with_region(index);
        }

        if ((region.base & kPageMask) != 0u) {
            report.error("REGION_BASE_ALIGNMENT",
                  "region base " + hex64(region.base) +
                      " is not 4 KiB aligned")
                .with_region(index)
                .with_address(region.base);
        }

        if ((region.top & kPageMask) != kPageMask) {
            report.error("REGION_TOP_ALIGNMENT",
                  "region top " + hex64(region.top) +
                      " low 12 bits must be 0xFFF")
                .with_region(index)
                .with_address(region.top);
        }

        if (region.top < region.base) {
            // top below base means the 64-bit [base, top] interval wraps.
            report.error("REGION_SIZE_WRAP",
                  "region top " + hex64(region.top) +
                      " is below base " + hex64(region.base) +
                      "; 64-bit address wrap is not representable")
                .with_region(index)
                .with_address(region.base);
            continue;
        }

        if (region.top > space_top) {
            report.error("REGION_OUT_OF_RANGE",
                  "region top " + hex64(region.top) +
                      " exceeds the " +
                      std::to_string(model.address_width) +
                      "-bit address space top " + hex64(space_top))
                .with_region(index)
                .with_address(region.top);
        }

        const uint64_t size = region_size_bytes(region.base, region.top);
        if (region.subregion_disable_mask != 0u) {
            if (size < kMinSubregionRegionSize) {
                report.error(
                    "REGION_SUBREGION_SIZE",
                    "subregion disable requires a region of at least 32 KiB "
                    "to form eight 4 KiB subregions; size=" +
                        std::to_string(size))
                    .with_region(index);
            } else {
                const uint64_t pages = size / kPageSize;
                if ((pages % kSubregionCount) != 0u) {
                    report.error(
                        "REGION_SUBREGION_SIZE",
                        "region size must be a multiple of eight pages so "
                        "the eight subregions are equal; pages=" +
                            std::to_string(pages))
                        .with_region(index);
                }
            }
        }
    }

    return model;
}

} // namespace tzc400
