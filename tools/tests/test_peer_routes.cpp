// Failure cases, written before the routing correction:
// - A server reply replaces the remembered player and steals the next friend packet.
// - Server payloads enter the ProtoTunnel client-id lookup as player packets.
// - Empty, self, or XLSP loopback addresses become remote-player candidates.
// - Filtering server traffic also rejects real LAN, public, virtual, or rig peers.
// - A match server's port is taken for a player's, so after a peer-hosted match the next match's
//   packets go to the last opponent (production, 2026-12-26: the ports had moved to 17700-27699).
// A real localhost UDP exchange exercises the receive/remember/send sequence.
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <cstdio>
#include <initializer_list>
#include <stdexcept>
#include "../../online/client/network/peer_address.h"
#pragma comment(lib, "ws2_32.lib")

static void Check(bool ok, const char* message) {
  std::printf("%s %s\n", ok ? "PASS" : "FAIL", message);
  if (!ok) throw std::runtime_error(message);
}

struct Endpoint {
  SOCKET socket = INVALID_SOCKET;
  sockaddr_in address{};
  explicit Endpoint(const char* ip) {
    socket = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (socket == INVALID_SOCKET) throw std::runtime_error("socket");
    address.sin_family = AF_INET;
    inet_pton(AF_INET, ip, &address.sin_addr);
    if (bind(socket, reinterpret_cast<sockaddr*>(&address), sizeof address))
      throw std::runtime_error("bind");
    int size = sizeof address;
    if (getsockname(socket, reinterpret_cast<sockaddr*>(&address), &size))
      throw std::runtime_error("getsockname");
    const DWORD timeout = 1000;
    setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof timeout);
  }
  ~Endpoint() { if (socket != INVALID_SOCKET) closesocket(socket); }
  void Send(sockaddr_in to, char payload) {
    if (sendto(socket, &payload, 1, 0, reinterpret_cast<sockaddr*>(&to), sizeof to) != 1)
      throw std::runtime_error("sendto");
  }
  uint32_t Receive(char expected) {
    sockaddr_in from{};
    int size = sizeof from;
    char payload = 0;
    if (recvfrom(socket, &payload, 1, 0, reinterpret_cast<sockaddr*>(&from), &size) != 1 || payload != expected)
      throw std::runtime_error("receive payload / timeout");
    return from.sin_addr.s_addr;
  }
};

int main() {
  WSADATA data{};
  if (WSAStartup(MAKEWORD(2, 2), &data)) return 2;
  int result = 0;
  try {
    Endpoint game("127.0.0.2"), server("127.0.0.3"), peer("127.0.0.4");
    const uint32_t local = game.address.sin_addr.s_addr, service = server.address.sin_addr.s_addr;
    const uint32_t loopback = htonl(INADDR_LOOPBACK);
    uint32_t remembered = 0;
    unsigned playerPackets = 0;
    auto receive = [&](char payload) {
      const uint32_t from = game.Receive(payload);
      if (nhl::online::ShouldLearnDatagramPeer(from, local, service, loopback)) {
        remembered = from;
        ++playerPackets;  // The same predicate guards LearnPeer's client-id packet cache.
      }
    };
    peer.Send(game.address, 'P');
    receive('P');
    Check(remembered == peer.address.sin_addr.s_addr, "real player learned over UDP");
    server.Send(game.address, 'S');
    receive('S');
    Check(remembered == peer.address.sin_addr.s_addr, "server reply preserves the remembered player");
    Check(playerPackets == 1, "server payload excluded from player client-id candidates");
    auto destination = peer.address;
    destination.sin_addr.s_addr = remembered;
    game.Send(destination, 'G');
    Check(peer.Receive('G') == local, "next game datagram reaches the real peer");
    for (uint32_t ip : {0u, local, loopback, service})
      Check(!nhl::online::ShouldLearnDatagramPeer(ip, local, service, loopback), "non-player address rejected");
    for (const char* text : {"10.66.1.2", "192.168.1.5", "203.0.113.7", "127.0.0.5"}) {
      in_addr ip{};
      inet_pton(AF_INET, text, &ip);
      Check(nhl::online::ShouldLearnDatagramPeer(ip.s_addr, local, service, loopback), "virtual/LAN/public/rig peer preserved");
    }
    // Both slots' match ports, first and last (tools/deploy/setup.sh slot_config), and the older range.
    for (uint16_t port : {17502, 17600, 17699, 17700, 22699, 22700, 27699})
      Check(nhl::online::IsServerPort(port), "match server port stays with the server");
    for (uint16_t port : {1000, 3074, 17499, 27700})
      Check(!nhl::online::IsServerPort(port), "player port goes to the opponent");
    std::puts("RESULT PASS");
  } catch (const std::exception& e) {
    std::printf("RESULT FAIL: %s\n", e.what());
    result = 1;
  }
  WSACleanup();
  return result;
}
