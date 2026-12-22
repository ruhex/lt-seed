#pragma once

#include "config.hpp"
#include "torrent_types.hpp"

#include <filesystem>
#include <string>

#include <nlohmann/json.hpp>

namespace ltseed {

// Single-responsibility repository for loading, validating, and atomically saving settings.json.
class SettingsStore {
public:
  explicit SettingsStore(std::filesystem::path settings_file)
      : settings_file_(std::move(settings_file)) {}

  PersistedState load(const DaemonConfig& cli_config) const;
  bool save(const PersistedState& state) const;
  bool exists() const;

  static bool parse_network_patch(const nlohmann::json& patch, const NetworkSettings& current,
                                  NetworkSettings& next_out, bool& port_changed,
                                  bool& pex_changed, std::string& error_out);

private:
  std::filesystem::path settings_file_;
};

} // namespace ltseed
