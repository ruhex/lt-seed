#include "http_router.hpp"

#include "embedded_index_html.hpp"

#include <cctype>
#include <optional>
#include <unordered_map>
#include <vector>

namespace ltseed {

namespace {

std::string url_decode(std::string_view in) {
  auto hex_val = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  std::string out;
  out.reserve(in.size());
  for (std::size_t i = 0; i < in.size(); ++i) {
    if (in[i] == '+') {
      out.push_back(' ');
    } else if (in[i] == '%' && i + 2 < in.size()) {
      const int hi = hex_val(in[i + 1]);
      const int lo = hex_val(in[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out.push_back(static_cast<char>((hi << 4) | lo));
        i += 2;
        continue;
      }
      out.push_back(in[i]);
    } else {
      out.push_back(in[i]);
    }
  }
  return out;
}

std::unordered_map<std::string, std::string> parse_query_params(std::string_view target) {
  std::unordered_map<std::string, std::string> params;
  const auto q = target.find('?');
  if (q == std::string_view::npos) return params;
  std::string_view qs = target.substr(q + 1);
  std::size_t pos = 0;
  while (pos < qs.size()) {
    const auto amp = qs.find('&', pos);
    const std::string_view pair =
        qs.substr(pos, amp == std::string_view::npos ? amp : amp - pos);
    if (!pair.empty()) {
      const auto eq = pair.find('=');
      if (eq == std::string_view::npos) {
        params[url_decode(pair)] = "";
      } else {
        params[url_decode(pair.substr(0, eq))] = url_decode(pair.substr(eq + 1));
      }
    }
    if (amp == std::string_view::npos) break;
    pos = amp + 1;
  }
  return params;
}

nlohmann::json api_key_info_json(const ApiKeyInfo& k) {
  return nlohmann::json{
      {"id", k.id},
      {"name", k.name},
      {"prefix", k.prefix},
      {"scope", k.scope},
      {"created_at", k.created_at},
      {"last_used_at", k.last_used_at},
  };
}

} // namespace

std::string_view strip_query(std::string_view target) {
  const auto q = target.find('?');
  return q == std::string_view::npos ? target : target.substr(0, q);
}

bool is_https_forwarded(const http::request<http::string_body>& req) {
  const auto it = req.find("X-Forwarded-Proto");
  if (it != req.end()) {
    const std::string_view proto = it->value();
    if (proto == "https" || proto == "HTTPS") return true;
  }
  return false;
}

bool is_same_origin_or_absent(const http::request<http::string_body>& req) {
  const auto origin_it = req.find(http::field::origin);
  if (origin_it == req.end()) return true;
  std::string_view origin = origin_it->value();
  if (origin.empty() || origin == "null") return false;

  const auto scheme_pos = origin.find("://");
  if (scheme_pos == std::string_view::npos) return false;
  std::string_view origin_host = origin.substr(scheme_pos + 3);
  const auto slash = origin_host.find('/');
  if (slash != std::string_view::npos) origin_host = origin_host.substr(0, slash);

  const std::string_view host = req[http::field::host];
  return !host.empty() && origin_host == host;
}

void set_security_headers(http::response<http::string_body>& res) {
  res.set(http::field::server, "LT-Seed/0.1.0");
  res.set("X-Content-Type-Options", "nosniff");
  res.set("X-Frame-Options", "DENY");
  res.set("Referrer-Policy", "no-referrer");
}

http::response<http::string_body> make_json_response(
    http::status status, const nlohmann::json& body, unsigned version, bool keep_alive) {
  http::response<http::string_body> res{status, version};
  set_security_headers(res);
  res.set(http::field::content_type, "application/json; charset=utf-8");
  res.set(http::field::cache_control, "no-store");
  res.keep_alive(keep_alive);
  res.body() = body.dump();
  res.prepare_payload();
  return res;
}

http::response<http::string_body> HttpRouter::RequestCtx::json(
    http::status status, const nlohmann::json& body, const AuthManager& auth) const {
  auto res = make_json_response(status, body, ver, ka);
  if (auth_res && auth_res->rotated_cookie_token) {
    res.set(http::field::set_cookie,
            auth.make_set_cookie_header(*auth_res->rotated_cookie_token, is_https));
  }
  return res;
}

http::response<http::string_body> HttpRouter::handle(const http::request<http::string_body>& req,
                                                     const std::string& remote_ip) const {
  const std::string_view path = strip_query(req.target());
  RequestCtx ctx{req, path, req.version(), req.keep_alive(), is_https_forwarded(req), remote_ip};
  const std::string cookie_token =
      AuthManager::extract_cookie(req[http::field::cookie], AuthManager::kCookieName);
  const std::string api_key_header =
      AuthManager::extract_api_key(req[http::field::authorization], req["X-API-Key"]);

  // CSRF mitigation for cookie-authenticated state-changing browser requests.
  // Requests authenticating via explicit API key header are not vulnerable to cookie CSRF.
  if (api_key_header.empty() && req.method() != http::verb::get &&
      req.method() != http::verb::head && !is_same_origin_or_absent(req)) {
    return make_json_response(http::status::forbidden,
                              {{"error", "cross-origin request rejected"}}, ctx.ver, ctx.ka);
  }

  // Public endpoints
  if (req.method() == http::verb::get && path == "/api/health") {
    return make_json_response(http::status::ok, {{"ok", true}}, ctx.ver, ctx.ka);
  }

  if (req.method() == http::verb::get && (path == "/" || path == "/index.html")) {
    const SessionAuthResult ar = auth_.authenticate_cookie(cookie_token, /*allow_rotate=*/true);
    http::response<http::string_body> res{http::status::ok, ctx.ver};
    set_security_headers(res);
    res.set(http::field::content_type, "text/html; charset=utf-8");
    res.set(http::field::cache_control, "no-cache");
    res.keep_alive(ctx.ka);
    if (ar.rotated_cookie_token) {
      res.set(http::field::set_cookie,
              auth_.make_set_cookie_header(*ar.rotated_cookie_token, ctx.is_https));
    }
    res.body().assign(assets::kIndexHtml().data(), assets::kIndexHtml().size());
    res.prepare_payload();
    return res;
  }

  if (auto auth_reply = handle_auth(ctx, cookie_token)) {
    return std::move(*auth_reply);
  }

  // Protected API middleware (supports both Web UI session cookie and external API key)
  const SessionAuthResult auth_res = auth_.authenticate_request(
      req[http::field::cookie], req[http::field::authorization], req["X-API-Key"],
      /*allow_rotate=*/true);
  if (!auth_res.authenticated) {
    return make_json_response(http::status::unauthorized, {{"error", "unauthorized"}}, ctx.ver,
                              ctx.ka);
  }
  ctx.auth_res = &auth_res;

  // Enforce read-only API key scope on all mutating endpoints
  if (req.method() != http::verb::get && req.method() != http::verb::head &&
      !auth_res.can_write()) {
    return ctx.json(http::status::forbidden, {{"error", "api key has read-only scope"}}, auth_);
  }

  if (auto res = handle_api_keys(ctx)) return std::move(*res);
  if (auto res = handle_settings(ctx)) return std::move(*res);
  if (auto res = handle_torrents(ctx)) return std::move(*res);

  return ctx.json(http::status::not_found, {{"error", "not found"}}, auth_);
}

std::optional<http::response<http::string_body>> HttpRouter::handle_api_keys(
    const RequestCtx& ctx) const {
  const auto& req = ctx.req;
  if (ctx.path != "/api/keys" && ctx.path.rfind("/api/keys/", 0) != 0) {
    return std::nullopt;
  }
  if (!ctx.auth_res || !ctx.auth_res->can_manage_keys()) {
    return ctx.json(http::status::forbidden,
                    {{"error", "API keys can only be managed via Web UI session"}}, auth_);
  }

  if (req.method() == http::verb::get && ctx.path == "/api/keys") {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& k : auth_.list_api_keys()) {
      arr.push_back(api_key_info_json(k));
    }
    return ctx.json(http::status::ok, {{"keys", std::move(arr)}}, auth_);
  }

  if (req.method() == http::verb::post && ctx.path == "/api/keys") {
    try {
      const auto body = nlohmann::json::parse(req.body());
      const std::string name = body.value("name", "");
      const std::string scope = body.value("scope", "full");
      const auto created = auth_.create_api_key(name, scope);
      if (!created.ok) {
        return ctx.json(http::status::bad_request, {{"error", created.error}}, auth_);
      }
      return ctx.json(http::status::created,
                      {{"ok", true},
                       {"key", created.raw_key},
                       {"record", api_key_info_json(created.info)}},
                      auth_);
    } catch (const std::exception& ex) {
      return ctx.json(http::status::bad_request, {{"error", ex.what()}}, auth_);
    }
  }

  if (req.method() == http::verb::delete_ && ctx.path.rfind("/api/keys/", 0) == 0) {
    constexpr std::string_view kPrefix = "/api/keys/";
    const std::string_view key_id = ctx.path.substr(kPrefix.size());
    if (key_id.empty() || key_id.find('/') != std::string_view::npos) {
      return ctx.json(http::status::bad_request, {{"error", "invalid key id"}}, auth_);
    }
    if (!auth_.revoke_api_key(key_id)) {
      return ctx.json(http::status::not_found, {{"error", "api key not found"}}, auth_);
    }
    return ctx.json(http::status::ok, {{"ok", true}, {"id", std::string(key_id)}}, auth_);
  }

  return std::nullopt;
}

std::optional<http::response<http::string_body>> HttpRouter::handle_auth(
    const RequestCtx& ctx, const std::string& cookie_token) const {
  const auto& req = ctx.req;
  if ((req.method() == http::verb::get && ctx.path == "/api/auth/me") ||
      (req.method() == http::verb::post && ctx.path == "/api/auth/refresh")) {
    const SessionAuthResult ar = auth_.authenticate_cookie(cookie_token, /*allow_rotate=*/true);
    if (!ar.authenticated) {
      return make_json_response(
          http::status::unauthorized,
          {{"authenticated", false}, {"auth_enabled", auth_.enabled()}}, ctx.ver, ctx.ka);
    }
    auto res = make_json_response(
        http::status::ok,
        {{"authenticated", true},
         {"username", ar.username},
         {"auth_enabled", auth_.enabled()},
         {"rotated", ar.rotated_cookie_token.has_value()}},
        ctx.ver, ctx.ka);
    if (ar.rotated_cookie_token) {
      res.set(http::field::set_cookie,
              auth_.make_set_cookie_header(*ar.rotated_cookie_token, ctx.is_https));
    }
    return res;
  }

  if (req.method() == http::verb::post && ctx.path == "/api/auth/login") {
    try {
      const auto body = nlohmann::json::parse(req.body());
      const std::string user = body.value("username", "");
      const std::string pass = body.value("password", "");
      if (user.empty() || pass.empty()) {
        return make_json_response(http::status::bad_request,
                                  {{"error", "username and password are required"}}, ctx.ver,
                                  ctx.ka);
      }
      const LoginResult lr = auth_.login(user, pass, ctx.remote_ip);
      if (lr.rate_limited) {
        auto res = make_json_response(http::status::too_many_requests,
                                      {{"error", lr.error}, {"retry_after", lr.retry_after_sec}},
                                      ctx.ver, ctx.ka);
        res.set(http::field::retry_after, std::to_string(lr.retry_after_sec));
        return res;
      }
      if (!lr.ok) {
        return make_json_response(http::status::unauthorized, {{"error", lr.error}}, ctx.ver,
                                  ctx.ka);
      }
      auto res = make_json_response(http::status::ok, {{"ok", true}, {"username", lr.username}},
                                    ctx.ver, ctx.ka);
      if (auth_.enabled()) {
        res.set(http::field::set_cookie,
                auth_.make_set_cookie_header(lr.cookie_token, ctx.is_https));
      }
      return res;
    } catch (const std::exception& ex) {
      return make_json_response(http::status::bad_request, {{"error", ex.what()}}, ctx.ver, ctx.ka);
    }
  }

  if (req.method() == http::verb::post && ctx.path == "/api/auth/logout") {
    auth_.logout(cookie_token);
    auto res = make_json_response(http::status::ok, {{"ok", true}}, ctx.ver, ctx.ka);
    res.set(http::field::set_cookie, auth_.make_set_cookie_header("", ctx.is_https));
    return res;
  }

  return std::nullopt;
}

std::optional<http::response<http::string_body>> HttpRouter::handle_settings(
    const RequestCtx& ctx) const {
  const auto& req = ctx.req;

  if (req.method() == http::verb::get && ctx.path == "/api/settings") {
    return ctx.json(http::status::ok, engine_.settings_json(), auth_);
  }

  if (req.method() == http::verb::post && ctx.path == "/api/cache/evict") {
    const std::size_t queued = engine_.evict_idle_cache_now();
    return ctx.json(http::status::ok, {{"ok", true}, {"queued", queued}}, auth_);
  }

  if (req.method() == http::verb::post && ctx.path == "/api/settings") {
    try {
      const auto body = nlohmann::json::parse(req.body());
      bool updated_any = false;

      if (body.contains("upload_multiplier")) {
        if (!body["upload_multiplier"].is_number()) {
          return ctx.json(http::status::bad_request, {{"error", "upload_multiplier must be numeric"}},
                          auth_);
        }
        std::string err;
        if (!engine_.set_upload_multiplier(body["upload_multiplier"].get<double>(), err)) {
          return ctx.json(http::status::bad_request, {{"error", err}}, auth_);
        }
        updated_any = true;
      }

      if (body.contains("block_tracker_stats")) {
        if (!body["block_tracker_stats"].is_boolean()) {
          return ctx.json(http::status::bad_request,
                          {{"error", "block_tracker_stats must be boolean"}}, auth_);
        }
        engine_.set_block_tracker_stats(body["block_tracker_stats"].get<bool>());
        updated_any = true;
      }

      if (body.contains("add_torrents_paused")) {
        if (!body["add_torrents_paused"].is_boolean()) {
          return ctx.json(http::status::bad_request,
                          {{"error", "add_torrents_paused must be boolean"}}, auth_);
        }
        engine_.set_add_torrents_paused(body["add_torrents_paused"].get<bool>());
        updated_any = true;
      }

      if (body.contains("client_profile")) {
        if (!body["client_profile"].is_string()) {
          return ctx.json(http::status::bad_request, {{"error", "client_profile must be a string"}},
                          auth_);
        }
        std::optional<std::string> fp, ua, hv;
        if (body.contains("peer_fingerprint") && body["peer_fingerprint"].is_string()) {
          fp = body["peer_fingerprint"].get<std::string>();
        }
        if (body.contains("user_agent") && body["user_agent"].is_string()) {
          ua = body["user_agent"].get<std::string>();
        }
        if (body.contains("handshake_client_version") &&
            body["handshake_client_version"].is_string()) {
          hv = body["handshake_client_version"].get<std::string>();
        }
        std::string err;
        if (!engine_.set_client_profile(body["client_profile"].get<std::string>(), fp, ua, hv,
                                        err)) {
          return ctx.json(http::status::bad_request, {{"error", err}}, auth_);
        }
        updated_any = true;
      }

      const bool has_net = body.contains("bt_port") || body.contains("encryption_mode") ||
                           body.contains("enable_utp") || body.contains("enable_dht") ||
                           body.contains("enable_pex") || body.contains("enable_lsd") ||
                           body.contains("enable_upnp");
      if (has_net) {
        std::string err;
        if (!engine_.update_network_settings(body, err)) {
          return ctx.json(http::status::bad_request, {{"error", err}}, auth_);
        }
        updated_any = true;
      }

      if (body.contains("idle_cache_evict_min")) {
        if (!body["idle_cache_evict_min"].is_number_integer()) {
          return ctx.json(http::status::bad_request,
                          {{"error", "idle_cache_evict_min must be an integer (0..1440)"}}, auth_);
        }
        std::string err;
        if (!engine_.set_idle_cache_evict_min(body["idle_cache_evict_min"].get<int>(), err)) {
          return ctx.json(http::status::bad_request, {{"error", err}}, auth_);
        }
        updated_any = true;
      }

      const bool has_sq = body.contains("smart_queue_enabled") ||
                          body.contains("smart_queue_strategy") ||
                          body.contains("smart_queue_min_active") ||
                          body.contains("smart_queue_max_active") ||
                          body.contains("smart_queue_slow_kib") ||
                          body.contains("smart_queue_target_mib") ||
                          body.contains("smart_queue_reset_peak");
      if (has_sq) {
        std::string err;
        if (!engine_.update_smart_queue_settings(body, err)) {
          return ctx.json(http::status::bad_request, {{"error", err}}, auth_);
        }
        updated_any = true;
      }

      if (!updated_any) {
        return ctx.json(http::status::bad_request,
                        {{"error", "no recognized settings fields provided"}}, auth_);
      }
      return ctx.json(http::status::ok, engine_.settings_json(), auth_);
    } catch (const std::exception& ex) {
      return ctx.json(http::status::bad_request, {{"error", ex.what()}}, auth_);
    }
  }

  return std::nullopt;
}

std::optional<http::response<http::string_body>> HttpRouter::handle_torrents(
    const RequestCtx& ctx) const {
  const auto& req = ctx.req;

  if (req.method() == http::verb::get &&
      (ctx.path == "/api/stats" || ctx.path == "/api/telemetry")) {
    return ctx.json(http::status::ok, engine_.stats_json(), auth_);
  }

  if (req.method() == http::verb::get && ctx.path == "/api/torrents") {
    const auto params = parse_query_params(req.target());
    TorrentEngine::TorrentQueryFilter filter;
    if (const auto it = params.find("status"); it != params.end()) {
      filter.status = it->second;
    }
    if (const auto it = params.find("q"); it != params.end()) {
      filter.query = it->second;
    }
    if (const auto it = params.find("favorite"); it != params.end() && !it->second.empty()) {
      if (it->second == "true" || it->second == "1") filter.favorite = true;
      else if (it->second == "false" || it->second == "0") filter.favorite = false;
      else {
        return ctx.json(http::status::bad_request, {{"error", "invalid favorite parameter"}},
                        auth_);
      }
    }
    try {
      if (const auto it = params.find("min_ratio"); it != params.end() && !it->second.empty()) {
        filter.min_ratio = std::stod(it->second);
      }
      if (const auto it = params.find("max_ratio"); it != params.end() && !it->second.empty()) {
        filter.max_ratio = std::stod(it->second);
      }
    } catch (...) {
      return ctx.json(http::status::bad_request, {{"error", "invalid ratio filter parameter"}},
                      auth_);
    }
    return ctx.json(http::status::ok, engine_.torrents_json(filter), auth_);
  }

  if (req.method() == http::verb::get && ctx.path.rfind("/api/torrents/", 0) == 0 &&
      ctx.path.ends_with("/files")) {
    constexpr std::string_view kPrefix = "/api/torrents/";
    constexpr std::string_view kSuffix = "/files";
    const std::string_view id =
        ctx.path.substr(kPrefix.size(), ctx.path.size() - kPrefix.size() - kSuffix.size());
    const auto info = engine_.get_torrent_files(id);
    if (!info) {
      return ctx.json(http::status::not_found, {{"error", "torrent not found"}}, auth_);
    }
    nlohmann::json files_arr = nlohmann::json::array();
    for (const auto& f : info->files) {
      files_arr.push_back({
          {"index", f.index},
          {"path", f.rel_path},
          {"size", f.size},
          {"done", f.done},
          {"exists", f.exists},
      });
    }
    return ctx.json(http::status::ok,
                    {{"id", info->id},
                     {"name", info->name},
                     {"save_path", info->save_path},
                     {"files", std::move(files_arr)}},
                    auth_);
  }

  if (req.method() == http::verb::post && ctx.path == "/api/torrents/add") {
    const auto ct = req[http::field::content_type];
    if (ct.find("application/octet-stream") != std::string_view::npos ||
        ct.find("application/x-bittorrent") != std::string_view::npos) {
      std::string err;
      if (!engine_.add_torrent_buffer(req.body(), {}, err)) {
        return ctx.json(http::status::bad_request, {{"error", err}}, auth_);
      }
      return ctx.json(http::status::ok, {{"added", 1}}, auth_);
    }
    try {
      const auto body = nlohmann::json::parse(req.body());
      const std::string save_path = body.value("save_path", "");
      int added = 0;
      std::vector<std::string> errors;
      if (body.contains("magnets") && body["magnets"].is_array()) {
        for (const auto& item : body["magnets"]) {
          if (!item.is_string()) continue;
          std::string err;
          if (engine_.add_magnet(item.get<std::string>(), save_path, err)) ++added;
          else errors.push_back(std::move(err));
        }
      }
      return ctx.json(http::status::ok, {{"added", added}, {"errors", errors}}, auth_);
    } catch (const std::exception& ex) {
      return ctx.json(http::status::bad_request, {{"error", ex.what()}}, auth_);
    }
  }

  if (req.method() == http::verb::post && ctx.path == "/api/torrents/favorite") {
    try {
      const auto body = nlohmann::json::parse(req.body());
      if (!body.contains("id") || !body["id"].is_string() || !body.contains("favorite") ||
          !body["favorite"].is_boolean()) {
        return ctx.json(http::status::bad_request,
                        {{"error", "id (string) and favorite (boolean) are required"}}, auth_);
      }
      const std::string id = body["id"].get<std::string>();
      const bool fav = body["favorite"].get<bool>();
      if (!engine_.set_favorite(id, fav)) {
        return ctx.json(http::status::not_found, {{"error", "torrent not found"}}, auth_);
      }
      return ctx.json(http::status::ok, {{"ok", true}, {"id", id}, {"favorite", fav}}, auth_);
    } catch (const std::exception& ex) {
      return ctx.json(http::status::bad_request, {{"error", ex.what()}}, auth_);
    }
  }

  if (req.method() == http::verb::post && ctx.path == "/api/torrents/action") {
    try {
      const auto body = nlohmann::json::parse(req.body());
      const std::string action = body.value("action", "");
      const bool delete_files = body.value("delete_files", false);
      std::vector<std::string> ids;
      if (body.contains("ids") && body["ids"].is_array()) {
        for (const auto& item : body["ids"]) {
          if (item.is_string()) ids.push_back(item.get<std::string>());
        }
      }
      if (action != "pause" && action != "resume" && action != "delete") {
        return ctx.json(http::status::bad_request, {{"error", "invalid action"}}, auth_);
      }
      const auto affected = engine_.bulk_action(action, ids, delete_files);
      return ctx.json(http::status::ok, {{"ok", true}, {"affected", affected}}, auth_);
    } catch (const std::exception& ex) {
      return ctx.json(http::status::bad_request, {{"error", ex.what()}}, auth_);
    }
  }

  // RESTful per-torrent shortcuts for external services:
  //   GET    /api/torrents/<id>
  //   POST   /api/torrents/<id>/pause
  //   POST   /api/torrents/<id>/resume
  //   DELETE /api/torrents/<id>[?delete_files=true]
  if (ctx.path.rfind("/api/torrents/", 0) == 0) {
    constexpr std::string_view kPrefix = "/api/torrents/";
    const std::string_view rest = ctx.path.substr(kPrefix.size());
    const auto slash = rest.find('/');

    if (slash == std::string_view::npos && !rest.empty()) {
      if (req.method() == http::verb::get) {
        const auto row = engine_.torrent_json(rest);
        if (!row) {
          return ctx.json(http::status::not_found, {{"error", "torrent not found"}}, auth_);
        }
        return ctx.json(http::status::ok, *row, auth_);
      }
      if (req.method() == http::verb::delete_) {
        const auto params = parse_query_params(req.target());
        bool delete_files = false;
        if (const auto it = params.find("delete_files"); it != params.end()) {
          delete_files = (it->second == "true" || it->second == "1");
        }
        const auto affected =
            engine_.bulk_action("delete", std::vector<std::string>{std::string(rest)},
                                delete_files);
        if (affected == 0) {
          return ctx.json(http::status::not_found, {{"error", "torrent not found"}}, auth_);
        }
        return ctx.json(http::status::ok,
                        {{"ok", true},
                         {"id", std::string(rest)},
                         {"deleted_files", delete_files}},
                        auth_);
      }
    } else if (slash != std::string_view::npos && req.method() == http::verb::post) {
      const std::string_view id = rest.substr(0, slash);
      const std::string_view action_tail = rest.substr(slash + 1);
      if (!id.empty() && (action_tail == "pause" || action_tail == "resume")) {
        const auto affected =
            engine_.bulk_action(action_tail, std::vector<std::string>{std::string(id)}, false);
        if (affected == 0) {
          return ctx.json(http::status::not_found, {{"error", "torrent not found"}}, auth_);
        }
        return ctx.json(http::status::ok,
                        {{"ok", true},
                         {"id", std::string(id)},
                         {"action", std::string(action_tail)}},
                        auth_);
      }
    }
  }

  return std::nullopt;
}

} // namespace ltseed
