#pragma once

#include "torrent_types.hpp"

#include <chrono>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>

namespace ltseed {

// Pure domain scheduler for adaptive download prioritization + Auto-Fill.
// Decoupled from libtorrent::session so scoring, probing, and saturation rollback
// are deterministically unit-testable.
class SmartQueueScheduler {
public:
  using Clock = std::chrono::steady_clock;

  struct Decision {
    bool slots_changed = false;
    int active_downloads = 3;
    std::string slot_change_reason;
    bool peak_needs_persist = false;
    bool state_dirty = false;
    bool should_reorder = false;
    std::vector<std::string> ordered_ids;
  };

  void configure(const SmartQueueSettings& settings, double initial_peak_bps,
                 Clock::time_point now);

  static bool parse_patch(const nlohmann::json& patch, const SmartQueueSettings& current,
                          SmartQueueSettings& next_out, bool& reset_peak_out,
                          std::string& error_out);

  void apply_settings(const SmartQueueSettings& next, bool reset_peak, Clock::time_point now);

  void erase_torrent(const std::string& id);

  // Evaluates EMA throughput, Auto-Fill probe/saturation state, and desired queue order.
  Decision evaluate(const std::unordered_map<std::string, TorrentRow>& rows,
                    Clock::time_point now, std::int64_t now_unix, bool force_now);

  double compute_score(const TorrentRow& row, Clock::time_point now, std::int64_t now_unix) const;

  const SmartQueueSettings& settings() const { return settings_; }
  int current_slots() const { return current_slots_; }
  double peak_dl_bps() const { return peak_total_dl_bps_; }
  bool saturated() const { return saturated_; }
  bool channel_loaded() const { return channel_loaded_; }
  std::int64_t auto_target_bps() const;

private:
  struct DownloadRuntime {
    double ema_dl_bps = 0.0;
    Clock::time_point active_since{};
    bool was_active = false;
  };

  SmartQueueSettings settings_{};
  int current_slots_ = 3;
  double ema_total_dl_bps_ = 0.0;
  double peak_total_dl_bps_ = 0.0;
  double persisted_peak_bps_ = 0.0;
  bool probe_active_ = false;
  double probe_base_ema_bps_ = 0.0;
  Clock::time_point probe_started_at_{};
  bool saturated_ = false;
  bool channel_loaded_ = false;
  Clock::time_point saturated_until_{};
  Clock::time_point last_eval_{};
  Clock::time_point last_slot_change_{};
  Clock::time_point last_scale_up_{};
  Clock::time_point last_peak_persist_{};
  std::unordered_map<std::string, DownloadRuntime> dl_runtime_;
};

} // namespace ltseed
