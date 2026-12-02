#pragma once

#include <cmath>
#include <cstdint>

namespace onion::overlay {

struct KernelTimespec {
  int64_t tv_sec;
  int64_t tv_nsec;
};

struct ProcStats {
  int32_t lo_data;                      // 0x00
  uint32_t td_tid;                      // 0x04
  KernelTimespec user_cpu_usage_time;   // 0x08
  KernelTimespec system_cpu_usage_time; // 0x18
}; // 0x28

inline constexpr int kMaxProcThreads = 3072;
inline constexpr int kCpuCores = 8;

struct ThreadUsageBank {
  KernelTimespec current_time{};
  int thread_count = 0;
  ProcStats threads[kMaxProcThreads]{};
};

inline double timespec_delta_sec(const KernelTimespec &newer,
                                 const KernelTimespec &older) {
  return static_cast<double>(newer.tv_sec - older.tv_sec) +
         static_cast<double>(newer.tv_nsec - older.tv_nsec) / 1000000000.0;
}

inline void calc_cpu_usage(const unsigned int idle_tid[kCpuCores],
                           const ThreadUsageBank *cur,
                           const ThreadUsageBank *prev,
                           float usage_out[kCpuCores]) {
  if (!cur || !prev || !usage_out || cur->thread_count <= 0 ||
      prev->thread_count <= 0) {
    return;
  }

  const double total_sec =
      timespec_delta_sec(cur->current_time, prev->current_time);
  if (!std::isfinite(total_sec) || total_sec <= 1e-6) {
    return;
  }

  struct IdlePair {
    const ProcStats *cur = nullptr;
    const ProcStats *prev = nullptr;
  };
  IdlePair data[kCpuCores]{};

  for (int i = 0; i < cur->thread_count && i < kMaxProcThreads; ++i) {
    for (int j = 0; j < kCpuCores; ++j) {
      if (idle_tid[j] != 0 && idle_tid[j] == cur->threads[i].td_tid)
        data[j].cur = &cur->threads[i];
    }
  }

  for (int i = 0; i < prev->thread_count && i < kMaxProcThreads; ++i) {
    for (int j = 0; j < kCpuCores; ++j) {
      if (idle_tid[j] != 0 && idle_tid[j] == prev->threads[i].td_tid)
        data[j].prev = &prev->threads[i];
    }
  }

  for (int i = 0; i < kCpuCores; ++i) {
    if (!data[i].cur || !data[i].prev) {
      usage_out[i] = 0.0f;
      continue;
    }

    const double idle_sec =
        timespec_delta_sec(data[i].cur->system_cpu_usage_time,
                           data[i].prev->system_cpu_usage_time) +
        timespec_delta_sec(data[i].cur->user_cpu_usage_time,
                           data[i].prev->user_cpu_usage_time);
    double idle_usage = idle_sec / total_sec;
    if (!std::isfinite(idle_usage) || idle_usage < 0.0)
      idle_usage = 0.0;
    else if (idle_usage > 1.0)
      idle_usage = 1.0;

    usage_out[i] = static_cast<float>((1.0 - idle_usage) * 100.0);
  }
}

} // namespace onion::overlay
