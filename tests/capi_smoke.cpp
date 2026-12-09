#include "gsb/gsb_boolean.hpp"

#include <cmath>
#include <cstdio>
#include <vector>

int main() {
    using namespace gsb;
    std::vector<double> verticesA = {
        -2,-1,-1, -1,-1,-1, -1,1,-1, -2,1,-1,
        -2,-1,1,  -1,-1,1,  -1,1,1,  -2,1,1
    };
    std::vector<double> verticesB = {
        1,-1,-1, 2,-1,-1, 2,1,-1, 1,1,-1,
        1,-1,1,  2,-1,1,  2,1,1,  1,1,1
    };
    std::vector<uint32_t> triangles = {
        0,2,1, 0,3,2, 4,5,6, 4,6,7,
        0,5,4, 0,1,5, 3,6,2, 3,7,6,
        0,4,7, 0,7,3, 1,2,6, 1,6,5
    };
    GsbMeshView a{verticesA.data(), 8, triangles.data(), 12};
    GsbMeshView b{verticesB.data(), 8, triangles.data(), 12};
    GsbBooleanHandle* handle = gsb_create(nullptr);
    GsbResult result{};
    int status = gsb_execute(handle, &a, &b, 0, &result);
    std::printf("capi status=%d vertices=%u triangles=%u volume=%.6f\n", status,
                result.vertexCount, result.triangleCount, result.volume);
    bool ok = status == 0 && result.triangleCount == 24 && std::abs(result.volume - 8.0) < 1e-12;
    gsb_result_release(&result);
    gsb_destroy(handle);
    std::printf(ok ? "CAPI SMOKE PASSED\n" : "CAPI SMOKE FAILED\n");
    return ok ? 0 : 1;
}
