/*
 * Rigorous allocator tests — intended to run only inside Docker (see Dockerfile).
 * Covers: basic alloc/free, alignment, coalescing, splitting, fragmentation,
 * full-heap exhaustion, double-free / NULL free, arena lifecycle, interleaved
 * patterns, and stress churn.
 */
#include "../alloc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

static int g_failures = 0;
static int g_tests = 0;

#define EXPECT(cond, msg) do { \
    g_tests++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); \
        g_failures++; \
    } \
} while (0)

#define EXPECT_EQ_SZ(a, b, msg) do { \
    g_tests++; \
    size_t _a = (size_t)(a), _b = (size_t)(b); \
    if (_a != _b) { \
        fprintf(stderr, "FAIL %s:%d: %s (got %zu expected %zu)\n", \
                __FILE__, __LINE__, msg, _a, _b); \
        g_failures++; \
    } \
} while (0)

static int is_aligned(const void *p, size_t align) {
    return ((uintptr_t)p % align) == 0;
}

/* ---- tests --------------------------------------------------------------- */

static void test_null_and_zero(void) {
    heap_init();
    heap_reset();

    EXPECT(heap_alloc(0) == NULL, "alloc(0) must return NULL");
    heap_free(NULL); /* must not crash */
    EXPECT(1, "heap_free(NULL) did not crash");

    heap_stats_t st;
    heap_stats(&st);
    EXPECT_EQ_SZ(st.live_blocks, 0, "no live blocks after null/zero");
}

static void test_basic_alloc_free(void) {
    heap_init();
    heap_reset();

    void *p = heap_alloc(32);
    EXPECT(p != NULL, "alloc 32");
    EXPECT(is_aligned(p, 16), "payload 16-byte aligned");
    memset(p, 0xAB, 32);

    heap_stats_t st;
    heap_stats(&st);
    EXPECT(st.live_blocks == 1, "one live block");
    EXPECT(st.alloc_count >= 1, "alloc_count");

    heap_free(p);
    heap_stats(&st);
    EXPECT_EQ_SZ(st.live_blocks, 0, "live blocks after free");
    EXPECT(st.free_count >= 1, "free_count");
    EXPECT(st.free_bytes > 0 || st.heap_bytes == 0, "free bytes or empty heap");
}

static void test_many_sizes_and_alignment(void) {
    heap_init();
    heap_reset();

    size_t sizes[] = {1, 2, 3, 7, 8, 15, 16, 17, 31, 32, 63, 64, 127, 128, 255, 256, 1023, 1024, 4096};
    void *ptrs[sizeof(sizes) / sizeof(sizes[0])];
    size_t n = sizeof(sizes) / sizeof(sizes[0]);

    for (size_t i = 0; i < n; i++) {
        ptrs[i] = heap_alloc(sizes[i]);
        EXPECT(ptrs[i] != NULL, "alloc various sizes");
        EXPECT(is_aligned(ptrs[i], 16), "aligned");
        memset(ptrs[i], (int)(i & 0xFF), sizes[i]);
    }
    for (size_t i = 0; i < n; i++)
        heap_free(ptrs[i]);

    heap_stats_t st;
    heap_stats(&st);
    EXPECT_EQ_SZ(st.live_blocks, 0, "all freed");
}

static void test_coalesce_external_fragmentation(void) {
    /*
     * Allocate A B C, free A and C (holes), then free B — should coalesce into
     * one large free region so a large allocation succeeds (external frag fix).
     */
    heap_init();
    heap_reset();

    void *a = heap_alloc(64);
    void *b = heap_alloc(64);
    void *c = heap_alloc(64);
    EXPECT(a && b && c, "A B C alloc");

    heap_free(a);
    heap_free(c);

    heap_stats_t st;
    heap_stats(&st);
    size_t free_blocks_before = st.free_blocks;
    EXPECT(free_blocks_before >= 2, "two holes before freeing middle");

    heap_free(b);
    heap_stats(&st);
    EXPECT(st.free_blocks <= free_blocks_before,
           "coalesce should not increase free block count");
    EXPECT(st.coalesce_count >= 1, "at least one coalesce");

    /* One big allocation should fit in the coalesced region. */
    void *big = heap_alloc(64 * 3);
    EXPECT(big != NULL, "large alloc after coalesce");
    heap_free(big);
}

static void test_split_reduces_internal_waste(void) {
    heap_init();
    heap_reset();

    /* Force a large free block, then small alloc should split. */
    void *big = heap_alloc(4096);
    EXPECT(big != NULL, "big alloc");
    heap_free(big);

    heap_stats_t st;
    heap_stats(&st);
    size_t splits_before = st.split_count;

    void *small = heap_alloc(32);
    EXPECT(small != NULL, "small alloc from large free");
    heap_stats(&st);
    EXPECT(st.split_count > splits_before || st.free_blocks >= 1,
           "split occurred or remainder still free");
    heap_free(small);
}

static void test_interleaved_free_pattern(void) {
    /* Classic external fragmentation pattern: free every other block. */
    heap_init();
    heap_reset();

    enum { N = 64 };
    void *p[N];
    for (int i = 0; i < N; i++) {
        p[i] = heap_alloc(48);
        EXPECT(p[i] != NULL, "batch alloc");
    }
    for (int i = 0; i < N; i += 2)
        heap_free(p[i]);

    heap_stats_t st;
    heap_stats(&st);
    EXPECT(st.live_blocks == N / 2, "half live");
    EXPECT(st.free_blocks >= 1, "free holes exist");
    size_t largest = st.largest_free_block;

    /* A request larger than any single hole but smaller than total free may fail
     * without coalesce of non-adjacent blocks — that's external fragmentation.
     * Adjacent frees should still work for 48-byte requests. */
    void *q = heap_alloc(48);
    EXPECT(q != NULL, "alloc into a hole");
    heap_free(q);

    for (int i = 1; i < N; i += 2)
        heap_free(p[i]);

    heap_stats(&st);
    EXPECT_EQ_SZ(st.live_blocks, 0, "all freed interleaved");
    EXPECT(st.largest_free_block >= largest, "largest free grew or stayed");
}

static void test_full_memory_fill_and_free_all(void) {
    /*
     * Allocate until failure (or a high water mark), then free everything,
     * then allocate again — proves reclaim works under pressure.
     */
    heap_init();
    heap_reset();

    /* Cap pointer table; also stop after a large total so the suite stays fast
     * under ASan while still exercising reclaim-after-pressure. */
    enum { MAX_PTRS = 20000 };
    void **ptrs = (void **)malloc(sizeof(void *) * MAX_PTRS);
    EXPECT(ptrs != NULL, "test harness malloc for pointer table");
    if (!ptrs)
        return;

    size_t count = 0;
    const size_t chunk = 1024;
    const size_t soft_cap_bytes = 32u * 1024u * 1024u; /* 32 MiB of payloads */
    size_t total_payload = 0;
    while (count < MAX_PTRS && total_payload < soft_cap_bytes) {
        void *p = heap_alloc(chunk);
        if (!p)
            break;
        memset(p, 0x5A, chunk);
        ptrs[count++] = p;
        total_payload += chunk;
    }

    EXPECT(count > 0, "allocated at least one block before OOM/cap");
    fprintf(stderr, "  [info] full-fill allocated %zu blocks of %zu bytes (~%zu MiB payload)\n",
            count, chunk, total_payload / (1024u * 1024u));

    heap_stats_t st;
    heap_stats(&st);
    EXPECT(st.live_blocks == count, "live matches count");

    for (size_t i = 0; i < count; i++)
        heap_free(ptrs[i]);

    heap_stats(&st);
    EXPECT_EQ_SZ(st.live_blocks, 0, "all freed after full fill");

    /* Should be able to allocate again. */
    void *again = heap_alloc(chunk);
    EXPECT(again != NULL, "alloc after freeing full heap");
    heap_free(again);

    free(ptrs);
}

static void test_exact_fit_and_min_size(void) {
    heap_init();
    heap_reset();

    void *p = heap_alloc(1);
    EXPECT(p != NULL, "1-byte alloc");
    EXPECT(is_aligned(p, 16), "min alloc aligned");
    *(unsigned char *)p = 0xFF;
    heap_free(p);

    void *q = heap_alloc(16);
    EXPECT(q != NULL, "16-byte alloc");
    heap_free(q);
}

static void test_write_read_integrity(void) {
    heap_init();
    heap_reset();

    enum { N = 32 };
    unsigned char *blocks[N];
    for (int i = 0; i < N; i++) {
        size_t sz = (size_t)(16 + i * 24);
        blocks[i] = (unsigned char *)heap_alloc(sz);
        EXPECT(blocks[i] != NULL, "integrity alloc");
        for (size_t j = 0; j < sz; j++)
            blocks[i][j] = (unsigned char)((i + j) & 0xFF);
    }
    for (int i = 0; i < N; i++) {
        size_t sz = (size_t)(16 + i * 24);
        for (size_t j = 0; j < sz; j++) {
            if (blocks[i][j] != (unsigned char)((i + j) & 0xFF)) {
                EXPECT(0, "payload corruption detected");
                goto done;
            }
        }
        EXPECT(1, "payload intact");
    }
done:
    for (int i = 0; i < N; i++)
        heap_free(blocks[i]);
}

static void test_double_free_safe(void) {
    heap_init();
    heap_reset();

    void *p = heap_alloc(64);
    EXPECT(p != NULL, "alloc for double-free test");
    heap_free(p);
    heap_free(p); /* best-effort guard — must not crash */

    void *q = heap_alloc(64);
    EXPECT(q != NULL, "alloc after double-free");
    heap_free(q);
}

static void test_stats_consistency(void) {
    heap_init();
    heap_reset();

    void *a = heap_alloc(100);
    void *b = heap_alloc(200);
    heap_free(a);

    heap_stats_t st;
    heap_stats(&st);
    EXPECT(st.heap_bytes >= st.used_bytes, "heap >= used");
    EXPECT(st.used_bytes + st.free_bytes <= st.heap_bytes + 64 /* tolerance */,
           "used+free roughly heap");
    EXPECT(st.live_blocks == 1, "one live");
    EXPECT(st.alloc_count >= 2, "two allocs");
    EXPECT(st.free_count >= 1, "one free");

    heap_free(b);
}

static void test_arena_basic(void) {
    heap_init();
    heap_reset();

    arena_t *a = arena_create(1024);
    EXPECT(a != NULL, "arena_create");
    EXPECT(arena_chunk_count(a) >= 1, "at least one chunk");
    EXPECT(arena_capacity(a) >= 1024, "capacity");

    void *p1 = arena_alloc(a, 100);
    void *p2 = arena_alloc(a, 200);
    EXPECT(p1 && p2, "arena allocs");
    EXPECT(is_aligned(p1, 16) && is_aligned(p2, 16), "arena aligned");
    EXPECT(arena_used(a) >= 300, "arena used");

    memset(p1, 1, 100);
    memset(p2, 2, 200);

    arena_reset(a);
    EXPECT_EQ_SZ(arena_used(a), 0, "used after reset");
    EXPECT(arena_capacity(a) >= 1024, "capacity retained after reset");

    void *p3 = arena_alloc(a, 50);
    EXPECT(p3 != NULL, "alloc after reset");
    /* May reuse same address as p1 — not required, but must work. */

    arena_destroy(a);

    heap_stats_t st;
    heap_stats(&st);
    EXPECT_EQ_SZ(st.live_blocks, 0, "arena destroy returned chunks to heap");
}

static void test_arena_grows_chunks(void) {
    heap_init();
    heap_reset();

    arena_t *a = arena_create(128);
    EXPECT(a != NULL, "small arena");

    size_t chunks_before = arena_chunk_count(a);
    /* Allocate more than one chunk worth. */
    for (int i = 0; i < 20; i++) {
        void *p = arena_alloc(a, 64);
        EXPECT(p != NULL, "arena growth alloc");
    }
    EXPECT(arena_chunk_count(a) >= chunks_before, "chunk count non-decreasing");
    EXPECT(arena_chunk_count(a) > 1 || arena_capacity(a) >= 20 * 64,
           "either multiple chunks or large first chunk");

    arena_destroy(a);
}

static void test_arena_large_single_alloc(void) {
    heap_init();
    heap_reset();

    arena_t *a = arena_create(64);
    void *p = arena_alloc(a, 10000);
    EXPECT(p != NULL, "oversized arena alloc grows chunk");
    EXPECT(is_aligned(p, 16), "large arena alloc aligned");
    memset(p, 0xCD, 10000);
    arena_destroy(a);
}

static void test_arena_null_guards(void) {
    EXPECT(arena_alloc(NULL, 10) == NULL, "arena_alloc NULL arena");
    arena_reset(NULL);
    arena_destroy(NULL);
    EXPECT_EQ_SZ(arena_used(NULL), 0, "used NULL");
    EXPECT_EQ_SZ(arena_capacity(NULL), 0, "cap NULL");
    EXPECT_EQ_SZ(arena_chunk_count(NULL), 0, "chunks NULL");
}

static void test_mixed_heap_and_arena(void) {
    heap_init();
    heap_reset();

    void *h1 = heap_alloc(128);
    arena_t *a = arena_create(512);
    void *ar = arena_alloc(a, 64);
    void *h2 = heap_alloc(256);

    EXPECT(h1 && a && ar && h2, "mixed allocs");
    heap_free(h1);
    arena_destroy(a);
    heap_free(h2);

    heap_stats_t st;
    heap_stats(&st);
    EXPECT_EQ_SZ(st.live_blocks, 0, "mixed cleanup");
}

static void test_stress_churn(void) {
    heap_init();
    heap_reset();

    enum { SLOTS = 256, ROUNDS = 2000 };
    void *slots[SLOTS];
    memset(slots, 0, sizeof(slots));

    for (int r = 0; r < ROUNDS; r++) {
        int i = r % SLOTS;
        if (slots[i]) {
            heap_free(slots[i]);
            slots[i] = NULL;
        } else {
            size_t sz = (size_t)(8 + (r * 17) % 512);
            slots[i] = heap_alloc(sz);
            if (slots[i])
                memset(slots[i], (int)(r & 0xFF), sz);
        }
    }
    for (int i = 0; i < SLOTS; i++) {
        if (slots[i])
            heap_free(slots[i]);
    }

    heap_stats_t st;
    heap_stats(&st);
    EXPECT_EQ_SZ(st.live_blocks, 0, "stress churn clean");
}

static void test_reset_rewinds(void) {
    heap_init();
    void *p = heap_alloc(1024);
    EXPECT(p != NULL, "alloc before reset");
    heap_reset();
    heap_stats_t st;
    heap_stats(&st);
    EXPECT_EQ_SZ(st.live_blocks, 0, "after reset no live");
    EXPECT_EQ_SZ(st.heap_bytes, 0, "after reset no heap bytes");
    void *q = heap_alloc(32);
    EXPECT(q != NULL, "alloc after reset");
    heap_free(q);
}

int main(void) {
    fprintf(stderr, "allocator test suite (Docker)\n");

    test_null_and_zero();
    test_basic_alloc_free();
    test_many_sizes_and_alignment();
    test_coalesce_external_fragmentation();
    test_split_reduces_internal_waste();
    test_interleaved_free_pattern();
    test_full_memory_fill_and_free_all();
    test_exact_fit_and_min_size();
    test_write_read_integrity();
    test_double_free_safe();
    test_stats_consistency();
    test_arena_basic();
    test_arena_grows_chunks();
    test_arena_large_single_alloc();
    test_arena_null_guards();
    test_mixed_heap_and_arena();
    test_stress_churn();
    test_reset_rewinds();

    fprintf(stderr, "\n%d checks, %d failures\n", g_tests, g_failures);
    if (g_failures == 0) {
        fprintf(stderr, "ALL TESTS PASSED\n");
        return 0;
    }
    fprintf(stderr, "TESTS FAILED\n");
    return 1;
}
