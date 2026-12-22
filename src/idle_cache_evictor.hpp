#pragma once

#include "torrent_types.hpp"

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace ltseed {

// Self-contained Linux Page Cache eviction service (SRP).
// Tracks per-torrent idle duration and runs POSIX_FADV_DONTNEED on a dedicated
// background worker thread so libtorrent's alert loop never blocks on disk syscalls.
class IdleCacheEvictor {
public:
  using Clock = std::chrono::steady_clock;

  struct EvictJob {
    std::string name;
    std::vector<std::filesystem::path> paths;
  };

  IdleCacheEvictor() = default;
  ~IdleCacheEvictor();

  IdleCacheEvictor(const IdleCacheEvictor&) = delete;
  IdleCacheEvictor& operator=(const IdleCacheEvictor&) = delete;

  void start(int timeout_minutes);
  void stop();

  void set_timeout_min(int minutes);
  int timeout_min() const;

  void note_row_state(const std::string& id, const TorrentRow& row, Clock::time_point now);
  void note_active(const std::string& id, Clock::time_point now);
  void erase(const std::string& id);

  // Returns true if this torrent was pending eviction and is still idle -> caller should enqueue files.
  bool mark_cache_flushed(const std::string& id, const TorrentRow* row);

  // Selects torrents eligible for cache eviction and marks them evict_pending.
  std::vector<std::string> select_due_for_sweep(
      const std::unordered_map<std::string, TorrentRow>& rows, Clock::time_point now,
      std::size_t max_batch = 16);
  std::vector<std::string> select_all_idle_now(
      const std::unordered_map<std::string, TorrentRow>& rows, Clock::time_point now);
  void clear_pending(const std::vector<std::string>& ids);

  void enqueue_jobs(std::vector<EvictJob> jobs);
  std::size_t evicted_count() const;

private:
  struct IdleState {
    Clock::time_point last_active{};
    Clock::time_point evict_requested_at{};
    bool evict_pending = false;
    bool evicted = false;
  };

  void worker_loop();

  mutable std::mutex state_mu_;
  int timeout_min_ = 15;
  Clock::time_point last_sweep_{};
  std::unordered_map<std::string, IdleState> states_;

  std::mutex queue_mu_;
  std::condition_variable queue_cv_;
  std::deque<EvictJob> queue_;
  bool worker_stop_ = false;
  std::thread worker_;
};

} // namespace ltseed
