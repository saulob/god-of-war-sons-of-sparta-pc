#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace sos::online {

inline constexpr int kProtocolVersion = 1;
inline constexpr char kGameId[] = "sons-of-sparta-pc";
inline constexpr char kImageId[] = "CUSA57767-1.00";
// The online protocol: both sides of a room must report the same one. The image only names each player's game version.
inline constexpr int kBuildNumber = 17;
inline constexpr char kServiceEnvVar[] = "SOS_LOBBY";
inline constexpr char kDefaultServiceUrl[] = "wss://sons-of-sparta-bug-report.saulobenigno.workers.dev/lobby";
inline constexpr char kDefaultStunServers[] = "stun.cloudflare.com:3478,stun.l.google.com:19302";
inline constexpr char kTokenDomain[] = "sos-token:";
inline constexpr char kPlayerIdPrefix[] = "sos-player-id:";

// An invitation accepted in the launcher stays claimable this long; the service's inviteHoldMs.
inline constexpr int kInviteHoldSeconds = 180;

inline constexpr int kMinSeats = 2;
inline constexpr int kMaxSeats = 2;
inline constexpr int kMaxRemotePeers = kMaxSeats - 1;

// Relay frame header ('S','S', version, type, token, seq, dest, src, length).
inline constexpr uint8_t kRelayMagic0 = 'S';
inline constexpr uint8_t kRelayMagic1 = 'S';
inline constexpr uint8_t kRelayVersion = 1;
inline constexpr uint8_t kRelayTypeData = 1;
inline constexpr size_t kRelayHeaderSize = 16;
inline constexpr size_t kRelayMaxPayload = 1472;
inline constexpr uint8_t kRelayDestAll = 0xFF;

// Gameplay UDP ports, tried in order. Disjoint from the other recompiled titles' 7001/7002/7101-7110.
inline constexpr uint16_t kFirstGamePort = 7201;
inline constexpr uint16_t kLastGamePort = 7210;

inline std::vector<uint16_t> GamePortRange() {
  std::vector<uint16_t> ports;
  for (uint32_t port = kFirstGamePort; port <= kLastGamePort; ++port) ports.push_back(uint16_t(port));
  return ports;
}

}  // namespace sos::online
