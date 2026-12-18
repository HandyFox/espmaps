// Files on the SD card, read through a shared block cache.
//
// A file may be split into parts (name.000, name.001, ...) to stay under
// FAT32's 4 GiB limit and GitHub's 2 GiB asset limit; it reads as one file.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct em_file em_file_t;

// Sets up the block cache (call once; size in bytes, block = 4 KiB).
void em_cache_init(size_t bytes);
// Cache statistics since start (for tuning and tests).
void em_cache_stats(uint64_t *hits, uint64_t *misses);

// Opens `path`, or `path.000`, `path.001`, ... when the plain file is missing.
em_file_t *em_file_open(const char *path);
void em_file_close(em_file_t *f);
uint64_t em_file_size(const em_file_t *f);
const char *em_file_path(const em_file_t *f);

// Reads `len` bytes at `off` through the cache. Returns false past the end
// or on an I/O error.
bool em_file_read(em_file_t *f, uint64_t off, void *buf, size_t len);
// Reads without caching (large one-off reads such as map tiles).
bool em_file_read_direct(em_file_t *f, uint64_t off, void *buf, size_t len);

static inline uint32_t em_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline uint16_t em_u16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static inline uint64_t em_u64(const uint8_t *p) { return (uint64_t)em_u32(p) | ((uint64_t)em_u32(p + 4) << 32); }
static inline int32_t em_i32(const uint8_t *p) { return (int32_t)em_u32(p); }

// Varints (LEB128) as written by the data tools.
static inline uint64_t em_varint(const uint8_t **pp, const uint8_t *end) {
    uint64_t v = 0;
    int shift = 0;
    const uint8_t *p = *pp;
    while (p < end) {
        uint8_t b = *p++;
        v |= (uint64_t)(b & 0x7f) << shift;
        if (!(b & 0x80)) break;
        shift += 7;
        if (shift > 63) break;
    }
    *pp = p;
    return v;
}
static inline int64_t em_unzigzag(uint64_t v) { return (int64_t)(v >> 1) ^ -(int64_t)(v & 1); }

#ifdef __cplusplus
}
#endif
