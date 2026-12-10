#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "online/constants.h"
#include "online/identity.h"
#include "online/stun.h"
#include "online/upnp.h"

namespace sos::online {

enum class Connection { kOff, kChecking, kOnline, kOffline, kError };

struct ConnectionFacts {
  enum class Router { kNone, kMapped, kMappedBehindNat };
  bool identity_ok = true;
  bool lobby_ok = false;
  std::string lobby_refusal;     // the service answered but refused this game; shown instead of "cannot reach"
  int64_t lobby_latency_ms = -1;  // the sign-in's round trip to the online service, not a player's Ping
  bool stun_off = false;
  bool udp_ok = false;          // a STUN server answered
  bool public_address = false;  // the STUN address is this PC's own
  bool second_answer = false;   // a second STUN server answered
  bool same_mapping = false;    // and saw the same public port
  Router router = Router::kNone;
  uint16_t udp_port = 0;     // the multiplayer port the test opened; 0: none, or any free one when none was asked
  std::string closed_ports;  // the multiplayer ports it could not open ("7101-7110"); empty when it opened one
  bool relay_ok = false;     // the service relays a match that cannot connect directly
};

struct ConnectionReport {
  enum class Mark { kOk, kNote, kProblem };
  struct Line {
    Mark mark = Mark::kProblem;
    std::string label;
    std::string text;
  };
  std::vector<Line> lines;  // plain language, no addresses; when ready only what makes it ready
  bool ready = false;
  std::string verdict;
  int latency_ms = -1;
  ConnectionFacts facts{};           // what produced the report; kept for the launcher's saved result
  std::vector<std::string> details;  // addresses, servers and errors, for the log
};

// "Ready", "Limited" or "Not ready".
inline const char* ConnectionStatusText(ConnectionReport::Mark mark) {
  return mark == ConnectionReport::Mark::kOk ? "Ready"
         : mark == ConnectionReport::Mark::kNote ? "Limited"
                                                 : "Not ready";
}

// The facts of a finished test as one settings value, with when it ran (Unix seconds); no addresses.
inline std::string EncodeConnectionFacts(const ConnectionFacts& f, int64_t when) {
  const auto bit = [](bool on) { return on ? '1' : '0'; };
  std::string flags{bit(f.identity_ok), bit(f.lobby_ok), bit(f.relay_ok), bit(f.stun_off), bit(f.udp_ok),
                    bit(f.public_address), bit(f.second_answer), bit(f.same_mapping), char('0' + int(f.router))};
  std::string ports;
  for (const char c : f.closed_ports) {
    if ((c >= '0' && c <= '9') || c == '-' || c == ',') ports += c;
  }
  return "1:" + flags + ":" + std::to_string(f.udp_port) + ":" + std::to_string(f.lobby_latency_ms) + ":" +
         std::to_string(when) + ":" + ports;
}

inline bool DecodeConnectionFacts(const std::string& text, ConnectionFacts& out, int64_t& when) {
  char flags[10] = {};
  unsigned port = 0;
  long long latency = 0, at = 0;
  char ports[32] = {};
  if (std::sscanf(text.c_str(), "1:%9[0-2]:%u:%lld:%lld:%31[0-9,-]", flags, &port, &latency, &at, ports) < 4 ||
      std::strlen(flags) != 9 || port > 65535 || at <= 0 || flags[8] > '2') {
    return false;
  }
  for (int i = 0; i < 8; ++i) {
    if (flags[i] > '1') return false;
  }
  ConnectionFacts f;
  f.identity_ok = flags[0] == '1';
  f.lobby_ok = flags[1] == '1';
  f.relay_ok = flags[2] == '1';
  f.stun_off = flags[3] == '1';
  f.udp_ok = flags[4] == '1';
  f.public_address = flags[5] == '1';
  f.second_answer = flags[6] == '1';
  f.same_mapping = flags[7] == '1';
  f.router = ConnectionFacts::Router(flags[8] - '0');
  f.udp_port = uint16_t(port);
  f.lobby_latency_ms = latency < -1 ? -1 : latency;
  f.closed_ports = ports;
  out = f;
  when = at;
  return true;
}

inline uint16_t ConnectionTestPort(uint16_t configured_port) { return configured_port ? configured_port : 7201; }

ConnectionReport SummarizeConnection(const ConnectionFacts& facts);

// A router that accepted the UPnP mapping and reports a private, carrier-grade or empty (0.0.0.0) address has another NAT
// in front of it.
ConnectionFacts::Router ClassifyRouter(uint32_t router_ip);

struct ConnectionTestRequest {
  std::string url;
  Identity identity;
  std::string name;
  std::string image = kImageId;
  int build = kBuildNumber;
  std::string stun = net::kDefaultStunServers;
  bool upnp = true;
  // STUN and UPnP use one socket bound to the first of these that is free, as the game's socket is, and never
  // another port. Empty: any free port.
  std::vector<uint16_t> game_ports = GamePortRange();
  std::function<net::upnp::Status(uint16_t port)> probe_upnp = net::upnp::Probe;
};

// Blocks for a few seconds (service, two STUN servers, the router); run it off the UI thread. Its socket is closed
// when it returns.
ConnectionReport RunConnectionTest(const ConnectionTestRequest& request);

}  // namespace sos::online
