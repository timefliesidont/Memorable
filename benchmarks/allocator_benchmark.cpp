#include "memorable/allocator.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

namespace {

enum class AllocatorKind {
  System,
  Memorable,
};

struct BenchmarkConfig {
  std::size_t operations = 1'000'000;
  std::size_t repeats = 5;
  std::size_t small_max_live = 4096;
  std::size_t large_max_live = 512;
  std::size_t mixed_max_live = 2048;
};

struct Workload {
  const char* name;
  std::size_t min_size;
  std::size_t max_size;
  std::size_t max_live;
  std::uint32_t seed;
};

struct LiveAllocation {
  void* ptr;
  std::size_t size;
};

struct Result {
  std::string workload;
  std::string allocator;
  std::size_t operations;
  double seconds;
  double ops_per_second;
  std::size_t total_requested_bytes;
  std::size_t peak_live_requested_bytes;
  std::size_t peak_live_payload_bytes;
  std::size_t free_payload_bytes;
  std::size_t largest_free_payload_bytes;
};

struct WorkloadSummary {
  std::string workload;
  std::size_t operations;
  std::size_t repeats;
  double system_ops_per_second;
  double memorable_ops_per_second;
  std::size_t peak_live_requested_bytes;
  std::size_t peak_live_payload_bytes;
  std::size_t free_payload_bytes;
  std::size_t largest_free_payload_bytes;
};

std::uint32_t next_value(std::uint32_t& state) {
  state = state * 1664525u + 1013904223u;
  return state;
}

std::size_t next_size(std::uint32_t& state, const Workload& workload) {
  const std::size_t range = workload.max_size - workload.min_size + 1;
  return workload.min_size + (next_value(state) % range);
}

void touch_payload(void* ptr, std::size_t size, unsigned char value) {
  auto* bytes = static_cast<unsigned char*>(ptr);
  bytes[0] = value;
  bytes[size - 1] = static_cast<unsigned char>(value ^ 0x5Au);
}

void* allocate(AllocatorKind allocator, std::size_t size) {
  return allocator == AllocatorKind::System ? std::malloc(size) : my_malloc(size);
}

void release(AllocatorKind allocator, void* ptr) {
  if (allocator == AllocatorKind::System) {
    std::free(ptr);
  } else {
    my_free(ptr);
  }
}

Result run_workload(AllocatorKind allocator, const Workload& workload, std::size_t operations) {
  if (allocator == AllocatorKind::Memorable) {
    memorable::my_allocator_reset_for_testing();
  }

  std::uint32_t generator = workload.seed;
  std::vector<LiveAllocation> live;
  live.reserve(workload.max_live);

  std::size_t total_requested_bytes = 0;
  std::size_t active_requested_bytes = 0;
  std::size_t peak_live_requested_bytes = 0;

  const auto started = std::chrono::steady_clock::now();
  for (std::size_t op = 0; op < operations; ++op) {
    const bool should_allocate =
        live.empty() || (live.size() < workload.max_live && (next_value(generator) % 100) < 60);

    if (should_allocate) {
      const std::size_t size = next_size(generator, workload);
      void* ptr = allocate(allocator, size);
      if (ptr == nullptr) {
        std::cerr << "allocation failed in workload " << workload.name << " for size " << size
                  << '\n';
        std::exit(2);
      }

      touch_payload(ptr, size, static_cast<unsigned char>(op & 0xFFu));
      live.push_back(LiveAllocation{ptr, size});
      total_requested_bytes += size;
      active_requested_bytes += size;
      peak_live_requested_bytes = std::max(peak_live_requested_bytes, active_requested_bytes);
      continue;
    }

    const std::size_t index = next_value(generator) % live.size();
    active_requested_bytes -= live[index].size;
    release(allocator, live[index].ptr);
    live[index] = live.back();
    live.pop_back();
  }
  const auto finished = std::chrono::steady_clock::now();

  for (const LiveAllocation& allocation : live) {
    release(allocator, allocation.ptr);
  }

  const double seconds = std::chrono::duration<double>(finished - started).count();
  Result result{
      workload.name,
      allocator == AllocatorKind::System ? "system_malloc" : "memorable",
      operations,
      seconds,
      static_cast<double>(operations) / seconds,
      total_requested_bytes,
      peak_live_requested_bytes,
      0,
      0,
      0,
  };

  if (allocator == AllocatorKind::Memorable) {
    const memorable::AllocatorStats stats = memorable::my_allocator_stats();
    result.total_requested_bytes = stats.requested_bytes;
    result.peak_live_requested_bytes = stats.peak_active_requested_bytes;
    result.peak_live_payload_bytes = stats.peak_active_payload_bytes;
    result.free_payload_bytes = stats.free_payload_bytes;
    result.largest_free_payload_bytes = stats.largest_free_payload_bytes;
  }

  return result;
}

Result median_result(std::vector<Result> results) {
  std::sort(results.begin(), results.end(), [](const Result& left, const Result& right) {
    return left.ops_per_second < right.ops_per_second;
  });
  return results[results.size() / 2];
}

WorkloadSummary summarize_workload(const Workload& workload,
                                   std::size_t operations,
                                   std::size_t repeats) {
  std::vector<Result> system_results;
  std::vector<Result> memorable_results;
  system_results.reserve(repeats);
  memorable_results.reserve(repeats);

  for (std::size_t repeat = 0; repeat < repeats; ++repeat) {
    system_results.push_back(run_workload(AllocatorKind::System, workload, operations));
    memorable_results.push_back(run_workload(AllocatorKind::Memorable, workload, operations));
  }

  const Result system = median_result(system_results);
  const Result memorable = median_result(memorable_results);
  return WorkloadSummary{
      workload.name,
      operations,
      repeats,
      system.ops_per_second,
      memorable.ops_per_second,
      memorable.peak_live_requested_bytes,
      memorable.peak_live_payload_bytes,
      memorable.free_payload_bytes,
      memorable.largest_free_payload_bytes,
  };
}

double percent_of(double numerator, double denominator) {
  return denominator == 0.0 ? 0.0 : 100.0 * numerator / denominator;
}

double percent_of(std::size_t numerator, std::size_t denominator) {
  return denominator == 0 ? 0.0
                          : 100.0 * static_cast<double>(numerator) /
                                static_cast<double>(denominator);
}

void print_summary(const WorkloadSummary& summary) {
  const double throughput_ratio =
      percent_of(summary.memorable_ops_per_second, summary.system_ops_per_second);
  const double internal_fragmentation =
      summary.peak_live_payload_bytes == 0
          ? 0.0
          : percent_of(summary.peak_live_payload_bytes - summary.peak_live_requested_bytes,
                       summary.peak_live_payload_bytes);
  const double largest_free_ratio =
      percent_of(summary.largest_free_payload_bytes, summary.free_payload_bytes);

  std::cout << std::left << std::setw(18) << summary.workload << std::right << std::setw(12)
            << summary.operations << std::setw(10) << summary.repeats << std::setw(16)
            << std::fixed << std::setprecision(0) << summary.system_ops_per_second
            << std::setw(16) << summary.memorable_ops_per_second << std::setw(14)
            << std::setprecision(1) << throughput_ratio << std::setw(16)
            << summary.peak_live_requested_bytes << std::setw(16)
            << summary.peak_live_payload_bytes << std::setw(14) << std::setprecision(2)
            << internal_fragmentation << std::setw(16) << summary.free_payload_bytes
            << std::setw(16) << summary.largest_free_payload_bytes << std::setw(14)
            << largest_free_ratio << '\n';
}

BenchmarkConfig parse_args(int argc, char** argv) {
  BenchmarkConfig config;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--ops" && i + 1 < argc) {
      config.operations = static_cast<std::size_t>(std::strtoull(argv[++i], nullptr, 10));
    } else if (arg == "--repeats" && i + 1 < argc) {
      config.repeats = static_cast<std::size_t>(std::strtoull(argv[++i], nullptr, 10));
    } else if (arg == "--small-max-live" && i + 1 < argc) {
      config.small_max_live = static_cast<std::size_t>(std::strtoull(argv[++i], nullptr, 10));
    } else if (arg == "--large-max-live" && i + 1 < argc) {
      config.large_max_live = static_cast<std::size_t>(std::strtoull(argv[++i], nullptr, 10));
    } else if (arg == "--mixed-max-live" && i + 1 < argc) {
      config.mixed_max_live = static_cast<std::size_t>(std::strtoull(argv[++i], nullptr, 10));
    } else {
      std::cerr << "usage: " << argv[0]
                << " [--ops N] [--repeats N] [--small-max-live N] [--large-max-live N]"
                   " [--mixed-max-live N]\n";
      std::exit(1);
    }
  }
  if (config.operations == 0 || config.repeats == 0 || config.small_max_live == 0 ||
      config.large_max_live == 0 || config.mixed_max_live == 0) {
    std::cerr << "benchmark arguments must be positive integers\n";
    std::exit(1);
  }
  return config;
}

}  // namespace

int main(int argc, char** argv) {
  const BenchmarkConfig config = parse_args(argc, argv);
  const std::vector<Workload> workloads = {
      Workload{"small_churn", 1, 2048, config.small_max_live, 0xC0FFEEu},
      Workload{"large_churn", 2049, 64 * 1024, config.large_max_live, 0xBADC0DEu},
      Workload{"mixed_churn", 1, 16 * 1024, config.mixed_max_live, 0xFEED123u},
  };

  std::cout << std::left << std::setw(18) << "workload" << std::right << std::setw(12) << "ops"
            << std::setw(10) << "repeats" << std::setw(16) << "system_ops/s"
            << std::setw(16) << "mem_ops/s" << std::setw(14) << "mem_vs_sys%"
            << std::setw(16) << "peak_req" << std::setw(16) << "peak_payload"
            << std::setw(14) << "int_frag%" << std::setw(16) << "free_bytes"
            << std::setw(16) << "largest_free" << std::setw(14) << "largest%"
            << '\n';

  for (const Workload& workload : workloads) {
    print_summary(summarize_workload(workload, config.operations, config.repeats));
  }
}
