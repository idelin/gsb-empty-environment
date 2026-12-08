#ifndef WAVEFORM_RDP_CORE_H
#define WAVEFORM_RDP_CORE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    RDP_DT_UNKNOWN = 0,
    RDP_DT_F64,
    RDP_DT_F32,
    RDP_DT_F16,
    RDP_DT_I64,
    RDP_DT_U64,
    RDP_DT_I32,
    RDP_DT_U32,
    RDP_DT_I16,
    RDP_DT_U16,
    RDP_DT_I8,
    RDP_DT_U8,
    RDP_DT_BOOL
} rdp_dtype;

typedef struct {
    const unsigned char *data;
    ptrdiff_t stride;
    size_t length;
    rdp_dtype dtype;
} rdp_array;

typedef enum {
    RDP_OK = 0,
    RDP_E_ARGUMENT = -1,
    RDP_E_DTYPE = -2,
    RDP_E_NOMEM = -3
} rdp_status;

rdp_dtype rdp_dtype_from_format(const char *format, size_t itemsize);
double rdp_read_double(const rdp_array *array, size_t index);

/*
 * Selects the contract-preserving indices.  On success *indices is a malloc'd
 * array of count int64_t values, sorted in increasing original order.
 * The caller must free(*indices).
 */
rdp_status rdp_decimate_indices(const rdp_array *timestamps,
                                const rdp_array *values,
                                double tolerance,
                                int64_t **indices,
                                size_t *count);

/* Mark selected indices in a caller-owned bit set.  The returned keep array is
 * malloc'd and must be freed with free(). */
rdp_status rdp_mark_keep(const rdp_array *timestamps,
                         const rdp_array *values,
                         double tolerance,
                         uint64_t **keep,
                         size_t *word_count);

size_t rdp_keep_count(const uint64_t *keep, size_t word_count);
void rdp_keep_collect(const uint64_t *keep, size_t length, int64_t *indices);

#ifdef RDP_PROFILE
extern uint64_t rdp_profile_segments;
extern uint64_t rdp_profile_scanned_candidates;
extern uint64_t rdp_profile_split_segments;
void rdp_profile_reset(void);
#endif

#ifdef __cplusplus
}
#endif

#endif
