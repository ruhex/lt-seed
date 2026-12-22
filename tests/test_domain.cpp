#include "auth.hpp"
#include "settings_store.hpp"
#include "smart_queue.hpp"

#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <unordered_map>

using namespace ltseed;

int main() {
  using Clock = SmartQueueScheduler::Clock;
  const auto t0 = Clock::now();
  const std::int64_t unix0 = 1700000000;

  // 1. SmartQueueScheduler: favorite always outranks non-favorite, smaller finishes first
  {
    SmartQueueScheduler sq;
    SmartQueueSettings cfg;
    cfg.enabled = true;
    cfg.strategy = "balanced";
    cfg.min_active = 2;
    cfg.max_active = 5;
    sq.configure(cfg, 50.0 * 1024 * 1024, t0);

    std::unordered_map<std::string, TorrentRow> rows;
    TorrentRow large;
    large.id = "aaa"; large.size = 50LL * 1024 * 1024 * 1024; large.bytes_left = large.size;
    large.status = "queued"; large.added_at = unix0 - 100; large.queue_pos = 0;

    TorrentRow small_item;
    small_item.id = "bbb"; small_item.size = 100LL * 1024 * 1024; small_item.bytes_left = small_item.size;
    small_item.status = "queued"; small_item.added_at = unix0 - 50; small_item.queue_pos = 1;

    TorrentRow fav_item;
    fav_item.id = "ccc"; fav_item.size = 20LL * 1024 * 1024 * 1024; fav_item.bytes_left = fav_item.size;
    fav_item.status = "queued"; fav_item.favorite = true; fav_item.added_at = unix0 - 10; fav_item.queue_pos = 2;

    rows[large.id] = large;
    rows[small_item.id] = small_item;
    rows[fav_item.id] = fav_item;

    auto dec = sq.evaluate(rows, t0 + std::chrono::seconds(16), unix0, true);
    assert(dec.should_reorder);
    assert(dec.ordered_ids.size() == 3);
    assert(dec.ordered_ids[0] == "ccc"); // favorite first
    assert(dec.ordered_ids[1] == "bbb"); // small before large
    assert(dec.ordered_ids[2] == "aaa");
  }

  // 2. SmartQueueScheduler: 25s saturation probe -> rollback when gain < 7%
  {
    SmartQueueScheduler sq;
    SmartQueueSettings cfg;
    cfg.enabled = true;
    cfg.min_active = 2;
    cfg.max_active = 6;
    sq.configure(cfg, 60.0 * 1024 * 1024, t0); // auto target = 46.8 MiB/s

    std::unordered_map<std::string, TorrentRow> rows;
    TorrentRow a; a.id = "a"; a.status = "downloading"; a.dl_rate = 10LL * 1024 * 1024; a.queue_pos = 0;
    TorrentRow b; b.id = "b"; b.status = "downloading"; b.dl_rate = 10LL * 1024 * 1024; b.queue_pos = 1;
    TorrentRow c; c.id = "c"; c.status = "queued"; c.dl_rate = 0; c.queue_pos = 2;
    rows["a"] = a; rows["b"] = b; rows["c"] = c;

    // Step 1: t+20s -> triggers probe scale-up (2 -> 3) because 20 MiB/s < 46.8 MiB/s
    auto d1 = sq.evaluate(rows, t0 + std::chrono::seconds(20), unix0 + 20, false);
    assert(d1.slots_changed);
    assert(d1.active_downloads == 3);
    assert(!sq.saturated());

    // Step 2: t+46s (26s probe elapsed), total speed stayed ~20.2 MiB/s (<7% gain) -> rollback to 2 + saturated
    auto d2 = sq.evaluate(rows, t0 + std::chrono::seconds(46), unix0 + 46, false);
    assert(d2.slots_changed);
    assert(d2.active_downloads == 2);
    assert(sq.saturated());
  }

  // 3. SettingsStore round-trip including add_torrents_paused & learned peak
  {
    const auto tmp = std::filesystem::temp_directory_path() / "ltseed_test_settings.json";
    std::error_code ec;
    std::filesystem::remove(tmp, ec);

    SettingsStore store(tmp);
    PersistedState st;
    st.upload_multiplier = 2.4;
    st.block_tracker_stats = true;
    st.add_torrents_paused = true;
    st.idle_cache_evict_min = 30;
    st.smart_queue.strategy = "srpt";
    st.smart_queue.min_active = 2;
    st.smart_queue.max_active = 9;
    st.smart_queue_learned_peak_bps = 55.0 * 1024 * 1024;
    st.favorites.insert("deadbeef");
    assert(store.save(st));

    DaemonConfig cli;
    const PersistedState loaded = store.load(cli);
    assert(loaded.add_torrents_paused == true);
    assert(loaded.block_tracker_stats == true);
    assert(loaded.idle_cache_evict_min == 30);
    assert(loaded.smart_queue.strategy == "srpt");
    assert(loaded.smart_queue.min_active == 2);
    assert(loaded.smart_queue.max_active == 9);
    assert(loaded.favorites.count("deadbeef") == 1);
    assert(loaded.smart_queue_learned_peak_bps > 54.0 * 1024 * 1024);

    std::filesystem::remove(tmp, ec);
  }

  // 4. AuthManager API keys: generation, hash-only persistence, Bearer/X-API-Key extraction, scopes & revoke
  {
    const auto state_dir = std::filesystem::temp_directory_path() / "ltseed_test_apikeys";
    std::error_code ec;
    std::filesystem::remove_all(state_dir, ec);

    DaemonConfig cfg;
    cfg.state_dir = state_dir;
    cfg.auth_enabled = true;
    cfg.auth_user = "admin";
    cfg.auth_password = "unit-test-password";

    std::string full_key, read_key, full_id;
    {
      AuthManager auth(cfg);
      auth.init();

      assert(AuthManager::extract_api_key("Bearer lts_abc123", "") == "lts_abc123");
      assert(AuthManager::extract_api_key("bearer   lts_abc123 ", "") == "lts_abc123");
      assert(AuthManager::extract_api_key("Bearer ignored", "lts_direct") == "lts_direct");
      assert(AuthManager::extract_api_key("Basic dXNlcjpwYXNz", "") == "");

      // Create full-access and read-only keys
      const auto k1 = auth.create_api_key("Bot Full", "full");
      assert(k1.ok && k1.raw_key.rfind("lts_", 0) == 0 && k1.raw_key.size() == 68);
      assert(k1.info.scope == "full" && k1.info.prefix == k1.raw_key.substr(0, 12));
      full_key = k1.raw_key;
      full_id = k1.info.id;

      const auto k2 = auth.create_api_key("Monitor Read", "read");
      assert(k2.ok && k2.info.scope == "read");
      read_key = k2.raw_key;

      // Reject invalid inputs
      assert(!auth.create_api_key("   ", "full").ok);
      assert(!auth.create_api_key("Bad Scope", "admin").ok);

      // Verify raw key is NEVER stored in api_keys.json (only SHA-256 hash)
      std::ifstream f(state_dir / "api_keys.json");
      std::ostringstream ss;
      ss << f.rdbuf();
      const std::string disk = ss.str();
      assert(disk.find(full_key) == std::string::npos);
      assert(disk.find(AuthManager::sha256_hex(full_key)) != std::string::npos);

      // Login to get a valid cookie and test fail-closed behavior when bad API key is also sent
      const auto lr = auth.login("admin", "unit-test-password", "127.0.0.1");
      assert(lr.ok);
      const std::string cookie_hdr = "ltseed_sid=" + lr.cookie_token;

      const auto via_cookie = auth.authenticate_request(cookie_hdr, "", "", false);
      assert(via_cookie.authenticated && !via_cookie.via_api_key && via_cookie.can_write() &&
             via_cookie.can_manage_keys());

      const auto bad_key_with_cookie = auth.authenticate_request(cookie_hdr, "Bearer lts_invalid", "", false);
      assert(!bad_key_with_cookie.authenticated);

      const auto via_full = auth.authenticate_request("", "Bearer " + full_key, "", false);
      assert(via_full.authenticated && via_full.via_api_key && via_full.can_write() &&
             !via_full.can_manage_keys());

      const auto via_read = auth.authenticate_request("", "", read_key, false);
      assert(via_read.authenticated && via_read.via_api_key && !via_read.can_write() &&
             !via_read.can_manage_keys());
    }

    // Reload from disk and verify persistence + revoke
    {
      AuthManager auth2(cfg);
      auth2.init();
      assert(auth2.list_api_keys().size() == 2);
      assert(auth2.authenticate_api_key(full_key).authenticated);
      assert(auth2.authenticate_api_key(read_key).authenticated);

      assert(auth2.revoke_api_key(full_id));
      assert(!auth2.revoke_api_key(full_id));
      assert(!auth2.authenticate_api_key(full_key).authenticated);
      assert(auth2.authenticate_api_key(read_key).authenticated);
      assert(auth2.list_api_keys().size() == 1);
    }

    std::filesystem::remove_all(state_dir, ec);
  }

  std::cout << "ALL DOMAIN UNIT TESTS PASSED!\n";
  return 0;
}
