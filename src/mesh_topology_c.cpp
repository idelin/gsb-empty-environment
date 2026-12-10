// SPDX-License-Identifier: MIT

#include "mesh_topology/mesh_topology_c.h"

#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string>

#include "mesh_topology/mesh_topology.hpp"
#include "mesh_topology/mesh_topology_report.hpp"

namespace {

char* dupString(const std::string& text) {
    char* copy = static_cast<char*>(std::malloc(text.size() + 1));
    if (copy != nullptr) {
        std::memcpy(copy, text.data(), text.size());
        copy[text.size()] = '\0';
    }
    return copy;
}

} // namespace

extern "C" mt_status mt_build_canonical_dump(const mt_mesh_input* input,
                                             uint8_t** out_buffer,
                                             size_t* out_length,
                                             char** error_out) {
    if (error_out != nullptr) *error_out = nullptr;
    if (out_buffer != nullptr) *out_buffer = nullptr;
    if (out_length != nullptr) *out_length = 0;

    auto setError = [&](const std::string& message) -> mt_status {
        if (error_out != nullptr) *error_out = dupString(message);
        return MT_INTERNAL_ERROR;
    };

    if (input == nullptr || input->triangles == nullptr ||
        input->struct_size < sizeof(mt_mesh_input) ||
        out_buffer == nullptr || out_length == nullptr) {
        if (error_out != nullptr) {
            *error_out = dupString("mt_build_canonical_dump: invalid argument");
        }
        return MT_INVALID_ARGUMENT;
    }

    try {
        mt::Options options;
        options.vertexCount = input->vertex_count;
        options.areaEpsilon = input->area_epsilon;
        options.allowInvalidFaces = input->allow_invalid_faces != 0;
        if (input->positions != nullptr && input->position_count != 0) {
            options.positions =
                std::span<const double>(input->positions, input->position_count);
        }
        const std::span<const mt::Index> triangles(
            input->triangles, size_t(3) * input->face_count);

        mt::Topology topology = mt::buildTopology(triangles, options);
        if (!topology.buildCompleted) {
            std::ostringstream message;
            message << "mesh validation rejected " << topology.issues.size()
                    << " face issue(s); first: face="
                    << (topology.issues.empty() ? 0 : topology.issues.front().face);
            if (error_out != nullptr) *error_out = dupString(message.str());
            return MT_VALIDATION_REJECTED;
        }

        mt::CanonicalReport report = mt::makeCanonicalReport(topology);
        std::ostringstream stream(std::ios::binary);
        if (!mt::writeCanonicalDump(report, stream)) {
            return setError("failed to serialize canonical report");
        }
        const std::string bytes = stream.str();
        uint8_t* buffer = static_cast<uint8_t*>(std::malloc(bytes.size()));
        if (buffer == nullptr) return setError("out of memory");
        std::memcpy(buffer, bytes.data(), bytes.size());
        *out_buffer = buffer;
        *out_length = bytes.size();
        return MT_OK;
    } catch (const std::exception& error) {
        return setError(std::string("exception: ") + error.what());
    } catch (...) {
        return setError("unknown exception");
    }
}

extern "C" void mt_free(void* pointer) { std::free(pointer); }

extern "C" const char* mt_version_string(void) { return "mt-topology-1.0.0-cpp20"; }
