use std::alloc::{Layout, alloc, dealloc, handle_alloc_error};
use std::ptr::NonNull;

const ALIGN: usize = 16;
const ARENA_SIZE: usize = 1024;

struct BumpAllocator {
    start: NonNull<u8>,
    layout: Layout,
    offset: usize,
}

impl BumpAllocator {
    fn new(capacity: usize) -> Self {
        assert!(capacity > 0, "arena capacity must be greater than zero");

        let layout = Layout::from_size_align(capacity, ALIGN).expect("invalid arena layout");

        // SAFETY: `layout` has a non-zero size and a valid power-of-two alignment.
        let start =
            NonNull::new(unsafe { alloc(layout) }).unwrap_or_else(|| handle_alloc_error(layout));

        Self {
            start,
            layout,
            offset: 0,
        }
    }

    fn alloc<T>(&mut self, value: T) -> Option<NonNull<T>> {
        let value_layout = Layout::new::<T>();
        let alignment = value_layout.align().max(ALIGN);
        let base = self.start.as_ptr() as usize;
        let current = base.checked_add(self.offset)?;
        let aligned = align_up(current, alignment)?;
        let start_offset = aligned.checked_sub(base)?;
        let padded_size = align_up(value_layout.size(), ALIGN)?;
        let end_offset = start_offset.checked_add(padded_size)?;

        if end_offset > self.capacity() {
            return None;
        }

        let pointer = NonNull::new(aligned as *mut T)?;

        // SAFETY: the bounds and alignment checks above reserve enough arena space for `T`.
        unsafe { pointer.as_ptr().write(value) };
        self.offset = end_offset;

        Some(pointer)
    }

    fn reset(&mut self) {
        self.offset = 0;
    }

    fn total_allocated(&self) -> usize {
        self.offset
    }

    fn capacity(&self) -> usize {
        self.layout.size()
    }
}

impl Drop for BumpAllocator {
    fn drop(&mut self) {
        // SAFETY: `start` was allocated with this exact layout and is deallocated once here.
        unsafe { dealloc(self.start.as_ptr(), self.layout) };
    }
}

fn align_up(value: usize, alignment: usize) -> Option<usize> {
    debug_assert!(alignment.is_power_of_two());
    value
        .checked_add(alignment - 1)
        .map(|value| value & !(alignment - 1))
}

fn main() {
    let mut allocator = BumpAllocator::new(ARENA_SIZE);

    let a = allocator.alloc(b'a').expect("arena is full");
    let b = allocator
        .alloc(std::f64::consts::PI)
        .expect("arena is full");

    // SAFETY: `b` points to an initialized `f64` and the arena has not been reset or dropped.
    println!("double: {}", unsafe { *b.as_ptr() });
    println!("addresses: {:p} {:p}", a.as_ptr(), b.as_ptr());
    println!(
        "requested: 1 + 8 = 9 bytes, actually used: {} bytes",
        allocator.total_allocated()
    );

    allocator.reset();

    let c = allocator.alloc(b'c').expect("arena is full");
    println!("after reset: {:p}", c.as_ptr());
    println!(
        "after reset, requested: 1 byte, actually used: {} bytes",
        allocator.total_allocated()
    );
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn allocations_are_aligned_and_accounted_for() {
        let mut allocator = BumpAllocator::new(64);

        let a = allocator.alloc(1_u8).unwrap();
        let b = allocator.alloc(2_u64).unwrap();

        assert_eq!(a.as_ptr() as usize % ALIGN, 0);
        assert_eq!(b.as_ptr() as usize % ALIGN, 0);
        assert_eq!(b.as_ptr() as usize - a.as_ptr() as usize, ALIGN);
        assert_eq!(allocator.total_allocated(), 2 * ALIGN);
    }

    #[test]
    fn reset_reuses_the_arena() {
        let mut allocator = BumpAllocator::new(32);
        let first = allocator.alloc(1_u8).unwrap();

        allocator.reset();
        let second = allocator.alloc(2_u8).unwrap();

        assert_eq!(first, second);
        assert_eq!(allocator.total_allocated(), ALIGN);
    }

    #[test]
    fn allocation_fails_without_advancing_past_capacity() {
        let mut allocator = BumpAllocator::new(16);

        assert!(allocator.alloc(1_u8).is_some());
        assert!(allocator.alloc(2_u8).is_none());
        assert_eq!(allocator.total_allocated(), 16);
    }
}
