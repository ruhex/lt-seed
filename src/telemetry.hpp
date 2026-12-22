#pragma once

#include <chrono>
#include <cstdint>

namespace ltseed {

struct SystemTelemetry {
  std::uint64_t ram_total_bytes = 0;
  std::uint64_t ram_used_bytes = 0;
  std::uint64_t page_cache_bytes = 0;
  std::uint64_t process_rss_bytes = 0;
  std::uint64_t ssd_write_bps = 0;
};

class TelemetryCollector {
public:
  TelemetryCollector();
  SystemTelemetry sample();

private:
#ifdef __linux__
  std::uint64_t prev_write_sectors_ = 0;
  bool has_prev_disk_sample_ = false;
#endif
  std::chrono::steady_clock::time_point prev_sample_time_;
};

} // namespace ltseed
