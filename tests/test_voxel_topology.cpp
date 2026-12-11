#include "voxel_topology/voxel_topology.hpp"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <queue>
#include <random>
#include <unordered_set>
#include <vector>

using namespace voxel_topology;

namespace {

int g_failures = 0;

#define CHECK_TRUE(condition)                                                         \
    do {                                                                              \
        if (!(condition)) {                                                           \
            std::cerr << "CHECK failed: " #condition " at line " << __LINE__ << '\n'; \
            ++g_failures;                                                             \
        }                                                                             \
    } while (false)

struct ReferenceComponent {
    std::size_t id = 0;
    std::uint64_t count = 0;
    BoundingBox box{};
    std::int64_t euler = 0;
    std::uint64_t tunnels = 0;
    std::uint64_t cavities = 0;
};

std::uint64_t cell_key(std::uint32_t type, std::int64_t a, std::int64_t b,
                       std::int64_t c) {
    constexpr std::uint64_t coordinate_mask = (1ULL << 20) - 1;
    return (static_cast<std::uint64_t>(type) << 60) |
           ((static_cast<std::uint64_t>(static_cast<std::int64_t>(a)) &
             coordinate_mask)
            << 40) |
           ((static_cast<std::uint64_t>(static_cast<std::int64_t>(b)) &
             coordinate_mask)
            << 20) |
           (static_cast<std::uint64_t>(static_cast<std::int64_t>(c)) &
            coordinate_mask);
}

void insert_voxel_cells(std::unordered_set<std::uint64_t>& cubes,
                        std::unordered_set<std::uint64_t>& faces,
                        std::unordered_set<std::uint64_t>& edges,
                        std::unordered_set<std::uint64_t>& vertices,
                        std::size_t x, std::size_t y, std::size_t z) {
    cubes.insert(cell_key(0, static_cast<int>(x), static_cast<int>(y),
                          static_cast<int>(z)));

    faces.insert(cell_key(1, static_cast<int>(x), static_cast<int>(y),
                          static_cast<int>(z)));
    faces.insert(cell_key(1, static_cast<int>(x) + 1, static_cast<int>(y),
                          static_cast<int>(z)));
    faces.insert(cell_key(2, static_cast<int>(x), static_cast<int>(y),
                          static_cast<int>(z)));
    faces.insert(cell_key(2, static_cast<int>(x), static_cast<int>(y) + 1,
                          static_cast<int>(z)));
    faces.insert(cell_key(3, static_cast<int>(x), static_cast<int>(y),
                          static_cast<int>(z)));
    faces.insert(cell_key(3, static_cast<int>(x), static_cast<int>(y),
                          static_cast<int>(z) + 1));

    for (int sy = 0; sy < 2; ++sy) {
        for (int sz = 0; sz < 2; ++sz) {
            edges.insert(cell_key(4, static_cast<int>(x),
                                 static_cast<int>(y) + sy,
                                 static_cast<int>(z) + sz));
        }
    }
    for (int sx = 0; sx < 2; ++sx) {
        for (int sz = 0; sz < 2; ++sz) {
            edges.insert(cell_key(5, static_cast<int>(x) + sx,
                                 static_cast<int>(y),
                                 static_cast<int>(z) + sz));
        }
    }
    for (int sx = 0; sx < 2; ++sx) {
        for (int sy = 0; sy < 2; ++sy) {
            edges.insert(cell_key(6, static_cast<int>(x) + sx,
                                 static_cast<int>(y) + sy,
                                 static_cast<int>(z)));
        }
    }

    for (int sx = 0; sx < 2; ++sx) {
        for (int sy = 0; sy < 2; ++sy) {
            for (int sz = 0; sz < 2; ++sz) {
                vertices.insert(cell_key(7, static_cast<int>(x) + sx,
                                          static_cast<int>(y) + sy,
                                          static_cast<int>(z) + sz));
            }
        }
    }
}

std::vector<ReferenceComponent> reference_analyze(
    const std::vector<std::uint8_t>& data, Dimensions dims,
    Adjacency adjacency) {
    const std::size_t nx = dims.x;
    const std::size_t ny = dims.y;
    const std::size_t nz = dims.z;
    const std::size_t total = nx * ny * nz;
    const bool use_26 = adjacency == Adjacency::Corner26;

    std::vector<int> labels(total, -1);
    std::vector<ReferenceComponent> references;

    const int offsets_6[6][3] = {{1, 0, 0},  {-1, 0, 0}, {0, 1, 0},
                                 {0, -1, 0}, {0, 0, 1},  {0, 0, -1}};
    int offsets_26[26][3];
    int offset_count = 0;
    for (int dx = -1; dx <= 1; ++dx) {
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dz = -1; dz <= 1; ++dz) {
                if (dx == 0 && dy == 0 && dz == 0) continue;
                offsets_26[offset_count][0] = dx;
                offsets_26[offset_count][1] = dy;
                offsets_26[offset_count][2] = dz;
                ++offset_count;
            }
        }
    }

    for (std::size_t z0 = 0; z0 < nz; ++z0) {
        for (std::size_t y0 = 0; y0 < ny; ++y0) {
            for (std::size_t x0 = 0; x0 < nx; ++x0) {
                const std::size_t seed = (z0 * ny + y0) * nx + x0;
                if (data[seed] == 0 || labels[seed] != -1) continue;

                const std::size_t component_id = references.size();
                ReferenceComponent ref;
                ref.id = component_id;
                ref.box = {x0, y0, z0, x0, y0, z0};

                std::unordered_set<std::uint64_t> cubes;
                std::unordered_set<std::uint64_t> faces;
                std::unordered_set<std::uint64_t> edges;
                std::unordered_set<std::uint64_t> vertices;

                std::queue<std::size_t> queue;
                labels[seed] = static_cast<int>(component_id);
                queue.push(seed);

                while (!queue.empty()) {
                    const std::size_t p = queue.front();
                    queue.pop();

                    const std::size_t x = p % nx;
                    const std::size_t y = (p / nx) % ny;
                    const std::size_t z = p / (nx * ny);

                    ++ref.count;
                    ref.box.min_x = std::min(ref.box.min_x, x);
                    ref.box.min_y = std::min(ref.box.min_y, y);
                    ref.box.min_z = std::min(ref.box.min_z, z);
                    ref.box.max_x = std::max(ref.box.max_x, x);
                    ref.box.max_y = std::max(ref.box.max_y, y);
                    ref.box.max_z = std::max(ref.box.max_z, z);
                    insert_voxel_cells(cubes, faces, edges, vertices, x, y, z);

                    const int(*offsets)[3] = use_26 ? offsets_26 : offsets_6;
                    const int count_offsets = use_26 ? 26 : 6;
                    for (int k = 0; k < count_offsets; ++k) {
                        const std::ptrdiff_t qx =
                            static_cast<std::ptrdiff_t>(x) + offsets[k][0];
                        const std::ptrdiff_t qy =
                            static_cast<std::ptrdiff_t>(y) + offsets[k][1];
                        const std::ptrdiff_t qz =
                            static_cast<std::ptrdiff_t>(z) + offsets[k][2];
                        if (qx < 0 || qx >= static_cast<std::ptrdiff_t>(nx) ||
                            qy < 0 || qy >= static_cast<std::ptrdiff_t>(ny) ||
                            qz < 0 || qz >= static_cast<std::ptrdiff_t>(nz)) {
                            continue;
                        }
                        const std::size_t q =
                            (static_cast<std::size_t>(qz) * ny +
                             static_cast<std::size_t>(qy)) *
                                nx +
                            static_cast<std::size_t>(qx);
                        if (data[q] != 0 && labels[q] == -1) {
                            labels[q] = static_cast<int>(component_id);
                            queue.push(q);
                        }
                    }
                }

                ref.euler = static_cast<std::int64_t>(vertices.size()) -
                            static_cast<std::int64_t>(edges.size()) +
                            static_cast<std::int64_t>(faces.size()) -
                            static_cast<std::int64_t>(cubes.size());

                const std::size_t px = nx + 2;
                const std::size_t py = ny + 2;
                const std::size_t pz = nz + 2;
                const std::size_t plane = px * py;
                const std::size_t padded_total = plane * pz;
                std::vector<std::uint8_t> seen(padded_total, 0);

                auto padded_index = [&](std::size_t x, std::size_t y,
                                        std::size_t z) {
                    return (z * py + y) * px + x;
                };
                auto is_active_component = [&](std::size_t p) {
                    const std::size_t mx = p % px;
                    const std::size_t middle = p / px;
                    const std::size_t my = middle % py;
                    const std::size_t mz = middle / py;
                    if (mx == 0 || mx == px - 1 || my == 0 || my == py - 1 ||
                        mz == 0 || mz == pz - 1) {
                        return false;
                    }
                    const std::size_t original =
                        ((mz - 1) * ny + (my - 1)) * nx + (mx - 1);
                    return labels[original] == static_cast<int>(component_id);
                };

                std::queue<std::size_t> cavity_queue;
                auto flood = [&](std::size_t start) {
                    cavity_queue.push(start);
                    seen[start] = 1;
                    while (!cavity_queue.empty()) {
                        const std::size_t p = cavity_queue.front();
                        cavity_queue.pop();
                        const std::size_t mx = p % px;
                        const std::size_t middle = p / px;
                        const std::size_t my = middle % py;
                        const std::size_t mz = middle / py;
                        const int dirs[6][3] = {{1, 0, 0},  {-1, 0, 0},
                                                 {0, 1, 0},  {0, -1, 0},
                                                 {0, 0, 1},  {0, 0, -1}};
                        for (const auto& dir : dirs) {
                            const std::ptrdiff_t qx =
                                static_cast<std::ptrdiff_t>(mx) + dir[0];
                            const std::ptrdiff_t qy =
                                static_cast<std::ptrdiff_t>(my) + dir[1];
                            const std::ptrdiff_t qz =
                                static_cast<std::ptrdiff_t>(mz) + dir[2];
                            if (qx < 0 || qx >= static_cast<std::ptrdiff_t>(px) ||
                                qy < 0 || qy >= static_cast<std::ptrdiff_t>(py) ||
                                qz < 0 || qz >= static_cast<std::ptrdiff_t>(pz)) {
                                continue;
                            }
                            const std::size_t q = padded_index(
                                static_cast<std::size_t>(qx),
                                static_cast<std::size_t>(qy),
                                static_cast<std::size_t>(qz));
                            if (!seen[q] && !is_active_component(q)) {
                                seen[q] = 1;
                                cavity_queue.push(q);
                            }
                        }
                    }
                };

                for (std::size_t x = 0; x < px; ++x) {
                    for (std::size_t y = 0; y < py; ++y) {
                        const std::size_t p0 = padded_index(x, y, 0);
                        const std::size_t p1 = padded_index(x, y, pz - 1);
                        if (!seen[p0] && !is_active_component(p0)) flood(p0);
                        if (!seen[p1] && !is_active_component(p1)) flood(p1);
                    }
                }
                for (std::size_t z = 0; z < pz; ++z) {
                    for (std::size_t y = 0; y < py; ++y) {
                        const std::size_t p0 = padded_index(0, y, z);
                        const std::size_t p1 = padded_index(px - 1, y, z);
                        if (!seen[p0] && !is_active_component(p0)) flood(p0);
                        if (!seen[p1] && !is_active_component(p1)) flood(p1);
                    }
                }
                for (std::size_t z = 0; z < pz; ++z) {
                    for (std::size_t x = 0; x < px; ++x) {
                        const std::size_t p0 = padded_index(x, 0, z);
                        const std::size_t p1 = padded_index(x, py - 1, z);
                        if (!seen[p0] && !is_active_component(p0)) flood(p0);
                        if (!seen[p1] && !is_active_component(p1)) flood(p1);
                    }
                }

                for (std::size_t p = 0; p < padded_total; ++p) {
                    if (!seen[p] && !is_active_component(p)) {
                        ++ref.cavities;
                        flood(p);
                    }
                }

                ref.tunnels = static_cast<std::uint64_t>(
                    1 + static_cast<std::int64_t>(ref.cavities) - ref.euler);
                references.push_back(ref);
            }
        }
    }
    return references;
}

void compare_with_reference(const std::vector<std::uint8_t>& data,
                            Dimensions dims, Adjacency adjacency,
                            const char* case_name) {
    const AnalysisResult actual = analyze(data.data(), dims, adjacency);
    const std::vector<ReferenceComponent> expected =
        reference_analyze(data, dims, adjacency);

    if (actual.components.size() != expected.size()) {
        std::cerr << '[' << case_name << "] component count mismatch: actual "
                  << actual.components.size() << " expected " << expected.size()
                  << " adjacency=" << adjacency_name(adjacency) << '\n';
        ++g_failures;
        return;
    }

    for (std::size_t i = 0; i < expected.size(); ++i) {
        const ComponentInfo& got = actual.components[i];
        const ReferenceComponent& want = expected[i];
        const bool ok = got.id == want.id &&
                        got.voxel_count == want.count &&
                        got.bounding_box.min_x == want.box.min_x &&
                        got.bounding_box.min_y == want.box.min_y &&
                        got.bounding_box.min_z == want.box.min_z &&
                        got.bounding_box.max_x == want.box.max_x &&
                        got.bounding_box.max_y == want.box.max_y &&
                        got.bounding_box.max_z == want.box.max_z &&
                        got.beta0_connected_components == 1 &&
                        got.euler_characteristic == want.euler &&
                        got.beta2_cavities == want.cavities &&
                        got.beta1_tunnels == want.tunnels;
        if (!ok) {
            std::cerr << '[' << case_name << "] mismatch component " << i
                      << " adj=" << adjacency_name(adjacency) << '\n';
            std::cerr << "  got count=" << got.voxel_count
                      << " box=[" << got.bounding_box.min_x << ','
                      << got.bounding_box.min_y << ',' << got.bounding_box.min_z
                      << "]->[" << got.bounding_box.max_x << ','
                      << got.bounding_box.max_y << ',' << got.bounding_box.max_z
                      << "] chi=" << got.euler_characteristic
                      << " b1=" << got.beta1_tunnels
                      << " b2=" << got.beta2_cavities << '\n';
            std::cerr << "  want count=" << want.count
                      << " box=[" << want.box.min_x << ',' << want.box.min_y
                      << ',' << want.box.min_z << "]->[" << want.box.max_x << ','
                      << want.box.max_y << ',' << want.box.max_z
                      << "] chi=" << want.euler
                      << " b1=" << want.tunnels
                      << " b2=" << want.cavities << '\n';
            ++g_failures;
        }
    }
}

std::vector<std::uint8_t> make_empty(Dimensions d) {
    return std::vector<std::uint8_t>(d.x * d.y * d.z, 0);
}

std::vector<std::uint8_t> make_full(Dimensions d) {
    return std::vector<std::uint8_t>(d.x * d.y * d.z, 1);
}

std::vector<std::uint8_t> make_shell(std::size_t n) {
    std::vector<std::uint8_t> data(n * n * n, 0);
    for (std::size_t z = 0; z < n; ++z) {
        for (std::size_t y = 0; y < n; ++y) {
            for (std::size_t x = 0; x < n; ++x) {
                if (x == 0 || x == n - 1 || y == 0 || y == n - 1 ||
                    z == 0 || z == n - 1) {
                    data[(z * n + y) * n + x] = 1;
                }
            }
        }
    }
    return data;
}

std::vector<std::uint8_t> make_nested_shells(std::size_t n) {
    std::vector<std::uint8_t> data(n * n * n, 0);
    auto set_voxel = [&](std::size_t x, std::size_t y, std::size_t z) {
        data[(z * n + y) * n + x] = 1;
    };
    for (std::size_t z = 0; z < n; ++z) {
        for (std::size_t y = 0; y < n; ++y) {
            for (std::size_t x = 0; x < n; ++x) {
                if (x == 0 || x == n - 1 || y == 0 || y == n - 1 ||
                    z == 0 || z == n - 1) {
                    set_voxel(x, y, z);
                }
                if (x >= 2 && x <= n - 3 && y >= 2 && y <= n - 3 &&
                    z >= 2 && z <= n - 3 &&
                    (x == 2 || x == n - 3 || y == 2 || y == n - 3 ||
                     z == 2 || z == n - 3)) {
                    set_voxel(x, y, z);
                }
            }
        }
    }
    return data;
}

std::vector<std::uint8_t> make_square_ring(std::size_t n) {
    Dimensions d{n, n, 1};
    std::vector<std::uint8_t> data(d.x * d.y * d.z, 0);
    for (std::size_t y = 0; y < n; ++y) {
        for (std::size_t x = 0; x < n; ++x) {
            if (x == 0 || x == n - 1 || y == 0 || y == n - 1) {
                data[y * n + x] = 1;
            }
        }
    }
    return data;
}

std::vector<std::uint8_t> make_linked_rings() {
    constexpr std::size_t n = 13;
    std::vector<std::uint8_t> data(n * n * n, 0);
    auto set = [&](std::size_t x, std::size_t y, std::size_t z) {
        data[(z * n + y) * n + x] = 1;
    };
    // Ring A lies in the X-Z plane at y=3.
    for (std::size_t u = 1; u <= 9; ++u) {
        set(u, 3, 1);
        set(u, 3, 9);
        set(1, 3, u);
        set(9, 3, u);
    }
    // Ring B lies in the Y-Z plane at x=5 and passes through A's aperture.
    for (std::size_t u = 1; u <= 11; ++u) {
        set(5, u, 1);
        set(5, u, 11);
        set(5, 1, u);
        set(5, 11, u);
    }
    return data;
}

void test_handcrafted() {
    {
        Dimensions d{8, 8, 8};
        auto data = make_empty(d);
        AnalysisResult result = analyze(data.data(), d, Adjacency::Face6);
        CHECK_TRUE(result.components.empty());
        CHECK_TRUE(result.foreground_voxels == 0);
    }
    {
        Dimensions d{4, 4, 4};
        auto data = make_full(d);
        for (Adjacency adj : {Adjacency::Face6, Adjacency::Corner26}) {
            AnalysisResult result = analyze(data.data(), d, adj);
            CHECK_TRUE(result.components.size() == 1);
            const auto& c = result.components[0];
            CHECK_TRUE(c.voxel_count == 64);
            CHECK_TRUE(c.bounding_box.min_x == 0 && c.bounding_box.max_x == 3);
            CHECK_TRUE(c.euler_characteristic == 1);
            CHECK_TRUE(c.beta0_connected_components == 1);
            CHECK_TRUE(c.beta1_tunnels == 0);
            CHECK_TRUE(c.beta2_cavities == 0);
        }
    }
    {
        auto data = make_shell(5);
        Dimensions d{5, 5, 5};
        for (Adjacency adj : {Adjacency::Face6, Adjacency::Corner26}) {
            AnalysisResult result = analyze(data.data(), d, adj);
            CHECK_TRUE(result.components.size() == 1);
            const auto& c = result.components[0];
            CHECK_TRUE(c.voxel_count == 125 - 27);
            CHECK_TRUE(c.euler_characteristic == 2);
            CHECK_TRUE(c.beta1_tunnels == 0);
            CHECK_TRUE(c.beta2_cavities == 1);
        }
        compare_with_reference(data, d, Adjacency::Face6, "shell-5");
        compare_with_reference(data, d, Adjacency::Corner26, "shell-5");
    }
    {
        auto data = make_nested_shells(9);
        Dimensions d{9, 9, 9};
        for (Adjacency adj : {Adjacency::Face6, Adjacency::Corner26}) {
            AnalysisResult result = analyze(data.data(), d, adj);
            CHECK_TRUE(result.components.size() == 2);
            CHECK_TRUE(result.components[0].voxel_count == 729 - 343);
            CHECK_TRUE(result.components[0].beta2_cavities == 1);
            CHECK_TRUE(result.components[0].beta1_tunnels == 0);
            CHECK_TRUE(result.components[1].voxel_count == 125 - 27);
            CHECK_TRUE(result.components[1].beta2_cavities == 1);
            CHECK_TRUE(result.components[1].beta1_tunnels == 0);
        }
        compare_with_reference(data, d, Adjacency::Face6, "nested-shells");
        compare_with_reference(data, d, Adjacency::Corner26, "nested-shells");
    }
    {
        auto data = make_square_ring(7);
        Dimensions d{7, 7, 1};
        for (Adjacency adj : {Adjacency::Face6, Adjacency::Corner26}) {
            AnalysisResult result = analyze(data.data(), d, adj);
            CHECK_TRUE(result.components.size() == 1);
            const auto& c = result.components[0];
            CHECK_TRUE(c.voxel_count == 24);
            CHECK_TRUE(c.euler_characteristic == 0);
            CHECK_TRUE(c.beta2_cavities == 0);
            CHECK_TRUE(c.beta1_tunnels == 1);
        }
        compare_with_reference(data, d, Adjacency::Face6, "square-ring");
        compare_with_reference(data, d, Adjacency::Corner26, "square-ring");
    }
    {
        auto data = make_linked_rings();
        Dimensions d{13, 13, 13};
        compare_with_reference(data, d, Adjacency::Face6, "linked-rings-6");
        compare_with_reference(data, d, Adjacency::Corner26, "linked-rings-26");
    }
}

void test_exhaustive_small() {
    constexpr std::size_t n = 2;
    Dimensions d{n, n, n};
    std::vector<std::uint8_t> data(n * n * n);
    for (unsigned mask = 0; mask < (1U << 8); ++mask) {
        for (std::size_t i = 0; i < data.size(); ++i) {
            data[i] = static_cast<std::uint8_t>((mask >> i) & 1U);
        }
        compare_with_reference(data, d, Adjacency::Face6, "exhaustive-2-cube-6");
        compare_with_reference(data, d, Adjacency::Corner26,
                               "exhaustive-2-cube-26");
    }

    Dimensions d2{2, 2, 3};
    std::vector<std::uint8_t> data2(d2.x * d2.y * d2.z);
    for (unsigned mask = 0; mask < (1U << 12); ++mask) {
        for (std::size_t i = 0; i < data2.size(); ++i) {
            data2[i] = static_cast<std::uint8_t>((mask >> i) & 1U);
        }
        compare_with_reference(data2, d2, Adjacency::Face6, "exhaustive-2x2x3-6");
        compare_with_reference(data2, d2, Adjacency::Corner26,
                               "exhaustive-2x2x3-26");
    }
}

void test_random_patterns() {
    std::mt19937_64 rng(0x512512ULL);
    const Dimensions cases[] = {
        Dimensions{3, 3, 3}, Dimensions{4, 4, 4}, Dimensions{5, 4, 3},
        Dimensions{6, 3, 3}};
    for (const Dimensions& d : cases) {
        std::uniform_int_distribution<unsigned> byte_dist(0, 255);
        std::bernoulli_distribution density(0.35);
        std::vector<std::uint8_t> data(d.x * d.y * d.z);
        for (int trial = 0; trial < 250; ++trial) {
            const bool structured = trial % 5 == 0;
            for (auto& value : data) {
                value = density(rng) ? 1 : 0;
            }
            if (structured) {
                // Add a closed shell or ring to make topology nontrivial.
                const std::size_t n = std::min({d.x, d.y, d.z});
                if (n >= 3) {
                    const std::size_t shift_x = (d.x - n) / 2;
                    const std::size_t shift_y = (d.y - n) / 2;
                    const std::size_t shift_z = (d.z - n) / 2;
                    for (std::size_t z = 0; z < n; ++z) {
                        for (std::size_t y = 0; y < n; ++y) {
                            for (std::size_t x = 0; x < n; ++x) {
                                if (x == 0 || x == n - 1 || y == 0 ||
                                    y == n - 1 || z == 0 || z == n - 1) {
                                    const std::size_t ix = x + shift_x;
                                    const std::size_t iy = y + shift_y;
                                    const std::size_t iz = z + shift_z;
                                    data[(iz * d.y + iy) * d.x + ix] = 1;
                                }
                            }
                        }
                    }
                }
            }
            compare_with_reference(data, d, Adjacency::Face6, "random-6");
            compare_with_reference(data, d, Adjacency::Corner26, "random-26");
        }
        (void)byte_dist;
    }
}

void test_span_overload() {
    auto data = make_shell(5);
    Dimensions d{5, 5, 5};
    std::span<const std::uint8_t> span(data.data(), data.size());
    AnalysisResult by_span = analyze(span, d, Adjacency::Face6);
    AnalysisResult by_pointer =
        analyze(data.data(), d.x, d.y, d.z, Adjacency::Face6);
    CHECK_TRUE(by_span.components.size() == by_pointer.components.size());
    CHECK_TRUE(by_span.components[0].beta2_cavities == 1);
}

}  // namespace

int main() {
    test_handcrafted();
    test_exhaustive_small();
    test_random_patterns();
    test_span_overload();

    if (g_failures == 0) {
        std::cout << "All voxel topology tests passed.\n";
        return 0;
    }
    std::cerr << g_failures << " test check(s) failed.\n";
    return 1;
}
