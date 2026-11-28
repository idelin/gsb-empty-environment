#include "memplan/memory_planner.h"

#include <cstdint>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

namespace {

memplan::TensorSpec tensor(std::string id, std::uint64_t size,
                           std::uint64_t alignment, int birth, int death) {
    memplan::TensorSpec spec;
    spec.id = std::move(id);
    spec.size_bytes = size;
    spec.alignment = alignment;
    spec.birth_op = birth;
    spec.death_op = death;
    return spec;
}

}  // namespace

int main() {
    std::vector<memplan::TensorSpec> tensors;

    memplan::TensorSpec weight = tensor("weight0", 1 << 20, 512, 0, 40);
    weight.pinned = true;
    tensors.push_back(weight);

    for (int block = 0; block < 10; ++block) {
        const int base = block * 7;
        tensors.push_back(tensor("act" + std::to_string(block), 1 << 16, 256,
                                 base, base + 3));
        // A deliberate unsafe in-place request: the branch is still live.
        memplan::TensorSpec unsafe_update =
            tensor("unsafe" + std::to_string(block), 1 << 16, 256, base + 1, base + 2);
        unsafe_update.in_place_of = "act" + std::to_string(block);
        tensors.push_back(unsafe_update);
        tensors.push_back(tensor("skip" + std::to_string(block), 1 << 16, 256,
                                 base + 1, base + 1));
        tensors.push_back(tensor("branch" + std::to_string(block), 1 << 15, 256,
                                 base + 1, base + 1));

        memplan::TensorSpec updated =
            tensor("upd" + std::to_string(block), 1 << 16, 256, base + 3, base + 3);
        updated.in_place_of = "act" + std::to_string(block);
        tensors.push_back(updated);
    }

    memplan::TensorSpec slice = tensor("slice0", 1 << 14, 256, 7, 12);
    slice.has_view = true;
    slice.view.parent_id = "act1";
    slice.view.rel_offset = 256;
    tensors.push_back(slice);

    const memplan::PlanResult result = memplan::plan(tensors);
    if (!result.ok) {
        std::cerr << "planning failed: " << result.error << '\n';
        return 1;
    }

    const double ratio = static_cast<double>(result.fragmentation_ratio_x1e4) / 10000.0;
    const double reduction =
        100.0 * (1.0 - static_cast<double>(result.workspace_size) /
                           static_cast<double>(result.naive_no_reuse_peak));

    std::cout << "tensors                 : " << tensors.size() << '\n';
    std::cout << "selected strategy       : " << result.selected_strategy << '\n';
    std::cout << "size-best-fit peak (B)  : " << result.size_best_fit_peak << '\n';
    std::cout << "greedy-breadth peak (B) : " << result.breadth_peak << '\n';
    std::cout << "workspace peak (B)      : " << result.workspace_size << '\n';
    std::cout << "peak-live lower bound   : " << result.peak_live_lower_bound << '\n';
    std::cout << "naive no-reuse peak     : " << result.naive_no_reuse_peak << '\n';
    std::cout << "fragmentation ratio     : " << std::fixed << std::setprecision(3)
              << ratio << '\n';
    std::cout << "reduction vs naive      : " << std::fixed << std::setprecision(1)
              << reduction << "%\n";
    for (const std::string& rejection : result.in_place_rejections) {
        std::cout << rejection << '\n';
    }
    return 0;
}
