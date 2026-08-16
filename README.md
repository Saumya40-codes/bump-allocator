# bump allocator

A minimal bump allocator in Rust demonstrating memory alignment, raw pointers, and
arena-style allocation.

## what it shows
- how values are aligned before being written into an arena
- how Rust's `Layout`, `NonNull`, and `std::alloc` APIs fit together
- internal fragmentation from padding to alignment boundaries
- arena reset: free everything at once by rewinding the heap pointer
- how to isolate and document the small amount of `unsafe` code an allocator needs

## build & run
```sh
cargo run
```

## test

```sh
cargo test
```

## note
After `BumpAllocator::reset`, previously returned pointers must no longer be used.
Resetting may cause new values to reuse the same memory, which is the tradeoff of
arena allocation.

The arena does not run destructors for allocated values. The example therefore uses
plain values; supporting values that own resources is a useful next step for the
project.

## related
blog post: [Why raw pointers can betray you](https://saumya-shah.vercel.app/blogs/why-raw-pointers-can-betray-you)
