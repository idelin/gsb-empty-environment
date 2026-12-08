/* bytepipe_c.h - stable C11-compatible ABI for the bytepipe stream
 * preprocessing component. The C++17 implementation is header-only core;
 * this wrapper links against the bytepipe_c static library.
 *
 * Record callbacks receive a pointer into the processor's reusable internal
 * staging buffer. The bytes are valid only for the duration of the callback;
 * copy them if you need to retain the record.
 */
#ifndef BYTEPIPE_C_H
#define BYTEPIPE_C_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bp_options {
    uint8_t delimiter;          /* default '\n' (10) */
    int strip_crlf;             /* default 1 */
    int unescape_backslash;     /* default 1 */
    int sanitize_utf8;          /* default 1 */
    int emit_final_empty;       /* default 1 */
} bp_options;

typedef struct bp_processor bp_processor;

/* Called once per completed record (including empty records between
 * delimiters). data/len describe the cleaned record payload. */
typedef void (*bp_record_callback)(void* user, const uint8_t* data, size_t len);

/* Returns options with the documented defaults. */
bp_options bp_default_options(void);

/* Creates a processor. Returns NULL on allocation failure. */
bp_processor* bp_create(const bp_options* options);

void bp_destroy(bp_processor* p);

/* Resets all stream state and the reusable record buffer without freeing
 * capacity, allowing the same processor to process a new stream. */
void bp_reset(bp_processor* p);

/* Feeds a chunk. May be called arbitrarily many times with arbitrary chunk
 * boundaries. Returns 0 on success, -1 on invalid arguments. */
int bp_feed(bp_processor* p, const void* data, size_t len,
            bp_record_callback cb, void* user);

/* Flushes cross-chunk constructs and delivers the final tail record.
 * Must be called exactly once after the last feed. Returns 0 on success. */
int bp_finish(bp_processor* p, bp_record_callback cb, void* user);

/* Number of bytes currently capacity-reserved for the reusable record
 * staging buffer (diagnostics; never grows per record after warmup). */
size_t bp_output_capacity(const bp_processor* p);

#ifdef __cplusplus
}
#endif

#endif /* BYTEPIPE_C_H */
