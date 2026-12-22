#include "port_check.hpp"

#include <chrono>
#include <future>
#include <string_view>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/stream.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <openssl/ssl.h>

namespace ltseed {

namespace {

namespace beast = boost::beast;
namespace http = beast::http;
namespace net = boost::asio;
namespace ssl = net::ssl;
using tcp = net::ip::tcp;

std::string trim_copy(std::string_view s) {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\r' || s.front() == '\n' ||
                        s.front() == '\t')) {
    s.remove_prefix(1);
  }
  while (!s.empty() && (s.back() == ' ' || s.back() == '\r' || s.back() == '\n' ||
                        s.back() == '\t')) {
    s.remove_suffix(1);
  }
  return std::string(s);
}

FamilyPortStatus probe_family(std::uint16_t port, tcp protocol, bool listening) {
  FamilyPortStatus st;
  st.listening = listening;

  try {
    net::io_context ioc;
    ssl::context ctx(ssl::context::tlsv12_client);
    ctx.set_default_verify_paths();
    ctx.set_verify_mode(ssl::verify_peer);

    tcp::resolver resolver(ioc);
    beast::error_code ec;
    const auto results = resolver.resolve(protocol, "portcheck.transmissionbt.com", "443", ec);
    if (ec || results.empty()) {
      st.external = "unavailable";
      st.detail = ec ? ec.message() : "no DNS records";
      return st;
    }

    ssl::stream<beast::tcp_stream> stream(ioc, ctx);
    if (!SSL_set_tlsext_host_name(stream.native_handle(), "portcheck.transmissionbt.com")) {
      st.external = "error";
      st.detail = "SNI setup failed";
      return st;
    }

    beast::get_lowest_layer(stream).expires_after(std::chrono::seconds(4));
    beast::get_lowest_layer(stream).connect(results, ec);
    if (ec) {
      if (ec == net::error::network_unreachable || ec == net::error::host_unreachable ||
          ec == net::error::address_family_not_supported) {
        st.external = "unavailable";
      } else {
        st.external = "error";
      }
      st.detail = ec.message();
      return st;
    }

    stream.handshake(ssl::stream_base::client, ec);
    if (ec) {
      st.external = "error";
      st.detail = "TLS handshake: " + ec.message();
      return st;
    }

    http::request<http::empty_body> req{http::verb::get, "/" + std::to_string(port), 11};
    req.set(http::field::host, "portcheck.transmissionbt.com");
    req.set(http::field::user_agent, "LT-Seed/0.1.0");
    req.set(http::field::connection, "close");

    http::write(stream, req, ec);
    if (ec) {
      st.external = "error";
      st.detail = ec.message();
      return st;
    }

    beast::flat_buffer buf;
    http::response<http::string_body> res;
    http::read(stream, buf, res, ec);
    if (ec && ec != http::error::end_of_stream) {
      st.external = "error";
      st.detail = ec.message();
      return st;
    }

    beast::error_code shutdown_ec;
    stream.shutdown(shutdown_ec);

    if (res.result() != http::status::ok) {
      st.external = "error";
      st.detail = "HTTP " + std::to_string(res.result_int());
      return st;
    }

    const std::string body = trim_copy(res.body());
    if (body == "1") {
      st.external = "open";
    } else if (body == "0") {
      st.external = "closed";
    } else {
      st.external = "error";
      st.detail = "unexpected response";
    }
  } catch (const std::exception& ex) {
    st.external = "error";
    st.detail = ex.what();
  }

  return st;
}

} // namespace

PortCheckResult check_external_port(std::uint16_t port, bool ipv4_listening, bool ipv6_listening) {
  // Run IPv4 and IPv6 probes concurrently so total latency is <= 4s
  auto f4 = std::async(std::launch::async, probe_family, port, tcp::v4(), ipv4_listening);
  auto f6 = std::async(std::launch::async, probe_family, port, tcp::v6(), ipv6_listening);

  PortCheckResult out;
  out.port = port;
  out.ipv4 = f4.get();
  out.ipv6 = f6.get();
  return out;
}

} // namespace ltseed
