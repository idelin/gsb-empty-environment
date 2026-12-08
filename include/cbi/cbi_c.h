/*
 * cbi_c.h - Optional C ABI for the Compact Bijective Index.
 *
 * This is a thin wrapper over the C++20 library in cbi/cbi.hpp.  It is
 * provided for embedders / foreign-function interfaces that cannot use C++
 * directly.  The hot lookup path itself remains the inline C++ implementation.
 */
#ifndef CBI_C_H
#define CBI_C_H

#include <stddef.h>
#include <stdint.h>

#ifndef CBI_API
#define CBI_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct cbi_index cbi_index;

typedef struct cbi_key {
    const uint8_t* data;
    size_t size;
} cbi_key;

typedef enum cbi_status {
    CBI_OK = 0,
    CBI_EMPTY_INPUT = 1,
    CBI_DUPLICATE_KEY = 2,
    CBI_INVALID_CONFIG = 3,
    CBI_BAD_ARGUMENT = 4,
    CBI_CONSTRUCTION_FAILED = 5,
    CBI_CORRUPT_BLOB = 6
} cbi_status;

/*
 * Build an index from `n` key views.  `seed` is the fixed reproducibility
 * seed; `fingerprint_bits` is 0 (off) or one of 4,8,12,16,24,32.
 * On success *out receives an index handle; free with cbi_index_free.
 */
CBI_API cbi_status cbi_build(const cbi_key* keys, size_t n, uint64_t seed,
                             uint32_t fingerprint_bits, cbi_index** out);

/* Build from a packed byte buffer + n+1 offsets (see cbi::Index::build_blob). */
CBI_API cbi_status cbi_build_blob(const uint8_t* data, size_t data_len,
                                  const uint64_t* offsets, size_t n,
                                  uint64_t seed, uint32_t fingerprint_bits,
                                  cbi_index** out);

/*
 * Verified lookup.  Returns 1 and sets *id when the key is accepted
 * (bijection hit, and fingerprint match when enabled), 0 when rejected or
 * not found.  Does no heap allocation on the query path.
 */
CBI_API int cbi_lookup(const cbi_index* index, const cbi_key* key,
                       uint32_t* id);

/* Pure MPH slot mapping (no fingerprint verification). */
CBI_API uint32_t cbi_map(const cbi_index* index, const cbi_key* key);

CBI_API size_t cbi_size(const cbi_index* index);
CBI_API size_t cbi_blob_size(const cbi_index* index);
CBI_API uint32_t cbi_fingerprint_bits(const cbi_index* index);

/* Serialize to a malloc'd buffer; release with cbi_free_buffer. */
CBI_API cbi_status cbi_serialize(const cbi_index* index, uint8_t** out_buffer,
                                 size_t* out_length);

/* Validate and adopt a serialized blob (the library copies it). */
CBI_API cbi_status cbi_load(const uint8_t* buffer, size_t length,
                            cbi_index** out);

CBI_API void cbi_free_buffer(void* buffer);
CBI_API void cbi_index_free(cbi_index* index);

#ifdef __cplusplus
}
#endif

#endif  /* CBI_C_H */
