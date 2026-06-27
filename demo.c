#include "alloc.h"
#include <stdio.h>
#include <string.h>

int main(void) {
    heap_init();

    char *a = heap_alloc(1);
    double *b = heap_alloc(sizeof(double));
    if (!a || !b) {
        fprintf(stderr, "alloc failed\n");
        return 1;
    }
    *a = 'x';
    *b = 3.14;
    printf("double: %f\n", *b);
    printf("addresses: %p %p\n", (void *)a, (void *)b);

    heap_stats_t st;
    heap_stats(&st);
    printf("heap=%zu used=%zu free=%zu live=%zu free_blocks=%zu\n",
           st.heap_bytes, st.used_bytes, st.free_bytes,
           st.live_blocks, st.free_blocks);

    heap_free(a);
    heap_free(b);

    arena_t *ar = arena_create(256);
    char *s = arena_alloc(ar, 32);
    memcpy(s, "arena-ok", 9);
    printf("arena: %s used=%zu cap=%zu chunks=%zu\n",
           s, arena_used(ar), arena_capacity(ar), arena_chunk_count(ar));
    arena_destroy(ar);

    heap_stats(&st);
    printf("after cleanup live=%zu\n", st.live_blocks);
    return 0;
}
