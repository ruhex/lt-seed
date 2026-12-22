#pragma once

#include "client_profiles.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_set>
#include <vector>

namespace ltseed {

struct TorrentRow {
  std::string id;
  std::string name;
  std::string post_url;
  std::string tracker_host;
  std::int64_t size = 0;
  std::int64_t bytes_left = 0;
  std::string status = "paused"; // "seeding" | "downloading" | "queued" | "checking" | "paused"
  double progress = 0.0;
  std::int64_t up_rate = 0;
  std::int64_t dl_rate = 0;
  std::int64_t uploaded = 0;
  double ratio = 0.0;
  int peers = 0;
  int queue_pos = -1;
  std::int64_t added_at = 0;
  bool favorite = false;

  bool operator==(const TorrentRow& o) const {
    const auto p1 = static_cast<int>(progress * 1000.0 + 0.5);
    const auto p2 = static_cast<int>(o.progress * 1000.0 + 0.5);
    return id == o.id && name == o.name && post_url == o.post_url &&
           tracker_host == o.tracker_host && size == o.size && bytes_left == o.bytes_left &&
           status == o.status && p1 == p2 && up_rate == o.up_rate && dl_rate == o.dl_rate &&
           uploaded == o.uploaded && peers == o.peers && queue_pos == o.queue_pos &&
           added_at == o.added_at && favorite == o.favorite;
  }
};

inline bool is_row_idle(const TorrentRow& r) {
  return (r.status == "seeding" || r.status == "paused") && r.peers == 0 && r.up_rate == 0 &&
         r.dl_rate == 0;
}

struct NetworkSettings {
  std::uint16_t bt_port = 51413;
  std::string encryption_mode = "prefer"; // "prefer" | "allow" | "require" | "disabled"
  bool enable_utp = true;
  bool enable_dht = true;
  bool enable_pex = true;
  bool enable_lsd = false;
  bool enable_upnp = false;
};

struct SmartQueueSettings {
  bool enabled = true;               // Adaptive smart download queue ON/OFF
  std::string strategy = "balanced"; // "balanced" | "srpt" | "fifo_fav"
  int min_active = 3;                // Baseline concurrent download slots
  int max_active = 8;                // Auto-fill ceiling when active downloads are slow
  int slow_threshold_kib = 150;      // KiB/s below which libtorrent ignores torrent in slot count
  int target_speed_mib = 0;          // 0 = auto from observed peak; >0 = explicit MiB/s target
};

struct TorrentFileEntry {
  int index = 0;
  std::string rel_path;
  std::int64_t size = 0;
  std::int64_t done = 0;
  bool exists = false;
  std::filesystem::path abs_path;
};

struct TorrentFilesInfo {
  std::string id;
  std::string name;
  std::string save_path;
  std::vector<TorrentFileEntry> files;
};

struct PersistedState {
  double upload_multiplier = 1.0;
  bool block_tracker_stats = false;
  bool add_torrents_paused = false;
  ClientProfile client_profile = default_client_profile();
  NetworkSettings network{};
  SmartQueueSettings smart_queue{};
  double smart_queue_learned_peak_bps = 0.0;
  int idle_cache_evict_min = 15;
  std::unordered_set<std::string> favorites;
};

} // namespace ltseed
