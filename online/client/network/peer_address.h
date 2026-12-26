#pragma once

#include <cstdint>

namespace nhl::online {

// Addresses are in network byte order, as received by Winsock.
inline bool ShouldLearnDatagramPeer(uint32_t source, uint32_t local, uint32_t server, uint32_t loopback) {
  return source && source != local && source != server && source != loopback;
}

// Ports on the server's address that really are the server's: QoS and the match servers
// (tools/deploy/setup.sh slot_config). Anything else sent there is for the last opponent.
inline bool IsServerPort(uint16_t port) { return port >= 17500 && port < 27700; }

}  // namespace nhl::online
