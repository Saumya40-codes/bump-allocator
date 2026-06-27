# allocator

A small C memory allocator with explicit `heap_free()`, fragmentation control, and **model arenas** (scoped bump regions for request/inference-style lifetimes).

## Features

### Heap allocator (`heap_*`)
- **`heap_alloc` / `heap_free`** — general-purpose allocation backed by `sbrk`/`brk`
- **16-byte alignment** on all payloads
- **External fragmentation**: adjacent free blocks are **coalesced** on free; free list uses first-fit
- **Internal fragmentation**: blocks are split when the remainder is large enough for another minimum block; tiny remainders stay with the allocated block (tracked in stats)
- **`heap_stats`** — live/free bytes, block counts, largest free region, alloc/free/coalesce/split counters
- **`heap_reset`** — rewind managed heap (tests / demos only; invalidates outstanding pointers)

### Model arenas (`arena_*`)
Arenas are growable chunk lists for many short-lived allocations that share a lifetime (e.g. one model inference pass or HTTP request):

| Call | Behavior |
|------|----------|
| `arena_create(cap)` | New arena; `cap == 0` uses a 64 KiB default chunk |
| `arena_alloc` | Bump-allocate inside the current chunk; grows via new chunks on demand |
| `arena_reset` | O(chunks) rewind — keeps capacity, no per-block free |
| `arena_destroy` | Returns all chunks to the heap allocator |

No per-object `free` inside an arena — that is the point: zero external fragmentation within the arena and cheap teardown.

## Build

```bash
make          # alloc.o
make demo     # small interactive demo
make clean
```

## Testing (Docker only for the real suite)

Automated tests are designed to run **inside Docker** so results are reproducible and host libc/`sbrk` quirks do not affect CI:

```bash
make test-docker        # primary suite in Debian container
make test-docker-oom    # same suite with a 64 MiB container memory limit
```

AddressSanitizer is **not** used in the container: ASan’s shadow memory and interceptors conflict with a custom heap driven by `sbrk`/`brk`.

Coverage includes alignment, coalesce/split, interleaved free patterns (external fragmentation), full-heap allocate-until-cap then free-all, payload integrity, double-free/`NULL` guards, arena growth/reset/destroy, mixed heap+arena use, and stress churn.

`make test` links and runs the suite on the host for local iteration only — prefer `test-docker` as the gate.

## API

See [`alloc.h`](alloc.h).

## Related

Blog post: [Why raw pointers can betray you](https://saumya-shah.vercel.app/blogs/why-raw-pointers-can-betray-you)
