#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Decompresses gzip, zlib or raw DEFLATE data. Returns a malloc'ed buffer
// (caller frees) and its length, or NULL on corrupt input. `hint` is the
// expected output size (0 = guess); `max_out` caps the output (0 = none).
uint8_t *em_inflate(const uint8_t *src, size_t n, size_t *out_len, size_t hint, size_t max_out);

#ifdef __cplusplus
}
#endif
