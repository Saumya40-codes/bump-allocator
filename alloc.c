#include <stdio.h>
#include <unistd.h>

#define ALIGN 16

size_t align_up(size_t size) {
    return (size + ALIGN - 1) & ~(ALIGN - 1);
}

void *bump_alloc(size_t size) {
    size = align_up(size);       // rounding up to the nearest multiple of ALIGN
    void *ptr = sbrk(size);
    if (ptr == (void *)-1) return NULL;
    return ptr;
}

int main() {
    char *a = bump_alloc(1);     // wastes 15 bytes, but pointer is safe
    double *b = bump_alloc(8);   // guaranteed aligned
    
    *b = 3.14;
    printf("double: %f\n", *b);
    printf("addresses: %p %p\n", a, b);  // %p will give pointer addr in hex -> should differ by 16
    return 0;
}
