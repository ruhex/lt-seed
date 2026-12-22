#include "smart_queue.hpp"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>

namespace ltseed {

void SmartQueueScheduler::configure(const SmartQueueSettings& settings, double initial_peak_bps,
                                    Clock::time_point now) {
  settings_ = settings;
  current_slots_ = std::clamp(settings_.min_active, 1, std::max(1, settings_.max_active));
  peak_total_dl_bps_ = std::max(0.0, initial_peak_bps);
  persisted_peak_bps_ = peak_total_dl_bps_;
  last_eval_ = now - std::chrono::seconds(10); // initial pass ~5s after boot
  last_slot_change_ = now;
  last_scale_up_ = now;
  last_peak_persist_ = now;
  probe_active_ = false;
  saturated_ = false;
  channel_loaded_ = false;
  saturated_until_ = Clock::time_point{};
}

bool SmartQueueScheduler::parse_patch(const nlohmann::json& patch,
                                      const SmartQueueSettings& current,
                                      SmartQueueSettings& next_out, bool& reset_peak_out,
                                      std::string& error_out) {
  next_out = current;
  reset_peak_out = false;

  if (patch.contains("smart_queue_enabled")) {
    if (!patch["smart_queue_enabled"].is_boolean()) {
      error_out = "smart_queue_enabled must be boolean";
      return false;
    }
    next_out.enabled = patch["smart_queue_enabled"].get<bool>();
  }
  if (patch.contains("smart_queue_strategy")) {
    if (!patch["smart_queue_strategy"].is_string()) {
      error_out = "smart_queue_strategy must be a string";
      return false;
    }
    const std::string s = patch["smart_queue_strategy"].get<std::string>();
    if (s != "balanced" && s != "srpt" && s != "fifo_fav") {
      error_out = "smart_queue_strategy must be balanced, srpt, or fifo_fav";
      return false;
    }
    next_out.strategy = s;
  }
  if (patch.contains("smart_queue_min_active")) {
    if (!patch["smart_queue_min_active"].is_number_integer()) {
      error_out = "smart_queue_min_active must be integer (1..50)";
      return false;
    }
    const int v = patch["smart_queue_min_active"].get<int>();
    if (v < 1 || v > 50) {
      error_out = "smart_queue_min_active must be between 1 and 50";
      return false;
    }
    next_out.min_active = v;
  }
  if (patch.contains("smart_queue_max_active")) {
    if (!patch["smart_queue_max_active"].is_number_integer()) {
      error_out = "smart_queue_max_active must be integer (1..100)";
      return false;
    }
    const int v = patch["smart_queue_max_active"].get<int>();
    if (v < 1 || v > 100) {
      error_out = "smart_queue_max_active must be between 1 and 100";
      return false;
    }
    next_out.max_active = v;
  }
  if (next_out.max_active < next_out.min_active) {
    next_out.max_active = next_out.min_active;
  }
  if (patch.contains("smart_queue_slow_kib")) {
    if (!patch["smart_queue_slow_kib"].is_number_integer()) {
      error_out = "smart_queue_slow_kib must be integer (0..102400)";
      return false;
    }
    const int v = patch["smart_queue_slow_kib"].get<int>();
    if (v < 0 || v > 102400) {
      error_out = "smart_queue_slow_kib must be between 0 and 102400";
      return false;
    }
    next_out.slow_threshold_kib = v;
  }
  if (patch.contains("smart_queue_target_mib")) {
    if (!patch["smart_queue_target_mib"].is_number_integer()) {
      error_out = "smart_queue_target_mib must be integer (0..2000)";
      return false;
    }
    const int v = patch["smart_queue_target_mib"].get<int>();
    if (v < 0 || v > 2000) {
      error_out = "smart_queue_target_mib must be between 0 and 2000";
      return false;
    }
    next_out.target_speed_mib = v;
  }
  if (patch.contains("smart_queue_reset_peak") && patch["smart_queue_reset_peak"].is_boolean()) {
    reset_peak_out = patch["smart_queue_reset_peak"].get<bool>();
  }
  return true;
}

void SmartQueueScheduler::apply_settings(const SmartQueueSettings& next, bool reset_peak,
                                         Clock::time_point now) {
  settings_ = next;
  current_slots_ = std::clamp(current_slots_, settings_.min_active, settings_.max_active);
  last_slot_change_ = now;
  probe_active_ = false;
  saturated_ = false;
  channel_loaded_ = false;
  saturated_until_ = Clock::time_point{};
  if (reset_peak) {
    peak_total_dl_bps_ = 0.0;
    persisted_peak_bps_ = 0.0;
  }
}

void SmartQueueScheduler::erase_torrent(const std::string& id) {
  dl_runtime_.erase(id);
}

std::int64_t SmartQueueScheduler::auto_target_bps() const {
  if (settings_.target_speed_mib > 0) {
    return static_cast<std::int64_t>(settings_.target_speed_mib) * 1024LL * 1024LL;
  }
  return static_cast<std::int64_t>(std::max(5.0 * 1024.0 * 1024.0, peak_total_dl_bps_ * 0.78));
}

double SmartQueueScheduler::compute_score(const TorrentRow& row, Clock::time_point now,
                                          std::int64_t now_unix) const {
  if (settings_.strategy == "fifo_fav") {
    const double fav_boost = row.favorite ? 1.0e12 : 0.0;
    return fav_boost - static_cast<double>(row.added_at);
  }

  double score = row.favorite ? 10000.0 : 0.0;
  const std::int64_t left_b =
      row.bytes_left > 0
          ? row.bytes_left
          : static_cast<std::int64_t>(std::max(0.0, 1.0 - row.progress) *
                                      static_cast<double>(row.size));
  const double left_mib = std::max(0.1, static_cast<double>(left_b) / (1024.0 * 1024.0));
  const double wait_hours =
      (row.added_at > 0 && now_unix > row.added_at)
          ? std::min(720.0, static_cast<double>(now_unix - row.added_at) / 3600.0)
          : 0.0;

  if (settings_.strategy == "srpt") {
    score += 800.0 / (1.0 + std::log2(1.0 + left_mib / 32.0));
    if (row.progress >= 0.60) score += 180.0 * row.progress * row.progress;
    score += std::min(80.0, wait_hours * 3.0);
  } else {
    score += 400.0 / (1.0 + std::log2(1.0 + left_mib / 64.0));
    if (row.progress >= 0.70) score += 120.0 * row.progress * row.progress;
    score += std::min(180.0, wait_hours * 12.0);
  }

  if (row.status == "downloading") {
    const double slow_bps = static_cast<double>(settings_.slow_threshold_kib) * 1024.0;
    auto it = dl_runtime_.find(row.id);
    const double ema =
        (it != dl_runtime_.end()) ? it->second.ema_dl_bps : static_cast<double>(row.dl_rate);
    const auto active_sec =
        (it != dl_runtime_.end() && it->second.was_active)
            ? std::chrono::duration_cast<std::chrono::seconds>(now - it->second.active_since)
                  .count()
            : 0;
    const double sticky = (settings_.strategy == "srpt") ? 45.0 : 65.0;
    if (active_sec < 60 || ema >= slow_bps) {
      score += sticky;
    } else if (active_sec >= 90 && slow_bps > 0.0 && ema < slow_bps * 0.5) {
      score -= 40.0;
    }
  }
  return score;
}

SmartQueueScheduler::Decision SmartQueueScheduler::evaluate(
    const std::unordered_map<std::string, TorrentRow>& rows, Clock::time_point now,
    std::int64_t now_unix, bool force_now) {
  Decision dec;
  dec.active_downloads = current_slots_;

  double total_dl = 0.0;
  int active_dl = 0;
  int queued_dl = 0;
  int fast_active_dl = 0;
  const double slow_bps = static_cast<double>(settings_.slow_threshold_kib) * 1024.0;

  for (const auto& [id, row] : rows) {
    if (row.status == "downloading") {
      ++active_dl;
      total_dl += static_cast<double>(row.dl_rate);
      auto& dr = dl_runtime_[id];
      if (!dr.was_active) {
        dr.was_active = true;
        dr.active_since = now;
        dr.ema_dl_bps = static_cast<double>(row.dl_rate);
      } else {
        dr.ema_dl_bps = 0.75 * dr.ema_dl_bps + 0.25 * static_cast<double>(row.dl_rate);
      }
      if (static_cast<double>(row.dl_rate) >= slow_bps || dr.ema_dl_bps >= slow_bps) {
        ++fast_active_dl;
      }
    } else {
      if (row.status == "queued") ++queued_dl;
      if (auto it = dl_runtime_.find(id); it != dl_runtime_.end()) {
        it->second.was_active = false;
        it->second.ema_dl_bps = 0.0;
      }
    }
  }

  if (active_dl > 0) {
    ema_total_dl_bps_ =
        (ema_total_dl_bps_ <= 0.0) ? total_dl : (0.75 * ema_total_dl_bps_ + 0.25 * total_dl);
    if (ema_total_dl_bps_ > peak_total_dl_bps_) {
      peak_total_dl_bps_ = ema_total_dl_bps_;
    }
    if (peak_total_dl_bps_ >= persisted_peak_bps_ * 1.10 &&
        peak_total_dl_bps_ >= persisted_peak_bps_ + (2.0 * 1024.0 * 1024.0) &&
        std::chrono::duration_cast<std::chrono::seconds>(now - last_peak_persist_).count() >= 60) {
      persisted_peak_bps_ = peak_total_dl_bps_;
      last_peak_persist_ = now;
      dec.peak_needs_persist = true;
      dec.state_dirty = true;
    }
  } else {
    ema_total_dl_bps_ *= 0.75;
  }

  const double target_bps = static_cast<double>(auto_target_bps());
  channel_loaded_ =
      settings_.enabled && active_dl > 0 && (saturated_ || ema_total_dl_bps_ >= target_bps * 0.90);

  if (!settings_.enabled) return dec;
  if (!force_now &&
      std::chrono::duration_cast<std::chrono::seconds>(now - last_eval_).count() < 15) {
    return dec;
  }
  last_eval_ = now;

  if (!force_now && settings_.max_active > settings_.min_active) {
    const auto since_change =
        std::chrono::duration_cast<std::chrono::seconds>(now - last_slot_change_).count();
    const auto since_scale_up =
        std::chrono::duration_cast<std::chrono::seconds>(now - last_scale_up_).count();

    if (saturated_ &&
        (now >= saturated_until_ || ema_total_dl_bps_ < probe_base_ema_bps_ * 0.72)) {
      saturated_ = false;
      saturated_until_ = Clock::time_point{};
      dec.state_dirty = true;
    }

    bool handled_by_probe = false;
    if (probe_active_) {
      const auto probe_age =
          std::chrono::duration_cast<std::chrono::seconds>(now - probe_started_at_).count();
      if (probe_age >= 25) {
        probe_active_ = false;
        const double min_gain_bps = std::max(512.0 * 1024.0, probe_base_ema_bps_ * 0.07);
        if (ema_total_dl_bps_ >= probe_base_ema_bps_ + min_gain_bps) {
          // Real throughput gain confirmed; keep expanded slot
        } else if (probe_base_ema_bps_ >= 3.0 * 1024.0 * 1024.0 &&
                   current_slots_ > settings_.min_active) {
          --current_slots_;
          last_slot_change_ = now;
          saturated_ = true;
          saturated_until_ = now + std::chrono::seconds(90);
          dec.slots_changed = true;
          dec.state_dirty = true;
          handled_by_probe = true;
          std::ostringstream oss;
          oss << "saturation detected at " << std::fixed << std::setprecision(1)
              << (ema_total_dl_bps_ / (1024.0 * 1024.0)) << " MiB/s (base "
              << (probe_base_ema_bps_ / (1024.0 * 1024.0))
              << " MiB/s, gain < 7%) -> rollback, cooldown 90s";
          dec.slot_change_reason = oss.str();
        }
      } else {
        handled_by_probe = true;
      }
    }

    if (!handled_by_probe) {
      if (queued_dl > 0 && current_slots_ < settings_.max_active && !saturated_ &&
          ema_total_dl_bps_ < target_bps && since_change >= 15) {
        probe_active_ = true;
        probe_base_ema_bps_ = ema_total_dl_bps_;
        probe_started_at_ = now;
        ++current_slots_;
        last_slot_change_ = now;
        last_scale_up_ = now;
        dec.slots_changed = true;
        dec.state_dirty = true;
        dec.slot_change_reason = "probe scale-up";
      } else if (current_slots_ > settings_.min_active && since_scale_up >= 45 &&
                 since_change >= 20 &&
                 ((queued_dl == 0 && active_dl < current_slots_) ||
                  (ema_total_dl_bps_ >= target_bps * 0.92 &&
                   fast_active_dl >= settings_.min_active))) {
        --current_slots_;
        last_slot_change_ = now;
        dec.slots_changed = true;
        dec.state_dirty = true;
        dec.slot_change_reason = "channel loaded -> trim";
      }
    }
  }
  dec.active_downloads = current_slots_;

  struct Candidate {
    std::string id;
    double score = 0.0;
    std::int64_t added_at = 0;
    int current_pos = -1;
  };
  std::vector<Candidate> cands;
  cands.reserve(static_cast<std::size_t>(active_dl + queued_dl));
  for (const auto& [id, row] : rows) {
    if (row.status != "downloading" && row.status != "queued") continue;
    cands.push_back(Candidate{id, compute_score(row, now, now_unix), row.added_at, row.queue_pos});
  }
  if (cands.size() <= 1) return dec;

  std::sort(cands.begin(), cands.end(), [](const Candidate& a, const Candidate& b) {
    if (std::abs(a.score - b.score) > 1e-6) return a.score > b.score;
    if (a.added_at != b.added_at) return a.added_at < b.added_at;
    return a.id < b.id;
  });

  bool diff = false;
  dec.ordered_ids.reserve(cands.size());
  for (std::size_t i = 0; i < cands.size(); ++i) {
    if (cands[i].current_pos != static_cast<int>(i)) diff = true;
    dec.ordered_ids.push_back(std::move(cands[i].id));
  }
  dec.should_reorder = diff;
  return dec;
}

} // namespace ltseed
