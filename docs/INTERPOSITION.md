# Shared-Library Interposition Demo

The normal allocator API remains `my_malloc` / `my_free`. Interposition is built as a separate shared library so replacing process-wide `malloc` / `free` is an explicit demo step instead of behavior every library consumer inherits.

## Build

```bash
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release
cmake --build build-release
```

## macOS Demo

macOS uses dyld's `__interpose` section. The demo binary is intentionally tiny and unmodified from the allocator's perspective: it calls standard `malloc` / `free`, and dyld redirects those calls through `libmemorable_interpose.dylib`.

```bash
MEMORABLE_INTERPOSE_LOG=1 \
DYLD_INSERT_LIBRARIES="$PWD/build-release/libmemorable_interpose.dylib" \
./build-release/memorable_interpose_demo
```

Expected output:

```text
[memorable] malloc/free interposition active
interpose demo completed
```

The two lines may appear in either order because stdout and stderr are buffered independently.

## Linux Shape

The same target exports `malloc` and `free` on Linux so the equivalent command is:

```bash
MEMORABLE_INTERPOSE_LOG=1 \
LD_PRELOAD="$PWD/build-release/libmemorable_interpose.so" \
./build-release/memorable_interpose_demo
```

## Current Boundary

This slice proves shared-library replacement for programs that allocate and free through `malloc` / `free`. Fully robust arbitrary-binary interposition should also implement `calloc`, `realloc`, aligned allocation APIs, and stricter handling for pointers that were not allocated by Memorable Allocator.

The demo target is compiled with builtin `malloc` / `free` optimizations disabled so the compiler cannot erase the exact dynamic symbols the interposition demo is meant to prove.
