#!/usr/bin/env python3

import argparse
import datetime
import platform
import subprocess
import sys


WORKLOAD_DESCRIPTIONS = {
    "small_churn": "Size-class throughput, slab refill, and small-block reuse.",
    "large_churn": "Boundary tags, splitting, free-list reuse, and coalescing.",
    "mixed_churn": "Routing balance between the small-object and large-object paths.",
}


def parse_rows(text):
    rows = []
    for line in text.splitlines():
        stripped = line.strip()
        if not stripped or stripped.startswith("workload"):
            continue
        parts = stripped.split()
        if len(parts) != 12:
            continue
        rows.append(
            {
                "workload": parts[0],
                "ops": parts[1],
                "repeats": parts[2],
                "system_ops": float(parts[3]),
                "mem_ops": float(parts[4]),
                "mem_vs_sys": float(parts[5]),
                "peak_req": int(parts[6]),
                "peak_payload": int(parts[7]),
                "int_frag": float(parts[8]),
                "free_bytes": int(parts[9]),
                "largest_free": int(parts[10]),
                "largest": float(parts[11]),
            }
        )
    if not rows:
        raise ValueError("no benchmark rows found on stdin")
    return rows


def short_ops(value):
    if value >= 1_000_000:
        return f"{value / 1_000_000:.1f}M"
    if value >= 1_000:
        return f"{value / 1_000:.1f}K"
    return f"{value:.0f}"


def command_output(command):
    try:
        return subprocess.check_output(command, text=True).strip()
    except Exception:
        return "unknown"


def render(args, rows):
    generated_on = args.date or datetime.date.today().isoformat()
    os_name = args.os or command_output(["sw_vers", "-productVersion"])
    machine = args.arch or platform.machine()
    compiler = args.compiler or command_output(["c++", "--version"]).splitlines()[0]

    lines = [
        "# Benchmark Report",
        "",
        "This report records how the allocator benchmark was run, what the columns mean, and how to interpret the current results. Regenerate it by piping benchmark output into `tools/generate_benchmark_report.py`.",
        "",
        "```bash",
        f"{args.command}",
        f"{args.command} | tools/generate_benchmark_report.py --command \"{args.command}\" > docs/BENCHMARKS.md",
        "```",
        "",
        "## Environment",
        "",
        f"- Date: {generated_on}",
        f"- OS: macOS {os_name}",
        f"- Architecture: {machine}",
        f"- Compiler: {compiler}",
        f"- Build: Release, sanitizers disabled",
        "",
        "## Methodology",
        "",
        "- The benchmark compares `my_malloc` / `my_free` against system `malloc` / `free` on the same deterministic workloads.",
        "- Workloads use fixed pseudo-random seeds, a 60% allocation bias while below the live-object cap, and randomized frees from the live set.",
        "- Each allocation touches the first and last payload byte so allocations are not optimized away, without turning the benchmark into a memory-bandwidth test.",
        "- The reported throughput is the median ops/sec across repeated samples, which reduces noise from one-off scheduler or cold-cache effects.",
        "- Memorable Allocator is reset between its samples so each measured run starts from an empty allocator state.",
        "",
        "## Metrics",
        "",
        "- `system_ops/s`: median operations per second for system `malloc` / `free`.",
        "- `mem_ops/s`: median operations per second for Memorable Allocator.",
        "- `mem_vs_sys%`: Memorable throughput as a percentage of system allocator throughput.",
        "- `peak_req`: peak live requested bytes during the Memorable sample.",
        "- `peak_payload`: peak live allocator payload capacity during the Memorable sample.",
        "- `int_frag%`: `(peak_payload - peak_req) / peak_payload`, showing internal fragmentation from size-class rounding and alignment.",
        "- `free_bytes`, `largest_free`, and `largest%`: reusable free memory after cleanup, useful for explaining coalescing and free-space concentration.",
        "",
        "## Results",
        "",
        "| Workload | Stress Area | Ops | Repeats | System ops/sec | Memorable ops/sec | Memorable vs system | Internal fragmentation | Free-space note |",
        "| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |",
    ]

    for row in rows:
        workload = row["workload"]
        description = WORKLOAD_DESCRIPTIONS.get(workload, "Allocator behavior under deterministic churn.")
        free_note = f"{row['largest']:.2f}% of {row['free_bytes']} free payload bytes are in the largest free block"
        lines.append(
            f"| `{workload}` | {description} | {row['ops']} | {row['repeats']} | "
            f"{short_ops(row['system_ops'])} | {short_ops(row['mem_ops'])} | "
            f"{row['mem_vs_sys']:.1f}% | {row['int_frag']:.2f}% | {free_note}. |"
        )

    lines.extend(
        [
            "",
            "## Interpretation",
            "",
            "- The small-object path is the intended fast path: fixed size classes and slab-carved free lists make allocation and free O(1), and this workload shows it can outperform the system allocator under small-object churn.",
            "- The large-object path deliberately prioritizes fragmentation behavior over speed at this stage: first-fit scans an address-ordered free list, so throughput falls sharply when many large blocks are active.",
            "- The mixed workload is the most honest current limitation because it exercises both the good small-object path and the slow large-object path under one global lock.",
            "- The fragmentation metrics are allocator-internal Memorable metrics only; system allocator fragmentation is not reported because those internals are not exposed portably.",
            "",
            "## Interview Takeaway",
            "",
            "The allocator is not claiming to beat libc universally. The defensible result is narrower and more useful: segregated free lists solve small-object throughput well, boundary-tag coalescing keeps large free space reusable, and the measured bottleneck points directly to future work such as size-indexed large free lists and thread-local arenas.",
            "",
        ]
    )
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser(description="Generate docs/BENCHMARKS.md from benchmark output.")
    parser.add_argument("--command", default="./build-release/memorable_allocator_benchmark --ops 1000000")
    parser.add_argument("--date")
    parser.add_argument("--os")
    parser.add_argument("--arch")
    parser.add_argument("--compiler")
    args = parser.parse_args()

    try:
        rows = parse_rows(sys.stdin.read())
        print(render(args, rows))
    except ValueError as error:
        print(f"error: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
