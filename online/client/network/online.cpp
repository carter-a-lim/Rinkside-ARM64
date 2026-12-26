// Online configuration, identity, tunnel registration and latency measurement.

#ifdef __APPLE__
#include "shared/app/macos/network_workers.h"
#endif
#include "online/client/network/transport_internal.h"
#include "offline/mods/mods.h"
#include "online/client/network/direct_path.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <random>
#include <thread>
#include <rex/logging.h>

namespace nhl::online::detail {
bool IsLoopbackOrAny(uint32_t net) {
  return net == 0 || (ntohl(net) >> 24) == 127;
}

uint32_t ParseIp(const char* s) {
  in_addr a{};
  return (s && *s && inet_pton(AF_INET, s, &a) == 1) ? a.s_addr : 0;
}

// An IPv4 literal or a host name (the launcher passes its server's).
uint32_t ResolveHost(const char* s) {
  if (const uint32_t ip = ParseIp(s)) return ip;
  if (!s || !*s) return 0;
#ifdef _WIN32
  WSADATA wsa;
  WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
  addrinfo hints{}, *res = nullptr;
  hints.ai_family = AF_INET;
  uint32_t ip = 0;
  if (getaddrinfo(s, nullptr, &hints, &res) == 0 && res) {
    ip = reinterpret_cast<sockaddr_in*>(res->ai_addr)->sin_addr.s_addr;
    freeaddrinfo(res);
  }
  return ip;
}

// First non-loopback IPv4 of this host (what a LAN peer would reach us at).
uint32_t PrimaryLanIp() {
#ifdef _WIN32
  WSADATA wsa;
  WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
  // Connecting a UDP socket sends nothing; it just picks the outbound route.
  SOCKET s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  uint32_t ip = 0;
  if (s != INVALID_SOCKET) {
    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(53);
    inet_pton(AF_INET, "8.8.8.8", &dst.sin_addr);
    if (::connect(s, reinterpret_cast<sockaddr*>(&dst), sizeof(dst)) == 0) {
      sockaddr_in me{};
      SocketLength len = sizeof(me);
      if (::getsockname(s, reinterpret_cast<sockaddr*>(&me), &len) == 0) ip = me.sin_addr.s_addr;
    }
    ::closesocket(s);
  }
  return ip ? ip : htonl(INADDR_LOOPBACK);
}

std::string IpStr(uint32_t net) {
  char buf[INET_ADDRSTRLEN] = {};
  in_addr a{};
  a.s_addr = net;
  inet_ntop(AF_INET, &a, buf, sizeof(buf));
  return buf;
}

// The XUID profile.cpp signs in with (FNV-1a of the lowercased profile name in
// the Live form), which keeps a player's tunnel address the same across runs.
uint64_t TunnelXuid() {
  std::string name = nhl::online::ProfileIdName();
  name.resize(std::min<size_t>(name.size(), 15));
  uint32_t h = 2166136261u;
  for (char ch : name) h = (h ^ uint8_t(std::tolower(uint8_t(ch)))) * 16777619u;
  return 0x0009000000000000ull | h;
}

// Ping to the server: every keepalive HELLO carries a fresh nonce, and the
// WELCOME that echoes it closes the round trip (ServerPingMs, the F1 counter).
std::atomic<uint32_t> g_ping_nonce{0};
std::atomic<int64_t> g_ping_sent_us{0};
std::atomic<int64_t> g_ping_reply_us{0};  // when the last answer came (0: none yet)
std::atomic<int> g_ping_ms{-1};
constexpr auto kPingEvery = std::chrono::seconds(2);

int64_t PingNowUs() {
  return std::chrono::duration_cast<std::chrono::microseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

void NotePingSent(uint32_t nonce) {
  g_ping_sent_us.store(PingNowUs());
  g_ping_nonce.store(nonce);
}

// The virtual address the tunnel gives this console (network order; 0: none yet). Every WELCOME
// carries it: the first can come after startup's short handshake gave up, and the server hands
// out another one when the player's endpoint changed or the tunnel restarted.
std::atomic<uint32_t> g_tunnel_address{0};

// A WELCOME (tunnel kind 2): the answer to the last HELLO, if its nonce matches (which also keeps
// a forged WELCOME from moving the address).
void OnTunnelWelcome(const char* p, int n) {
  if (n < 16) return;
  uint32_t nonce = 0, vip = 0;
  std::memcpy(&nonce, p + 8, 4);
  if (nonce != g_ping_nonce.load()) return;
  std::memcpy(&vip, p + 12, 4);
  if (vip && g_tunnel_address.exchange(vip) != vip) REXLOG_INFO("[online] tunnel address {}", IpStr(vip));
  const int64_t now = PingNowUs();
  const int ms = int((now - g_ping_sent_us.load() + 500) / 1000);
  // Smoothed a little so the number doesn't jump around every reading.
  const int prev = g_ping_ms.load();
  g_ping_ms.store(prev < 0 ? ms : (prev * 3 + ms + 2) / 4);
  g_ping_reply_us.store(now);
}

// NHL_ONLINE_TUNNEL=<host>:<port>: the server's game tunnel (online/matchserver,
// Tunnel). Peer traffic goes through it, so nobody needs a forwarded port: the
// tunnel gives this console a virtual address in 10.66/16, which it advertises
// in its XNADDR, and datagrams to such addresses are sent to the tunnel, which
// forwards them. Returns whether the tunnel socket is up (false: play direct); the address
// comes with the first WELCOME (g_tunnel_address).
bool JoinTunnel(Config& c, const char* spec) {
#ifdef _WIN32
  WSADATA wsa;
  WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
  std::string host = spec;
  const size_t colon = host.rfind(':');
  const int port = colon == std::string::npos ? 47801 : std::atoi(host.c_str() + colon + 1);
  if (colon != std::string::npos) host.resize(colon);
  sockaddr_in dst{};
  dst.sin_family = AF_INET;
  dst.sin_port = htons(uint16_t(port));
  dst.sin_addr.s_addr = ResolveHost(host.c_str());
  SOCKET s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (s == INVALID_SOCKET || !dst.sin_addr.s_addr ||
      ::connect(s, reinterpret_cast<sockaddr*>(&dst), sizeof(dst)) != 0) {
    if (s != INVALID_SOCKET) ::closesocket(s);
    return false;
  }
#ifdef __APPLE__
  timeval timeout_ms{1, 500000};
#else
  DWORD timeout_ms = 1500;
#endif
  ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));
  const uint32_t nonce = std::random_device{}();
  const uint64_t xuid = TunnelXuid();
  // HELLO: nonce, XUID, and the launcher's game ticket (NHL_ONLINE_TICKET), which
  // proves the account to the server (friends, invites, the Blaze sign-in).
  char hello[84] = {'N', 'H', 'L', 'T', 1, 0, 0, 0};
  std::memcpy(hello + 8, &nonce, 4);
  std::memcpy(hello + 12, &xuid, 8);
  int hello_len = 20;
  if (const char* ticket = std::getenv("NHL_ONLINE_TICKET"); ticket && *ticket) {
    const size_t n = std::min<size_t>(std::strlen(ticket), sizeof(hello) - 20);
    std::memcpy(hello + 20, ticket, n);
    hello_len += int(n);
  }
  // Short: Cfg() runs this on whichever thread asks first, the render thread too. A server that
  // answers later is heard by the keepalive below, whose first WELCOME sets the address; until
  // then the game advertises its own address and plays direct.
  for (int attempt = 0; attempt < 2 && !g_tunnel_address.load(); ++attempt) {
    NotePingSent(nonce);
    ::send(s, hello, hello_len, 0);
    char reply[64];
    const int n = ::recv(s, reply, sizeof(reply), 0);
    if (n >= 16 && std::memcmp(reply, "NHLT", 4) == 0 && reply[4] == 2) OnTunnelWelcome(reply, n);
  }
#ifdef __APPLE__
  timeout_ms = {0, 200000};  // Let the receiver see shutdown even on an idle tunnel.
#else
  timeout_ms = {};
#endif
  ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));
  c.tunnel = s;
  // The direct path's socket, on the tunnel socket's own address so the server sees both from one
  // address (online/client/network/direct_path.h).
  static SOCKET tunnel_socket = s;
  sockaddr_in own{};
  SocketLength own_len = sizeof(own);
  ::getsockname(s, reinterpret_cast<sockaddr*>(&own), &own_len);
  nhl::online::direct::Hooks hooks;
  hooks.deliver = [](uint32_t ip, uint16_t port, uint16_t dport, const char* data, int n) {
    DeliverTunnelDatagram(ip, port, dport, data, n);
  };
  hooks.to_tunnel = [](const char* data, int n) { ::send(tunnel_socket, data, n, 0); };
  hooks.server_ping = [] { return ServerPingMs(); };
  hooks.my_vip = [] { return g_tunnel_address.load(); };
  nhl::online::direct::Start(hooks, dst.sin_addr.s_addr, uint16_t(port), xuid, own.sin_addr.s_addr);
  // Re-register every couple of seconds: keeps the tunnel's entry (it drops idle
  // ones) and the router's mapping alive, and each answer (to the receive thread)
  // is a ping reading. A HELLO from a registered game is a lookup and a reply on
  // the server, so this is cheap.
  auto keepalive = [s, hello_copy = std::string(hello, size_t(hello_len)),
               next = uint32_t(nonce)]() mutable {
    for (;;) {
#ifdef __APPLE__
      for (auto waited = std::chrono::milliseconds(0); waited < kPingEvery; waited += std::chrono::milliseconds(100)) {
        if (stopping) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
      }
#else
      std::this_thread::sleep_for(kPingEvery);
#endif
      StartTunnelReceiver();  // reads the answers (and so the address, if the handshake had none)
      ++next;
      std::memcpy(hello_copy.data() + 8, &next, 4);
      NotePingSent(next);
      ::send(s, hello_copy.data(), int(hello_copy.size()), 0);
    }
  };
#ifdef __APPLE__
  StartWorker(std::move(keepalive));
#else
  std::thread(std::move(keepalive)).detach();
#endif
  return true;
}

const Config& Cfg() {
  static const Config c = [] {
    Config c;
    const char* on = std::getenv("NHL_ONLINE");
    if (!on || !*on || std::strcmp(on, "0") == 0) return c;
    // Local music does not affect simulation. Other mods still require offline play.
    if (nhl::mods::BlocksOnline()) {
      REXLOG_WARN("[online] off: mods are on ({}). Only local music is allowed online.", nhl::mods::Summary());
      return c;
    }
    c.enabled = true;
    if (const char* t = std::getenv("NHL_ONLINE_TRACE")) c.trace = std::atoi(t);
    c.server = ResolveHost(std::getenv("NHL_ONLINE_SERVER"));
    if (!c.server) c.server = htonl(INADDR_LOOPBACK);
    c.local = ParseIp(std::getenv("NHL_ONLINE_IP"));
    c.pinned = c.local != 0;
    c.bind = c.local;
    if (!c.local) c.local = PrimaryLanIp();
    if (const char* tunnel = std::getenv("NHL_ONLINE_TUNNEL"); tunnel && *tunnel) {
      if (!JoinTunnel(c, tunnel))
        REXLOG_WARN("[online] game tunnel {} could not be reached; connecting to players directly", tunnel);
      else if (!g_tunnel_address.load())
        REXLOG_WARN("[online] game tunnel {} did not answer yet; connecting to players directly until it does",
                    tunnel);
    }
    const uint32_t vip = g_tunnel_address.load();
    REXLOG_INFO("[online] enabled: server {} local {}{}{}", IpStr(c.server), IpStr(vip ? vip : c.local),
                c.pinned ? " (pinned)" : "", c.tunnel != INVALID_SOCKET ? " (tunnel)" : "");
    return c;
  }();
  return c;
}

void TunnelSend(uint8_t kind, const void* body, size_t len) {
  std::vector<char> packet(8 + len);
  std::memcpy(packet.data(), "NHLT", 4);
  packet[4] = char(kind);
  if (len) std::memcpy(packet.data() + 8, body, len);
  ::send(Cfg().tunnel, packet.data(), int(packet.size()), 0);
}
}  // namespace nhl::online::detail

namespace nhl::online {
using namespace detail;


bool Enabled() { return Cfg().enabled; }
bool Trace() { return Cfg().trace > 0; }
uint32_t ServerAddr() { return Cfg().server; }
uint32_t LocalAddr() {
  const uint32_t vip = g_tunnel_address.load();
  return vip ? vip : Cfg().local;
}
bool PinnedLocalAddr() { return Cfg().pinned; }

uint64_t OnlineXuid(uint64_t offline_xuid) {
  return 0x0009000000000000ull | (offline_xuid & 0x0000FFFFFFFFFFFFull);
}

std::string ProfileIdName() {
  for (const char* var : {"NHL_PROFILE_ID", "NHL_PROFILE_NAME"})
    if (const char* v = std::getenv(var); v && *v) return v;
  return "Player";
}

int ServerPingMs() {
  if (!Cfg().enabled || !Tunneled()) return -1;
  StartTunnelReceiver();  // the answers are read there
  const int64_t last = g_ping_reply_us.load();
  // Three missed answers in a row: the server isn't answering right now.
  if (last == 0 || PingNowUs() - last > 7'000'000) return -2;
  return g_ping_ms.load();
}

int CounterPingMs() {
  const int server = ServerPingMs();
  if (server == -1) return -1;
  const int peer = nhl::online::direct::PeerPingMs();
  return peer >= 0 ? peer : server;
}

bool VoiceTunnel() {
  if (!Cfg().enabled || !Tunneled()) return false;
  StartTunnelReceiver();  // voice and its roster arrive there
  return true;
}

void VoiceSend(uint8_t kind, const void* body, size_t len) {
  if (Cfg().enabled && Tunneled()) TunnelSend(kind, body, len);
}

}  // namespace nhl::online
