#ifndef AMF3_C_API_H
#define AMF3_C_API_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AMF3_FLAG_RECOVER 0x00000001u

/// Returns the library version string (static storage, do not free).
const char* amf3_version(void);

/// Decode a complete stream of concatenated AMF3 top-level messages and render
/// the result as a JSON document.
///
/// `data`/`len` describe the full input; arbitrary caller-side chunking is
/// irrelevant because this entry point takes the assembled bytes (the C++
/// library additionally exposes chunk-span decoding).
///
/// Returns 0 on a fully clean decode, 1 when diagnostics were produced (the
/// JSON still contains every recovered message), 2 for bad arguments, 3 for
/// allocation failure, 4/5 for an internal exception.
/// On success a malloc'd NUL-terminated JSON string is stored in *out_json
/// (when out_json is non-NULL). On a decode diagnostic a malloc'd description
/// is stored in *out_error (when out_error is non-NULL). Free every returned
/// string with amf3_free_string().
int amf3_decode_json(const uint8_t* data, size_t len, uint32_t flags,
                    char** out_json, char** out_error);

void amf3_free_string(char* string);

#ifdef __cplusplus
}
#endif

#endif  // AMF3_C_API_H
