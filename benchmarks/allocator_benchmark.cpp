#include "memorable/allocator.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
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

void print_result(const Result& result) {
  const double internal_fragmentation =
      result.peak_live_payload_bytes == 0
          ? 0.0
          : 100.0 * static_cast<double>(result.peak_live_payload_bytes -
                                        result.peak_live_requested_bytes) /
                static_cast<double>(result.peak_live_payload_bytes);
  const double largest_free_ratio =
      result.free_payload_bytes == 0
          ? 0.0
          : 100.0 * static_cast<double>(result.largest_free_payload_bytes) /
                static_cast<double>(result.free_payload_bytes);

  std::cout << std::left << std::setw(18) << result.workload << std::setw(16) << result.allocator
            << std::right << std::setw(12) << result.operations << std::setw(14) << std::fixed
            << std::setprecision(0) << result.ops_per_second << std::setw(16)
            << result.peak_live_requested_bytes << std::setw(16)
            << result.peak_live_payload_bytes << std::setw(14) << std::setprecision(2)
            << internal_fragmentation << std::setw(16) << result.free_payload_bytes
            << std::setw(16) << result.largest_free_payload_bytes << std::setw(14)
            << largest_free_ratio << '\n';
}

BenchmarkConfig parse_args(int argc, char** argv) {
  BenchmarkConfig config;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--ops" && i + 1 < argc) {
      config.operations = static_cast<std::size_t>(std::strtoull(argv[++i], nullptr, 10));
    } else if (arg == "--small-max-live" && i + 1 < argc) {
      config.small_max_live = static_cast<std::size_t>(std::strtoull(argv[++i], nullptr, 10));
    } else if (arg == "--large-max-live" && i + 1 < argc) {
      config.large_max_live = static_cast<std::size_t>(std::strtoull(argv[++i], nullptr, 10));
    } else if (arg == "--mixed-max-live" && i + 1 < argc) {
      config.mixed_max_live = static_cast<std::size_t>(std::strtoull(argv[++i], nullptr, 10));
    } else {
      std::cerr << "usage: " << argv[0]
                << " [--ops N] [--small-max-live N] [--large-max-live N]"
                   " [--mixed-max-live N]\n";
      std::exit(1);
    }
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

  std::cout << std::left << std::setw(18) << "workload" << std::setw(16) << "allocator"
            << std::right << std::setw(12) << "ops" << std::setw(14) << "ops/sec"
            << std::setw(16) << "peak_req" << std::setw(16) << "peak_payload"
            << std::setw(14) << "int_frag%" << std::setw(16) << "free_bytes"
            << std::setw(16) << "largest_free" << std::setw(14) << "largest%"
            << '\n';

  for (const Workload& workload : workloads) {
    print_result(run_workload(AllocatorKind::System, workload, config.operations));
    print_result(run_workload(AllocatorKind::Memorable, workload, config.operations));
  }
}
