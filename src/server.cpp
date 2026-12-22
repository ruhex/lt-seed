#include "server.hpp"

#include "download_stream.hpp"
#include "http_router.hpp"
#include "port_check.hpp"

#include <chrono>
#include <deque>
#include <iostream>
#include <optional>
#include <thread>
#include <utility>

#include <boost/asio/dispatch.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/strand.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/websocket.hpp>
#include <nlohmann/json.hpp>

namespace ltseed {

namespace beast = boost::beast;
namespace http = beast::http;
namespace websocket = beast::websocket;
namespace net = boost::asio;
using tcp = net::ip::tcp;

// ---------------------------------------------------------------------------
// WebSocket session with strand-serialized outbound queue
// ---------------------------------------------------------------------------
class WsSession : public std::enable_shared_from_this<WsSession> {
public:
  WsSession(tcp::socket&& socket, std::shared_ptr<WsHub> hub, TorrentEngine& engine)
      : ws_(std::move(socket)), hub_(std::move(hub)), engine_(engine) {}

  template <class Body, class Allocator>
  void run(http::request<Body, http::basic_fields<Allocator>> req) {
    ws_.set_option(websocket::stream_base::timeout::suggested(beast::role_type::server));
    ws_.set_option(websocket::stream_base::decorator([](websocket::response_type& res) {
      res.set(http::field::server, "LT-Seed/0.1.0");
    }));

    ws_.async_accept(req, beast::bind_front_handler(&WsSession::on_accept, shared_from_this()));
  }

  void send(std::shared_ptr<const std::string> payload) {
    net::post(ws_.get_executor(),
              [self = shared_from_this(), p = std::move(payload)]() mutable {
                self->enqueue_write(std::move(p));
              });
  }

  void close() {
    net::post(ws_.get_executor(), [self = shared_from_this()]() {
      beast::error_code ec;
      self->ws_.next_layer().socket().close(ec);
    });
  }

private:
  void on_accept(beast::error_code ec) {
    if (ec) return;

    hub_->join(shared_from_this());

    // Push immediate full snapshot to this client
    auto snap = std::make_shared<std::string>(engine_.full_snapshot_json().dump());
    enqueue_write(std::move(snap));

    do_read();
  }

  void do_read() {
    ws_.async_read(buffer_, beast::bind_front_handler(&WsSession::on_read, shared_from_this()));
  }

  void on_read(beast::error_code ec, std::size_t) {
    if (ec) {
      hub_->leave(shared_from_this());
      return;
    }
    buffer_.consume(buffer_.size());
    do_read();
  }

  void enqueue_write(std::shared_ptr<const std::string> payload) {
    if (write_queue_.size() > 8) {
      write_queue_.pop_front();
    }
    write_queue_.push_back(std::move(payload));
    if (write_queue_.size() > 1) return;
    do_write();
  }

  void do_write() {
    ws_.text(true);
    ws_.async_write(net::buffer(*write_queue_.front()),
                    beast::bind_front_handler(&WsSession::on_write, shared_from_this()));
  }

  void on_write(beast::error_code ec, std::size_t) {
    if (ec) {
      hub_->leave(shared_from_this());
      return;
    }
    write_queue_.pop_front();
    if (!write_queue_.empty()) {
      do_write();
    }
  }

  websocket::stream<beast::tcp_stream> ws_;
  beast::flat_buffer buffer_;
  std::deque<std::shared_ptr<const std::string>> write_queue_;
  std::shared_ptr<WsHub> hub_;
  TorrentEngine& engine_;
};

// ---------------------------------------------------------------------------
// WsHub
// ---------------------------------------------------------------------------
void WsHub::join(std::shared_ptr<WsSession> session) {
  std::lock_guard<std::mutex> lock(mu_);
  sessions_.insert(std::move(session));
}

void WsHub::leave(const std::shared_ptr<WsSession>& session) {
  std::lock_guard<std::mutex> lock(mu_);
  sessions_.erase(session);
}

void WsHub::broadcast(std::shared_ptr<const std::string> payload) {
  std::vector<std::shared_ptr<WsSession>> targets;
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (sessions_.empty()) return;
    targets.reserve(sessions_.size());
    for (const auto& s : sessions_) {
      targets.push_back(s);
    }
  }
  for (const auto& s : targets) {
    s->send(payload);
  }
}

void WsHub::close_all() {
  std::vector<std::shared_ptr<WsSession>> targets;
  {
    std::lock_guard<std::mutex> lock(mu_);
    for (const auto& s : sessions_) targets.push_back(s);
    sessions_.clear();
  }
  for (const auto& s : targets) {
    s->close();
  }
}

// ---------------------------------------------------------------------------
// HTTP session (transport: WS upgrade, async port-check, streaming downloads,
// delegates REST endpoints to HttpRouter)
// ---------------------------------------------------------------------------
class HttpSession : public std::enable_shared_from_this<HttpSession> {
public:
  HttpSession(tcp::socket&& socket, std::shared_ptr<WsHub> hub, TorrentEngine& engine,
              AuthManager& auth)
      : stream_(std::move(socket)), hub_(std::move(hub)), engine_(engine), auth_(auth) {
    beast::error_code ec;
    const auto ep = stream_.socket().remote_endpoint(ec);
    if (!ec) {
      remote_ip_ = ep.address().to_string();
    }
  }

  void run() {
    net::dispatch(stream_.get_executor(),
                  beast::bind_front_handler(&HttpSession::do_read, shared_from_this()));
  }

private:
  void do_read() {
    parser_.emplace();
    parser_->body_limit(16 * 1024 * 1024); // Allow up to 16 MB .torrent uploads
    stream_.expires_after(std::chrono::seconds(30));

    http::async_read(stream_, buffer_, *parser_,
                     beast::bind_front_handler(&HttpSession::on_read, shared_from_this()));
  }

  void on_read(beast::error_code ec, std::size_t) {
    if (ec == http::error::end_of_stream) {
      do_close();
      return;
    }
    if (ec) return;

    auto req = parser_->release();
    const std::string_view path = strip_query(req.target());

    // Upgrade WebSocket connections on /ws (session cookie requires same-origin; API key allowed)
    if (path == "/ws" && websocket::is_upgrade(req)) {
      const std::string api_key_hdr =
          AuthManager::extract_api_key(req[http::field::authorization], req["X-API-Key"]);
      if (api_key_hdr.empty() && !is_same_origin_or_absent(req)) {
        auto forb = std::make_shared<http::response<http::string_body>>(make_json_response(
            http::status::forbidden, {{"error", "cross-origin websocket rejected"}}, req.version(),
            false));
        http::async_write(stream_, *forb,
                          [self = shared_from_this(), forb](beast::error_code, std::size_t) {
                            self->do_close();
                          });
        return;
      }
      const SessionAuthResult auth_res = auth_.authenticate_request(
          req[http::field::cookie], req[http::field::authorization], req["X-API-Key"],
          /*allow_rotate=*/false);
      if (!auth_res.authenticated) {
        auto unauth = std::make_shared<http::response<http::string_body>>(make_json_response(
            http::status::unauthorized, {{"error", "unauthorized"}}, req.version(), false));
        http::async_write(stream_, *unauth,
                          [self = shared_from_this(), unauth](beast::error_code, std::size_t) {
                            self->do_close();
                          });
        return;
      }

      std::make_shared<WsSession>(stream_.release_socket(), hub_, engine_)->run(std::move(req));
      return;
    }

    // Async non-blocking external port check (IPv4 + IPv6 via portcheck.transmissionbt.com)
    if ((req.method() == http::verb::post || req.method() == http::verb::get) &&
        path == "/api/network/port-check") {
      const unsigned ver = req.version();
      const bool ka = req.keep_alive();
      const bool is_https = is_https_forwarded(req);
      const std::string api_key_hdr =
          AuthManager::extract_api_key(req[http::field::authorization], req["X-API-Key"]);
      if (api_key_hdr.empty() && req.method() != http::verb::get &&
          !is_same_origin_or_absent(req)) {
        send_response(make_json_response(http::status::forbidden,
                                         {{"error", "cross-origin request rejected"}}, ver, ka));
        return;
      }
      const SessionAuthResult ar = auth_.authenticate_request(
          req[http::field::cookie], req[http::field::authorization], req["X-API-Key"],
          /*allow_rotate=*/true);
      if (!ar.authenticated) {
        send_response(
            make_json_response(http::status::unauthorized, {{"error", "unauthorized"}}, ver, ka));
        return;
      }
      if (req.method() != http::verb::get && !ar.can_write()) {
        send_response(make_json_response(http::status::forbidden,
                                         {{"error", "api key has read-only scope"}}, ver, ka));
        return;
      }

      const auto ls = engine_.listen_status();
      auto self = shared_from_this();
      std::thread([self, ls, ver, ka, is_https, ar]() {
        const PortCheckResult result =
            check_external_port(ls.port, ls.ipv4_listening, ls.ipv6_listening);
        net::post(self->stream_.get_executor(), [self, result, ver, ka, is_https, ar]() {
          auto res = make_json_response(http::status::ok, result.to_json(), ver, ka);
          if (ar.rotated_cookie_token) {
            res.set(http::field::set_cookie,
                    self->auth_.make_set_cookie_header(*ar.rotated_cookie_token, is_https));
          }
          self->send_response(std::move(res));
        });
      }).detach();
      return;
    }

    // Streaming file download (/api/torrents/<id>/files/<idx>) and PAX TAR (/api/torrents/<id>/archive.tar)
    if ((req.method() == http::verb::get || req.method() == http::verb::head) &&
        path.rfind("/api/torrents/", 0) == 0 &&
        (path.find("/files/") != std::string_view::npos ||
         path.ends_with("/archive.tar"))) {
      handle_streaming_download(req, path);
      return;
    }

    send_response(handle_request(req));
  }

  void handle_streaming_download(const http::request<http::string_body>& req,
                                 std::string_view path) {
    const unsigned ver = req.version();
    const bool is_https = is_https_forwarded(req);
    const bool head_only = (req.method() == http::verb::head);

    const SessionAuthResult ar = auth_.authenticate_request(
        req[http::field::cookie], req[http::field::authorization], req["X-API-Key"],
        /*allow_rotate=*/true);
    if (!ar.authenticated) {
      send_response(
          make_json_response(http::status::unauthorized, {{"error", "unauthorized"}}, ver, false));
      return;
    }

    // Parse /api/torrents/<id>/...
    constexpr std::string_view kPrefix = "/api/torrents/";
    const std::string_view rest = path.substr(kPrefix.size());
    const auto slash = rest.find('/');
    if (slash == std::string_view::npos) {
      send_response(make_json_response(http::status::not_found, {{"error", "not found"}}, ver,
                                       false));
      return;
    }
    const std::string_view torrent_id = rest.substr(0, slash);
    const std::string_view tail = rest.substr(slash);

    const auto info = engine_.get_torrent_files(torrent_id);
    if (!info) {
      send_response(make_json_response(http::status::not_found,
                                       {{"error", "torrent not found"}}, ver, false));
      return;
    }

    auto common_headers = [&](std::ostringstream& hdr, bool cacheable_media = false) {
      hdr << "Server: LT-Seed/0.1.0\r\n"
          << "X-Content-Type-Options: nosniff\r\n"
          << "X-Frame-Options: DENY\r\n"
          << "Referrer-Policy: no-referrer\r\n"
          << (cacheable_media ? "Cache-Control: private, max-age=3600\r\n"
                              : "Cache-Control: no-store\r\n")
          << "Connection: close\r\n";
      if (ar.rotated_cookie_token) {
        hdr << "Set-Cookie: " << auth_.make_set_cookie_header(*ar.rotated_cookie_token, is_https)
            << "\r\n";
      }
    };

    // Case 1: Full torrent uncompressed PAX TAR archive
    if (tail == "/archive.tar") {
      std::vector<download::TarFileItem> items;
      std::uint64_t total_tar_bytes = 1024; // final 2x512 zero blocks
      const std::int64_t now_ts =
          std::chrono::duration_cast<std::chrono::seconds>(
              std::chrono::system_clock::now().time_since_epoch())
              .count();

      for (const auto& f : info->files) {
        if (!f.exists) continue;
        std::error_code ec;
        const std::uint64_t disk_size = std::filesystem::file_size(f.abs_path, ec);
        if (ec) continue;

        download::TarFileItem item;
        item.rel_path = f.rel_path;
        item.abs_path = f.abs_path;
        item.size = disk_size;
        item.mtime = now_ts;
        item.header_bytes = download::build_tar_entry_prefix(item.rel_path, item.size, item.mtime);

        const std::uint64_t pad = (512 - (item.size % 512)) % 512;
        total_tar_bytes += item.header_bytes.size() + item.size + pad;
        items.push_back(std::move(item));
      }

      if (items.empty()) {
        send_response(make_json_response(http::status::not_found,
                                         {{"error", "no downloaded files available on disk"}}, ver,
                                         false));
        return;
      }

      std::ostringstream hdr;
      hdr << "HTTP/1.1 200 OK\r\n";
      common_headers(hdr);
      hdr << "Content-Type: application/x-tar\r\n"
          << "Content-Disposition: " << download::make_content_disposition(info->name + ".tar")
          << "\r\n"
          << "Content-Length: " << total_tar_bytes << "\r\n\r\n";

      std::make_shared<download::AsyncTarDownload>(
          std::move(stream_), hdr.str(), std::move(items), head_only)
          ->start();
      return;
    }

    // Case 2: Single file download with HTTP Range support (/files/<index>)
    constexpr std::string_view kFilesPrefix = "/files/";
    if (tail.rfind(kFilesPrefix, 0) == 0) {
      int req_index = -1;
      try {
        req_index = std::stoi(std::string(tail.substr(kFilesPrefix.size())));
      } catch (...) {
        send_response(make_json_response(http::status::bad_request,
                                         {{"error", "invalid file index"}}, ver, false));
        return;
      }

      const TorrentFileEntry* target = nullptr;
      for (const auto& f : info->files) {
        if (f.index == req_index) {
          target = &f;
          break;
        }
      }
      if (!target || !target->exists) {
        send_response(make_json_response(http::status::not_found,
                                         {{"error", "file not found on disk"}}, ver, false));
        return;
      }

      std::error_code ec;
      const std::uint64_t disk_size = std::filesystem::file_size(target->abs_path, ec);
      if (ec) {
        send_response(make_json_response(http::status::internal_server_error,
                                         {{"error", "failed to stat file"}}, ver, false));
        return;
      }

      const download::ByteRange range =
          download::parse_byte_range(req[http::field::range], disk_size);
      if (range.unsatisfiable) {
        http::response<http::string_body> res{http::status::range_not_satisfiable, ver};
        set_security_headers(res);
        res.set(http::field::content_range, "bytes */" + std::to_string(disk_size));
        res.keep_alive(false);
        res.prepare_payload();
        send_response(std::move(res));
        return;
      }

      const std::uint64_t send_len = (disk_size == 0) ? 0 : (range.end - range.start + 1);
      const std::string base_name = target->abs_path.filename().string();
      const std::string_view full_target(req.target().data(), req.target().size());
      const auto qpos = full_target.find('?');
      const bool inline_mode =
          (qpos != std::string_view::npos) &&
          (full_target.find("inline=1", qpos + 1) != std::string_view::npos);

      std::string etag;
      if (inline_mode) {
        std::error_code m_ec;
        const auto mtime = std::filesystem::last_write_time(target->abs_path, m_ec);
        const std::int64_t mtime_sec =
            m_ec ? 0
                 : std::chrono::duration_cast<std::chrono::seconds>(mtime.time_since_epoch())
                       .count();
        etag = "\"" + std::to_string(disk_size) + "-" + std::to_string(mtime_sec) + "\"";
        if (!range.partial && req[http::field::if_none_match] == etag) {
          http::response<http::string_body> res{http::status::not_modified, ver};
          set_security_headers(res);
          res.set(http::field::cache_control, "private, max-age=3600");
          res.set(http::field::etag, etag);
          res.keep_alive(false);
          res.prepare_payload();
          send_response(std::move(res));
          return;
        }
      }

      std::ostringstream hdr;
      if (range.partial) {
        hdr << "HTTP/1.1 206 Partial Content\r\n"
            << "Content-Range: bytes " << range.start << "-" << range.end << "/" << disk_size
            << "\r\n";
      } else {
        hdr << "HTTP/1.1 200 OK\r\n";
      }
      common_headers(hdr, inline_mode);
      if (!etag.empty()) {
        hdr << "ETag: " << etag << "\r\n";
      }
      hdr << "Accept-Ranges: bytes\r\n"
          << "Content-Type: "
          << (inline_mode ? download::mime_type_for_path(target->abs_path)
                          : std::string_view("application/octet-stream"))
          << "\r\n"
          << "Content-Disposition: " << download::make_content_disposition(base_name, inline_mode)
          << "\r\n"
          << "Content-Length: " << send_len << "\r\n\r\n";

      std::make_shared<download::AsyncFileDownload>(
          std::move(stream_), hdr.str(), target->abs_path, range.start, send_len, head_only)
          ->start();
      return;
    }

    send_response(make_json_response(http::status::not_found, {{"error", "not found"}}, ver,
                                     false));
  }

  void send_response(http::response<http::string_body> response) {
    auto res = std::make_shared<http::response<http::string_body>>(std::move(response));
    const bool keep_alive = res->keep_alive();
    http::async_write(
        stream_, *res,
        [self = shared_from_this(), res, keep_alive](beast::error_code wec, std::size_t) {
          if (wec || !keep_alive) {
            self->do_close();
            return;
          }
          self->do_read();
        });
  }

  http::response<http::string_body> handle_request(const http::request<http::string_body>& req) {
    HttpRouter router(engine_, auth_);
    return router.handle(req, remote_ip_);
  }

  void do_close() {
    beast::error_code ec;
    stream_.socket().shutdown(tcp::socket::shutdown_send, ec);
  }

  beast::tcp_stream stream_;
  beast::flat_buffer buffer_;
  std::optional<http::request_parser<http::string_body>> parser_;
  std::shared_ptr<WsHub> hub_;
  TorrentEngine& engine_;
  AuthManager& auth_;
  std::string remote_ip_;
};

// ---------------------------------------------------------------------------
// HttpWsServer
// ---------------------------------------------------------------------------
HttpWsServer::HttpWsServer(net::io_context& ioc, const std::string& address, std::uint16_t port,
                           TorrentEngine& engine, AuthManager& auth)
    : ioc_(ioc),
      acceptor_(net::make_strand(ioc)),
      tick_timer_(ioc),
      engine_(engine),
      auth_(auth),
      hub_(std::make_shared<WsHub>()) {
  const auto ep = tcp::endpoint(net::ip::make_address(address), port);
  acceptor_.open(ep.protocol());
  acceptor_.set_option(net::socket_base::reuse_address(true));
  acceptor_.bind(ep);
  acceptor_.listen(net::socket_base::max_listen_connections);
}

void HttpWsServer::start() {
  do_accept();
  schedule_tick();
  const auto ep = acceptor_.local_endpoint();
  std::cout << "[server] Listening on http://" << ep.address().to_string() << ":" << ep.port()
            << " (WebSocket: /ws)\n";
}

void HttpWsServer::stop() {
  stopping_ = true;
  beast::error_code ec;
  acceptor_.close(ec);
  tick_timer_.cancel();
  hub_->close_all();
}

void HttpWsServer::do_accept() {
  acceptor_.async_accept(
      net::make_strand(ioc_),
      [self = shared_from_this()](beast::error_code ec, tcp::socket socket) {
        if (!ec && !self->stopping_) {
          std::make_shared<HttpSession>(std::move(socket), self->hub_, self->engine_, self->auth_)
              ->run();
        }
        if (!self->stopping_) {
          self->do_accept();
        }
      });
}

void HttpWsServer::schedule_tick() {
  tick_timer_.expires_after(std::chrono::seconds(1));
  tick_timer_.async_wait([self = shared_from_this()](beast::error_code ec) {
    if (ec || self->stopping_) return;
    nlohmann::json delta = self->engine_.tick();
    if (!delta.is_null() && !delta.empty()) {
      self->hub_->broadcast(std::make_shared<std::string>(delta.dump()));
    }
    self->schedule_tick();
  });
}

} // namespace ltseed
