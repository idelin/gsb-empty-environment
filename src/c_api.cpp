#include "gsb/c_api.h"

#include "gsb/moments.hpp"

#include <cstdlib>
#include <cstring>
#include <new>
#include <vector>

struct gsb_stream {
    explicit gsb_stream(int dimension) : stream(dimension) {}
    explicit gsb_stream(gsb::MomentStream s) : stream(std::move(s)) {}
    gsb::MomentStream stream;
};

namespace {
int toCStatus(gsb::Status status) { return static_cast<int>(status); }
} // namespace

extern "C" GSB_API gsb_stream* gsb_create(int dimension) {
    if (dimension < 1 || dimension > gsb::kMaxDimension) return nullptr;
    try {
        return new gsb_stream(dimension);
    } catch (...) {
        return nullptr;
    }
}

extern "C" GSB_API void gsb_destroy(gsb_stream* handle) {
    delete handle;
}

extern "C" GSB_API int gsb_add(gsb_stream* handle, const double* vector,
                               double weight) {
    if (handle == nullptr) return GSB_BAD_POINTER;
    return toCStatus(handle->stream.add(vector, weight));
}

extern "C" GSB_API int gsb_merge(gsb_stream* dst, const gsb_stream* src) {
    if (dst == nullptr || src == nullptr) return GSB_BAD_POINTER;
    return toCStatus(dst->stream.merge(src->stream));
}

extern "C" GSB_API int gsb_compute(const gsb_stream* handle,
                                   gsb_metrics* out) {
    if (handle == nullptr || out == nullptr) return GSB_BAD_POINTER;
    gsb::Metrics m = handle->stream.finalize();
    out->dimension = m.dimension;
    out->status = static_cast<int>(m.status);
    out->skewness = m.skewness;
    out->kurtosis = m.kurtosis;
    out->weight_sum = m.weight_sum;
    out->vector_count = m.vector_count;
    out->eigen_min = m.eigen_min;
    out->eigen_max = m.eigen_max;
    out->condition = m.condition;
    return out->status;
}

extern "C" GSB_API size_t gsb_state_bytes(const gsb_stream* handle) {
    if (handle == nullptr) return 0;
    return handle->stream.stateBytes();
}

extern "C" GSB_API int gsb_serialize(const gsb_stream* handle,
                                    unsigned char* buf, size_t cap,
                                    size_t* needed) {
    if (handle == nullptr) return GSB_BAD_POINTER;
    std::vector<std::uint8_t> bytes = handle->stream.serialize();
    if (needed != nullptr) *needed = bytes.size();
    if (buf == nullptr || cap < bytes.size()) return GSB_BUFFER_TOO_SMALL;
    std::memcpy(buf, bytes.data(), bytes.size());
    return GSB_OK;
}

extern "C" GSB_API gsb_stream* gsb_deserialize(const unsigned char* bytes,
                                              size_t length) {
    if (bytes == nullptr || length == 0) return nullptr;
    try {
        gsb::MomentStream restored;
        gsb::Status st = gsb::MomentStream::deserialize(bytes, length, restored);
        if (st != gsb::Status::Ok) return nullptr;
        return new gsb_stream(std::move(restored));
    } catch (...) {
        return nullptr;
    }
}

extern "C" GSB_API const char* gsb_status_message(int code) {
    switch (code) {
    case GSB_OK: return gsb::statusMessage(gsb::Status::Ok);
    case GSB_INVALID_DIMENSION: return gsb::statusMessage(gsb::Status::InvalidDimension);
    case GSB_BAD_POINTER: return gsb::statusMessage(gsb::Status::BadPointer);
    case GSB_NON_FINITE_INPUT: return gsb::statusMessage(gsb::Status::NonFiniteInput);
    case GSB_BAD_WEIGHT: return gsb::statusMessage(gsb::Status::BadWeight);
    case GSB_EMPTY_STREAM: return gsb::statusMessage(gsb::Status::EmptyStream);
    case GSB_SINGULAR_COVARIANCE:
        return gsb::statusMessage(gsb::Status::SingularCovariance);
    case GSB_MOMENT_OVERFLOW: return gsb::statusMessage(gsb::Status::MomentOverflow);
    case GSB_MERGE_DIMENSION_MISMATCH:
        return gsb::statusMessage(gsb::Status::MergeDimensionMismatch);
    case GSB_DESERIALIZATION_ERROR:
        return gsb::statusMessage(gsb::Status::DeserializationError);
    case GSB_UNSUPPORTED_VERSION:
        return gsb::statusMessage(gsb::Status::UnsupportedVersion);
    case GSB_BUFFER_TOO_SMALL: return "serialization buffer too small";
    }
    return "unknown status";
}

extern "C" GSB_API int gsb_version(void) { return gsb::libraryVersion(); }
