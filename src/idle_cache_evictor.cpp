#include "idle_cache_evictor.hpp"

#include <iomanip>
#include <iostream>
#include <sstream>

#ifdef __linux__
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace ltseed {

IdleCacheEvictor::~IdleCacheEvictor() {
  stop();
}

void IdleCacheEvictor::start(int timeout_minutes) {
  {
    std::lock_guard<std::mutex> lock(state_mu_);
    timeout_min_ = timeout_minutes;
    last_sweep_ = Clock::now();
  }
  {
    std::lock_guard<std::mutex> lock(queue_mu_);
    worker_stop_ = false;
  }
  if (!worker_.joinable()) {
    worker_ = std::thread([this] { worker_loop(); });
  }
}

void IdleCacheEvictor::stop() {
  {
    std::lock_guard<std::mutex> lock(queue_mu_);
    worker_stop_ = true;
    queue_.clear();
  }
  queue_cv_.notify_all();
  if (worker_.joinable()) {
    worker_.join();
  }
}

void IdleCacheEvictor::set_timeout_min(int minutes) {
  std::lock_guard<std::mutex> lock(state_mu_);
  timeout_min_ = minutes;
}

int IdleCacheEvictor::timeout_min() const {
  std::lock_guard<std::mutex> lock(state_mu_);
  return timeout_min_;
}

void IdleCacheEvictor::note_row_state(const std::string& id, const TorrentRow& row,
                                      Clock::time_point now) {
  std::lock_guard<std::mutex> lock(state_mu_);
  auto& ic = states_[id];
  if (ic.last_active.time_since_epoch().count() == 0 || !is_row_idle(row)) {
    ic.last_active = now;
    if (!is_row_idle(row)) {
      ic.evicted = false;
    }
  }
}

void IdleCacheEvictor::note_active(const std::string& id, Clock::time_point now) {
  std::lock_guard<std::mutex> lock(state_mu_);
  auto& ic = states_[id];
  ic.last_active = now;
  ic.evicted = false;
}

void IdleCacheEvictor::erase(const std::string& id) {
  std::lock_guard<std::mutex> lock(state_mu_);
  states_.erase(id);
}

bool IdleCacheEvictor::mark_cache_flushed(const std::string& id, const TorrentRow* row) {
  std::lock_guard<std::mutex> lock(state_mu_);
  auto it = states_.find(id);
  if (it == states_.end() || !it->second.evict_pending) return false;
  it->second.evict_pending = false;
  if (row && is_row_idle(*row)) {
    it->second.evicted = true;
    return true;
  }
  return false;
}

std::vector<std::string> IdleCacheEvictor::select_due_for_sweep(
    const std::unordered_map<std::string, TorrentRow>& rows, Clock::time_point now,
    std::size_t max_batch) {
  std::lock_guard<std::mutex> lock(state_mu_);
  if (timeout_min_ <= 0) return {};
  if (std::chrono::duration_cast<std::chrono::seconds>(now - last_sweep_).count() < 15) {
    return {};
  }
  last_sweep_ = now;

  const auto threshold = std::chrono::minutes(timeout_min_);
  std::vector<std::string> ids;
  for (const auto& [id, row] : rows) {
    auto& ic = states_[id];
    if (ic.last_active.time_since_epoch().count() == 0) {
      ic.last_active = now;
      continue;
    }
    if (ic.evict_pending && (now - ic.evict_requested_at) >= std::chrono::minutes(2)) {
      ic.evict_pending = false;
    }
    if (!is_row_idle(row)) {
      ic.last_active = now;
      ic.evicted = false;
      continue;
    }
    if (ic.evicted || ic.evict_pending) continue;
    if ((now - ic.last_active) < threshold) continue;

    ic.evict_pending = true;
    ic.evict_requested_at = now;
    ids.push_back(id);
    if (ids.size() >= max_batch) break;
  }
  return ids;
}

std::vector<std::string> IdleCacheEvictor::select_all_idle_now(
    const std::unordered_map<std::string, TorrentRow>& rows, Clock::time_point now) {
  std::lock_guard<std::mutex> lock(state_mu_);
  std::vector<std::string> ids;
  ids.reserve(rows.size());
  for (const auto& [id, row] : rows) {
    if (!is_row_idle(row)) continue;
    auto& ic = states_[id];
    if (ic.evict_pending && (now - ic.evict_requested_at) < std::chrono::minutes(2)) {
      continue;
    }
    ic.evict_pending = true;
    ic.evict_requested_at = now;
    ids.push_back(id);
  }
  return ids;
}

void IdleCacheEvictor::clear_pending(const std::vector<std::string>& ids) {
  if (ids.empty()) return;
  std::lock_guard<std::mutex> lock(state_mu_);
  for (const auto& id : ids) {
    if (auto it = states_.find(id); it != states_.end()) {
      it->second.evict_pending = false;
    }
  }
}

void IdleCacheEvictor::enqueue_jobs(std::vector<EvictJob> jobs) {
  if (jobs.empty()) return;
  {
    std::lock_guard<std::mutex> lock(queue_mu_);
    for (auto& job : jobs) {
      queue_.push_back(std::move(job));
    }
  }
  queue_cv_.notify_one();
}

std::size_t IdleCacheEvictor::evicted_count() const {
  std::lock_guard<std::mutex> lock(state_mu_);
  std::size_t n = 0;
  for (const auto& [id, st] : states_) {
    if (st.evicted) ++n;
  }
  return n;
}

void IdleCacheEvictor::worker_loop() {
  while (true) {
    EvictJob job;
    {
      std::unique_lock<std::mutex> lock(queue_mu_);
      queue_cv_.wait(lock, [this] { return worker_stop_ || !queue_.empty(); });
      if (worker_stop_ && queue_.empty()) return;
      job = std::move(queue_.front());
      queue_.pop_front();
    }

#ifdef __linux__
    std::size_t files_evicted = 0;
    std::uint64_t bytes_advised = 0;
    for (const auto& p : job.paths) {
      {
        std::lock_guard<std::mutex> lock(queue_mu_);
        if (worker_stop_) return;
      }
      int fd = ::open(p.c_str(), O_RDONLY | O_CLOEXEC | O_NOATIME);
      if (fd < 0 && errno == EPERM) {
        fd = ::open(p.c_str(), O_RDONLY | O_CLOEXEC);
      }
      if (fd < 0) continue;
      struct stat sb {};
      if (::fstat(fd, &sb) == 0 && S_ISREG(sb.st_mode) && sb.st_size > 0) {
        if (::posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED) == 0) {
          ++files_evicted;
          bytes_advised += static_cast<std::uint64_t>(sb.st_size);
        }
      }
      ::close(fd);
    }
    if (files_evicted > 0) {
      std::ostringstream oss;
      const double gib = static_cast<double>(bytes_advised) / (1024.0 * 1024.0 * 1024.0);
      oss << "[cache] Evicted idle Page Cache for '" << job.name << "' (" << files_evicted
          << " file(s), " << std::fixed << std::setprecision(2) << gib << " GiB)\n";
      std::cout << oss.str();
    }
#else
    (void)job;
#endif
  }
}

} // namespace ltseed
