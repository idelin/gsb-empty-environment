/*
 * bpe/bpe_c.h - Stable C ABI for the pure-standard-library BPE engine.
 *
 * All buffers passed to bpe_encode_* are raw UTF-8 / arbitrary bytes; the
 * engine never requires valid UTF-8. Offsets are byte offsets into the
 * input buffer and intervals are half-open [start, end).
 */
#ifndef BPE_C_H
#define BPE_C_H

#include <stddef.h>
#include <stdint.h>

#if defined(__cplusplus)
extern "C" {
#endif

#if defined(BPE_STATIC)
#  define BPE_API
#elif defined(_WIN32)
#  if defined(BPE_BUILD_SHARED)
#    define BPE_API __declspec(dllexport)
#  else
#    define BPE_API __declspec(dllimport)
#  endif
#else
#  if defined(BPE_BUILD_SHARED)
#    define BPE_API __attribute__((visibility("default")))
#  else
#    define BPE_API
#  endif
#endif

enum {
    BPE_OK = 0,
    BPE_ERR_IO = 1,          /* vocab file cannot be read */
    BPE_ERR_PARSE = 2,       /* vocab file syntax error */
    BPE_ERR_ARGUMENT = 3,    /* null pointer / invalid capacity */
    BPE_ERR_TOO_LARGE = 4,   /* input exceeds uint32 offset range */
    BPE_ERR_NOMEM = 5        /* allocation failure */
};

typedef struct bpe_vocab bpe_vocab;

/* Load an ordered merge vocabulary file. Returns NULL on failure; copy the
 * error message into err (at most err_cap bytes, NUL-terminated). */
BPE_API bpe_vocab* bpe_vocab_load(const char* path, char* err, size_t err_cap);

/* Release a vocabulary handle (NULL is ignored). */
BPE_API void bpe_vocab_free(bpe_vocab* vocab);

/* Number of ordered merge rules in the vocabulary. */
BPE_API uint32_t bpe_vocab_rule_count(const bpe_vocab* vocab);

/*
 * Encode `data[0..len)` into caller-provided arrays.
 *   ids[cap], starts[cap], ends[cap] must each have room for `cap` tokens.
 * Returns the total number of tokens produced (which may exceed `cap`; in
 * that case nothing is written beyond cap and the return value is the needed
 * capacity). Returns a negative BPE_ERR_* code on invalid arguments.
 */
BPE_API int bpe_encode(const bpe_vocab* vocab,
                       const uint8_t* data, size_t len,
                       int32_t* ids, uint32_t* starts, uint32_t* ends,
                       size_t cap);

/*
 * Encode and allocate tightly-sized output arrays with malloc. The caller
 * must release every non-NULL array with bpe_free. Returns BPE_OK or a
 * negative BPE_ERR_* code. On success *out_count is the token count.
 */
BPE_API int bpe_encode_alloc(const bpe_vocab* vocab,
                             const uint8_t* data, size_t len,
                             int32_t** out_ids,
                             uint32_t** out_starts,
                             uint32_t** out_ends,
                             size_t* out_count);

/* Free arrays allocated by bpe_encode_alloc (NULL pointers are ignored). */
BPE_API void bpe_free(void* ptr);

BPE_API const char* bpe_version(void);

#if defined(__cplusplus)
} /* extern "C" */
#endif

#endif /* BPE_C_H */
