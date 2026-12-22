#pragma once

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>

namespace ltseed {

struct DaemonConfig {
  std::string listen_address = "0.0.0.0";
  std::uint16_t http_port = 8080;
  std::uint16_t bt_port = 51413;

  std::filesystem::path save_path = "./downloads";
  std::filesystem::path state_dir = "./state";

  double upload_multiplier = 1.0;
  int resume_interval_sec = 600; // 10 minutes batch flush (SSD-friendly)

  // Client identity / mimicry (default: qBittorrent 5.0.4)
  std::string client_profile = "qbittorrent-5.0.4";
  std::string custom_peer_fingerprint;
  std::string custom_user_agent;
  std::string custom_handshake_version;

  // Authentication & rotating sessions
  bool auth_enabled = true;
  bool secure_cookie = false;
  std::string auth_user = "admin";
  std::string auth_password;
  std::string auth_password_hash;
  std::string hash_password_cli; // If non-empty, prints PBKDF2 hash and exits
  std::int64_t session_ttl_sec = 30LL * 24 * 3600; // 30 days sliding lifetime
  std::int64_t session_rotate_sec = 3600;          // Rotate token every 1 hour
  int file_umask = -1; // -1 = keep process default; e.g. 0 for 0000 (shared with Jellyfin/FileBrowser)

  int aio_threads = 0;       // 0 = auto from vCPU count
  int hashing_threads = 0;   // 0 = auto from vCPU count
  int connections_limit = 2000;
  int active_seeds = 10000;
  int active_downloads = 200;
  int file_pool_size = 2048;
  int max_http_announces = 200;

  static void print_usage(const char* prog) {
    std::cout
        << "Usage: " << prog << " [options]\n"
        << "Options:\n"
        << "  --listen <addr>            HTTP/WS bind address (default: 0.0.0.0)\n"
        << "  --port <port>              HTTP/WS port (default: 8080)\n"
        << "  --bt-port <port>           BitTorrent listen port (default: 51413)\n"
        << "  --save-path <dir>          Default download/seed directory (default: ./downloads)\n"
        << "  --state-dir <dir>          Directory for .fastresume & settings (default: ./state)\n"
        << "  --upload-multiplier <num>  Initial tracker upload multiplier (default: 1.0)\n"
        << "  --client-profile <id>      Client mimicry preset (default: qbittorrent-5.0.4)\n"
        << "                             Presets: qbittorrent-5.0.4, qbittorrent-4.6.7,\n"
        << "                                      deluge-2.1.1, rtorrent-0.9.8, utorrent-2.2.1,\n"
        << "                                      ktorrent-24.08, transmission-4.0.6, lt-seed, custom\n"
        << "  --peer-fingerprint <str>   Override 8-20 byte peer_id prefix (e.g. -qB5040-)\n"
        << "  --user-agent <str>         Override HTTP tracker User-Agent\n"
        << "  --handshake-version <str>  Override BEP 10 extended handshake client string\n"
        << "  --resume-interval <sec>    Batch fastresume flush interval in seconds (default: 600)\n"
        << "  --auth-user <user>         Web UI login username (default: admin, env: LT_SEED_USER)\n"
        << "  --auth-password <pass>     Web UI password (prefer env: LT_SEED_PASSWORD)\n"
        << "  --auth-password-hash <h>   PBKDF2 hash (env: LT_SEED_PASSWORD_HASH)\n"
        << "  --hash-password <pass>     Print PBKDF2-SHA256 hash for password and exit\n"
        << "  --session-ttl <sec>        Sliding session lifetime (default: 2592000 = 30d)\n"
        << "  --session-rotate <sec>     Session token rotation interval (default: 3600 = 1h)\n"
        << "  --secure-cookie            Always add Secure attribute to session cookie\n"
        << "  --no-auth                  Disable authentication (only for localhost/trusted VPN)\n"
        << "  --aio-threads <n>          libtorrent aio_threads (default: auto)\n"
        << "  --hashing-threads <n>      libtorrent hashing_threads (default: auto)\n"
        << "  --max-connections <n>      Global peer connection limit (default: 2000)\n"
        << "  --active-seeds <n>         Max active seeding torrents (default: 10000)\n"
        << "  --file-pool-size <n>       Open file descriptor pool size (default: 2048)\n"
        << "  -h, --help                 Show this help message\n";
  }

  static bool parse_args(int argc, char* argv[], DaemonConfig& cfg) {
    // Load defaults from environment first (avoids exposing secrets in process list)
    if (const char* v = std::getenv("LT_SEED_USER"); v && *v) cfg.auth_user = v;
    if (const char* v = std::getenv("LT_SEED_PASSWORD"); v && *v) cfg.auth_password = v;
    if (const char* v = std::getenv("LT_SEED_PASSWORD_HASH"); v && *v) cfg.auth_password_hash = v;
    if (const char* v = std::getenv("LT_SEED_UMASK"); v && *v) {
      cfg.file_umask = std::stoi(v, nullptr, 8);
    }

    auto next_val = [&](int& i, const char* flag) -> std::string {
      if (i + 1 >= argc) {
        std::cerr << "Missing value for " << flag << "\n";
        std::exit(2);
      }
      return argv[++i];
    };

    for (int i = 1; i < argc; ++i) {
      std::string arg = argv[i];
      if (arg == "-h" || arg == "--help") {
        print_usage(argv[0]);
        return false;
      } else if (arg == "--listen") {
        cfg.listen_address = next_val(i, "--listen");
      } else if (arg == "--port") {
        cfg.http_port = static_cast<std::uint16_t>(std::stoi(next_val(i, "--port")));
      } else if (arg == "--bt-port") {
        cfg.bt_port = static_cast<std::uint16_t>(std::stoi(next_val(i, "--bt-port")));
      } else if (arg == "--save-path") {
        cfg.save_path = next_val(i, "--save-path");
      } else if (arg == "--state-dir") {
        cfg.state_dir = next_val(i, "--state-dir");
      } else if (arg == "--upload-multiplier") {
        cfg.upload_multiplier = std::stod(next_val(i, "--upload-multiplier"));
      } else if (arg == "--client-profile") {
        cfg.client_profile = next_val(i, "--client-profile");
      } else if (arg == "--peer-fingerprint") {
        cfg.custom_peer_fingerprint = next_val(i, "--peer-fingerprint");
      } else if (arg == "--user-agent") {
        cfg.custom_user_agent = next_val(i, "--user-agent");
      } else if (arg == "--handshake-version") {
        cfg.custom_handshake_version = next_val(i, "--handshake-version");
      } else if (arg == "--resume-interval") {
        cfg.resume_interval_sec = std::stoi(next_val(i, "--resume-interval"));
      } else if (arg == "--auth-user") {
        cfg.auth_user = next_val(i, "--auth-user");
      } else if (arg == "--auth-password") {
        cfg.auth_password = next_val(i, "--auth-password");
      } else if (arg == "--auth-password-hash") {
        cfg.auth_password_hash = next_val(i, "--auth-password-hash");
      } else if (arg == "--hash-password") {
        cfg.hash_password_cli = next_val(i, "--hash-password");
      } else if (arg == "--session-ttl") {
        cfg.session_ttl_sec = std::stoll(next_val(i, "--session-ttl"));
      } else if (arg == "--session-rotate") {
        cfg.session_rotate_sec = std::stoll(next_val(i, "--session-rotate"));
      } else if (arg == "--secure-cookie") {
        cfg.secure_cookie = true;
      } else if (arg == "--no-auth") {
        cfg.auth_enabled = false;
      } else if (arg == "--aio-threads") {
        cfg.aio_threads = std::stoi(next_val(i, "--aio-threads"));
      } else if (arg == "--hashing-threads") {
        cfg.hashing_threads = std::stoi(next_val(i, "--hashing-threads"));
      } else if (arg == "--max-connections") {
        cfg.connections_limit = std::stoi(next_val(i, "--max-connections"));
      } else if (arg == "--active-seeds") {
        cfg.active_seeds = std::stoi(next_val(i, "--active-seeds"));
      } else if (arg == "--file-pool-size") {
        cfg.file_pool_size = std::stoi(next_val(i, "--file-pool-size"));
      } else {
        std::cerr << "Unknown option: " << arg << "\n";
        print_usage(argv[0]);
        std::exit(2);
      }
    }

    const int hw = static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));
    if (cfg.aio_threads <= 0) {
      cfg.aio_threads = std::max(4, hw * 2);
    }
    if (cfg.hashing_threads <= 0) {
      cfg.hashing_threads = std::max(2, hw);
    }
    if (cfg.resume_interval_sec < 30) {
      cfg.resume_interval_sec = 30;
    }
    if (cfg.session_ttl_sec < 300) {
      cfg.session_ttl_sec = 300;
    }
    if (cfg.session_rotate_sec < 60) {
      cfg.session_rotate_sec = 60;
    }
    if (cfg.session_rotate_sec > cfg.session_ttl_sec) {
      cfg.session_rotate_sec = cfg.session_ttl_sec / 2;
    }
    if (cfg.upload_multiplier < 0.1 || cfg.upload_multiplier > 100.0) {
      cfg.upload_multiplier = 1.0;
    }
    return true;
  }
};

} // namespace ltseed
