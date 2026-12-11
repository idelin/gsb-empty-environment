#ifndef GSB_C_API_H_INCLUDED
#define GSB_C_API_H_INCLUDED

#include <stddef.h>

#if defined(_WIN32)
#  if defined(GSB_BUILD_SHARED)
#    define GSB_API __declspec(dllexport)
#  else
#    define GSB_API
#  endif
#elif defined(__GNUC__) || defined(__clang__)
#  if defined(GSB_BUILD_SHARED)
#    define GSB_API __attribute__((visibility("default")))
#  else
#    define GSB_API
#  endif
#else
#  define GSB_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct gsb_stream gsb_stream;

typedef struct gsb_metrics {
    int dimension;
    int status;          /* 0 = GSB_OK, otherwise gsb_status_code */
    double skewness;     /* Mardia multivariate skewness */
    double kurtosis;     /* Mardia multivariate kurtosis */
    double weight_sum;
    double vector_count;
    double eigen_min;
    double eigen_max;
    double condition;
} gsb_metrics;

enum gsb_status_code {
    GSB_OK = 0,
    GSB_INVALID_DIMENSION = 1,
    GSB_BAD_POINTER = 2,
    GSB_NON_FINITE_INPUT = 3,
    GSB_BAD_WEIGHT = 4,
    GSB_EMPTY_STREAM = 5,
    GSB_SINGULAR_COVARIANCE = 6,
    GSB_MOMENT_OVERFLOW = 7,
    GSB_MERGE_DIMENSION_MISMATCH = 8,
    GSB_DESERIALIZATION_ERROR = 9,
    GSB_UNSUPPORTED_VERSION = 10,
    GSB_BUFFER_TOO_SMALL = 11
};

GSB_API gsb_stream* gsb_create(int dimension);
GSB_API void gsb_destroy(gsb_stream* handle);

/* Add one d-dimensional weighted vector. weight may be 1.0. Returns a status code. */
GSB_API int gsb_add(gsb_stream* handle, const double* vector, double weight);

/* Merge a shard state into dst (dst and src must share dimension). */
GSB_API int gsb_merge(gsb_stream* dst, const gsb_stream* src);

/* Compute metrics; on failure out is filled with finite diagnostic values. */
GSB_API int gsb_compute(const gsb_stream* handle, gsb_metrics* out);

GSB_API size_t gsb_state_bytes(const gsb_stream* handle);

/* Serialize state. If buf is NULL or cap too small, *needed receives the
 * required size and GSB_BUFFER_TOO_SMALL is returned. */
GSB_API int gsb_serialize(const gsb_stream* handle, unsigned char* buf,
                          size_t cap, size_t* needed);

/* Rebuild a stream from serialized bytes; NULL on failure. */
GSB_API gsb_stream* gsb_deserialize(const unsigned char* bytes, size_t length);

GSB_API const char* gsb_status_message(int code);

/* Integer library version: major*10000 + minor*100 + patch. */
GSB_API int gsb_version(void);

#ifdef __cplusplus
}
#endif

#endif /* GSB_C_API_H_INCLUDED */
