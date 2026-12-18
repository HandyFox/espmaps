#include "em_io.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BLOCK_SHIFT 12
#define BLOCK_SIZE (1u << BLOCK_SHIFT)
#define MAX_PARTS 64

struct em_file {
    char path[160];
    uint32_t id;
    int nparts;
    FILE *fp[MAX_PARTS];
    uint64_t part_start[MAX_PARTS + 1];
};

typedef struct {
    uint64_t key;  // (file id << 40) | block number; 0 = empty
    uint32_t len;  // valid bytes (last block may be short)
    uint8_t ref;
} slot_t;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_io_lock = PTHREAD_MUTEX_INITIALIZER;
static slot_t *g_slots;
static uint8_t *g_data;
static uint32_t g_nslots;
static int32_t *g_hash;  // open addressing over slot indexes, -1 empty
static uint32_t g_hmask;
static uint32_t g_hand;
static uint32_t g_next_id = 1;
static uint64_t g_hits, g_misses;

void em_cache_init(size_t bytes) {
    pthread_mutex_lock(&g_lock);
    free(g_slots);
    free(g_data);
    free(g_hash);
    g_nslots = (uint32_t)(bytes / BLOCK_SIZE);
    if (g_nslots < 16) g_nslots = 16;
    g_slots = calloc(g_nslots, sizeof(slot_t));
    g_data = malloc((size_t)g_nslots * BLOCK_SIZE);
    uint32_t hs = 1;
    while (hs < g_nslots * 2) hs <<= 1;
    g_hmask = hs - 1;
    g_hash = malloc(sizeof(int32_t) * hs);
    for (uint32_t i = 0; i < hs; i++) g_hash[i] = -1;
    g_hand = 0;
    pthread_mutex_unlock(&g_lock);
}

void em_cache_stats(uint64_t *hits, uint64_t *misses) {
    if (hits) *hits = g_hits;
    if (misses) *misses = g_misses;
}

static FILE *open_part(const char *p) {
    FILE *f = fopen(p, "rb");
    if (f) setvbuf(f, NULL, _IONBF, 0);  // reads go through our own block cache
    return f;
}

em_file_t *em_file_open(const char *path) {
    em_file_t *f = calloc(1, sizeof(*f));
    if (!f) return NULL;
    snprintf(f->path, sizeof f->path, "%s", path);
    FILE *fp = open_part(path);
    if (fp) {
        f->fp[0] = fp;
        f->nparts = 1;
    } else {
        char name[192];
        for (int i = 0; i < MAX_PARTS; i++) {
            snprintf(name, sizeof name, "%s.%03d", path, i);
            fp = open_part(name);
            if (!fp) break;
            f->fp[f->nparts++] = fp;
        }
    }
    if (f->nparts == 0) {
        free(f);
        return NULL;
    }
    uint64_t total = 0;
    for (int i = 0; i < f->nparts; i++) {
        f->part_start[i] = total;
        fseek(f->fp[i], 0, SEEK_END);
        total += (uint64_t)ftell(f->fp[i]);
    }
    f->part_start[f->nparts] = total;
    pthread_mutex_lock(&g_lock);
    f->id = g_next_id++;
    pthread_mutex_unlock(&g_lock);
    return f;
}

void em_file_close(em_file_t *f) {
    if (!f) return;
    for (int i = 0; i < f->nparts; i++) fclose(f->fp[i]);
    free(f);
}

uint64_t em_file_size(const em_file_t *f) { return f->part_start[f->nparts]; }
const char *em_file_path(const em_file_t *f) { return f->path; }

bool em_file_read_direct(em_file_t *f, uint64_t off, void *buf, size_t len) {
    if (off + len > em_file_size(f)) return false;
    uint8_t *out = buf;
    pthread_mutex_lock(&g_io_lock);
    while (len > 0) {
        int p = 0;
        while (p + 1 < f->nparts && f->part_start[p + 1] <= off) p++;
        uint64_t in_part = off - f->part_start[p];
        uint64_t avail = f->part_start[p + 1] - off;
        size_t n = len < avail ? len : (size_t)avail;
        if (fseek(f->fp[p], (long)in_part, SEEK_SET) != 0 || fread(out, 1, n, f->fp[p]) != n) {
            pthread_mutex_unlock(&g_io_lock);
            return false;
        }
        out += n;
        off += n;
        len -= n;
    }
    pthread_mutex_unlock(&g_io_lock);
    return true;
}

static inline uint32_t hash_key(uint64_t k) {
    k ^= k >> 33;
    k *= 0xff51afd7ed558ccdULL;
    k ^= k >> 33;
    return (uint32_t)k;
}

static int32_t lookup(uint64_t key) {
    uint32_t h = hash_key(key) & g_hmask;
    while (g_hash[h] >= 0) {
        if (g_slots[g_hash[h]].key == key) return g_hash[h];
        h = (h + 1) & g_hmask;
    }
    return -1;
}

static void hash_remove(uint64_t key) {
    uint32_t h = hash_key(key) & g_hmask;
    while (g_hash[h] >= 0 && g_slots[g_hash[h]].key != key) h = (h + 1) & g_hmask;
    if (g_hash[h] < 0) return;
    g_hash[h] = -1;
    // Re-insert the rest of the cluster.
    uint32_t j = (h + 1) & g_hmask;
    while (g_hash[j] >= 0) {
        int32_t s = g_hash[j];
        g_hash[j] = -1;
        uint32_t k = hash_key(g_slots[s].key) & g_hmask;
        while (g_hash[k] >= 0) k = (k + 1) & g_hmask;
        g_hash[k] = s;
        j = (j + 1) & g_hmask;
    }
}

static void hash_insert(uint64_t key, int32_t slot) {
    uint32_t h = hash_key(key) & g_hmask;
    while (g_hash[h] >= 0) h = (h + 1) & g_hmask;
    g_hash[h] = slot;
}

// Returns the slot holding block `blk` of `f` (loading it), or -1.
// Caller holds g_lock.
static int32_t get_block(em_file_t *f, uint64_t blk) {
    uint64_t key = ((uint64_t)f->id << 40) | (blk + 1);
    int32_t s = lookup(key);
    if (s >= 0) {
        g_hits++;
        g_slots[s].ref = 1;
        return s;
    }
    g_misses++;
    // Clock eviction.
    for (;;) {
        slot_t *sl = &g_slots[g_hand];
        if (sl->ref && sl->key) {
            sl->ref = 0;
            g_hand = (g_hand + 1) % g_nslots;
            continue;
        }
        break;
    }
    s = (int32_t)g_hand;
    g_hand = (g_hand + 1) % g_nslots;
    if (g_slots[s].key) hash_remove(g_slots[s].key);
    g_slots[s].key = 0;
    uint64_t off = blk << BLOCK_SHIFT;
    uint64_t size = em_file_size(f);
    if (off >= size) return -1;
    uint32_t n = (uint32_t)((size - off) < BLOCK_SIZE ? (size - off) : BLOCK_SIZE);
    if (!em_file_read_direct(f, off, g_data + (size_t)s * BLOCK_SIZE, n)) return -1;
    g_slots[s].key = key;
    g_slots[s].len = n;
    g_slots[s].ref = 1;
    hash_insert(key, s);
    return s;
}

bool em_file_read(em_file_t *f, uint64_t off, void *buf, size_t len) {
    if (!g_slots) em_cache_init(1 << 20);
    if (off + len > em_file_size(f)) return false;
    if (len > 8 * BLOCK_SIZE) return em_file_read_direct(f, off, buf, len);
    uint8_t *out = buf;
    pthread_mutex_lock(&g_lock);
    while (len > 0) {
        uint64_t blk = off >> BLOCK_SHIFT;
        uint32_t in = (uint32_t)(off & (BLOCK_SIZE - 1));
        int32_t s = get_block(f, blk);
        if (s < 0) {
            pthread_mutex_unlock(&g_lock);
            return false;
        }
        uint32_t n = g_slots[s].len - in;
        if (n > len) n = (uint32_t)len;
        memcpy(out, g_data + (size_t)s * BLOCK_SIZE + in, n);
        out += n;
        off += n;
        len -= n;
    }
    pthread_mutex_unlock(&g_lock);
    return true;
}
