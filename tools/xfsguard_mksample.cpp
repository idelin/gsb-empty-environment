// SPDX-License-Identifier: MIT
//
// xfsguard_mksample - write synthetic XFS v5 fixture images (one valid and
// several malicious variants) into a directory.  Used by CTest and for
// manual end-to-end CLI verification.

#include "xfs_fixture.hpp"

#include <filesystem>
#include <iostream>
#include <string>

using namespace xfsguard_test;

int main(int argc, char** argv) {
    const std::string dir = argc > 1 ? argv[1] : "samples";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        std::cerr << "xfsguard_mksample: cannot create directory " << dir
                  << ": " << ec.message() << "\n";
        return 2;
    }

    struct Sample {
        const char* name;
        Image (*builder)();
    };

    const Sample samples[] = {
        {"valid.xfs", buildValidImage},
        {"fork_overlap.xfs", [] { return buildForkOverlapImage(); }},
        {"fork_overlap_control.xfs",
         [] { return buildForkOverlapImage(true); }},
        {"fork_off_oob.xfs",
         [] { return buildForkOverlapImage(false, true); }},
        {"bit_boundary.xfs", buildBitBoundaryImage},
        {"logical_overlap.xfs", buildLogicalOverlapImage},
        {"logical_order.xfs", buildLogicalOrderImage},
        {"sibling_cycle.xfs", [] { return buildBmapSiblingCycleImage(); }},
        {"sibling_mismatch.xfs",
         [] { return buildBmapSiblingCycleImage(true); }},
        {"inobt_cycle.xfs", buildInobtSiblingCycleImage},
        {"level_descent.xfs", buildBmapLevelDescentImage},
        {"deep_bmap.xfs", buildBmapDeepTreeImage},
        {"deep_inobt.xfs", buildInobtDeepTreeImage},
        {"phys_overlap.xfs", buildCrossInodeOverlapImage},
        {"meta_overlap.xfs", buildMetadataOverlapImage},
    };

    for (const Sample& sample : samples) {
        Image image = sample.builder();
        const std::string path = dir + "/" + sample.name;
        if (!writeImageFile(path, image)) {
            std::cerr << "xfsguard_mksample: failed to write " << path
                      << "\n";
            return 2;
        }
        std::cout << "wrote " << path << " (" << image.data.size()
                  << " bytes)\n";
    }
    return 0;
}
