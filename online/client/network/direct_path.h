#pragma once

// Direct path between two players' games (documentation/online/client-online.md "Direct path").
//
// Every game in the tunnel opens a second UDP socket and tells the tunnel server where that socket
// is seen from (DIRECT-HELLO, kind 16, every 2 s). When the Blaze server matches two players it asks
// the tunnel to have them ping each other (PROBE-START, kind 17, to both at once: each side's first
// pings open its router for the other's, the usual hole punch). Each game reports the direct round
// trip and its own round trip to the server (PROBE-REPORT, kind 18); Blaze picks a peer-hosted game
// only when direct is faster for both. In a peer-hosted game the traffic to that player then goes
// over the direct socket (DIRECT-DATA, kind 21) while pings keep answering and the direct round trip
// beats the tunnel's; when the pings stop it goes back through the tunnel by itself (the game's own
// link resends what was lost). The pair's token from the tunnel proves every direct packet.
//
// NHL_DIRECT=0 turns it off (no socket, no probe answers: Blaze then keeps the game server);
// NHL_DIRECT=force sends direct whenever the pings answer, slower or not (rigs on one PC);
// NHL_DIRECT_CUT_AFTER=<s> (rigs) drops every direct packet both ways once direct game traffic has
// gone on for <s> seconds: the fallback to the tunnel must keep the match going.

#include <cstdint>
#include <cstddef>

namespace nhl::online::direct {

struct Hooks {
  // A datagram from a player, as if the tunnel had brought it (source virtual address and port).
  void (*deliver)(uint32_t src_vip, uint16_t sport, uint16_t dport, const char* data, int n);
  // A packet to the tunnel server on the tunnel socket (PROBE-REPORT).
  void (*to_tunnel)(const char* data, int n);
  // This game's round trip to the tunnel server in ms (< 0: not known).
  int (*server_ping)();
  // This game's virtual address (network order; 0 until the tunnel gave one).
  uint32_t (*my_vip)();
};

// Opens the direct socket, bound to `bind_ip` (network order: the tunnel socket's own address, so
// the server sees both from one address), and starts its threads. Once; a no-op with NHL_DIRECT=0.
void Start(const Hooks& hooks, uint32_t server_ip, uint16_t server_port, uint64_t xuid, uint32_t bind_ip);

// PROBE-START from the tunnel (the whole packet, header included).
void OnProbeStart(const char* p, int n);

// Sends one game datagram to `dest_vip` over the direct path when it is up and faster than the
// tunnel; false: send it through the tunnel. Every call also marks the pair as in use.
bool Send(uint32_t dest_vip, uint16_t dport, uint16_t sport, const uint8_t* data, uint32_t n);

// The round trip game traffic takes to the player of a peer-to-peer match in play (game traffic
// in the last few seconds): the direct pings' while it goes direct, else the tunnel's (both games'
// round trips to the server added). The slowest such player; -1: none, or the tunnel's not known.
int PeerPingMs();

// Direct only, even when the tunnel is faster for gameplay. No fallback.
void SendRoster(uint32_t vip, const uint8_t* data, size_t size);

}  // namespace nhl::online::direct
