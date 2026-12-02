#ifndef JFSVERIFY_VERIFIER_HPP
#define JFSVERIFY_VERIFIER_HPP

#include <cstdint>
#include <string>
#include <vector>

#include "jfsverify/byte_image.hpp"
#include "jfsverify/diagnostics.hpp"
#include "jfsverify/dmap.hpp"
#include "jfsverify/superblock.hpp"
#include "jfsverify/xtree.hpp"

namespace jfsverify {

struct DmapRef {
    std::uint64_t page_block = 0;   // fs block holding the dmap page
    std::uint64_t base_block = 0;  // first aggregate block covered by bitmap
    DmapGeometry geometry;
};

struct VerificationPlan {
    SuperblockLayout superblock;
    std::vector<InodeTreeRef> trees;
    std::vector<DmapRef> dmaps;
    TreeLimits tree_limits;
    std::uint32_t fallback_block_size = 4096;
    bool verify_dmap_self_consistency = true;
    bool check_extent_metadata_overlap = true;
};

// Runs the complete forensic consistency verification over an in-memory
// disk image according to the plan.  Never throws for malformed input;
// every detected problem is recorded in the returned Report.
Report verify_image(const ImageView& image, const VerificationPlan& plan);

// Convenience wrapper that loads an image file and verifies it.
bool verify_image_file(const std::string& path, const VerificationPlan& plan,
                       Report& report, std::string& load_error);

}  // namespace jfsverify

#endif  // JFSVERIFY_VERIFIER_HPP
