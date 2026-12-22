#include "settings_store.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <vector>

namespace ltseed {

bool SettingsStore::exists() const {
  std::error_code ec;
  return std::filesystem::exists(settings_file_, ec);
}

PersistedState SettingsStore::load(const DaemonConfig& cli_config) const {
  PersistedState st;
  st.upload_multiplier = cli_config.upload_multiplier;
  st.network.bt_port = cli_config.bt_port;

  if (auto p = find_builtin_client_profile(cli_config.client_profile)) {
    st.client_profile = std::move(*p);
  } else {
    st.client_profile = default_client_profile();
  }

  std::ifstream f(settings_file_);
  if (f) {
    try {
      nlohmann::json j;
      f >> j;
      if (j.contains("upload_multiplier") && j["upload_multiplier"].is_number()) {
        const double v = j["upload_multiplier"].get<double>();
        if (std::isfinite(v) && v >= 0.1 && v <= 100.0) st.upload_multiplier = v;
      }
      if (j.contains("block_tracker_stats") && j["block_tracker_stats"].is_boolean()) {
        st.block_tracker_stats = j["block_tracker_stats"].get<bool>();
      }
      if (j.contains("add_torrents_paused") && j["add_torrents_paused"].is_boolean()) {
        st.add_torrents_paused = j["add_torrents_paused"].get<bool>();
      }
      if (j.contains("client_profile") && j["client_profile"].is_string()) {
        const std::string pid = j["client_profile"].get<std::string>();
        if (auto p = find_builtin_client_profile(pid)) {
          st.client_profile = std::move(*p);
        } else if (pid == "custom") {
          ClientProfile custom;
          custom.id = "custom";
          custom.label = "Custom";
          custom.peer_fingerprint = j.value("peer_fingerprint", st.client_profile.peer_fingerprint);
          custom.user_agent = j.value("user_agent", st.client_profile.user_agent);
          custom.handshake_client_version =
              j.value("handshake_client_version", st.client_profile.handshake_client_version);
          std::string err;
          if (validate_client_profile(custom, err)) st.client_profile = std::move(custom);
        }
      }
      if (j.contains("bt_port") && j["bt_port"].is_number_integer()) {
        const int p = j["bt_port"].get<int>();
        if (p >= 1024 && p <= 65535) st.network.bt_port = static_cast<std::uint16_t>(p);
      }
      if (j.contains("encryption_mode") && j["encryption_mode"].is_string()) {
        const std::string em = j["encryption_mode"].get<std::string>();
        if (em == "prefer" || em == "allow" || em == "require" || em == "disabled") {
          st.network.encryption_mode = em;
        }
      }
      if (j.contains("enable_utp") && j["enable_utp"].is_boolean()) {
        st.network.enable_utp = j["enable_utp"].get<bool>();
      }
      if (j.contains("enable_dht") && j["enable_dht"].is_boolean()) {
        st.network.enable_dht = j["enable_dht"].get<bool>();
      }
      if (j.contains("enable_pex") && j["enable_pex"].is_boolean()) {
        st.network.enable_pex = j["enable_pex"].get<bool>();
      }
      if (j.contains("enable_lsd") && j["enable_lsd"].is_boolean()) {
        st.network.enable_lsd = j["enable_lsd"].get<bool>();
      }
      if (j.contains("enable_upnp") && j["enable_upnp"].is_boolean()) {
        st.network.enable_upnp = j["enable_upnp"].get<bool>();
      }
      if (j.contains("idle_cache_evict_min") && j["idle_cache_evict_min"].is_number_integer()) {
        const int m = j["idle_cache_evict_min"].get<int>();
        if (m >= 0 && m <= 1440) st.idle_cache_evict_min = m;
      }
      if (j.contains("favorites") && j["favorites"].is_array()) {
        st.favorites.clear();
        for (const auto& item : j["favorites"]) {
          if (item.is_string()) {
            const std::string id = item.get<std::string>();
            if (!id.empty() && id.size() <= 64) st.favorites.insert(id);
          }
        }
      }
      if (j.contains("smart_queue") && j["smart_queue"].is_object()) {
        const auto& sq = j["smart_queue"];
        if (sq.contains("enabled") && sq["enabled"].is_boolean()) {
          st.smart_queue.enabled = sq["enabled"].get<bool>();
        }
        if (sq.contains("strategy") && sq["strategy"].is_string()) {
          const std::string s = sq["strategy"].get<std::string>();
          if (s == "balanced" || s == "srpt" || s == "fifo_fav") st.smart_queue.strategy = s;
        }
        if (sq.contains("min_active") && sq["min_active"].is_number_integer()) {
          st.smart_queue.min_active = std::clamp(sq["min_active"].get<int>(), 1, 50);
        }
        if (sq.contains("max_active") && sq["max_active"].is_number_integer()) {
          st.smart_queue.max_active = std::clamp(sq["max_active"].get<int>(), 1, 100);
        }
        if (st.smart_queue.max_active < st.smart_queue.min_active) {
          st.smart_queue.max_active = st.smart_queue.min_active;
        }
        if (sq.contains("slow_threshold_kib") && sq["slow_threshold_kib"].is_number_integer()) {
          st.smart_queue.slow_threshold_kib =
              std::clamp(sq["slow_threshold_kib"].get<int>(), 0, 102400);
        }
        if (sq.contains("target_speed_mib") && sq["target_speed_mib"].is_number_integer()) {
          st.smart_queue.target_speed_mib =
              std::clamp(sq["target_speed_mib"].get<int>(), 0, 2000);
        }
        if (sq.contains("learned_peak_dl_bps") && sq["learned_peak_dl_bps"].is_number()) {
          const double p = sq["learned_peak_dl_bps"].get<double>();
          if (std::isfinite(p) && p >= 0.0 && p <= 2.0 * 1024.0 * 1024.0 * 1024.0) {
            st.smart_queue_learned_peak_bps = p;
          }
        }
      }
    } catch (const std::exception& ex) {
      std::cerr << "[settings] Failed to parse " << settings_file_ << ": " << ex.what() << "\n";
    }
  }

  // Explicit CLI overrides always win over persisted settings.json
  const bool has_custom_cli = !cli_config.custom_peer_fingerprint.empty() ||
                              !cli_config.custom_user_agent.empty() ||
                              !cli_config.custom_handshake_version.empty();
  if (has_custom_cli) {
    ClientProfile overridden = st.client_profile;
    overridden.id = "custom";
    overridden.label = "Custom";
    if (!cli_config.custom_peer_fingerprint.empty()) {
      overridden.peer_fingerprint = cli_config.custom_peer_fingerprint;
    }
    if (!cli_config.custom_user_agent.empty()) {
      overridden.user_agent = cli_config.custom_user_agent;
    }
    if (!cli_config.custom_handshake_version.empty()) {
      overridden.handshake_client_version = cli_config.custom_handshake_version;
    }
    std::string err;
    if (validate_client_profile(overridden, err)) {
      st.client_profile = std::move(overridden);
    } else {
      std::cerr << "[settings] Ignoring invalid CLI client override: " << err << "\n";
    }
  }
  return st;
}

bool SettingsStore::save(const PersistedState& state) const {
  const auto tmp = settings_file_.string() + ".tmp";
  try {
    std::vector<std::string> fav_list(state.favorites.begin(), state.favorites.end());
    std::sort(fav_list.begin(), fav_list.end());
    nlohmann::json j{
        {"upload_multiplier", state.upload_multiplier},
        {"block_tracker_stats", state.block_tracker_stats},
        {"add_torrents_paused", state.add_torrents_paused},
        {"client_profile", state.client_profile.id},
        {"peer_fingerprint", state.client_profile.peer_fingerprint},
        {"user_agent", state.client_profile.user_agent},
        {"handshake_client_version", state.client_profile.handshake_client_version},
        {"bt_port", state.network.bt_port},
        {"encryption_mode", state.network.encryption_mode},
        {"enable_utp", state.network.enable_utp},
        {"enable_dht", state.network.enable_dht},
        {"enable_pex", state.network.enable_pex},
        {"enable_lsd", state.network.enable_lsd},
        {"enable_upnp", state.network.enable_upnp},
        {"idle_cache_evict_min", state.idle_cache_evict_min},
        {"favorites", fav_list},
        {"smart_queue",
         {
             {"enabled", state.smart_queue.enabled},
             {"strategy", state.smart_queue.strategy},
             {"min_active", state.smart_queue.min_active},
             {"max_active", state.smart_queue.max_active},
             {"slow_threshold_kib", state.smart_queue.slow_threshold_kib},
             {"target_speed_mib", state.smart_queue.target_speed_mib},
             {"learned_peak_dl_bps",
              static_cast<std::int64_t>(state.smart_queue_learned_peak_bps)},
         }},
    };
    std::ofstream f(tmp, std::ios::trunc);
    f << j.dump(2) << "\n";
    f.close();
    std::filesystem::rename(tmp, settings_file_);
    return true;
  } catch (const std::exception& ex) {
    std::cerr << "[settings] Failed to write " << settings_file_ << ": " << ex.what() << "\n";
    return false;
  }
}

bool SettingsStore::parse_network_patch(const nlohmann::json& patch, const NetworkSettings& current,
                                        NetworkSettings& next_out, bool& port_changed,
                                        bool& pex_changed, std::string& error_out) {
  next_out = current;
  port_changed = false;
  pex_changed = false;

  if (patch.contains("bt_port")) {
    if (!patch["bt_port"].is_number_integer()) {
      error_out = "bt_port must be an integer (1024..65535)";
      return false;
    }
    const int p = patch["bt_port"].get<int>();
    if (p < 1024 || p > 65535) {
      error_out = "bt_port must be between 1024 and 65535";
      return false;
    }
    port_changed = (next_out.bt_port != static_cast<std::uint16_t>(p));
    next_out.bt_port = static_cast<std::uint16_t>(p);
  }
  if (patch.contains("encryption_mode")) {
    if (!patch["encryption_mode"].is_string()) {
      error_out = "encryption_mode must be a string";
      return false;
    }
    const std::string em = patch["encryption_mode"].get<std::string>();
    if (em != "prefer" && em != "allow" && em != "require" && em != "disabled") {
      error_out = "encryption_mode must be one of: prefer, allow, require, disabled";
      return false;
    }
    next_out.encryption_mode = em;
  }
  auto parse_bool = [&](const char* key, bool& target) -> bool {
    if (!patch.contains(key)) return true;
    if (!patch[key].is_boolean()) {
      error_out = std::string(key) + " must be boolean";
      return false;
    }
    target = patch[key].get<bool>();
    return true;
  };
  const bool old_pex = next_out.enable_pex;
  if (!parse_bool("enable_utp", next_out.enable_utp) ||
      !parse_bool("enable_dht", next_out.enable_dht) ||
      !parse_bool("enable_pex", next_out.enable_pex) ||
      !parse_bool("enable_lsd", next_out.enable_lsd) ||
      !parse_bool("enable_upnp", next_out.enable_upnp)) {
    return false;
  }
  pex_changed = (old_pex != next_out.enable_pex);
  return true;
}

} // namespace ltseed
