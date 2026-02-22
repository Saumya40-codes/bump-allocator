#include <stdio.h>
#include <unistd.h>

#define ALIGN 16
void *heap_start;
static size_t total_allocated = 0;

size_t align_up(size_t size) {
  return (size + ALIGN - 1) & ~(ALIGN - 1);
}

void allocator_init() {
  heap_start = sbrk(0);
}

void allocator_reset() {
  brk(heap_start);
  total_allocated = 0;
}

void *bump_alloc(size_t size) {
  size = align_up(size);       // rounding up to the nearest multiple of ALIGN
  total_allocated += size;
  void *ptr = sbrk(size);
  if (ptr == (void *)-1) return NULL;
  return ptr;
}

int main() {
  allocator_init();
  char *a = bump_alloc(1);     // wastes 15 bytes, but pointer is safe
  double *b = bump_alloc(8);   // guaranteed aligned
  
  *b = 3.14;
  printf("double: %f\n", *b);
  printf("addresses: %p %p\n", a, b);  // %p will give pointer addr in hex -> should differ by 16
  
  printf("requested: 1 + 8 = 9 bytes, actually used: %zu bytes\n", total_allocated);

  allocator_reset();
  
  char *c = bump_alloc(1);
  printf("after reset: %p\n", c);  // should match a's address, proving reset worked

  printf("after reset, requested: 1 bytes, actually used: %zu bytes\n", total_allocated);

  return 0;
}
