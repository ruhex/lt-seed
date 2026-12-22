#include "auth.hpp"
#include "config.hpp"
#include "engine.hpp"
#include "server.hpp"

#include <csignal>
#include <iostream>
#include <memory>

#ifndef _WIN32
#include <sys/stat.h>
#endif

#include <boost/asio/io_context.hpp>
#include <boost/asio/signal_set.hpp>

int main(int argc, char* argv[]) {
  // Flush stdout immediately so logs (including initial generated password) appear in docker logs/journald
  std::cout.setf(std::ios::unitbuf);

  ltseed::DaemonConfig cfg;
  if (!ltseed::DaemonConfig::parse_args(argc, argv, cfg)) {
    return 0;
  }

  if (!cfg.hash_password_cli.empty()) {
    std::cout << ltseed::AuthManager::hash_password(cfg.hash_password_cli) << "\n";
    return 0;
  }

#ifndef _WIN32
  if (cfg.file_umask >= 0) {
    ::umask(static_cast<mode_t>(cfg.file_umask));
  }
#endif

  try {
    ltseed::AuthManager auth(cfg);
    auth.init();

    ltseed::TorrentEngine engine(cfg);
    engine.start();

    boost::asio::io_context ioc(1);
    auto server = std::make_shared<ltseed::HttpWsServer>(
        ioc, cfg.listen_address, cfg.http_port, engine, auth);
    server->start();

    boost::asio::signal_set signals(ioc, SIGINT, SIGTERM);
    signals.async_wait([&](const boost::system::error_code&, int sig) {
      std::cout << "\n[main] Caught signal " << sig << ", shutting down...\n";
      server->stop();
      engine.shutdown();
      ioc.stop();
    });

    ioc.run();
    engine.shutdown();
    return 0;
  } catch (const std::exception& ex) {
    std::cerr << "[main] Fatal error: " << ex.what() << "\n";
    return 1;
  }
}
