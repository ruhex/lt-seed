#include "engine.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <iostream>

#include <libtorrent/add_torrent_params.hpp>
#include <libtorrent/alert_types.hpp>
#include <libtorrent/load_torrent.hpp>
#include <libtorrent/magnet_uri.hpp>
#include <libtorrent/read_resume_data.hpp>
#include <libtorrent/settings_pack.hpp>
#include <libtorrent/torrent_flags.hpp>
#include <libtorrent/torrent_status.hpp>
#include <libtorrent/version.hpp>
#include <libtorrent/write_resume_data.hpp>

#if !defined(LIBTORRENT_HAS_UPLOAD_MULTIPLIER) || !defined(LIBTORRENT_HAS_BLOCK_TRACKER_STATS)
#error "lt-seed requires libtorrent patched with patches/libtorrent-2.1.3-upload-multiplier.patch"
#endif

namespace ltseed {

namespace {

int multiplier_to_permille(double mult) {
  const double clamped = std::clamp(mult, 0.1, 100.0);
  return static_cast<int>(std::lround(clamped * 1000.0));
}

std::string extract_http_url(std::string_view text) {
  std::size_t pos = text.find("https://");
  if (pos == std::string_view::npos) pos = text.find("http://");
  if (pos == std::string_view::npos) return {};

  std::size_t end = pos;
  while (end < text.size()) {
    const unsigned char c = static_cast<unsigned char>(text[end]);
    if (c <= 0x20 || c == '"' || c == '\'' || c == '<' || c == '>' || c == ')' || c == ']') {
      break;
    }
    ++end;
  }
  std::string url(text.substr(pos, end - pos));
  while (!url.empty() && (url.back() == '.' || url.back() == ',' || url.back() == ';')) {
    url.pop_back();
  }
  const auto scheme_end = url.find("://");
  if (scheme_end == std::string::npos || scheme_end + 3 >= url.size()) return {};
  return url;
}

std::string extract_url_host(std::string_view url) {
  const auto scheme = url.find("://");
  if (scheme == std::string_view::npos) return {};
  std::string_view rest = url.substr(scheme + 3);
  const auto slash = rest.find('/');
  if (slash != std::string_view::npos) rest = rest.substr(0, slash);
  const auto colon = rest.find(':');
  if (colon != std::string_view::npos) rest = rest.substr(0, colon);
  if (rest.rfind("www.", 0) == 0) rest.remove_prefix(4);
  return std::string(rest);
}

bool is_path_within_root(const std::filesystem::path& candidate,
                         const std::filesystem::path& root) {
  auto c_it = candidate.begin();
  auto r_it = root.begin();
  for (; r_it != root.end(); ++r_it, ++c_it) {
    if (c_it == candidate.end() || *c_it != *r_it) return false;
  }
  return true;
}

bool read_file_bytes(const std::filesystem::path& p, std::vector<char>& out) {
  std::ifstream f(p, std::ios::binary | std::ios::ate);
  if (!f) return false;
  const auto sz = f.tellg();
  if (sz <= 0) return false;
  out.resize(static_cast<std::size_t>(sz));
  f.seekg(0, std::ios::beg);
  return static_cast<bool>(f.read(out.data(), sz));
}

} // namespace

TorrentEngine::TorrentEngine(DaemonConfig config)
    : config_(std::move(config)),
      resume_dir_(config_.state_dir / "resume"),
      settings_store_(config_.state_dir / "settings.json"),
      upload_multiplier_(config_.upload_multiplier),
      last_resume_flush_(std::chrono::steady_clock::now()) {
  network_.bt_port = config_.bt_port;
}

TorrentEngine::~TorrentEngine() {
  if (started_ && !stopped_) {
    shutdown();
  }
}

std::string TorrentEngine::info_hash_hex(const lt::info_hash_t& ih) {
  const lt::sha1_hash h = ih.get_best();
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(40);
  for (std::uint8_t byte : h) {
    out.push_back(kHex[(byte >> 4) & 0x0F]);
    out.push_back(kHex[byte & 0x0F]);
  }
  return out;
}

TorrentRow TorrentEngine::status_to_row(const std::string& hex_id, const lt::torrent_status& st) {
  TorrentRow r;
  r.id = hex_id;
  r.name = st.name.empty() ? hex_id : st.name;
  r.size = st.total_wanted > 0 ? st.total_wanted : st.total;
  r.bytes_left = std::max<std::int64_t>(0, st.total_wanted - st.total_wanted_done);
  r.progress = static_cast<double>(st.progress);
  r.up_rate = st.upload_payload_rate;
  r.dl_rate = st.download_payload_rate;
  r.uploaded = st.all_time_upload;
  r.ratio = (r.size > 0) ? (static_cast<double>(r.uploaded) / static_cast<double>(r.size)) : 0.0;
  r.peers = st.num_peers;
  r.queue_pos = static_cast<int>(st.queue_position);
  r.added_at = static_cast<std::int64_t>(st.added_time);

  const bool is_paused = static_cast<bool>(st.flags & lt::torrent_flags::paused);
  const bool is_auto_managed = static_cast<bool>(st.flags & lt::torrent_flags::auto_managed);
  const bool is_complete = (st.state == lt::torrent_status::seeding ||
                            st.state == lt::torrent_status::finished || st.is_seeding);

  if (is_paused && !is_auto_managed) {
    r.status = "paused";
    r.up_rate = 0;
    r.dl_rate = 0;
  } else if (st.state == lt::torrent_status::checking_files ||
             st.state == lt::torrent_status::checking_resume_data) {
    r.status = "checking";
  } else if (is_complete) {
    r.status = is_paused ? "paused" : "seeding";
    if (is_paused) {
      r.up_rate = 0;
      r.dl_rate = 0;
    }
  } else if (is_paused && is_auto_managed) {
    r.status = "queued";
    r.up_rate = 0;
    r.dl_rate = 0;
  } else {
    r.status = "downloading";
  }
  return r;
}

nlohmann::json TorrentEngine::row_to_json(const TorrentRow& r) {
  return nlohmann::json{
      {"id", r.id},
      {"name", r.name},
      {"postUrl", r.post_url},
      {"trackerHost", r.tracker_host},
      {"size", r.size},
      {"status", r.status},
      {"progress", std::round(r.progress * 10000.0) / 10000.0},
      {"upRate", r.up_rate},
      {"dlRate", r.dl_rate},
      {"uploaded", r.uploaded},
      {"ratio", std::round(r.ratio * 100.0) / 100.0},
      {"peers", r.peers},
      {"queuePos", r.queue_pos},
      {"addedAt", r.added_at},
      {"favorite", r.favorite},
  };
}

void TorrentEngine::remember_torrent_meta(const lt::add_torrent_params& atp) {
  lt::info_hash_t ih = atp.info_hashes;
  if (!ih.has_v1() && !ih.has_v2() && atp.ti) ih = atp.ti->info_hashes();
  if (!ih.has_v1() && !ih.has_v2()) return;

  const std::string id = info_hash_hex(ih);
  std::string post_url = extract_http_url(atp.comment);
  if (post_url.empty()) post_url = extract_http_url(atp.created_by);
  std::string host = post_url.empty() ? std::string{} : extract_url_host(post_url);
  if (host.empty() && !atp.trackers.empty()) host = extract_url_host(atp.trackers.front());

  std::lock_guard<std::mutex> lock(mu_);
  if (!post_url.empty()) post_urls_[id] = std::move(post_url);
  if (!host.empty()) tracker_hosts_[id] = std::move(host);
}

void TorrentEngine::attach_cached_meta_locked(TorrentRow& row) const {
  if (auto it = post_urls_.find(row.id); it != post_urls_.end()) row.post_url = it->second;
  if (auto it = tracker_hosts_.find(row.id); it != tracker_hosts_.end()) {
    row.tracker_host = it->second;
  }
  row.favorite = (favorites_.find(row.id) != favorites_.end());
}

PersistedState TorrentEngine::snapshot_persisted_state_locked() const {
  PersistedState st;
  st.upload_multiplier = upload_multiplier_;
  st.block_tracker_stats = block_tracker_stats_;
  st.add_torrents_paused = add_torrents_paused_;
  st.client_profile = active_profile_;
  st.network = network_;
  st.smart_queue = smart_queue_.settings();
  st.smart_queue_learned_peak_bps = smart_queue_.peak_dl_bps();
  st.idle_cache_evict_min = cache_evictor_.timeout_min();
  st.favorites = favorites_;
  return st;
}

void TorrentEngine::persist_settings_locked() const {
  settings_store_.save(snapshot_persisted_state_locked());
}

void TorrentEngine::apply_network_to_pack(const NetworkSettings& net, lt::settings_pack& pack) {
  pack.set_str(lt::settings_pack::listen_interfaces,
               "0.0.0.0:" + std::to_string(net.bt_port) + ",[::]:" +
                   std::to_string(net.bt_port));
  pack.set_bool(lt::settings_pack::enable_incoming_utp, net.enable_utp);
  pack.set_bool(lt::settings_pack::enable_outgoing_utp, net.enable_utp);
  pack.set_bool(lt::settings_pack::enable_dht, net.enable_dht);
  pack.set_bool(lt::settings_pack::enable_lsd, net.enable_lsd);
  pack.set_bool(lt::settings_pack::enable_upnp, net.enable_upnp);
  pack.set_bool(lt::settings_pack::enable_natpmp, net.enable_upnp);

  if (net.encryption_mode == "require") {
    pack.set_int(lt::settings_pack::in_enc_policy, lt::settings_pack::pe_forced);
    pack.set_int(lt::settings_pack::out_enc_policy, lt::settings_pack::pe_forced);
    pack.set_int(lt::settings_pack::allowed_enc_level, lt::settings_pack::pe_rc4);
    pack.set_bool(lt::settings_pack::prefer_rc4, true);
  } else if (net.encryption_mode == "allow") {
    pack.set_int(lt::settings_pack::in_enc_policy, lt::settings_pack::pe_enabled);
    pack.set_int(lt::settings_pack::out_enc_policy, lt::settings_pack::pe_disabled);
    pack.set_int(lt::settings_pack::allowed_enc_level, lt::settings_pack::pe_both);
    pack.set_bool(lt::settings_pack::prefer_rc4, false);
  } else if (net.encryption_mode == "disabled") {
    pack.set_int(lt::settings_pack::in_enc_policy, lt::settings_pack::pe_disabled);
    pack.set_int(lt::settings_pack::out_enc_policy, lt::settings_pack::pe_disabled);
    pack.set_int(lt::settings_pack::allowed_enc_level, lt::settings_pack::pe_plaintext);
    pack.set_bool(lt::settings_pack::prefer_rc4, false);
  } else {
    pack.set_int(lt::settings_pack::in_enc_policy, lt::settings_pack::pe_enabled);
    pack.set_int(lt::settings_pack::out_enc_policy, lt::settings_pack::pe_enabled);
    pack.set_int(lt::settings_pack::allowed_enc_level, lt::settings_pack::pe_both);
    pack.set_bool(lt::settings_pack::prefer_rc4, true);
  }
}

void TorrentEngine::apply_smart_queue_to_pack_locked(lt::settings_pack& pack) const {
  const auto& sq = smart_queue_.settings();
  if (sq.enabled) {
    pack.set_int(lt::settings_pack::active_downloads, smart_queue_.current_slots());
    pack.set_bool(lt::settings_pack::dont_count_slow_torrents, sq.slow_threshold_kib > 0);
    pack.set_int(lt::settings_pack::inactive_down_rate, sq.slow_threshold_kib * 1024);
    pack.set_int(lt::settings_pack::auto_manage_interval, 10);
  } else {
    pack.set_int(lt::settings_pack::active_downloads, config_.active_downloads);
    pack.set_bool(lt::settings_pack::dont_count_slow_torrents, true);
    pack.set_int(lt::settings_pack::inactive_down_rate, 2048);
    pack.set_int(lt::settings_pack::auto_manage_interval, 30);
  }
}

void TorrentEngine::apply_pex_flag_to_torrents(bool enable_pex) {
  std::vector<lt::torrent_handle> targets;
  {
    std::lock_guard<std::mutex> lock(mu_);
    targets.reserve(handles_.size());
    for (const auto& [id, h] : handles_) {
      if (h.is_valid()) targets.push_back(h);
    }
  }
  for (const auto& h : targets) {
    if (enable_pex) h.unset_flags(lt::torrent_flags::disable_pex);
    else h.set_flags(lt::torrent_flags::disable_pex);
  }
}

void TorrentEngine::start() {
  std::filesystem::create_directories(config_.save_path);
  std::filesystem::create_directories(resume_dir_);

  const auto now = std::chrono::steady_clock::now();
  const PersistedState loaded = settings_store_.load(config_);
  {
    std::lock_guard<std::mutex> lock(mu_);
    upload_multiplier_ = loaded.upload_multiplier;
    block_tracker_stats_ = loaded.block_tracker_stats;
    add_torrents_paused_ = loaded.add_torrents_paused;
    active_profile_ = loaded.client_profile;
    network_ = loaded.network;
    favorites_ = loaded.favorites;
    smart_queue_.configure(loaded.smart_queue, loaded.smart_queue_learned_peak_bps, now);
    cache_evictor_.start(loaded.idle_cache_evict_min);
    if (!settings_store_.exists()) {
      persist_settings_locked();
    }
  }

  lt::settings_pack pack;
  pack.set_bool(lt::settings_pack::anonymous_mode, false);
  pack.set_str(lt::settings_pack::peer_fingerprint, active_profile_.peer_fingerprint);
  pack.set_str(lt::settings_pack::user_agent, active_profile_.user_agent);
  pack.set_str(lt::settings_pack::handshake_client_version,
               active_profile_.handshake_client_version);
  boot_peer_fingerprint_ = active_profile_.peer_fingerprint;

  apply_network_to_pack(network_, pack);

  pack.set_int(lt::settings_pack::alert_mask,
               lt::alert_category::status | lt::alert_category::storage |
                   lt::alert_category::error);
  pack.set_int(lt::settings_pack::alert_queue_size, 10000);

  pack.set_int(lt::settings_pack::aio_threads, config_.aio_threads);
  pack.set_int(lt::settings_pack::hashing_threads, config_.hashing_threads);
  pack.set_int(lt::settings_pack::connections_limit, config_.connections_limit);
  pack.set_int(lt::settings_pack::active_seeds, config_.active_seeds);
  {
    std::lock_guard<std::mutex> lock(mu_);
    apply_smart_queue_to_pack_locked(pack);
  }
  pack.set_int(lt::settings_pack::active_limit,
               config_.active_seeds + config_.active_downloads + 500);
  pack.set_int(lt::settings_pack::file_pool_size, config_.file_pool_size);
  pack.set_int(lt::settings_pack::max_concurrent_http_announces, config_.max_http_announces);
  pack.set_int(lt::settings_pack::unchoke_slots_limit, 64);
  pack.set_int(lt::settings_pack::send_buffer_watermark, 3 * 1024 * 1024);
  pack.set_int(lt::settings_pack::send_buffer_low_watermark, 1 * 1024 * 1024);
  pack.set_int(lt::settings_pack::send_buffer_watermark_factor, 150);

  pack.set_int(lt::settings_pack::upload_multiplier_permille,
               multiplier_to_permille(upload_multiplier_));
  pack.set_bool(lt::settings_pack::block_tracker_stats, block_tracker_stats_);

  session_ = std::make_unique<lt::session>(lt::session_params(std::move(pack)));
  started_ = true;

  load_resume_files();
  session_->post_torrent_updates(lt::torrent_handle::query_name);
  last_sys_telemetry_ = telemetry_.sample();
  last_resume_flush_ = now;

  const auto& sq = smart_queue_.settings();
  std::cout << "[engine] Started libtorrent " << lt::version()
            << " (bt-port=" << network_.bt_port
            << ", aio_threads=" << config_.aio_threads
            << ", hashing_threads=" << config_.hashing_threads
            << ", client=" << active_profile_.id
            << " [" << active_profile_.peer_fingerprint << " / " << active_profile_.user_agent
            << "], enc=" << network_.encryption_mode
            << ", utp=" << (network_.enable_utp ? "on" : "off")
            << ", dht=" << (network_.enable_dht ? "on" : "off")
            << ", pex=" << (network_.enable_pex ? "on" : "off")
            << ", lsd=" << (network_.enable_lsd ? "on" : "off")
            << ", upnp=" << (network_.enable_upnp ? "on" : "off")
            << ", add_paused=" << (add_torrents_paused_ ? "on" : "off")
            << ", idle_cache_evict=" << cache_evictor_.timeout_min() << "m"
            << ", smart_queue="
            << (sq.enabled ? (sq.strategy + " " + std::to_string(sq.min_active) + ".." +
                              std::to_string(sq.max_active))
                           : "off")
            << ", upload_multiplier=" << upload_multiplier_ << "x)\n";
}

void TorrentEngine::load_resume_files() {
  std::size_t loaded = 0;
  for (const auto& entry : std::filesystem::directory_iterator(resume_dir_)) {
    if (!entry.is_regular_file() || entry.path().extension() != ".fastresume") continue;
    std::vector<char> buf;
    if (!read_file_bytes(entry.path(), buf)) continue;

    lt::error_code ec;
    lt::add_torrent_params atp = lt::read_resume_data(buf, ec);
    if (ec) {
      std::cerr << "[engine] Skipping corrupt resume file " << entry.path() << ": "
                << ec.message() << "\n";
      continue;
    }
    if (atp.save_path.empty()) atp.save_path = config_.save_path.string();
    atp.storage_mode = lt::storage_mode_sparse;
    if (!network_.enable_pex) atp.flags |= lt::torrent_flags::disable_pex;
    remember_torrent_meta(atp);
    session_->async_add_torrent(std::move(atp));
    ++loaded;
  }
  if (loaded > 0) {
    std::cout << "[engine] Queued " << loaded << " torrents from .fastresume\n";
  }
}

void TorrentEngine::save_resume_to_disk(const std::string& hex_id, const std::vector<char>& buf) {
  const auto target = resume_dir_ / (hex_id + ".fastresume");
  const auto tmp = resume_dir_ / (hex_id + ".fastresume.tmp");
  try {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    f.write(buf.data(), static_cast<std::streamsize>(buf.size()));
    f.close();
    std::filesystem::rename(tmp, target);
  } catch (const std::exception& ex) {
    std::cerr << "[engine] Failed saving " << target << ": " << ex.what() << "\n";
  }
}

void TorrentEngine::trigger_batch_resume_save(bool force_all) {
  std::vector<lt::torrent_handle> to_save;
  {
    std::lock_guard<std::mutex> lock(mu_);
    to_save.reserve(handles_.size());
    for (const auto& [id, h] : handles_) {
      if (h.is_valid()) to_save.push_back(h);
    }
  }
  int queued = 0;
  const auto flags = lt::torrent_handle::save_info_dict |
                     (force_all ? lt::resume_data_flags_t{} : lt::torrent_handle::only_if_modified);
  for (const auto& h : to_save) {
    if (!force_all && !h.need_save_resume_data()) continue;
    h.save_resume_data(flags);
    ++queued;
  }
  outstanding_resume_saves_ += queued;
  if (queued > 0) {
    std::cout << "[engine] Requested batch .fastresume save for " << queued << " torrent(s)\n";
  }
}

void TorrentEngine::drain_alerts(std::vector<TorrentRow>& updated_rows,
                                 std::vector<std::string>& removed_ids,
                                 std::vector<lt::torrent_handle>& flushed_for_eviction) {
  std::vector<lt::alert*> alerts;
  session_->pop_alerts(&alerts);

  const auto now = std::chrono::steady_clock::now();
  std::lock_guard<std::mutex> lock(mu_);

  for (lt::alert* a : alerts) {
    if (auto* su = lt::alert_cast<lt::state_update_alert>(a)) {
      for (const lt::torrent_status& st : su->status) {
        const std::string id = info_hash_hex(st.info_hashes);
        TorrentRow row = status_to_row(id, st);
        attach_cached_meta_locked(row);
        if (st.handle.is_valid()) handles_[id] = st.handle;
        cache_evictor_.note_row_state(id, row, now);
        auto it = rows_.find(id);
        if (it == rows_.end() || !(it->second == row)) {
          rows_[id] = row;
          updated_rows.push_back(std::move(row));
        }
      }
    } else if (auto* added = lt::alert_cast<lt::add_torrent_alert>(a)) {
      if (added->error) {
        std::cerr << "[engine] Failed adding torrent: " << added->error.message() << "\n";
        continue;
      }
      const lt::torrent_handle h = added->handle;
      if (!h.is_valid()) continue;
      const lt::torrent_status st = h.status(lt::torrent_handle::query_name);
      const std::string id = info_hash_hex(st.info_hashes);
      handles_[id] = h;
      TorrentRow row = status_to_row(id, st);
      attach_cached_meta_locked(row);
      cache_evictor_.note_active(id, now);
      rows_[id] = row;
      updated_rows.push_back(std::move(row));
      std::error_code f_ec;
      if (!std::filesystem::exists(resume_dir_ / (id + ".fastresume"), f_ec)) {
        h.save_resume_data(lt::torrent_handle::save_info_dict);
        ++outstanding_resume_saves_;
      }
    } else if (auto* mr = lt::alert_cast<lt::metadata_received_alert>(a)) {
      if (mr->handle.is_valid()) {
        mr->handle.save_resume_data(lt::torrent_handle::save_info_dict);
        ++outstanding_resume_saves_;
      }
    } else if (auto* fin = lt::alert_cast<lt::torrent_finished_alert>(a)) {
      if (fin->handle.is_valid()) {
        cache_evictor_.note_active(info_hash_hex(fin->handle.info_hashes()), now);
        fin->handle.save_resume_data(lt::torrent_handle::save_info_dict |
                                     lt::torrent_handle::only_if_modified);
        ++outstanding_resume_saves_;
      }
    } else if (auto* cf = lt::alert_cast<lt::cache_flushed_alert>(a)) {
      if (!cf->handle.is_valid()) continue;
      const std::string id = info_hash_hex(cf->handle.info_hashes());
      auto rit = rows_.find(id);
      const TorrentRow* row_ptr = (rit != rows_.end()) ? &rit->second : nullptr;
      if (cache_evictor_.mark_cache_flushed(id, row_ptr)) {
        flushed_for_eviction.push_back(cf->handle);
      }
    } else if (auto* rem = lt::alert_cast<lt::torrent_removed_alert>(a)) {
      const std::string id = info_hash_hex(rem->info_hashes);
      rows_.erase(id);
      handles_.erase(id);
      post_urls_.erase(id);
      tracker_hosts_.erase(id);
      cache_evictor_.erase(id);
      smart_queue_.erase_torrent(id);
      if (favorites_.erase(id) > 0) persist_settings_locked();
      removed_ids.push_back(id);
      std::error_code ec;
      std::filesystem::remove(resume_dir_ / (id + ".fastresume"), ec);
    } else if (auto* rd = lt::alert_cast<lt::save_resume_data_alert>(a)) {
      save_resume_to_disk(info_hash_hex(rd->handle.info_hashes()),
                          lt::write_resume_data_buf(rd->params));
      if (outstanding_resume_saves_ > 0) --outstanding_resume_saves_;
    } else if (lt::alert_cast<lt::save_resume_data_failed_alert>(a)) {
      if (outstanding_resume_saves_ > 0) --outstanding_resume_saves_;
    } else if (auto* ls = lt::alert_cast<lt::listen_succeeded_alert>(a)) {
      if (ls->address.is_v4()) ipv4_listening_ = true;
      else if (ls->address.is_v6()) ipv6_listening_ = true;
    } else if (auto* lf = lt::alert_cast<lt::listen_failed_alert>(a)) {
      if (lf->address.is_v4()) ipv4_listening_ = false;
      else if (lf->address.is_v6()) ipv6_listening_ = false;
    }
  }

  if (!pending_fav_updates_.empty()) {
    for (const auto& id : pending_fav_updates_) {
      auto rit = rows_.find(id);
      if (rit == rows_.end()) continue;
      const bool already = std::any_of(updated_rows.begin(), updated_rows.end(),
                                       [&](const TorrentRow& r) { return r.id == id; });
      if (!already) updated_rows.push_back(rit->second);
    }
    pending_fav_updates_.clear();
  }
}

nlohmann::json TorrentEngine::build_telemetry_json_locked(const SystemTelemetry& sys) const {
  std::int64_t total_up_rate = 0, total_dl_rate = 0, total_peers = 0;
  for (const auto& [id, r] : rows_) {
    total_up_rate += r.up_rate;
    total_dl_rate += r.dl_rate;
    total_peers += r.peers;
  }
  const auto& sq = smart_queue_.settings();
  return nlohmann::json{
      {"upRate", total_up_rate},
      {"dlRate", total_dl_rate},
      {"ramUsedBytes", sys.ram_used_bytes},
      {"ramTotalBytes", sys.ram_total_bytes},
      {"pageCacheBytes", sys.page_cache_bytes},
      {"processRssBytes", sys.process_rss_bytes},
      {"ssdWriteBps", sys.ssd_write_bps},
      {"peers", total_peers},
      {"uploadMultiplier", upload_multiplier_},
      {"blockTrackerStats", block_tracker_stats_},
      {"smartQueueEnabled", sq.enabled},
      {"smartQueueStrategy", sq.strategy},
      {"smartQueueSlots", smart_queue_.current_slots()},
      {"smartQueueMin", sq.min_active},
      {"smartQueueMax", sq.max_active},
      {"smartQueueSaturated", smart_queue_.saturated()},
      {"smartQueueLoaded", smart_queue_.channel_loaded()},
      {"smartQueuePeakBps", static_cast<std::int64_t>(smart_queue_.peak_dl_bps())},
      {"clientProfile", active_profile_.id},
      {"clientLabel", active_profile_.label},
      {"peerFingerprint", active_profile_.peer_fingerprint},
      {"userAgent", active_profile_.user_agent},
      {"handshakeClientVersion", active_profile_.handshake_client_version},
      {"peerIdRestartRequired",
       !rows_.empty() && active_profile_.peer_fingerprint != boot_peer_fingerprint_},
      {"libtorrentVersion", lt::version()},
      {"totalTorrents", rows_.size()},
  };
}

nlohmann::json TorrentEngine::tick() {
  if (!session_ || stopped_) return nlohmann::json{};

  session_->post_torrent_updates(lt::torrent_handle::query_name);

  std::vector<TorrentRow> updated_rows;
  std::vector<std::string> removed_ids;
  std::vector<lt::torrent_handle> flushed_for_eviction;
  drain_alerts(updated_rows, removed_ids, flushed_for_eviction);

  if (!flushed_for_eviction.empty()) enqueue_cache_eviction(flushed_for_eviction);
  sweep_idle_cache();
  run_smart_queue_scheduler(false);

  const auto now = std::chrono::steady_clock::now();
  if (std::chrono::duration_cast<std::chrono::seconds>(now - last_resume_flush_).count() >=
      config_.resume_interval_sec) {
    trigger_batch_resume_save(false);
    last_resume_flush_ = now;
  }

  const SystemTelemetry sys = telemetry_.sample();

  std::lock_guard<std::mutex> lock(mu_);
  last_sys_telemetry_ = sys;

  std::int64_t total_up_rate = 0, total_dl_rate = 0, total_peers = 0;
  for (const auto& [id, r] : rows_) {
    total_up_rate += r.up_rate;
    total_dl_rate += r.dl_rate;
    total_peers += r.peers;
  }

  constexpr std::uint64_t kRamBucket = 16ULL * 1024 * 1024;
  constexpr std::uint64_t kRssBucket = 4ULL * 1024 * 1024;
  constexpr std::uint64_t kDiskBucket = 16ULL * 1024;
  constexpr std::uint64_t kPeakBucket = 2ULL * 1024 * 1024;
  BroadcastTelemetryKey cur_key{
      total_up_rate,
      total_dl_rate,
      total_peers,
      rows_.size(),
      sys.ram_used_bytes / kRamBucket,
      sys.page_cache_bytes / kRamBucket,
      sys.process_rss_bytes / kRssBucket,
      sys.ssd_write_bps / kDiskBucket,
      static_cast<std::uint64_t>(std::max(0.0, smart_queue_.peak_dl_bps())) / kPeakBucket,
      smart_queue_.channel_loaded(),
      smart_queue_.saturated(),
      true,
  };

  const bool telemetry_changed =
      !last_sent_telemetry_.initialized || !(cur_key == last_sent_telemetry_);
  const bool send_settings = settings_dirty_;

  if (updated_rows.empty() && removed_ids.empty() && !telemetry_changed && !send_settings) {
    return nlohmann::json{};
  }

  nlohmann::json msg{{"type", "delta"}};
  if (telemetry_changed || send_settings) {
    const auto& sq = smart_queue_.settings();
    nlohmann::json tel{
        {"upRate", total_up_rate},
        {"dlRate", total_dl_rate},
        {"ramUsedBytes", sys.ram_used_bytes},
        {"ramTotalBytes", sys.ram_total_bytes},
        {"pageCacheBytes", sys.page_cache_bytes},
        {"processRssBytes", sys.process_rss_bytes},
        {"ssdWriteBps", sys.ssd_write_bps},
        {"peers", total_peers},
        {"totalTorrents", rows_.size()},
        {"smartQueueEnabled", sq.enabled},
        {"smartQueueStrategy", sq.strategy},
        {"smartQueueSlots", smart_queue_.current_slots()},
        {"smartQueueMin", sq.min_active},
        {"smartQueueMax", sq.max_active},
        {"smartQueueLoaded", smart_queue_.channel_loaded()},
        {"smartQueueSaturated", smart_queue_.saturated()},
        {"smartQueuePeakBps", static_cast<std::int64_t>(smart_queue_.peak_dl_bps())},
    };
    if (send_settings) {
      tel["uploadMultiplier"] = upload_multiplier_;
      tel["blockTrackerStats"] = block_tracker_stats_;
      tel["clientProfile"] = active_profile_.id;
      tel["clientLabel"] = active_profile_.label;
      tel["peerFingerprint"] = active_profile_.peer_fingerprint;
      tel["userAgent"] = active_profile_.user_agent;
      tel["handshakeClientVersion"] = active_profile_.handshake_client_version;
      tel["peerIdRestartRequired"] =
          !rows_.empty() && active_profile_.peer_fingerprint != boot_peer_fingerprint_;
      settings_dirty_ = false;
    }
    msg["telemetry"] = std::move(tel);
    last_sent_telemetry_ = cur_key;
  }

  if (!updated_rows.empty()) {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& r : updated_rows) arr.push_back(row_to_json(r));
    msg["updated"] = std::move(arr);
  }
  if (!removed_ids.empty()) msg["removed"] = std::move(removed_ids);
  return msg;
}

nlohmann::json TorrentEngine::full_snapshot_json() const {
  std::lock_guard<std::mutex> lock(mu_);
  nlohmann::json arr = nlohmann::json::array();
  for (const auto& [id, r] : rows_) arr.push_back(row_to_json(r));
  return nlohmann::json{
      {"type", "snapshot"},
      {"telemetry", build_telemetry_json_locked(last_sys_telemetry_)},
      {"torrents", std::move(arr)},
  };
}

nlohmann::json TorrentEngine::stats_json() const {
  std::lock_guard<std::mutex> lock(mu_);
  std::size_t seeding = 0, downloading = 0, paused = 0, queued = 0, checking = 0, favorites = 0;
  std::int64_t total_size = 0;
  for (const auto& [id, r] : rows_) {
    total_size += r.size;
    if (r.favorite) ++favorites;
    if (r.status == "seeding") ++seeding;
    else if (r.status == "downloading") ++downloading;
    else if (r.status == "paused") ++paused;
    else if (r.status == "queued") ++queued;
    else if (r.status == "checking") ++checking;
  }
  return nlohmann::json{
      {"telemetry", build_telemetry_json_locked(last_sys_telemetry_)},
      {"counts",
       {{"total", rows_.size()},
        {"seeding", seeding},
        {"downloading", downloading},
        {"paused", paused},
        {"queued", queued},
        {"checking", checking},
        {"favorites", favorites},
        {"totalSize", total_size}}},
  };
}

nlohmann::json TorrentEngine::torrents_json(const TorrentQueryFilter& filter) const {
  auto to_lower = [](std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
    return out;
  };
  const std::string q_low = to_lower(filter.query);

  std::lock_guard<std::mutex> lock(mu_);
  nlohmann::json arr = nlohmann::json::array();
  for (const auto& [id, r] : rows_) {
    if (!filter.status.empty() && r.status != filter.status) continue;
    if (filter.favorite.has_value() && r.favorite != *filter.favorite) continue;
    if (filter.min_ratio.has_value() && r.ratio < *filter.min_ratio) continue;
    if (filter.max_ratio.has_value() && r.ratio > *filter.max_ratio) continue;
    if (!q_low.empty()) {
      const std::string name_low = to_lower(r.name);
      const std::string host_low = to_lower(r.tracker_host);
      if (name_low.find(q_low) == std::string::npos &&
          host_low.find(q_low) == std::string::npos) {
        continue;
      }
    }
    arr.push_back(row_to_json(r));
  }
  return nlohmann::json{
      {"total", rows_.size()},
      {"filtered", arr.size()},
      {"torrents", std::move(arr)},
      {"telemetry", build_telemetry_json_locked(last_sys_telemetry_)},
  };
}

std::optional<nlohmann::json> TorrentEngine::torrent_json(std::string_view hex_id) const {
  std::lock_guard<std::mutex> lock(mu_);
  const auto it = rows_.find(std::string(hex_id));
  if (it == rows_.end()) return std::nullopt;
  return row_to_json(it->second);
}

nlohmann::json TorrentEngine::settings_json() const {
  std::lock_guard<std::mutex> lock(mu_);
  nlohmann::json profiles = nlohmann::json::array();
  for (const auto& p : kBuiltinClientProfiles) {
    profiles.push_back({
        {"id", p.id},
        {"label", p.label},
        {"peer_fingerprint", p.peer_fingerprint},
        {"user_agent", p.user_agent},
        {"handshake_client_version", p.handshake_client_version},
    });
  }
  const auto& sq = smart_queue_.settings();
  return nlohmann::json{
      {"upload_multiplier", upload_multiplier_},
      {"block_tracker_stats", block_tracker_stats_},
      {"add_torrents_paused", add_torrents_paused_},
      {"client_profile", active_profile_.id},
      {"client_label", active_profile_.label},
      {"peer_fingerprint", active_profile_.peer_fingerprint},
      {"user_agent", active_profile_.user_agent},
      {"handshake_client_version", active_profile_.handshake_client_version},
      {"peer_id_restart_required",
       !rows_.empty() && active_profile_.peer_fingerprint != boot_peer_fingerprint_},
      {"available_profiles", std::move(profiles)},
      {"bt_port", network_.bt_port},
      {"encryption_mode", network_.encryption_mode},
      {"enable_utp", network_.enable_utp},
      {"enable_dht", network_.enable_dht},
      {"enable_pex", network_.enable_pex},
      {"enable_lsd", network_.enable_lsd},
      {"enable_upnp", network_.enable_upnp},
      {"idle_cache_evict_min", cache_evictor_.timeout_min()},
      {"smart_queue_enabled", sq.enabled},
      {"smart_queue_strategy", sq.strategy},
      {"smart_queue_min_active", sq.min_active},
      {"smart_queue_max_active", sq.max_active},
      {"smart_queue_slow_kib", sq.slow_threshold_kib},
      {"smart_queue_target_mib", sq.target_speed_mib},
      {"smart_queue_current_slots", smart_queue_.current_slots()},
      {"smart_queue_peak_bps", static_cast<std::int64_t>(smart_queue_.peak_dl_bps())},
      {"smart_queue_saturated", smart_queue_.saturated()},
      {"smart_queue_channel_loaded", smart_queue_.channel_loaded()},
      {"smart_queue_auto_target_bps", smart_queue_.auto_target_bps()},
      {"evicted_idle_torrents", cache_evictor_.evicted_count()},
      {"ipv4_listening", ipv4_listening_},
      {"ipv6_listening", ipv6_listening_},
      {"save_path", config_.save_path.string()},
      {"resume_interval_sec", config_.resume_interval_sec},
      {"libtorrent_version", lt::version()},
  };
}

bool TorrentEngine::update_network_settings(const nlohmann::json& patch, std::string& error_out) {
  NetworkSettings current;
  {
    std::lock_guard<std::mutex> lock(mu_);
    current = network_;
  }
  NetworkSettings next;
  bool port_changed = false, pex_changed = false;
  if (!SettingsStore::parse_network_patch(patch, current, next, port_changed, pex_changed,
                                          error_out)) {
    return false;
  }

  {
    std::lock_guard<std::mutex> lock(mu_);
    network_ = next;
    if (port_changed) {
      ipv4_listening_ = false;
      ipv6_listening_ = false;
    }
    settings_dirty_ = true;
    persist_settings_locked();
  }

  if (session_) {
    lt::settings_pack pack;
    apply_network_to_pack(next, pack);
    session_->apply_settings(std::move(pack));
    if (pex_changed) apply_pex_flag_to_torrents(next.enable_pex);
  }
  std::cout << "[engine] Network updated (port=" << next.bt_port << ", enc=" << next.encryption_mode
            << ", utp=" << (next.enable_utp ? "on" : "off")
            << ", dht=" << (next.enable_dht ? "on" : "off")
            << ", pex=" << (next.enable_pex ? "on" : "off")
            << ", lsd=" << (next.enable_lsd ? "on" : "off")
            << ", upnp=" << (next.enable_upnp ? "on" : "off") << ")\n";
  return true;
}

TorrentEngine::ListenStatus TorrentEngine::listen_status() const {
  std::lock_guard<std::mutex> lock(mu_);
  return ListenStatus{network_.bt_port, ipv4_listening_, ipv6_listening_};
}

bool TorrentEngine::update_smart_queue_settings(const nlohmann::json& patch,
                                                std::string& error_out) {
  SmartQueueSettings current;
  {
    std::lock_guard<std::mutex> lock(mu_);
    current = smart_queue_.settings();
  }
  SmartQueueSettings next;
  bool reset_peak = false;
  if (!SmartQueueScheduler::parse_patch(patch, current, next, reset_peak, error_out)) {
    return false;
  }

  lt::settings_pack pack;
  {
    std::lock_guard<std::mutex> lock(mu_);
    smart_queue_.apply_settings(next, reset_peak, std::chrono::steady_clock::now());
    settings_dirty_ = true;
    apply_smart_queue_to_pack_locked(pack);
    persist_settings_locked();
  }
  if (session_) session_->apply_settings(std::move(pack));

  std::cout << "[engine] Smart Queue " << (next.enabled ? "ENABLED" : "DISABLED")
            << " (strategy=" << next.strategy << ", slots=" << next.min_active << ".."
            << next.max_active << ", slow=" << next.slow_threshold_kib
            << " KiB/s, target=" << next.target_speed_mib << " MiB/s)\n";
  if (next.enabled) run_smart_queue_scheduler(true);
  return true;
}

void TorrentEngine::run_smart_queue_scheduler(bool force_now) {
  if (!session_ || stopped_) return;

  const auto now = std::chrono::steady_clock::now();
  const auto now_unix = std::chrono::duration_cast<std::chrono::seconds>(
                            std::chrono::system_clock::now().time_since_epoch())
                            .count();

  SmartQueueScheduler::Decision dec;
  std::vector<lt::torrent_handle> ordered_handles;
  {
    std::lock_guard<std::mutex> lock(mu_);
    dec = smart_queue_.evaluate(rows_, now, now_unix, force_now);
    if (dec.state_dirty) settings_dirty_ = true;
    if (dec.peak_needs_persist) persist_settings_locked();
    if (dec.should_reorder) {
      ordered_handles.reserve(dec.ordered_ids.size());
      for (const auto& id : dec.ordered_ids) {
        auto hit = handles_.find(id);
        if (hit != handles_.end() && hit->second.is_valid()) {
          ordered_handles.push_back(hit->second);
        }
      }
    }
  }

  if (dec.slots_changed) {
    lt::settings_pack pack;
    pack.set_int(lt::settings_pack::active_downloads, dec.active_downloads);
    session_->apply_settings(std::move(pack));
    std::cout << "[engine] Smart Queue Auto-Fill adjusted active_downloads -> "
              << dec.active_downloads << " (" << dec.slot_change_reason << ")\n";
  }

  if (ordered_handles.size() > 1) {
    for (std::size_t i = 0; i < ordered_handles.size(); ++i) {
      if (ordered_handles[i].is_valid()) {
        ordered_handles[i].queue_position_set(lt::queue_position_t{static_cast<int>(i)});
      }
    }
  }
}

bool TorrentEngine::set_idle_cache_evict_min(int minutes, std::string& error_out) {
  if (minutes < 0 || minutes > 1440) {
    error_out = "idle_cache_evict_min must be between 0 and 1440";
    return false;
  }
  {
    std::lock_guard<std::mutex> lock(mu_);
    cache_evictor_.set_timeout_min(minutes);
    persist_settings_locked();
  }
  std::cout << "[engine] Idle cache eviction timeout set to " << minutes
            << (minutes == 0 ? "m (disabled)\n" : "m\n");
  return true;
}

void TorrentEngine::flush_handles_for_ids(const std::vector<std::string>& ids, bool log_manual) {
  if (ids.empty()) return;
  std::vector<std::pair<std::string, lt::torrent_handle>> targets;
  {
    std::lock_guard<std::mutex> lock(mu_);
    targets.reserve(ids.size());
    for (const auto& id : ids) {
      auto hit = handles_.find(id);
      if (hit != handles_.end() && hit->second.is_valid()) {
        targets.emplace_back(id, hit->second);
      }
    }
  }

  std::size_t queued = 0;
  std::vector<std::string> skipped;
  for (const auto& [id, h] : targets) {
    if (h.is_valid() && h.torrent_file()) {
      h.flush_cache();
      ++queued;
    } else {
      skipped.push_back(id);
    }
  }
  cache_evictor_.clear_pending(skipped);
  if (log_manual && queued > 0) {
    std::cout << "[engine] Requested manual idle cache eviction for " << queued
              << " torrent(s)\n";
  }
}

std::size_t TorrentEngine::evict_idle_cache_now() {
  if (!session_ || stopped_) return 0;
  std::vector<std::string> ids;
  {
    std::lock_guard<std::mutex> lock(mu_);
    ids = cache_evictor_.select_all_idle_now(rows_, std::chrono::steady_clock::now());
  }
  flush_handles_for_ids(ids, true);
  return ids.size();
}

void TorrentEngine::sweep_idle_cache() {
  if (!session_ || stopped_) return;
  std::vector<std::string> ids;
  {
    std::lock_guard<std::mutex> lock(mu_);
    ids = cache_evictor_.select_due_for_sweep(rows_, std::chrono::steady_clock::now(), 16);
  }
  flush_handles_for_ids(ids, false);
}

void TorrentEngine::enqueue_cache_eviction(const std::vector<lt::torrent_handle>& handles) {
  std::vector<IdleCacheEvictor::EvictJob> jobs;
  jobs.reserve(handles.size());

  for (const auto& h : handles) {
    if (!h.is_valid()) continue;
    const auto tf = h.torrent_file();
    if (!tf) continue;

    const lt::torrent_status st =
        h.status(lt::torrent_handle::query_name | lt::torrent_handle::query_save_path);
    const std::string save_dir = st.save_path.empty() ? config_.save_path.string() : st.save_path;

    std::error_code ec;
    const std::filesystem::path root = std::filesystem::weakly_canonical(save_dir, ec);
    if (ec) continue;

    const lt::file_storage& fs = tf->layout();
    const int num_files = fs.num_files();
    IdleCacheEvictor::EvictJob job;
    job.name = st.name.empty() ? info_hash_hex(st.info_hashes) : st.name;
    job.paths.reserve(static_cast<std::size_t>(num_files));

    for (int i = 0; i < num_files; ++i) {
      const lt::file_index_t idx{i};
      if (fs.pad_file_at(idx)) continue;
      std::string rel = fs.file_path(idx);
      std::replace(rel.begin(), rel.end(), '\\', '/');
      const std::filesystem::path candidate = std::filesystem::weakly_canonical(root / rel, ec);
      if (ec || !is_path_within_root(candidate, root)) continue;
      job.paths.push_back(candidate);
    }
    if (!job.paths.empty()) jobs.push_back(std::move(job));
  }
  cache_evictor_.enqueue_jobs(std::move(jobs));
}

bool TorrentEngine::set_client_profile(
    std::string_view profile_id,
    const std::optional<std::string>& custom_fingerprint,
    const std::optional<std::string>& custom_user_agent,
    const std::optional<std::string>& custom_handshake_version,
    std::string& error_out) {
  ClientProfile next;
  if (profile_id == "custom") {
    {
      std::lock_guard<std::mutex> lock(mu_);
      next = active_profile_;
    }
    next.id = "custom";
    next.label = "Custom";
    if (custom_fingerprint) next.peer_fingerprint = *custom_fingerprint;
    if (custom_user_agent) next.user_agent = *custom_user_agent;
    if (custom_handshake_version) next.handshake_client_version = *custom_handshake_version;
  } else if (auto builtin = find_builtin_client_profile(profile_id)) {
    next = std::move(*builtin);
  } else {
    error_out = "unknown client_profile: " + std::string(profile_id);
    return false;
  }

  if (!validate_client_profile(next, error_out)) return false;

  {
    std::lock_guard<std::mutex> lock(mu_);
    active_profile_ = next;
    settings_dirty_ = true;
    persist_settings_locked();
  }
  if (session_) {
    lt::settings_pack pack;
    pack.set_bool(lt::settings_pack::anonymous_mode, false);
    pack.set_str(lt::settings_pack::peer_fingerprint, next.peer_fingerprint);
    pack.set_str(lt::settings_pack::user_agent, next.user_agent);
    pack.set_str(lt::settings_pack::handshake_client_version, next.handshake_client_version);
    session_->apply_settings(std::move(pack));
  }
  return true;
}

bool TorrentEngine::set_upload_multiplier(double mult, std::string& error_out) {
  if (!std::isfinite(mult) || mult < 0.1 || mult > 100.0) {
    error_out = "upload_multiplier must be between 0.1 and 100.0";
    return false;
  }
  const int permille = multiplier_to_permille(mult);
  {
    std::lock_guard<std::mutex> lock(mu_);
    upload_multiplier_ = static_cast<double>(permille) / 1000.0;
    settings_dirty_ = true;
    persist_settings_locked();
  }
  if (session_) {
    lt::settings_pack pack;
    pack.set_int(lt::settings_pack::upload_multiplier_permille, permille);
    session_->apply_settings(std::move(pack));
  }
  return true;
}

double TorrentEngine::upload_multiplier() const {
  std::lock_guard<std::mutex> lock(mu_);
  return upload_multiplier_;
}

void TorrentEngine::set_block_tracker_stats(bool blocked) {
  {
    std::lock_guard<std::mutex> lock(mu_);
    block_tracker_stats_ = blocked;
    settings_dirty_ = true;
    persist_settings_locked();
  }
  if (session_) {
    lt::settings_pack pack;
    pack.set_bool(lt::settings_pack::block_tracker_stats, blocked);
    session_->apply_settings(std::move(pack));
  }
}

bool TorrentEngine::block_tracker_stats() const {
  std::lock_guard<std::mutex> lock(mu_);
  return block_tracker_stats_;
}

void TorrentEngine::set_add_torrents_paused(bool paused) {
  {
    std::lock_guard<std::mutex> lock(mu_);
    add_torrents_paused_ = paused;
    settings_dirty_ = true;
    persist_settings_locked();
  }
  std::cout << "[engine] Newly added torrents mode: "
            << (paused ? "PAUSED (waiting)" : "START immediately") << "\n";
}

bool TorrentEngine::add_torrents_paused() const {
  std::lock_guard<std::mutex> lock(mu_);
  return add_torrents_paused_;
}

bool TorrentEngine::add_magnet(std::string_view uri, std::string_view save_path,
                               std::string& error_out) {
  if (!session_) {
    error_out = "session not started";
    return false;
  }
  lt::error_code ec;
  lt::add_torrent_params atp = lt::parse_magnet_uri(std::string(uri), ec);
  if (ec) {
    error_out = "invalid magnet URI: " + ec.message();
    return false;
  }
  atp.save_path = save_path.empty() ? config_.save_path.string() : std::string(save_path);
  atp.storage_mode = lt::storage_mode_sparse;
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (!network_.enable_pex) atp.flags |= lt::torrent_flags::disable_pex;
    if (add_torrents_paused_) {
      atp.flags &= ~lt::torrent_flags::auto_managed;
      atp.flags |= lt::torrent_flags::paused;
    }
  }
  remember_torrent_meta(atp);
  session_->async_add_torrent(std::move(atp));
  return true;
}

bool TorrentEngine::add_torrent_buffer(std::string_view raw_bytes, std::string_view save_path,
                                       std::string& error_out) {
  if (!session_) {
    error_out = "session not started";
    return false;
  }
  if (raw_bytes.empty()) {
    error_out = "empty torrent payload";
    return false;
  }
  lt::error_code ec;
  lt::add_torrent_params atp = lt::load_torrent_buffer(
      lt::span<char const>(raw_bytes.data(), static_cast<std::ptrdiff_t>(raw_bytes.size())), ec,
      lt::load_torrent_limits{});
  if (ec) {
    error_out = "invalid .torrent file: " + ec.message();
    return false;
  }
  atp.save_path = save_path.empty() ? config_.save_path.string() : std::string(save_path);
  atp.storage_mode = lt::storage_mode_sparse;
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (!network_.enable_pex) atp.flags |= lt::torrent_flags::disable_pex;
    if (add_torrents_paused_) {
      atp.flags &= ~lt::torrent_flags::auto_managed;
      atp.flags |= lt::torrent_flags::paused;
    }
  }
  remember_torrent_meta(atp);
  session_->async_add_torrent(std::move(atp));
  return true;
}

std::size_t TorrentEngine::bulk_action(std::string_view action,
                                       const std::vector<std::string>& ids,
                                       bool delete_files) {
  if (!session_) return 0;
  std::vector<lt::torrent_handle> targets;
  {
    std::lock_guard<std::mutex> lock(mu_);
    targets.reserve(ids.size());
    for (const auto& id : ids) {
      auto it = handles_.find(id);
      if (it != handles_.end() && it->second.is_valid()) targets.push_back(it->second);
    }
  }
  for (const auto& h : targets) {
    if (action == "pause") {
      h.unset_flags(lt::torrent_flags::auto_managed);
      h.pause();
    } else if (action == "resume") {
      h.set_flags(lt::torrent_flags::auto_managed);
      h.resume();
    } else if (action == "delete") {
      session_->remove_torrent(
          h, delete_files ? lt::session::delete_files : lt::remove_flags_t{});
    }
  }
  return targets.size();
}

bool TorrentEngine::set_favorite(std::string_view hex_id, bool favorite) {
  bool should_reschedule = false;
  {
    std::lock_guard<std::mutex> lock(mu_);
    const std::string id(hex_id);
    auto rit = rows_.find(id);
    if (rit == rows_.end()) return false;
    const bool changed = favorite ? favorites_.insert(id).second : (favorites_.erase(id) > 0);
    rit->second.favorite = favorite;
    if (changed) {
      pending_fav_updates_.push_back(id);
      persist_settings_locked();
      if (smart_queue_.settings().enabled &&
          (rit->second.status == "downloading" || rit->second.status == "queued")) {
        should_reschedule = true;
      }
    }
  }
  if (should_reschedule) run_smart_queue_scheduler(true);
  return true;
}

std::optional<TorrentFilesInfo> TorrentEngine::get_torrent_files(std::string_view hex_id) const {
  lt::torrent_handle h;
  {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = handles_.find(std::string(hex_id));
    if (it == handles_.end() || !it->second.is_valid()) return std::nullopt;
    h = it->second;
  }

  const auto tf = h.torrent_file();
  const lt::torrent_status st =
      h.status(lt::torrent_handle::query_name | lt::torrent_handle::query_save_path);

  TorrentFilesInfo info;
  info.id = std::string(hex_id);
  info.name = st.name.empty() ? info.id : st.name;
  info.save_path = st.save_path.empty() ? config_.save_path.string() : st.save_path;
  if (!tf) return info;

  const lt::file_storage& fs = tf->layout();
  std::vector<std::int64_t> progress;
  h.file_progress(progress, lt::torrent_handle::piece_granularity);

  std::error_code ec;
  const std::filesystem::path root = std::filesystem::weakly_canonical(info.save_path, ec);
  if (ec) return info;

  const int num_files = fs.num_files();
  info.files.reserve(static_cast<std::size_t>(num_files));
  for (int i = 0; i < num_files; ++i) {
    const lt::file_index_t idx{i};
    if (fs.pad_file_at(idx)) continue;
    std::string rel = fs.file_path(idx);
    std::replace(rel.begin(), rel.end(), '\\', '/');
    const std::filesystem::path candidate = std::filesystem::weakly_canonical(root / rel, ec);
    if (ec || !is_path_within_root(candidate, root)) continue;

    TorrentFileEntry entry;
    entry.index = i;
    entry.rel_path = std::move(rel);
    entry.size = fs.file_size(idx);
    entry.done = (static_cast<std::size_t>(i) < progress.size()) ? progress[i] : 0;
    entry.abs_path = candidate;
    std::error_code st_ec;
    entry.exists = std::filesystem::is_regular_file(candidate, st_ec) && !st_ec;
    info.files.push_back(std::move(entry));
  }
  return info;
}

void TorrentEngine::shutdown() {
  if (stopped_ || !session_) return;
  stopped_ = true;

  std::cout << "[engine] Shutting down: pausing session and flushing .fastresume...\n";
  {
    std::lock_guard<std::mutex> lock(mu_);
    persist_settings_locked();
  }
  cache_evictor_.stop();

  session_->pause();
  trigger_batch_resume_save(false);

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
  while (outstanding_resume_saves_ > 0 && std::chrono::steady_clock::now() < deadline) {
    session_->wait_for_alert(std::chrono::milliseconds(200));
    std::vector<TorrentRow> unused_u;
    std::vector<std::string> unused_r;
    std::vector<lt::torrent_handle> unused_f;
    drain_alerts(unused_u, unused_r, unused_f);
  }

  session_.reset();
  std::cout << "[engine] Clean shutdown complete.\n";
}

} // namespace ltseed
