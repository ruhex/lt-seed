#pragma once

#include "auth.hpp"
#include "engine.hpp"

#include <string>
#include <string_view>

#include <boost/beast/http.hpp>
#include <nlohmann/json.hpp>

namespace ltseed {

namespace http = boost::beast::http;

std::string_view strip_query(std::string_view target);
bool is_https_forwarded(const http::request<http::string_body>& req);
bool is_same_origin_or_absent(const http::request<http::string_body>& req);
void set_security_headers(http::response<http::string_body>& res);
http::response<http::string_body> make_json_response(
    http::status status, const nlohmann::json& body, unsigned version, bool keep_alive);

// Presentation-layer REST router separated from Boost.Beast transport (SRP).
class HttpRouter {
public:
  HttpRouter(TorrentEngine& engine, AuthManager& auth) : engine_(engine), auth_(auth) {}

  http::response<http::string_body> handle(const http::request<http::string_body>& req,
                                           const std::string& remote_ip) const;

private:
  struct RequestCtx {
    const http::request<http::string_body>& req;
    std::string_view path;
    unsigned ver;
    bool ka;
    bool is_https;
    const std::string& remote_ip;
    const SessionAuthResult* auth_res = nullptr;

    http::response<http::string_body> json(http::status status, const nlohmann::json& body,
                                           const AuthManager& auth) const;
  };

  std::optional<http::response<http::string_body>> handle_auth(
      const RequestCtx& ctx, const std::string& cookie_token) const;
  std::optional<http::response<http::string_body>> handle_api_keys(const RequestCtx& ctx) const;
  std::optional<http::response<http::string_body>> handle_settings(const RequestCtx& ctx) const;
  std::optional<http::response<http::string_body>> handle_torrents(const RequestCtx& ctx) const;

  TorrentEngine& engine_;
  AuthManager& auth_;
};

} // namespace ltseed
