#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <optional>
#include <string>
#include <string_view>

namespace ltseed {

struct ClientProfile {
  std::string id;
  std::string label;
  std::string peer_fingerprint;          // 8-char Azureus prefix (or up to 20-byte full peer_id)
  std::string user_agent;                // HTTP tracker User-Agent
  std::string handshake_client_version;  // BEP 10 extended handshake "v" string
};

struct BuiltinClientProfile {
  std::string_view id;
  std::string_view label;
  std::string_view peer_fingerprint;
  std::string_view user_agent;
  std::string_view handshake_client_version;
};

inline constexpr std::array<BuiltinClientProfile, 8> kBuiltinClientProfiles{{
    {
        "qbittorrent-5.0.4",
        "qBittorrent 5.0.4",
        "-qB5040-",
        "qBittorrent/5.0.4",
        "qBittorrent/5.0.4",
    },
    {
        "qbittorrent-4.6.7",
        "qBittorrent 4.6.7",
        "-qB4670-",
        "qBittorrent/4.6.7",
        "qBittorrent/4.6.7",
    },
    {
        "deluge-2.1.1",
        "Deluge 2.1.1",
        "-DE211s-",
        "Deluge/2.1.1 libtorrent/2.0.10.0",
        "Deluge 2.1.1",
    },
    {
        "rtorrent-0.9.8",
        "rTorrent 0.9.8",
        "-lt0D80-",
        "rtorrent/0.9.8/0.13.8",
        "libTorrent 0.13.8",
    },
    {
        "utorrent-2.2.1",
        "uTorrent 2.2.1",
        "-UT2210-",
        "uTorrent/2210(25302)",
        "\xc2\xb5Torrent 2.2.1",
    },
    {
        "ktorrent-24.08",
        "KTorrent 24.08",
        "-KT2408-",
        "KTorrent/24.08.0",
        "KTorrent 24.08.0",
    },
    {
        "transmission-4.0.6",
        "Transmission 4.0.6",
        "-TR4060-",
        "Transmission/4.0.6",
        "Transmission 4.0.6",
    },
    {
        "lt-seed",
        "LT-Seed (Native)",
        "-LT2130-",
        "LT-Seed/0.1.0 libtorrent/2.1.3.0",
        "LT-Seed/0.1.0",
    },
}};

inline std::optional<ClientProfile> find_builtin_client_profile(std::string_view id) {
  for (const auto& p : kBuiltinClientProfiles) {
    if (p.id == id) {
      return ClientProfile{
          std::string(p.id),
          std::string(p.label),
          std::string(p.peer_fingerprint),
          std::string(p.user_agent),
          std::string(p.handshake_client_version),
      };
    }
  }
  return std::nullopt;
}

inline ClientProfile default_client_profile() {
  return *find_builtin_client_profile("qbittorrent-5.0.4");
}

inline bool is_safe_header_string(std::string_view s, std::size_t max_len) {
  if (s.empty() || s.size() > max_len) return false;
  for (unsigned char c : s) {
    if (c == '\r' || c == '\n' || c < 0x20 || c == 0x7f) return false;
  }
  return true;
}

inline bool validate_client_profile(const ClientProfile& p, std::string& error_out) {
  if (!is_safe_header_string(p.peer_fingerprint, 20)) {
    error_out = "peer_fingerprint must be 1..20 printable ASCII characters";
    return false;
  }
  if (!is_safe_header_string(p.user_agent, 128)) {
    error_out = "user_agent must be 1..128 printable characters without CR/LF";
    return false;
  }
  if (!p.handshake_client_version.empty() &&
      !is_safe_header_string(p.handshake_client_version, 128)) {
    error_out = "handshake_client_version must be <=128 printable characters without CR/LF";
    return false;
  }
  return true;
}

} // namespace ltseed
