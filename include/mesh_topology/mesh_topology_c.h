/* SPDX-License-Identifier: MIT
 *
 * Stable C ABI for the mt-topology engine.  The returned buffer is the same
 * canonical binary dump produced by `mt-topology dump` and can be parsed with
 * mt::readCanonicalDump or the documented MTTOPO1 layout.
 *
 * This header is C-compatible and the implementation only links the C++
 * standard library statically into the mt_topology static archive.
 */
#ifndef MESH_TOPOLOGY_C_H
#define MESH_TOPOLOGY_C_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MT_API_VERSION 1u

typedef enum mt_status {
    MT_OK = 0,
    MT_INVALID_ARGUMENT = 1,
    MT_VALIDATION_REJECTED = 2, /* issues found in strict mode */
    MT_INTERNAL_ERROR = 3
} mt_status;

typedef struct mt_mesh_input {
    uint32_t struct_size;       /* set to sizeof(mt_mesh_input) */
    uint32_t vertex_count;      /* declared V; 0 => infer */
    uint32_t face_count;        /* number of triangles */
    const uint32_t* triangles; /* 3*face_count row-major indices */
    const double* positions;    /* optional 3*vertex_count xyz, may be NULL */
    size_t position_count;      /* number of doubles in positions */
    double area_epsilon;        /* 0.0 = exact zero area */
    int allow_invalid_faces;    /* 1 = skip bad faces instead of rejecting */
} mt_mesh_input;

/*
 * Build topology and serialize the canonical report into a freshly allocated
 * buffer.  On MT_VALIDATION_REJECTED no buffer is produced and *error_out
 * (if non-NULL) receives a NUL-terminated description that the caller must
 * free with mt_free.  On success the out_buffer and out_length parameters are
 * set and must be released with mt_free.  error_out is always either NULL or
 * mt_free-able.
 */
mt_status mt_build_canonical_dump(const mt_mesh_input* input,
                                  uint8_t** out_buffer,
                                  size_t* out_length,
                                  char** error_out);

/* Free any buffer/string returned by this API. */
void mt_free(void* pointer);

const char* mt_version_string(void);

#ifdef __cplusplus
}
#endif

#endif /* MESH_TOPOLOGY_C_H */
