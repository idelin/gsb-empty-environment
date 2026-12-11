#include "voxel_topology/voxel_topology.hpp"

#include <cstdint>
#include <iostream>
#include <vector>

int main() {
    constexpr std::size_t n = 5;
    std::vector<std::uint8_t> voxels(n * n * n, 0);

    for (std::size_t z = 0; z < n; ++z) {
        for (std::size_t y = 0; y < n; ++y) {
            for (std::size_t x = 0; x < n; ++x) {
                if (x == 0 || x == n - 1 || y == 0 || y == n - 1 ||
                    z == 0 || z == n - 1) {
                    voxels[(z * n + y) * n + x] = 1;
                }
            }
        }
    }

    const auto result = voxel_topology::analyze(
        voxels.data(), voxel_topology::Dimensions{n, n, n},
        voxel_topology::Adjacency::Face6);

    for (const auto& component : result.components) {
        std::cout << "component=" << component.id
                  << " voxels=" << component.voxel_count
                  << " tunnels=" << component.beta1_tunnels
                  << " cavities=" << component.beta2_cavities
                  << " chi=" << component.euler_characteristic << '\n';
    }
    return result.component_count == 1 ? 0 : 1;
}
