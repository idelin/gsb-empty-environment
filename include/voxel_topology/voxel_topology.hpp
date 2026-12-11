#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <stdexcept>
#include <vector>

namespace voxel_topology {

enum class Adjacency : std::uint8_t {
    Face6 = 6,
    Corner26 = 26,
};

struct Dimensions {
    std::size_t x = 0;
    std::size_t y = 0;
    std::size_t z = 0;
};

struct BoundingBox {
    std::size_t min_x = 0;
    std::size_t min_y = 0;
    std::size_t min_z = 0;
    std::size_t max_x = 0;
    std::size_t max_y = 0;
    std::size_t max_z = 0;
};

struct ComponentInfo {
    std::size_t id = 0;
    std::uint64_t voxel_count = 0;
    BoundingBox bounding_box{};

    // Betti numbers of the cubical complex induced by this component.
    // beta_0 is the number of connected branches and is always one for a
    // record produced by this library.
    std::uint64_t beta0_connected_components = 0;
    std::uint64_t beta1_tunnels = 0;
    std::uint64_t beta2_cavities = 0;

    // V - E + F - C for the unique cubical cells of the component.
    std::int64_t euler_characteristic = 0;
};

struct AnalysisResult {
    Dimensions dimensions{};
    Adjacency adjacency = Adjacency::Face6;
    std::uint64_t foreground_voxels = 0;
    std::size_t component_count = 0;
    std::vector<ComponentInfo> components;
};

class InvalidArgument : public std::invalid_argument {
public:
    explicit InvalidArgument(const char* message) : std::invalid_argument(message) {}
};

// The input is a contiguous C-order array:
// index = ((z * dimensions.y) + y) * dimensions.x + x.
// Any non-zero byte is treated as foreground.
AnalysisResult analyze(const std::uint8_t* voxels, Dimensions dimensions,
                       Adjacency adjacency);

AnalysisResult analyze(std::span<const std::uint8_t> voxels, Dimensions dimensions,
                       Adjacency adjacency);

// Convenience overload for the common 512^3-style call.
AnalysisResult analyze(const std::uint8_t* voxels, std::size_t nx, std::size_t ny,
                       std::size_t nz, Adjacency adjacency);

// Streams components in deterministic first-voxel order. This overload keeps
// the component record vector empty and is suitable for very large numbers
// of small components. The returned object still contains global totals.
AnalysisResult analyze(
    const std::uint8_t* voxels, Dimensions dimensions, Adjacency adjacency,
    const std::function<void(const ComponentInfo&)>& emit_component);

const char* adjacency_name(Adjacency adjacency);

}  // namespace voxel_topology
