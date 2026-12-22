#pragma once

#include "config.hpp"

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ltseed {

struct SessionAuthResult {
  bool authenticated = false;
  std::string username;
  bool via_api_key = false;
  std::string api_key_id;
  std::string api_key_scope; // "full" | "read" when via_api_key == true
  std::optional<std::string> rotated_cookie_token; // Set when token rotated and Set-Cookie must be emitted

  bool can_write() const noexcept {
    return authenticated && (!via_api_key || api_key_scope == "full");
  }
  bool can_manage_keys() const noexcept {
    return authenticated && !via_api_key;
  }
};

struct ApiKeyInfo {
  std::string id;
  std::string name;
  std::string prefix;
  std::string scope; // "full" | "read"
  std::int64_t created_at = 0;
  std::int64_t last_used_at = 0;
};

struct CreateApiKeyResult {
  bool ok = false;
  std::string raw_key;
  ApiKeyInfo info;
  std::string error;
};

struct LoginResult {
  bool ok = false;
  bool rate_limited = false;
  int retry_after_sec = 0;
  std::string cookie_token;
  std::string username;
  std::string error;
};

class AuthManager {
public:
  explicit AuthManager(const DaemonConfig& config);

  void init();

  bool enabled() const noexcept { return enabled_; }

  // Creates a PBKDF2-HMAC-SHA256 hash string: "pbkdf2_sha256$<iter>$<salt_hex>$<hash_hex>"
  static std::string hash_password(std::string_view password, int iterations = 100000);
  static bool verify_password(std::string_view password, std::string_view stored_hash);
  static std::string sha256_hex(std::string_view input);

  // Extracts cookie value by name from an HTTP Cookie header.
  static std::string extract_cookie(std::string_view cookie_header, std::string_view name);

  // Extracts API key from X-API-Key or Authorization: Bearer <key>.
  static std::string extract_api_key(std::string_view auth_header,
                                     std::string_view x_api_key_header);

  // Builds a Set-Cookie header value for session cookie (or clears it when token is empty).
  std::string make_set_cookie_header(std::string_view token, bool secure) const;

  LoginResult login(std::string_view username, std::string_view password,
                    std::string_view remote_ip);

  SessionAuthResult authenticate_cookie(std::string_view raw_token, bool allow_rotate = true);
  SessionAuthResult authenticate_api_key(std::string_view raw_key);
  SessionAuthResult authenticate_request(std::string_view cookie_header,
                                         std::string_view auth_header,
                                         std::string_view x_api_key_header,
                                         bool allow_rotate = true);

  // API key management (persisted as SHA-256 hashes in state_dir/api_keys.json)
  std::vector<ApiKeyInfo> list_api_keys() const;
  CreateApiKeyResult create_api_key(std::string_view name, std::string_view scope);
  bool revoke_api_key(std::string_view id);

  void logout(std::string_view raw_token);

  static constexpr std::string_view kCookieName = "ltseed_sid";
  static constexpr std::string_view kApiKeyPrefix = "lts_";

private:
  struct SessionRecord {
    std::string id; // internal stable session id
    std::string username;
    std::string token_hash;
    std::string prev_token_hash;
    std::int64_t prev_grace_until = 0;
    std::int64_t created_at = 0;
    std::int64_t rotated_at = 0;
    std::int64_t expires_at = 0;
  };

  struct ApiKeyRecord {
    ApiKeyInfo info;
    std::string key_hash;
  };

  struct RateLimitBucket {
    int failures = 0;
    std::int64_t window_start = 0;
  };

  static std::string random_hex(std::size_t num_bytes);
  static std::string random_password(std::size_t length);
  static std::int64_t unix_now();
  static void write_file_0600_atomic(const std::filesystem::path& path, const std::string& content);

  void load_or_create_credentials();
  void persist_credentials() const;
  void load_sessions();
  void persist_sessions_locked() const;
  void load_api_keys();
  void persist_api_keys_locked() const;
  void prune_expired_locked(std::int64_t now);

  DaemonConfig config_;
  std::filesystem::path auth_file_;
  std::filesystem::path sessions_file_;
  std::filesystem::path api_keys_file_;
  bool enabled_ = true;

  mutable std::mutex mu_;
  std::string username_;
  std::string password_hash_;

  // Sessions indexed by stable session id, plus fast lookup by active/previous token hash
  std::unordered_map<std::string, SessionRecord> sessions_;
  std::unordered_map<std::string, std::string> token_to_session_;
  // API keys indexed by id, plus fast lookup by SHA-256 key hash
  std::unordered_map<std::string, ApiKeyRecord> api_keys_;
  std::unordered_map<std::string, std::string> hash_to_api_key_;
  std::int64_t last_api_keys_persist_ = 0;
  std::unordered_map<std::string, RateLimitBucket> login_failures_;
};

} // namespace ltseed
