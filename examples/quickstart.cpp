// SPDX-License-Identifier: MIT
//
// Minimal consumer example for the virtio-iommu isolation component.
// It exercises ATTACH (including a domain switch), MAP, strict UNMAP,
// bypass translation, cross-page DMA fault reporting and the raw wire
// codec.  Build with the project targets (virtio_iommu_example) or:
//   clang++ -std=c++17 -Iinclude examples/quickstart.cpp \
//       src/controller.cpp src/wire.cpp -o quickstart

#include <cstdint>
#include <cstdio>
#include <cstdlib>

#include "virtio_iommu.hpp"

using namespace virtio_iommu;

namespace {

void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "quickstart check failed: %s\n", message);
        std::abort();
    }
}

}  // namespace

int main() {
    IommuController controller;

    // Endpoint 1 sits in a bypass domain: DMA addresses pass through.
    require(controller.attach(/*endpoint=*/1, /*domain=*/10,
                              kAttachFlagBypass) == Status::Ok,
             "bypass attach");
    TranslationResult bypass = controller.translate(1, 0xDEADBEEFULL,
                                                      DmaAccess::Write);
    require(bypass.ok && bypass.phys == 0xDEADBEEFULL, "bypass identity translate");

    // Endpoint 2 lives in a protected domain with explicit permissions.
    require(controller.attach(2, 20) == Status::Ok, "protected attach");
    require(controller.map(20, 0x0, 0xFFF, 0x100000,
                           kMapFlagRead | kMapFlagWrite) == Status::Ok,
             "rw map");
    TranslationResult translated = controller.translate(2, 0x100,
                                                         DmaAccess::Write);
    require(translated.ok && translated.phys == 0x100100ULL, "normal translate");

    // Overlapping maps are rejected with VIRTIO_IOMMU_S_RANGE.
    require(controller.map(20, 0x0, 0xFFF, 0x200000, kMapFlagRead) ==
                Status::Range,
             "overlap rejected");

    // A cross-page DMA that runs into an unmapped page reports a fault.
    DmaTranslation dma = controller.translate_dma(2, 0xFF0, 0x20,
                                                    DmaAccess::Write);
    require(!dma.ok && dma.fault == FaultReason::Unmapped, "cross-page fault");
    require(dma.fault_address == 0x1000ULL, "cross-page fault address");

    // Raw virtio-iommu wire requests drive the same kernel.
    std::vector<std::uint8_t> map_request = encode_map(
        20, 0x2000, 0x2FFF, 0x300000, kMapFlagWrite | kMapFlagMmio);
    require(dispatch_wire(controller, map_request) == Status::Ok, "wire map");
    require(controller.mapping_count(20) == 2, "mapping count after wire map");

    // Partial unmap of a two-page node is rejected atomically.
    require(controller.map(20, 0x4000, 0x5FFF, 0x400000,
                           kMapFlagRead | kMapFlagWrite) == Status::Ok,
             "two-page map");
    require(controller.unmap(20, 0x4800, 0x4FFF) == Status::Range,
             "partial unmap rejected");
    require(controller.mapping_count(20) == 3, "no fragment left behind");

    std::printf("virtio-iommu quickstart OK\n");
    return 0;
}
