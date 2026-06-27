#define _DEFAULT_SOURCE
#include "alloc.h"

#include <string.h>
#include <unistd.h>

/* -------------------------------------------------------------------------- */
/* Block header layout                                                        */
/*                                                                            */
/*  [ header | payload ... | optional padding ]                               */
/*                                                                            */
/*  size  = total block bytes including header (always ALIGN-multiple)        */
/*  Free blocks sit on an explicit LIFO free list; physical order is walked   */
/*  via size + prev_phys for O(1) bidirectional coalescing.                   */
/* -------------------------------------------------------------------------- */

#define ALIGN               16u
#define MIN_PAYLOAD         16u
#define MIN_BLOCK           (sizeof(block_header_t) + MIN_PAYLOAD)
#define DEFAULT_ARENA_CHUNK (64u * 1024u)
#define HEAP_GROW_MIN       (4u * 1024u)

#define FLAG_FREE           0x1u

typedef struct block_header {
    size_t size;                      /* total size incl. this header, ALIGN'd */
    size_t flags;
    struct block_header *prev_phys;   /* previous block in address order */
    struct block_header *next_free;   /* free-list links (valid iff FREE) */
    struct block_header *prev_free;
    /* Pad so sizeof(header) is a multiple of ALIGN → payload is ALIGN'd when
     * the block itself is ALIGN'd (true for all blocks from sbrk growth). */
    unsigned char _pad[ALIGN - ((3 * sizeof(void *) + 2 * sizeof(size_t)) % ALIGN)];
} block_header_t;

/* Compile-time check: header size must be ALIGN-multiple for payload alignment. */
typedef char block_header_align_check[
    (sizeof(block_header_t) % ALIGN == 0) ? 1 : -1];

static void *g_heap_base = NULL;
static void *g_heap_end  = NULL;      /* one past last managed byte */
static block_header_t *g_free_head = NULL;
static int g_initialized = 0;

static heap_stats_t g_stats;

/* ---- helpers ------------------------------------------------------------- */

static size_t align_up(size_t n) {
    return (n + (ALIGN - 1u)) & ~(size_t)(ALIGN - 1u);
}

static int is_free(const block_header_t *b) {
    return (b->flags & FLAG_FREE) != 0;
}

static void set_free(block_header_t *b, int free) {
    if (free)
        b->flags |= FLAG_FREE;
    else
        b->flags &= ~(size_t)FLAG_FREE;
}

static block_header_t *next_phys(block_header_t *b) {
    char *p = (char *)b + b->size;
    if (p >= (char *)g_heap_end)
        return NULL;
    return (block_header_t *)p;
}

static void *payload_of(block_header_t *b) {
    return (char *)b + sizeof(block_header_t);
}

static block_header_t *header_of(void *ptr) {
    return (block_header_t *)((char *)ptr - sizeof(block_header_t));
}

static size_t request_to_block_size(size_t size) {
    size_t need = sizeof(block_header_t) + size;
    need = align_up(need);
    if (need < MIN_BLOCK)
        need = MIN_BLOCK;
    return need;
}

static void free_list_insert(block_header_t *b) {
    b->next_free = g_free_head;
    b->prev_free = NULL;
    if (g_free_head)
        g_free_head->prev_free = b;
    g_free_head = b;
}

static void free_list_remove(block_header_t *b) {
    if (b->prev_free)
        b->prev_free->next_free = b->next_free;
    else
        g_free_head = b->next_free;
    if (b->next_free)
        b->next_free->prev_free = b->prev_free;
    b->next_free = NULL;
    b->prev_free = NULL;
}

static void link_following_prev(block_header_t *b) {
    char *after = (char *)b + b->size;
    if (after < (char *)g_heap_end) {
        block_header_t *n = (block_header_t *)after;
        n->prev_phys = b;
    }
}

static void stats_recount(void) {
    size_t used = 0, freeb = 0, live = 0, free_blocks = 0;
    size_t largest = 0;

    block_header_t *b = (block_header_t *)g_heap_base;
    while (b && (char *)b < (char *)g_heap_end) {
        if (is_free(b)) {
            freeb += b->size;
            free_blocks++;
            if (b->size > largest)
                largest = b->size;
        } else {
            used += b->size;
            live++;
        }
        b = next_phys(b);
    }

    g_stats.heap_bytes = (size_t)((char *)g_heap_end - (char *)g_heap_base);
    g_stats.used_bytes = used;
    g_stats.free_bytes = freeb;
    g_stats.live_blocks = live;
    g_stats.free_blocks = free_blocks;
    g_stats.largest_free_block = largest;
    /* internal_frag_bytes maintained incrementally in split_block */
}

/* Split a free block so the front is `need` bytes (total incl header).
 * Remainder stays free on the free list — reduces internal fragmentation
 * when the remainder is large enough for another allocation. */
static block_header_t *split_block(block_header_t *b, size_t need) {
    if (b->size < need + MIN_BLOCK) {
        /* Remainder too small — keep whole block (internal frag). */
        size_t waste = b->size - need;
        if (waste > 0)
            g_stats.internal_frag_bytes += waste;
        return b;
    }

    size_t rem = b->size - need;
    block_header_t *rest = (block_header_t *)((char *)b + need);
    rest->size = rem;
    set_free(rest, 1);
    rest->prev_phys = b;
    rest->next_free = NULL;
    rest->prev_free = NULL;
    link_following_prev(rest);

    b->size = need;
    free_list_insert(rest);
    g_stats.split_count++;
    return b;
}

/* Coalesce with adjacent free physical neighbors to fight external fragmentation. */
static block_header_t *coalesce(block_header_t *b) {
    block_header_t *n = next_phys(b);
    if (n && is_free(n)) {
        free_list_remove(n);
        b->size += n->size;
        link_following_prev(b);
        g_stats.coalesce_count++;
    }

    block_header_t *p = b->prev_phys;
    if (p && is_free(p)) {
        free_list_remove(p);
        p->size += b->size;
        link_following_prev(p);
        g_stats.coalesce_count++;
        b = p;
    }

    return b;
}

/* Align `mem` upward to ALIGN; returns usable bytes after skew is applied. */
static size_t align_region_start(void *mem, size_t bytes, void **out_base, void **out_end) {
    uintptr_t addr = (uintptr_t)mem;
    uintptr_t aligned = (addr + (ALIGN - 1u)) & ~(uintptr_t)(ALIGN - 1u);
    size_t skew = (size_t)(aligned - addr);
    if (skew >= bytes)
        return 0;
    *out_base = (void *)aligned;
    *out_end = (char *)mem + bytes;
    return bytes - skew;
}

/* Grow managed heap via sbrk and append one big free block. */
static block_header_t *grow_heap(size_t min_block_size) {
    size_t grow = min_block_size;
    if (grow < HEAP_GROW_MIN)
        grow = HEAP_GROW_MIN;
    grow = align_up(grow);

    void *mem = sbrk((intptr_t)grow);
    if (mem == (void *)-1)
        return NULL;

    size_t usable = grow;
    int fresh_region = 0;

    if (g_heap_base == g_heap_end) {
        /* Empty managed heap — start (or restart after reset) at this mapping. */
        void *base = NULL, *end = NULL;
        usable = align_region_start(mem, grow, &base, &end);
        if (usable < MIN_BLOCK)
            return NULL;
        g_heap_base = base;
        g_heap_end = end;
        fresh_region = 1;
    } else if (mem == g_heap_end) {
        g_heap_end = (char *)g_heap_end + grow;
    } else {
        /* Non-contiguous sbrk (e.g. failed brk during reset). Abandon old
         * metadata and adopt the new contiguous region as the managed heap. */
        void *base = NULL, *end = NULL;
        usable = align_region_start(mem, grow, &base, &end);
        if (usable < MIN_BLOCK)
            return NULL;
        g_heap_base = base;
        g_heap_end = end;
        g_free_head = NULL;
        fresh_region = 1;
    }

    block_header_t *b = (block_header_t *)((char *)g_heap_end - (ptrdiff_t)usable);
    b->size = usable;
    set_free(b, 1);
    b->prev_phys = NULL;
    b->next_free = NULL;
    b->prev_free = NULL;

    if (!fresh_region && (char *)b > (char *)g_heap_base) {
        block_header_t *cur = (block_header_t *)g_heap_base;
        block_header_t *last = NULL;
        while ((char *)cur < (char *)b) {
            last = cur;
            cur = (block_header_t *)((char *)cur + cur->size);
        }
        b->prev_phys = last;
    }

    if (b->prev_phys && is_free(b->prev_phys)) {
        block_header_t *p = b->prev_phys;
        free_list_remove(p);
        p->size += b->size;
        b = p;
        set_free(b, 1);
        g_stats.coalesce_count++;
        free_list_insert(b);
    } else {
        free_list_insert(b);
    }

    g_stats.heap_bytes = (size_t)((char *)g_heap_end - (char *)g_heap_base);
    return b;
}

static block_header_t *find_fit(size_t need) {
    for (block_header_t *b = g_free_head; b; b = b->next_free) {
        if (b->size >= need)
            return b;
    }
    return NULL;
}

/* ---- public heap API ----------------------------------------------------- */

void heap_init(void) {
    if (g_initialized)
        return;
    g_free_head = NULL;
    memset(&g_stats, 0, sizeof(g_stats));
    g_heap_base = sbrk(0);
    g_heap_end = g_heap_base;
    g_initialized = 1;
}

void heap_reset(void) {
    if (!g_initialized)
        heap_init();
    if (g_heap_base && g_heap_end && g_heap_end != g_heap_base) {
        if (brk(g_heap_base) != 0) {
            /* Cannot shrink program break — drop managed region and re-anchor
             * at the current break so the next grow is contiguous. */
            g_heap_base = sbrk(0);
        }
    }
    g_heap_end = g_heap_base;
    g_free_head = NULL;
    memset(&g_stats, 0, sizeof(g_stats));
}

void *heap_alloc(size_t size) {
    if (!g_initialized)
        heap_init();
    if (size == 0)
        return NULL;

    size_t need = request_to_block_size(size);
    block_header_t *b = find_fit(need);

    if (!b) {
        b = grow_heap(need);
        if (!b)
            return NULL;
        if (!is_free(b) || b->size < need) {
            b = find_fit(need);
            if (!b)
                return NULL;
        }
    }

    free_list_remove(b);
    b = split_block(b, need);
    set_free(b, 0);
    b->next_free = NULL;
    b->prev_free = NULL;

    g_stats.alloc_count++;
    stats_recount();
    return payload_of(b);
}

void heap_free(void *ptr) {
    if (!ptr)
        return;
    if (!g_initialized)
        return;

    block_header_t *b = header_of(ptr);
    if (is_free(b))
        return; /* best-effort double-free guard */

    set_free(b, 1);
    b = coalesce(b);
    free_list_insert(b);

    g_stats.free_count++;
    stats_recount();
}

void heap_stats(heap_stats_t *out) {
    if (!out)
        return;
    if (!g_initialized)
        heap_init();
    stats_recount();
    *out = g_stats;
}

int heap_can_alloc(size_t size) {
    if (size == 0)
        return 0;
    if (!g_initialized)
        heap_init();
    size_t need = request_to_block_size(size);
    if (find_fit(need))
        return 1;
    /* Growth is usually possible unless the OS denies sbrk. */
    return 1;
}

/* ---- model arenas -------------------------------------------------------- */

struct arena_chunk {
    struct arena_chunk *next;
    size_t capacity;   /* usable bytes after header */
    size_t used;
    /* Pad so (chunk + 1) is ALIGN-aligned when chunk is ALIGN-aligned. */
    unsigned char _pad[ALIGN - ((sizeof(void *) + 2 * sizeof(size_t)) % ALIGN)];
    /* char data[capacity] follows */
};

typedef char arena_chunk_align_check[
    (sizeof(struct arena_chunk) % ALIGN == 0) ? 1 : -1];

struct arena {
    struct arena_chunk *head;   /* newest chunk first */
    struct arena_chunk *tail;   /* oldest / first chunk */
    size_t default_chunk;
    size_t total_used;
    size_t total_capacity;
    size_t chunk_count;
};

static struct arena_chunk *arena_new_chunk(arena_t *a, size_t min_payload) {
    size_t cap = a->default_chunk;
    if (min_payload > cap)
        cap = align_up(min_payload);
    size_t total = sizeof(struct arena_chunk) + cap;
    struct arena_chunk *c = (struct arena_chunk *)heap_alloc(total);
    if (!c)
        return NULL;
    c->next = a->head;
    c->capacity = cap;
    c->used = 0;
    a->head = c;
    if (!a->tail)
        a->tail = c;
    a->chunk_count++;
    a->total_capacity += cap;
    return c;
}

arena_t *arena_create(size_t initial_capacity) {
    if (!g_initialized)
        heap_init();

    arena_t *a = (arena_t *)heap_alloc(sizeof(arena_t));
    if (!a)
        return NULL;
    a->head = NULL;
    a->tail = NULL;
    a->default_chunk = initial_capacity ? align_up(initial_capacity) : DEFAULT_ARENA_CHUNK;
    a->total_used = 0;
    a->total_capacity = 0;
    a->chunk_count = 0;

    if (!arena_new_chunk(a, 0)) {
        heap_free(a);
        return NULL;
    }
    return a;
}

void *arena_alloc(arena_t *a, size_t size) {
    if (!a || size == 0)
        return NULL;

    size_t need = align_up(size);
    struct arena_chunk *c = a->head;
    if (!c || c->used + need > c->capacity) {
        c = arena_new_chunk(a, need);
        if (!c)
            return NULL;
    }

    void *p = (char *)(c + 1) + c->used;
    c->used += need;
    a->total_used += need;
    return p;
}

void arena_reset(arena_t *a) {
    if (!a)
        return;
    for (struct arena_chunk *c = a->head; c; c = c->next)
        c->used = 0;
    a->total_used = 0;
}

void arena_destroy(arena_t *a) {
    if (!a)
        return;
    struct arena_chunk *c = a->head;
    while (c) {
        struct arena_chunk *n = c->next;
        heap_free(c);
        c = n;
    }
    heap_free(a);
}

size_t arena_used(const arena_t *a) {
    return a ? a->total_used : 0;
}

size_t arena_capacity(const arena_t *a) {
    return a ? a->total_capacity : 0;
}

size_t arena_chunk_count(const arena_t *a) {
    return a ? a->chunk_count : 0;
}
