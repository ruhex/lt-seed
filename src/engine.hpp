#pragma once

#include "client_profiles.hpp"
#include "config.hpp"
#include "idle_cache_evictor.hpp"
#include "settings_store.hpp"
#include "smart_queue.hpp"
#include "telemetry.hpp"
#include "torrent_types.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <libtorrent/session.hpp>
#include <libtorrent/torrent_handle.hpp>
#include <nlohmann/json.hpp>

namespace ltseed {

// Application-layer coordinator that owns libtorrent::session and delegates
// settings persistence, smart queue scheduling, and Page Cache eviction to
// focused single-responsibility collaborators.
class TorrentEngine {
public:
  explicit TorrentEngine(DaemonConfig config);
  ~TorrentEngine();

  TorrentEngine(const TorrentEngine&) = delete;
  TorrentEngine& operator=(const TorrentEngine&) = delete;

  void start();
  void shutdown();

  // 1-second tick: drains alerts, runs periodic eviction/scheduling/resume, returns WS delta JSON.
  nlohmann::json tick();
  nlohmann::json full_snapshot_json() const;

  struct TorrentQueryFilter {
    std::string status; // optional: seeding|downloading|paused|queued|checking
    std::optional<bool> favorite;
    std::string query; // case-insensitive substring on name / trackerHost
    std::optional<double> min_ratio;
    std::optional<double> max_ratio;
  };
  nlohmann::json stats_json() const;
  nlohmann::json torrents_json(const TorrentQueryFilter& filter) const;
  std::optional<nlohmann::json> torrent_json(std::string_view hex_id) const;

  // Runtime settings API.
  nlohmann::json settings_json() const;
  bool set_upload_multiplier(double mult, std::string& error_out);
  double upload_multiplier() const;
  void set_block_tracker_stats(bool blocked);
  bool block_tracker_stats() const;
  void set_add_torrents_paused(bool paused);
  bool add_torrents_paused() const;
  bool set_client_profile(std::string_view profile_id,
                          const std::optional<std::string>& custom_fingerprint,
                          const std::optional<std::string>& custom_user_agent,
                          const std::optional<std::string>& custom_handshake_version,
                          std::string& error_out);
  bool update_network_settings(const nlohmann::json& patch, std::string& error_out);
  bool update_smart_queue_settings(const nlohmann::json& patch, std::string& error_out);
  bool set_idle_cache_evict_min(int minutes, std::string& error_out);
  std::size_t evict_idle_cache_now();

  struct ListenStatus {
    std::uint16_t port = 0;
    bool ipv4_listening = false;
    bool ipv6_listening = false;
  };
  ListenStatus listen_status() const;

  // Torrent management API.
  bool add_magnet(std::string_view uri, std::string_view save_path, std::string& error_out);
  bool add_torrent_buffer(std::string_view raw_bytes, std::string_view save_path,
                          std::string& error_out);
  std::size_t bulk_action(std::string_view action, const std::vector<std::string>& ids,
                          bool delete_files);
  bool set_favorite(std::string_view hex_id, bool favorite);
  std::optional<TorrentFilesInfo> get_torrent_files(std::string_view hex_id) const;

private:
  static void apply_network_to_pack(const NetworkSettings& net, lt::settings_pack& pack);
  void apply_smart_queue_to_pack_locked(lt::settings_pack& pack) const;
  void run_smart_queue_scheduler(bool force_now);
  void apply_pex_flag_to_torrents(bool enable_pex);
  void remember_torrent_meta(const lt::add_torrent_params& atp);
  void attach_cached_meta_locked(TorrentRow& row) const;
  PersistedState snapshot_persisted_state_locked() const;
  void persist_settings_locked() const;

  void load_resume_files();
  void trigger_batch_resume_save(bool force_all);
  void save_resume_to_disk(const std::string& hex_id, const std::vector<char>& buf);
  void drain_alerts(std::vector<TorrentRow>& updated_rows,
                    std::vector<std::string>& removed_ids,
                    std::vector<lt::torrent_handle>& flushed_for_eviction);
  void sweep_idle_cache();
  void flush_handles_for_ids(const std::vector<std::string>& ids, bool log_manual);
  void enqueue_cache_eviction(const std::vector<lt::torrent_handle>& handles);

  nlohmann::json build_telemetry_json_locked(const SystemTelemetry& sys) const;
  static nlohmann::json row_to_json(const TorrentRow& r);
  static TorrentRow status_to_row(const std::string& hex_id, const lt::torrent_status& st);
  static std::string info_hash_hex(const lt::info_hash_t& ih);

  DaemonConfig config_;
  std::filesystem::path resume_dir_;
  SettingsStore settings_store_;

  std::unique_ptr<lt::session> session_;
  TelemetryCollector telemetry_;
  IdleCacheEvictor cache_evictor_;

  mutable std::mutex mu_;
  double upload_multiplier_ = 1.0;
  bool block_tracker_stats_ = false;
  bool add_torrents_paused_ = false;
  ClientProfile active_profile_ = default_client_profile();
  NetworkSettings network_{};
  SmartQueueScheduler smart_queue_;

  bool ipv4_listening_ = false;
  bool ipv6_listening_ = false;
  std::string boot_peer_fingerprint_;
  std::unordered_map<std::string, TorrentRow> rows_;
  std::unordered_map<std::string, lt::torrent_handle> handles_;
  std::unordered_map<std::string, std::string> post_urls_;
  std::unordered_map<std::string, std::string> tracker_hosts_;
  std::unordered_set<std::string> favorites_;
  std::vector<std::string> pending_fav_updates_;

  SystemTelemetry last_sys_telemetry_{};

  struct BroadcastTelemetryKey {
    std::int64_t up_rate = -1;
    std::int64_t dl_rate = -1;
    std::int64_t peers = -1;
    std::size_t total_torrents = 0;
    std::uint64_t ram_used_bucket = 0;
    std::uint64_t page_cache_bucket = 0;
    std::uint64_t process_rss_bucket = 0;
    std::uint64_t ssd_write_bucket = 0;
    std::uint64_t sq_peak_bucket = 0;
    bool sq_loaded = false;
    bool sq_saturated = false;
    bool initialized = false;

    bool operator==(const BroadcastTelemetryKey&) const = default;
  };
  BroadcastTelemetryKey last_sent_telemetry_{};
  bool settings_dirty_ = false;

  std::chrono::steady_clock::time_point last_resume_flush_;
  int outstanding_resume_saves_ = 0;
  bool started_ = false;
  bool stopped_ = false;
};

} // namespace ltseed
