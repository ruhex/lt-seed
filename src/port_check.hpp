#pragma once

#include <cstdint>
#include <string>

#include <nlohmann/json.hpp>

namespace ltseed {

struct FamilyPortStatus {
  bool listening = false;
  std::string external = "unknown"; // "open" | "closed" | "unavailable" | "error"
  std::string detail;
};

struct PortCheckResult {
  std::uint16_t port = 0;
  FamilyPortStatus ipv4;
  FamilyPortStatus ipv6;

  nlohmann::json to_json() const {
    return nlohmann::json{
        {"port", port},
        {"ipv4",
         {{"listening", ipv4.listening},
          {"external", ipv4.external},
          {"detail", ipv4.detail}}},
        {"ipv6",
         {{"listening", ipv6.listening},
          {"external", ipv6.external},
          {"detail", ipv6.detail}}},
    };
  }
};

// Queries portcheck.transmissionbt.com/<port> over IPv4 and IPv6 independently (4s timeout each).
PortCheckResult check_external_port(std::uint16_t port, bool ipv4_listening, bool ipv6_listening);

} // namespace ltseed
