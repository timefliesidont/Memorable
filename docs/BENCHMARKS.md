# Benchmark Report

This report records how the allocator benchmark was run, what the columns mean, and how to interpret the current results. Regenerate it by piping benchmark output into `tools/generate_benchmark_report.py`.

```bash
./build-release/memorable_allocator_benchmark --ops 1000000
./build-release/memorable_allocator_benchmark --ops 1000000 | tools/generate_benchmark_report.py --command "./build-release/memorable_allocator_benchmark --ops 1000000" > docs/BENCHMARKS.md
```

## Environment

- Date: 2026-08-19
- OS: macOS 15.1.1
- Architecture: arm64
- Compiler: Apple clang version 16.0.0 (clang-1600.0.26.6)
- Build: Release, sanitizers disabled

## Methodology

- The benchmark compares `my_malloc` / `my_free` against system `malloc` / `free` on the same deterministic workloads.
- Workloads use fixed pseudo-random seeds, a 60% allocation bias while below the live-object cap, and randomized frees from the live set.
- Each allocation touches the first and last payload byte so allocations are not optimized away, without turning the benchmark into a memory-bandwidth test.
- The reported throughput is the median ops/sec across repeated samples, which reduces noise from one-off scheduler or cold-cache effects.
- Memorable Allocator is reset between its samples so each measured run starts from an empty allocator state.

## Metrics

- `system_ops/s`: median operations per second for system `malloc` / `free`.
- `mem_ops/s`: median operations per second for Memorable Allocator.
- `mem_vs_sys%`: Memorable throughput as a percentage of system allocator throughput.
- `peak_req`: peak live requested bytes during the Memorable sample.
- `peak_payload`: peak live allocator payload capacity during the Memorable sample.
- `int_frag%`: `(peak_payload - peak_req) / peak_payload`, showing internal fragmentation from size-class rounding and alignment.
- `free_bytes`, `largest_free`, and `largest%`: reusable free memory after cleanup, useful for explaining coalescing and free-space concentration.

## Results

| Workload | Stress Area | Ops | Repeats | System ops/sec | Memorable ops/sec | Memorable vs system | Internal fragmentation | Free-space note |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| `small_churn` | Size-class throughput, slab refill, and small-block reuse. | 1000000 | 5 | 21.4M | 23.5M | 110.0% | 24.80% | 0.02% of 12263280 free payload bytes are in the largest free block. |
| `large_churn` | Boundary tags, splitting, free-list reuse, and coalescing. | 1000000 | 5 | 18.3M | 2.2M | 11.9% | 0.04% | 100.00% of 21126440 free payload bytes are in the largest free block. |
| `mixed_churn` | Routing balance between the small-object and large-object paths. | 1000000 | 5 | 19.6M | 0.6M | 3.3% | 0.58% | 73.03% of 26208792 free payload bytes are in the largest free block. |

## Interpretation

- The small-object path is the intended fast path: fixed size classes and slab-carved free lists make allocation and free O(1), and this workload shows it can outperform the system allocator under small-object churn.
- The large-object path deliberately prioritizes fragmentation behavior over speed at this stage: first-fit scans an address-ordered free list, so throughput falls sharply when many large blocks are active.
- The mixed workload is the most honest current limitation because it exercises both the good small-object path and the slow large-object path under one global lock.
- The fragmentation metrics are allocator-internal Memorable metrics only; system allocator fragmentation is not reported because those internals are not exposed portably.

## Interview Takeaway

The allocator is not claiming to beat libc universally. The defensible result is narrower and more useful: segregated free lists solve small-object throughput well, boundary-tag coalescing keeps large free space reusable, and the measured bottleneck points directly to future work such as size-indexed large free lists and thread-local arenas.

