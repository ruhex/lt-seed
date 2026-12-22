#pragma once

#include "auth.hpp"
#include "engine.hpp"

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/steady_timer.hpp>

namespace ltseed {

class WsSession;

class WsHub {
public:
  void join(std::shared_ptr<WsSession> session);
  void leave(const std::shared_ptr<WsSession>& session);
  void broadcast(std::shared_ptr<const std::string> payload);
  void close_all();

private:
  std::mutex mu_;
  std::unordered_set<std::shared_ptr<WsSession>> sessions_;
};

class HttpWsServer : public std::enable_shared_from_this<HttpWsServer> {
public:
  HttpWsServer(boost::asio::io_context& ioc, const std::string& address, std::uint16_t port,
               TorrentEngine& engine, AuthManager& auth);

  void start();
  void stop();

private:
  void do_accept();
  void schedule_tick();

  boost::asio::io_context& ioc_;
  boost::asio::ip::tcp::acceptor acceptor_;
  boost::asio::steady_timer tick_timer_;
  TorrentEngine& engine_;
  AuthManager& auth_;
  std::shared_ptr<WsHub> hub_;
  bool stopping_ = false;
};

} // namespace ltseed
