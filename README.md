# Memorable Allocator

Memorable Allocator is a custom C++ memory allocator project focused on a real systems problem: fragmentation. The goal is not to wrap `malloc`, but to build and explain the tradeoffs behind two allocation paths:

- **Small objects:** segregated free lists backed by slabs for fast fixed-size allocation.
- **Large objects:** a boundary-tag allocator with coalescing to reduce external fragmentation.

The project is intentionally interview-oriented: each meaningful architecture and implementation choice is recorded in a local `DECISION.md` file so the reasoning can be defended later.

## Current Status

Implemented:

- CMake C++17 project skeleton.
- Debug sanitizer configuration for ASan/UBSan on Clang/GCC-like compilers.
- Catch2-based correctness tests through CMake FetchContent.
- Baseline `my_malloc` / `my_free` API.
- Small-object size-class lookup, slab refill, allocation, free, and reuse.
- Large-object boundary tags, address-ordered free-list reuse, splitting, and coalescing.
- Benchmark-ready stats for live bytes, peak bytes, free bytes, and largest free block.
- Deterministic benchmark harness comparing Memorable Allocator against system `malloc`.
- Internal implementation split into focused modules for the public facade, small slabs, large blocks, and OS memory mapping.

Planned:

- Resume-grade benchmark runs and result analysis.

## Architecture

```text
my_malloc(size)
  |
  +-- size <= 2048 bytes
  |     |
  |     +-- round up to size class
  |     +-- pop block from that class free list
  |     +-- refill from a slab when empty
  |
  +-- size > 2048 bytes
        |
        +-- find/split a large free block
        +-- coalesce neighbors on free using boundary tags
```

### Small Objects

Small allocations will use doubling size classes from 16 bytes through 2048 bytes. This keeps class lookup simple and fast, but accepts worst-case internal fragmentation just under 50% when a request barely crosses a class boundary.

Each class owns a singly-linked free list. When a block is free, the next pointer is stored inside the block's payload, avoiding separate per-free-block metadata.

### Slabs

Small blocks will come from slabs instead of one OS call per allocation. A slab reserves a larger chunk of memory, carves it into same-sized blocks, and pushes those blocks onto the owning class's free list.

The default target is roughly 1 MiB slabs. Bigger slabs reduce syscall overhead but may reserve memory before the application actually needs every block.

### Large Objects

Requests above 2048 bytes will use a separate coalescing allocator. Each large block will carry a header and footer storing size and allocation state, allowing `free` to inspect adjacent blocks and merge neighboring free memory.

This path is slower than the small-object path, but it directly addresses external fragmentation.

## API

```cpp
extern "C" void* my_malloc(std::size_t size) noexcept;
extern "C" void my_free(void* ptr) noexcept;
```

`my_calloc` and `my_realloc` are intentionally out of scope until the allocator's fragmentation behavior is implemented and benchmarked.

## Build

Debug builds enable sanitizers by default on supported compilers:

```bash
cmake -S . -B build-debug -DCMAKE_BUILD_TYPE=Debug
cmake --build build-debug
ctest --test-dir build-debug --output-on-failure
```

Release builds are intended for benchmarking and leave sanitizers off:

```bash
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release
cmake --build build-release
./build-release/memorable_allocator_benchmark --ops 1000000
```

## Platform Notes

The project is developed on macOS and uses `mmap` on POSIX platforms. A small `VirtualAlloc` path is included for Windows so the code is not unnecessarily tied to macOS, though Windows is not the primary validation target yet.

## Benchmark Plan

The benchmark harness compares `my_malloc` / `my_free` against system `malloc` / `free` using deterministic allocation/free workloads. Run it from a Release build:

```bash
./build-release/memorable_allocator_benchmark --ops 1000000
```

The output reports throughput for both allocators and allocator-internal memory metrics for Memorable Allocator. `int_frag%` is computed from peak live requested bytes versus peak live payload capacity; `free_bytes`, `largest_free`, and `largest%` describe the allocator's reusable free memory after the workload is cleaned up.

| Workload | What it stresses | System malloc ops/sec | Custom allocator ops/sec | Fragmentation notes |
| --- | --- | ---: | ---: | --- |
| `small_churn` | Size-class throughput, slab refill, and reuse | TBD | TBD | TBD |
| `large_churn` | Boundary tags, splitting, free-list reuse, and coalescing | TBD | TBD | TBD |
| `mixed_churn` | Routing balance between small and large paths | TBD | TBD | TBD |

## Future Work

- Replace doubling classes with denser jemalloc-style classes to reduce internal fragmentation.
- Add thread-local caches to reduce lock contention.
- Return mostly empty slabs to the OS.
- Add `my_calloc` and `my_realloc`.
- Add allocator interposition for real application experiments.
