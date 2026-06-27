#ifndef ALLOC_H
#define ALLOC_H

#include <stddef.h>
#include <stdint.h>

/* ---- heap allocator (malloc/free style) ---- */

void  heap_init(void);
void  heap_reset(void);              /* rewind entire managed heap (tests only) */
void *heap_alloc(size_t size);       /* returns NULL on failure / OOM */
void  heap_free(void *ptr);          /* no-op on NULL; safe coalescing */

/* fragmentation & accounting (for tests / introspection) */
typedef struct {
    size_t heap_bytes;               /* bytes obtained from OS (sbrk) */
    size_t used_bytes;               /* payload + headers of live blocks */
    size_t free_bytes;               /* sum of free block payloads+headers */
    size_t live_blocks;
    size_t free_blocks;
    size_t internal_frag_bytes;      /* alignment padding + unsplit remainder < MIN */
    size_t largest_free_block;       /* max contiguous free region (external frag signal) */
    size_t alloc_count;
    size_t free_count;
    size_t coalesce_count;
    size_t split_count;
} heap_stats_t;

void  heap_stats(heap_stats_t *out);
int   heap_can_alloc(size_t size);   /* 1 if a request of `size` would succeed without growing OS heap
                                        OR after growing — actually checks if satisfied from free list
                                        or growth is possible; returns 1 if heap_alloc would not return NULL
                                        for reasons other than OS denial. Prefer checking heap_alloc. */

/* ---- model arenas (scoped lifetime, O(1) reset) ----
 *
 * An arena is a growable region used for many short-lived allocations that
 * share a lifetime (e.g. one inference pass, one request). Individual
 * blocks cannot be freed; call arena_reset() to reclaim everything at once.
 * This eliminates external fragmentation within the arena and avoids per-block
 * free-list overhead — at the cost of holding memory until reset/destroy.
 */
typedef struct arena arena_t;

arena_t *arena_create(size_t initial_capacity); /* 0 = default chunk size */
void    *arena_alloc(arena_t *a, size_t size);
void     arena_reset(arena_t *a);               /* keep capacity, rewind cursor */
void     arena_destroy(arena_t *a);             /* return all chunks to OS heap */
size_t   arena_used(const arena_t *a);
size_t   arena_capacity(const arena_t *a);
size_t   arena_chunk_count(const arena_t *a);

#endif /* ALLOC_H */
