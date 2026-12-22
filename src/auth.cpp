#include "auth.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <vector>

#include <nlohmann/json.hpp>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace ltseed {

namespace {

constexpr int kPbkdf2Iterations = 100000;
constexpr std::size_t kSaltBytes = 16;
constexpr std::size_t kHashBytes = 32;
constexpr std::size_t kTokenBytes = 32; // 256-bit session token
constexpr std::int64_t kRotationGraceSec = 60;
constexpr std::size_t kMaxSessions = 64;
constexpr std::size_t kMaxApiKeys = 64;
constexpr std::int64_t kApiKeyTouchPersistSec = 60;
constexpr int kMaxLoginFailures = 10;
constexpr std::int64_t kRateLimitWindowSec = 300;

std::string bytes_to_hex(const unsigned char* data, std::size_t len) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(len * 2);
  for (std::size_t i = 0; i < len; ++i) {
    out.push_back(kHex[(data[i] >> 4) & 0x0F]);
    out.push_back(kHex[data[i] & 0x0F]);
  }
  return out;
}

bool hex_to_bytes(std::string_view hex, std::vector<unsigned char>& out) {
  if (hex.size() % 2 != 0) return false;
  auto nibble = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  out.resize(hex.size() / 2);
  for (std::size_t i = 0; i < out.size(); ++i) {
    const int hi = nibble(hex[2 * i]);
    const int lo = nibble(hex[2 * i + 1]);
    if (hi < 0 || lo < 0) return false;
    out[i] = static_cast<unsigned char>((hi << 4) | lo);
  }
  return true;
}

std::string_view trim_ws(std::string_view s) {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
  return s;
}

} // namespace

AuthManager::AuthManager(const DaemonConfig& config)
    : config_(config),
      auth_file_(config_.state_dir / "auth.json"),
      sessions_file_(config_.state_dir / "sessions.json"),
      api_keys_file_(config_.state_dir / "api_keys.json"),
      enabled_(config_.auth_enabled) {}

std::int64_t AuthManager::unix_now() {
  return std::chrono::duration_cast<std::chrono::seconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

std::string AuthManager::random_hex(std::size_t num_bytes) {
  std::vector<unsigned char> buf(num_bytes);
  if (RAND_bytes(buf.data(), static_cast<int>(buf.size())) != 1) {
    throw std::runtime_error("OpenSSL RAND_bytes failed");
  }
  return bytes_to_hex(buf.data(), buf.size());
}

std::string AuthManager::random_password(std::size_t length) {
  static constexpr char kAlphabet[] =
      "ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz23456789";
  constexpr std::size_t kAlphaLen = sizeof(kAlphabet) - 1;
  std::vector<unsigned char> rnd(length);
  if (RAND_bytes(rnd.data(), static_cast<int>(rnd.size())) != 1) {
    throw std::runtime_error("OpenSSL RAND_bytes failed");
  }
  std::string out;
  out.reserve(length);
  for (unsigned char b : rnd) {
    out.push_back(kAlphabet[b % kAlphaLen]);
  }
  return out;
}

std::string AuthManager::sha256_hex(std::string_view input) {
  std::array<unsigned char, SHA256_DIGEST_LENGTH> digest{};
  SHA256(reinterpret_cast<const unsigned char*>(input.data()), input.size(), digest.data());
  return bytes_to_hex(digest.data(), digest.size());
}

std::string AuthManager::hash_password(std::string_view password, int iterations) {
  std::array<unsigned char, kSaltBytes> salt{};
  if (RAND_bytes(salt.data(), static_cast<int>(salt.size())) != 1) {
    throw std::runtime_error("OpenSSL RAND_bytes failed");
  }
  std::array<unsigned char, kHashBytes> dk{};
  if (PKCS5_PBKDF2_HMAC(password.data(), static_cast<int>(password.size()), salt.data(),
                        static_cast<int>(salt.size()), iterations, EVP_sha256(),
                        static_cast<int>(dk.size()), dk.data()) != 1) {
    throw std::runtime_error("PKCS5_PBKDF2_HMAC failed");
  }
  return "pbkdf2_sha256$" + std::to_string(iterations) + "$" +
         bytes_to_hex(salt.data(), salt.size()) + "$" + bytes_to_hex(dk.data(), dk.size());
}

bool AuthManager::verify_password(std::string_view password, std::string_view stored_hash) {
  // Expected format: pbkdf2_sha256$<iterations>$<salt_hex>$<hash_hex>
  const auto p1 = stored_hash.find('$');
  if (p1 == std::string_view::npos) return false;
  const auto p2 = stored_hash.find('$', p1 + 1);
  if (p2 == std::string_view::npos) return false;
  const auto p3 = stored_hash.find('$', p2 + 1);
  if (p3 == std::string_view::npos) return false;

  if (stored_hash.substr(0, p1) != "pbkdf2_sha256") return false;

  int iterations = 0;
  try {
    iterations = std::stoi(std::string(stored_hash.substr(p1 + 1, p2 - p1 - 1)));
  } catch (...) {
    return false;
  }
  if (iterations < 10000 || iterations > 5000000) return false;

  std::vector<unsigned char> salt;
  std::vector<unsigned char> expected;
  if (!hex_to_bytes(stored_hash.substr(p2 + 1, p3 - p2 - 1), salt) || salt.empty()) return false;
  if (!hex_to_bytes(stored_hash.substr(p3 + 1), expected) || expected.empty()) return false;

  std::vector<unsigned char> actual(expected.size());
  if (PKCS5_PBKDF2_HMAC(password.data(), static_cast<int>(password.size()), salt.data(),
                        static_cast<int>(salt.size()), iterations, EVP_sha256(),
                        static_cast<int>(actual.size()), actual.data()) != 1) {
    return false;
  }
  return CRYPTO_memcmp(actual.data(), expected.data(), expected.size()) == 0;
}

std::string AuthManager::extract_cookie(std::string_view cookie_header, std::string_view name) {
  std::size_t pos = 0;
  while (pos < cookie_header.size()) {
    const auto semi = cookie_header.find(';', pos);
    const std::string_view part =
        trim_ws(cookie_header.substr(pos, semi == std::string_view::npos ? semi : semi - pos));
    const auto eq = part.find('=');
    if (eq != std::string_view::npos) {
      if (trim_ws(part.substr(0, eq)) == name) {
        return std::string(trim_ws(part.substr(eq + 1)));
      }
    }
    if (semi == std::string_view::npos) break;
    pos = semi + 1;
  }
  return {};
}

std::string AuthManager::extract_api_key(std::string_view auth_header,
                                         std::string_view x_api_key_header) {
  const auto direct = trim_ws(x_api_key_header);
  if (!direct.empty()) {
    return std::string(direct);
  }
  const auto auth = trim_ws(auth_header);
  constexpr std::string_view kBearer = "bearer ";
  if (auth.size() > kBearer.size()) {
    bool match = true;
    for (std::size_t i = 0; i < kBearer.size(); ++i) {
      const char c = auth[i];
      const char lower = (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
      if (lower != kBearer[i]) {
        match = false;
        break;
      }
    }
    if (match) {
      return std::string(trim_ws(auth.substr(kBearer.size())));
    }
  }
  return {};
}

std::string AuthManager::make_set_cookie_header(std::string_view token, bool secure) const {
  std::ostringstream oss;
  oss << kCookieName << "=" << token << "; Path=/; HttpOnly; SameSite=Lax";
  if (token.empty()) {
    oss << "; Max-Age=0";
  } else {
    oss << "; Max-Age=" << config_.session_ttl_sec;
  }
  if (secure || config_.secure_cookie) {
    oss << "; Secure";
  }
  return oss.str();
}

void AuthManager::write_file_0600_atomic(const std::filesystem::path& path,
                                         const std::string& content) {
  const auto tmp = path.string() + ".tmp";
  std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
  if (!f) {
    std::cerr << "[auth] Failed to open " << tmp << " for writing\n";
    return;
  }
  f.write(content.data(), static_cast<std::streamsize>(content.size()));
  f.close();
#ifndef _WIN32
  ::chmod(tmp.c_str(), 0600);
#endif
  std::error_code ec;
  std::filesystem::rename(tmp, path, ec);
  if (ec) {
    std::cerr << "[auth] Failed to rename " << tmp << " -> " << path << ": " << ec.message()
              << "\n";
  }
}

void AuthManager::init() {
  std::filesystem::create_directories(config_.state_dir);
  load_api_keys();
  if (!enabled_) {
    std::cout << "[auth] Authentication DISABLED (--no-auth)\n";
    return;
  }
  load_or_create_credentials();
  load_sessions();
  std::cout << "[auth] Login enabled for user '" << username_
            << "' (session_ttl=" << config_.session_ttl_sec
            << "s, rotate_every=" << config_.session_rotate_sec
            << "s, api_keys=" << api_keys_.size() << ")\n";
}

void AuthManager::load_or_create_credentials() {
  std::lock_guard<std::mutex> lock(mu_);
  username_ = config_.auth_user.empty() ? "admin" : config_.auth_user;

  // 1. Explicit hash from CLI / env takes priority
  if (!config_.auth_password_hash.empty()) {
    password_hash_ = config_.auth_password_hash;
    persist_credentials();
    return;
  }

  // 2. Explicit plaintext password from CLI / env -> hash & persist
  if (!config_.auth_password.empty()) {
    password_hash_ = hash_password(config_.auth_password, kPbkdf2Iterations);
    persist_credentials();
    return;
  }

  // 3. Load previously persisted credentials from state/auth.json
  std::ifstream f(auth_file_);
  if (f) {
    try {
      nlohmann::json j;
      f >> j;
      const std::string stored_user = j.value("username", "");
      const std::string stored_hash = j.value("password_hash", "");
      if (!stored_user.empty() && !stored_hash.empty()) {
        username_ = stored_user;
        password_hash_ = stored_hash;
        return;
      }
    } catch (const std::exception& ex) {
      std::cerr << "[auth] Failed parsing " << auth_file_ << ": " << ex.what() << "\n";
    }
  }

  // 4. First launch with no password provided -> generate strong random password once
  const std::string generated = random_password(16);
  password_hash_ = hash_password(generated, kPbkdf2Iterations);
  persist_credentials();
  std::cout << "=================================================================\n"
            << "[auth] Generated initial credentials (saved hash to " << auth_file_ << "):\n"
            << "       Username: " << username_ << "\n"
            << "       Password: " << generated << "\n"
            << "=================================================================\n";
}

void AuthManager::persist_credentials() const {
  nlohmann::json j{
      {"username", username_},
      {"password_hash", password_hash_},
  };
  write_file_0600_atomic(auth_file_, j.dump(2) + "\n");
}

void AuthManager::load_sessions() {
  std::lock_guard<std::mutex> lock(mu_);
  sessions_.clear();
  token_to_session_.clear();

  std::ifstream f(sessions_file_);
  if (!f) return;

  try {
    nlohmann::json j;
    f >> j;
    const auto now = unix_now();
    if (!j.is_array()) return;

    for (const auto& item : j) {
      SessionRecord rec;
      rec.id = item.value("id", "");
      rec.username = item.value("username", "");
      rec.token_hash = item.value("token_hash", "");
      rec.prev_token_hash = item.value("prev_token_hash", "");
      rec.prev_grace_until = item.value("prev_grace_until", std::int64_t{0});
      rec.created_at = item.value("created_at", std::int64_t{0});
      rec.rotated_at = item.value("rotated_at", std::int64_t{0});
      rec.expires_at = item.value("expires_at", std::int64_t{0});

      if (rec.id.empty() || rec.token_hash.empty() || rec.expires_at <= now) {
        continue;
      }
      token_to_session_[rec.token_hash] = rec.id;
      if (!rec.prev_token_hash.empty() && rec.prev_grace_until > now) {
        token_to_session_[rec.prev_token_hash] = rec.id;
      }
      sessions_[rec.id] = std::move(rec);
    }
  } catch (const std::exception& ex) {
    std::cerr << "[auth] Failed parsing " << sessions_file_ << ": " << ex.what() << "\n";
  }
}

void AuthManager::persist_sessions_locked() const {
  nlohmann::json arr = nlohmann::json::array();
  for (const auto& [id, s] : sessions_) {
    arr.push_back({
        {"id", s.id},
        {"username", s.username},
        {"token_hash", s.token_hash},
        {"prev_token_hash", s.prev_token_hash},
        {"prev_grace_until", s.prev_grace_until},
        {"created_at", s.created_at},
        {"rotated_at", s.rotated_at},
        {"expires_at", s.expires_at},
    });
  }
  write_file_0600_atomic(sessions_file_, arr.dump(2) + "\n");
}

void AuthManager::load_api_keys() {
  std::lock_guard<std::mutex> lock(mu_);
  api_keys_.clear();
  hash_to_api_key_.clear();

  std::ifstream f(api_keys_file_);
  if (!f) return;

  try {
    nlohmann::json j;
    f >> j;
    if (!j.is_array()) return;

    for (const auto& item : j) {
      ApiKeyRecord rec;
      rec.info.id = item.value("id", "");
      rec.info.name = item.value("name", "");
      rec.info.prefix = item.value("prefix", "");
      rec.info.scope = item.value("scope", "full");
      if (rec.info.scope != "read" && rec.info.scope != "full") {
        rec.info.scope = "full";
      }
      rec.info.created_at = item.value("created_at", std::int64_t{0});
      rec.info.last_used_at = item.value("last_used_at", std::int64_t{0});
      rec.key_hash = item.value("key_hash", "");
      if (rec.info.id.empty() || rec.key_hash.empty()) continue;

      hash_to_api_key_[rec.key_hash] = rec.info.id;
      api_keys_[rec.info.id] = std::move(rec);
    }
  } catch (const std::exception& ex) {
    std::cerr << "[auth] Failed parsing " << api_keys_file_ << ": " << ex.what() << "\n";
  }
}

void AuthManager::persist_api_keys_locked() const {
  nlohmann::json arr = nlohmann::json::array();
  for (const auto& [id, rec] : api_keys_) {
    arr.push_back({
        {"id", rec.info.id},
        {"name", rec.info.name},
        {"prefix", rec.info.prefix},
        {"scope", rec.info.scope},
        {"created_at", rec.info.created_at},
        {"last_used_at", rec.info.last_used_at},
        {"key_hash", rec.key_hash},
    });
  }
  write_file_0600_atomic(api_keys_file_, arr.dump(2) + "\n");
}

void AuthManager::prune_expired_locked(std::int64_t now) {
  for (auto it = sessions_.begin(); it != sessions_.end();) {
    auto& rec = it->second;
    if (rec.expires_at <= now) {
      token_to_session_.erase(rec.token_hash);
      if (!rec.prev_token_hash.empty()) {
        token_to_session_.erase(rec.prev_token_hash);
      }
      it = sessions_.erase(it);
      continue;
    }
    if (!rec.prev_token_hash.empty() && rec.prev_grace_until <= now) {
      token_to_session_.erase(rec.prev_token_hash);
      rec.prev_token_hash.clear();
      rec.prev_grace_until = 0;
    }
    ++it;
  }

  // Cap total active sessions by evicting oldest rotated session if over limit
  while (sessions_.size() > kMaxSessions) {
    auto oldest = sessions_.begin();
    for (auto it = sessions_.begin(); it != sessions_.end(); ++it) {
      if (it->second.rotated_at < oldest->second.rotated_at) {
        oldest = it;
      }
    }
    token_to_session_.erase(oldest->second.token_hash);
    if (!oldest->second.prev_token_hash.empty()) {
      token_to_session_.erase(oldest->second.prev_token_hash);
    }
    sessions_.erase(oldest);
  }
}

LoginResult AuthManager::login(std::string_view username, std::string_view password,
                               std::string_view remote_ip) {
  LoginResult res;
  if (!enabled_) {
    res.ok = true;
    res.username = username_.empty() ? "admin" : username_;
    return res;
  }

  const auto now = unix_now();
  const std::string ip_key(remote_ip);

  std::string expected_user;
  std::string expected_hash;
  {
    std::lock_guard<std::mutex> lock(mu_);
    auto& bucket = login_failures_[ip_key];
    if (bucket.window_start > 0 && (now - bucket.window_start) >= kRateLimitWindowSec) {
      bucket.failures = 0;
      bucket.window_start = 0;
    }
    if (bucket.failures >= kMaxLoginFailures) {
      res.rate_limited = true;
      res.retry_after_sec = static_cast<int>(kRateLimitWindowSec - (now - bucket.window_start));
      res.error = "too many failed login attempts";
      return res;
    }
    expected_user = username_;
    expected_hash = password_hash_;
  }

  // Verify PBKDF2 outside the lock so concurrent requests are not blocked
  const bool user_match = (username.size() == expected_user.size()) &&
                          (CRYPTO_memcmp(username.data(), expected_user.data(),
                                         expected_user.size()) == 0);
  const bool pass_match = verify_password(password, expected_hash);

  std::lock_guard<std::mutex> lock(mu_);
  if (!user_match || !pass_match) {
    auto& bucket = login_failures_[ip_key];
    if (bucket.window_start == 0) bucket.window_start = now;
    ++bucket.failures;
    res.error = "invalid username or password";
    return res;
  }

  login_failures_.erase(ip_key);
  prune_expired_locked(now);

  const std::string raw_token = random_hex(kTokenBytes);
  const std::string token_hash = sha256_hex(raw_token);

  SessionRecord rec;
  rec.id = random_hex(12);
  rec.username = expected_user;
  rec.token_hash = token_hash;
  rec.created_at = now;
  rec.rotated_at = now;
  rec.expires_at = now + config_.session_ttl_sec;

  token_to_session_[token_hash] = rec.id;
  sessions_[rec.id] = std::move(rec);
  prune_expired_locked(now);
  persist_sessions_locked();

  res.ok = true;
  res.cookie_token = raw_token;
  res.username = expected_user;
  return res;
}

SessionAuthResult AuthManager::authenticate_cookie(std::string_view raw_token, bool allow_rotate) {
  SessionAuthResult res;
  if (!enabled_) {
    res.authenticated = true;
    res.username = "admin";
    return res;
  }
  if (raw_token.empty()) {
    return res;
  }

  const std::string hash = sha256_hex(raw_token);
  const auto now = unix_now();

  std::lock_guard<std::mutex> lock(mu_);
  const auto tok_it = token_to_session_.find(hash);
  if (tok_it == token_to_session_.end()) {
    return res;
  }
  const auto ses_it = sessions_.find(tok_it->second);
  if (ses_it == sessions_.end()) {
    token_to_session_.erase(tok_it);
    return res;
  }

  SessionRecord& rec = ses_it->second;
  if (rec.expires_at <= now) {
    prune_expired_locked(now);
    persist_sessions_locked();
    return res;
  }

  const bool is_prev_token = (!rec.prev_token_hash.empty() && hash == rec.prev_token_hash);
  if (is_prev_token && rec.prev_grace_until <= now) {
    token_to_session_.erase(rec.prev_token_hash);
    rec.prev_token_hash.clear();
    rec.prev_grace_until = 0;
    return res;
  }

  res.authenticated = true;
  res.username = rec.username;

  // Automatic sliding session rotation: issue a fresh token after session_rotate_sec
  // and keep the old token valid for kRotationGraceSec so parallel requests never race.
  if (allow_rotate && !is_prev_token && (now - rec.rotated_at) >= config_.session_rotate_sec) {
    const std::string next_raw = random_hex(kTokenBytes);
    const std::string next_hash = sha256_hex(next_raw);

    if (!rec.prev_token_hash.empty()) {
      token_to_session_.erase(rec.prev_token_hash);
    }
    rec.prev_token_hash = rec.token_hash;
    rec.prev_grace_until = now + kRotationGraceSec;
    rec.token_hash = next_hash;
    rec.rotated_at = now;
    rec.expires_at = now + config_.session_ttl_sec;

    token_to_session_[next_hash] = rec.id;
    prune_expired_locked(now);
    persist_sessions_locked();

    res.rotated_cookie_token = next_raw;
  }

  return res;
}

SessionAuthResult AuthManager::authenticate_api_key(std::string_view raw_key) {
  SessionAuthResult res;
  if (raw_key.empty()) {
    return res;
  }
  const std::string hash = sha256_hex(raw_key);
  const auto now = unix_now();

  std::lock_guard<std::mutex> lock(mu_);
  const auto it = hash_to_api_key_.find(hash);
  if (it == hash_to_api_key_.end()) {
    return res;
  }
  const auto rec_it = api_keys_.find(it->second);
  if (rec_it == api_keys_.end()) {
    hash_to_api_key_.erase(it);
    return res;
  }

  auto& rec = rec_it->second;
  rec.info.last_used_at = now;
  if (now - last_api_keys_persist_ >= kApiKeyTouchPersistSec) {
    last_api_keys_persist_ = now;
    persist_api_keys_locked();
  }

  res.authenticated = true;
  res.username = username_.empty() ? "admin" : username_;
  res.via_api_key = true;
  res.api_key_id = rec.info.id;
  res.api_key_scope = rec.info.scope;
  return res;
}

SessionAuthResult AuthManager::authenticate_request(std::string_view cookie_header,
                                                    std::string_view auth_header,
                                                    std::string_view x_api_key_header,
                                                    bool allow_rotate) {
  if (!enabled_) {
    SessionAuthResult res;
    res.authenticated = true;
    res.username = username_.empty() ? "admin" : username_;
    return res;
  }
  const std::string api_key = extract_api_key(auth_header, x_api_key_header);
  if (!api_key.empty()) {
    // Explicit API key header must validate as an API key (fail closed, no cookie fallback).
    return authenticate_api_key(api_key);
  }
  const std::string cookie_token = extract_cookie(cookie_header, kCookieName);
  return authenticate_cookie(cookie_token, allow_rotate);
}

std::vector<ApiKeyInfo> AuthManager::list_api_keys() const {
  std::lock_guard<std::mutex> lock(mu_);
  std::vector<ApiKeyInfo> out;
  out.reserve(api_keys_.size());
  for (const auto& [id, rec] : api_keys_) {
    out.push_back(rec.info);
  }
  std::sort(out.begin(), out.end(), [](const ApiKeyInfo& a, const ApiKeyInfo& b) {
    return a.created_at > b.created_at;
  });
  return out;
}

CreateApiKeyResult AuthManager::create_api_key(std::string_view name, std::string_view scope) {
  CreateApiKeyResult res;
  const std::string_view trimmed = trim_ws(name);
  if (trimmed.empty() || trimmed.size() > 64) {
    res.error = "key name must be 1..64 characters";
    return res;
  }
  std::string norm_scope = scope.empty() ? "full" : std::string(trim_ws(scope));
  if (norm_scope != "full" && norm_scope != "read") {
    res.error = "scope must be 'full' or 'read'";
    return res;
  }

  std::error_code ec;
  std::filesystem::create_directories(config_.state_dir, ec);

  const auto now = unix_now();
  const std::string raw_key = std::string(kApiKeyPrefix) + random_hex(kTokenBytes);
  const std::string key_hash = sha256_hex(raw_key);

  std::lock_guard<std::mutex> lock(mu_);
  if (api_keys_.size() >= kMaxApiKeys) {
    res.error = "maximum number of API keys reached (" + std::to_string(kMaxApiKeys) + ")";
    return res;
  }

  ApiKeyRecord rec;
  rec.info.id = random_hex(8);
  rec.info.name = std::string(trimmed);
  rec.info.prefix = raw_key.substr(0, 12);
  rec.info.scope = norm_scope;
  rec.info.created_at = now;
  rec.info.last_used_at = 0;
  rec.key_hash = key_hash;

  hash_to_api_key_[key_hash] = rec.info.id;
  api_keys_[rec.info.id] = rec;
  last_api_keys_persist_ = now;
  persist_api_keys_locked();

  res.ok = true;
  res.raw_key = raw_key;
  res.info = rec.info;
  return res;
}

bool AuthManager::revoke_api_key(std::string_view id) {
  std::lock_guard<std::mutex> lock(mu_);
  const auto it = api_keys_.find(std::string(id));
  if (it == api_keys_.end()) {
    return false;
  }
  hash_to_api_key_.erase(it->second.key_hash);
  api_keys_.erase(it);
  last_api_keys_persist_ = unix_now();
  persist_api_keys_locked();
  return true;
}

void AuthManager::logout(std::string_view raw_token) {
  if (!enabled_ || raw_token.empty()) return;
  const std::string hash = sha256_hex(raw_token);

  std::lock_guard<std::mutex> lock(mu_);
  const auto tok_it = token_to_session_.find(hash);
  if (tok_it == token_to_session_.end()) return;

  const auto ses_it = sessions_.find(tok_it->second);
  if (ses_it != sessions_.end()) {
    token_to_session_.erase(ses_it->second.token_hash);
    if (!ses_it->second.prev_token_hash.empty()) {
      token_to_session_.erase(ses_it->second.prev_token_hash);
    }
    sessions_.erase(ses_it);
    persist_sessions_locked();
  } else {
    token_to_session_.erase(tok_it);
  }
}

} // namespace ltseed
