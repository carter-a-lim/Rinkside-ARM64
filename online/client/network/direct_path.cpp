// Direct path between two players' games: see direct_path.h. Packets ("NHLT", u8 kind, 3 zero
// bytes, little-endian bodies, addresses in network order; the tunnel side is in
// online/matchserver/matchserver.py above TUNNEL_MAGIC):
//   16 DIRECT-HELLO  to the tunnel server: u32 nonce, u64 xuid   <- 16 u32 nonce, ip, u16 port
//   17 PROBE-START   from the tunnel: token[8], peer vip, peer ip, u16 peer port, u16 0
//   18 PROBE-REPORT  to the tunnel: token[8], i32 direct ms (-1 none), i32 server ms (-1 unknown)
//   19 PING          game to game: token[8], sender vip, u32 seq, u64 sender's clock us, i32 server ms
//   20 PONG          the PING's fields echoed, with the answering game's vip and server ms
//   21 DIRECT-DATA   game to game: token[8], source vip, u16 source port, u16 dest port, payload
//   22 ROSTER        game to game only: token[8], source vip, request or file chunk

#ifdef __APPLE__
#include "shared/app/macos/network_workers.h"
#endif
#include "online/client/match/private_roster.h"
#include "online/client/network/direct_path.h"

#ifdef __APPLE__
#include "shared/app/macos/sockets.h"
#else
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
using SocketLength = int;
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <rex/logging.h>

namespace nhl::online::direct {
namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

constexpr auto kHelloEvery = std::chrono::seconds(2);
constexpr auto kProbeFor = milliseconds(1500);   // PROBE-REPORT this long after PROBE-START
constexpr auto kFastPing = milliseconds(100);    // while probing
constexpr auto kActivePing = milliseconds(250);  // while game traffic flows
constexpr auto kIdlePing = milliseconds(1000);   // waiting for the game (it loads for a minute)
constexpr auto kActiveFor = std::chrono::seconds(5);
constexpr auto kKeepFor = std::chrono::seconds(120);  // a pair whose game never came (a relay match)
constexpr auto kQuietFor = std::chrono::seconds(60);
constexpr int kMaxDatagram = 2048;

struct Peer {
  sockaddr_in ep{};
  uint8_t token[8]{};
  Clock::time_point start, last_pong, last_ping, last_data, direct_since, last_stats;
  bool pong = false, reported = false, direct = false, cut = false;
  int rtt_ms = -1, min_rtt = -1, peer_server_ms = -1;
  uint32_t seq = 0;
  uint64_t sent = 0, received = 0;
};

struct Settings {
  bool off = false, force = false;
  int cut_after_s = -1;
  int lag_ms = 0, lag_jitter_ms = 0;  // rigs: NHL_DIRECT_LAG=<ms>[,<jitter ms>], added to every packet received
};

const Settings& Opts() {
  static const Settings s = [] {
    Settings s;
    if (const char* v = std::getenv("NHL_DIRECT")) {
      s.off = v[0] == '0';
      s.force = std::strcmp(v, "force") == 0;
    }
    if (const char* v = std::getenv("NHL_DIRECT_CUT_AFTER"); v && *v) s.cut_after_s = std::atoi(v);
    if (const char* v = std::getenv("NHL_DIRECT_LAG"); v && *v) {
      s.lag_ms = std::atoi(v);
      if (const char* comma = std::strchr(v, ',')) s.lag_jitter_ms = std::atoi(comma + 1);
    }
    return s;
  }();
  return s;
}

Hooks g_hooks{};
SOCKET g_sock = INVALID_SOCKET;
sockaddr_in g_server{};
uint64_t g_xuid = 0;
std::mutex g_mutex;
std::map<uint32_t, Peer> g_peers;  // by the peer's virtual address

std::string Ip(uint32_t net) {
  char s[INET_ADDRSTRLEN] = {};
  in_addr a{};
  a.s_addr = net;
  inet_ntop(AF_INET, &a, s, sizeof(s));
  return s;
}

std::string Ep(const sockaddr_in& a) { return Ip(a.sin_addr.s_addr) + ":" + std::to_string(ntohs(a.sin_port)); }

uint64_t NowUs() {
  return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count());
}

void Head(std::vector<char>& p, uint8_t kind) {
  p.assign({'N', 'H', 'L', 'T', char(kind), 0, 0, 0});
}

template <typename T>
void Put(std::vector<char>& p, const T& v) {
  const char* b = reinterpret_cast<const char*>(&v);
  p.insert(p.end(), b, b + sizeof(T));
}

template <typename T>
T Get(const char* p) {
  T v;
  std::memcpy(&v, p, sizeof(T));
  return v;
}

void SendTo(const std::vector<char>& p, const sockaddr_in& to) {
  ::sendto(g_sock, p.data(), int(p.size()), 0, reinterpret_cast<const sockaddr*>(&to), sizeof(to));
}

int ServerMs() {
  const int ms = g_hooks.server_ping ? g_hooks.server_ping() : -1;
  return ms < 0 ? -1 : ms;
}

// The round trip a datagram to the peer takes through the tunnel: up to the server and down to it,
// as both games' round trips to the server add up. -1 when either is not known.
int TunnelMs(const Peer& peer) {
  const int mine = ServerMs();
  return mine < 0 || peer.peer_server_ms < 0 ? -1 : mine + peer.peer_server_ms;
}

// Whether game traffic to the peer goes direct now. Under g_mutex.
bool UseDirect(Peer& peer, Clock::time_point now) {
  if (peer.cut || !peer.pong) return false;
  const bool active = now - peer.last_data <= kActiveFor;
  // Four missed pings in play (a second), or a few while the game loads.
  if (now - peer.last_pong > (active ? milliseconds(1000) : milliseconds(2600))) return false;
  if (Opts().force) return true;
  const int tunnel = TunnelMs(peer);
  if (tunnel < 0) return true;  // the tunnel's is not known: the pings answer, so direct works
  // A little slack each way, so one ping's jitter doesn't swap paths back and forth.
  return peer.direct ? peer.rtt_ms <= tunnel + 5 : peer.rtt_ms + 5 < tunnel;
}

void Ping(Peer& peer, uint32_t vip, Clock::time_point now) {
  std::vector<char> p;
  Head(p, 19);
  p.insert(p.end(), peer.token, peer.token + 8);
  Put(p, g_hooks.my_vip ? g_hooks.my_vip() : 0u);
  Put(p, ++peer.seq);
  Put(p, NowUs());
  Put(p, int32_t(ServerMs()));
  peer.last_ping = now;
  SendTo(p, peer.ep);
  (void)vip;
}

void Report(Peer& peer, uint32_t vip) {
  peer.reported = true;
  std::vector<char> p;
  Head(p, 18);
  p.insert(p.end(), peer.token, peer.token + 8);
  Put(p, int32_t(peer.pong ? peer.min_rtt : -1));
  Put(p, int32_t(ServerMs()));
  if (g_hooks.to_tunnel) g_hooks.to_tunnel(p.data(), int(p.size()));
  REXLOG_INFO("[direct] probe with {} at {}: direct {} ms (best {}), server {} ms", Ip(vip), Ep(peer.ep),
              peer.pong ? peer.rtt_ms : -1, peer.pong ? peer.min_rtt : -1, ServerMs());
}

// A packet of `kind` from `from` with the pair's token and the sender's vip at 8 / 16: its peer,
// or null. Under g_mutex.
Peer* Match(const char* p, const sockaddr_in& from, uint32_t& vip) {
  vip = Get<uint32_t>(p + 16);
  auto it = g_peers.find(vip);
  if (it == g_peers.end() || std::memcmp(it->second.token, p + 8, 8) != 0) return nullptr;
  Peer& peer = it->second;
  if (peer.cut) return nullptr;
  // A router may map the peer's socket to another port for us than for the server: answer where
  // its packets come from.
  if (peer.ep.sin_addr.s_addr != from.sin_addr.s_addr || peer.ep.sin_port != from.sin_port) {
    REXLOG_INFO("[direct] {} answers from {} (the tunnel saw {})", Ip(vip), Ep(from), Ep(peer.ep));
    peer.ep = from;
  }
  return &peer;
}

void Handle(const std::vector<char>& buf, int n, const sockaddr_in& from) {
  if (n < 8 || std::memcmp(buf.data(), "NHLT", 4) != 0) return;
  const uint8_t kind = uint8_t(buf[4]);
  const char* p = buf.data();
  if (kind == 16 && n >= 18) {
    static bool told = false;  // one thread handles packets
    if (!told) {
      told = true;
      sockaddr_in seen{};
      std::memcpy(&seen.sin_addr, p + 12, 4);
      seen.sin_port = htons(Get<uint16_t>(p + 16));
      REXLOG_INFO("[direct] the tunnel sees this game's direct socket as {}", Ep(seen));
    }
    return;
  }
  const auto now = Clock::now();
  if ((kind == 19 || kind == 20) && n >= 36) {
    std::lock_guard lock(g_mutex);
    uint32_t vip;
    Peer* peer = Match(p, from, vip);
    if (!peer) return;
    peer->peer_server_ms = Get<int32_t>(p + 32);
    if (kind == 19) {
      std::vector<char> pong(buf.begin(), buf.begin() + 36);
      pong[4] = 20;
      const uint32_t mine = g_hooks.my_vip ? g_hooks.my_vip() : 0;
      std::memcpy(pong.data() + 16, &mine, 4);
      const int32_t ms = ServerMs();
      std::memcpy(pong.data() + 32, &ms, 4);
      SendTo(pong, peer->ep);
    } else {
      const int rtt = int((NowUs() - Get<uint64_t>(p + 24)) / 1000);
      if (rtt < 0 || rtt > 5000) return;
      if (!peer->pong) REXLOG_INFO("[direct] {} answers directly: {} ms", Ip(vip), rtt);
      peer->pong = true;
      peer->last_pong = now;
      peer->rtt_ms = peer->rtt_ms < 0 ? rtt : (peer->rtt_ms * 3 + rtt + 2) / 4;
      peer->min_rtt = peer->min_rtt < 0 ? rtt : (std::min)(peer->min_rtt, rtt);
    }
    return;
  }
  if (kind == 22 && n >= 28) {
    uint32_t vip;
    {
      std::lock_guard lock(g_mutex);
      if (!Match(p, from, vip)) return;
    }
    custom::Direct(vip, {reinterpret_cast<const uint8_t*>(p + 20), size_t(n - 20)});
    return;
  }
  if (kind == 21 && n >= 24) {
    uint32_t vip;
    uint16_t sport, dport;
    {
      std::lock_guard lock(g_mutex);
      Peer* peer = Match(p, from, vip);
      if (!peer) return;
      peer->last_data = now;
      ++peer->received;
      sport = Get<uint16_t>(p + 20);
      dport = Get<uint16_t>(p + 22);
    }
    if (g_hooks.deliver) g_hooks.deliver(vip, sport, dport, p + 24, n - 24);
  }
}

struct Held {
  Clock::time_point due;
  std::vector<char> data;
  sockaddr_in from;
};
std::mutex g_held_mutex;
std::deque<Held> g_held;  // NHL_DIRECT_LAG, in order

void Release() {
  for (;;) {
    std::vector<Held> ready;
    {
      std::lock_guard lock(g_held_mutex);
      while (!g_held.empty() && g_held.front().due <= Clock::now()) {
        ready.push_back(std::move(g_held.front()));
        g_held.pop_front();
      }
    }
    for (const Held& h : ready) Handle(h.data, int(h.data.size()), h.from);
    std::this_thread::sleep_for(milliseconds(1));
  }
}

void Receive() {
  const bool lag = Opts().lag_ms > 0 || Opts().lag_jitter_ms > 0;
  if (lag) {
    REXLOG_WARN("[direct] NHL_DIRECT_LAG: {} ms + up to {} ms on every packet received", Opts().lag_ms, Opts().lag_jitter_ms);
    std::thread(Release).detach();
  }
  std::minstd_rand random(1);
  std::vector<char> buf(kMaxDatagram);
  for (;;) {
    sockaddr_in from{};
    SocketLength len = sizeof(from);
#ifdef __APPLE__
    if (detail::stopping) return;
#endif
    const int n = ::recvfrom(g_sock, buf.data(), int(buf.size()), 0, reinterpret_cast<sockaddr*>(&from), &len);
    if (n < 0) {
      std::this_thread::sleep_for(milliseconds(5));  // an ICMP reset from an earlier send: go on
      continue;
    }
    if (!lag) {
      Handle(buf, n, from);
      continue;
    }
    const auto due = Clock::now() + milliseconds(Opts().lag_ms + int(random() % uint32_t(Opts().lag_jitter_ms + 1)));
    std::lock_guard lock(g_held_mutex);
    g_held.push_back({g_held.empty() ? due : (std::max)(due, g_held.back().due), {buf.begin(), buf.begin() + n}, from});
  }
}

void Tick() {
  uint32_t nonce = std::random_device{}();
  auto hello_at = Clock::time_point{};
  for (;;) {
#ifdef __APPLE__
    if (detail::stopping) return;
#endif
    std::this_thread::sleep_for(milliseconds(50));
    const auto now = Clock::now();
    if (now - hello_at >= kHelloEvery) {
      hello_at = now;
      std::vector<char> p;
      Head(p, 16);
      Put(p, ++nonce);
      Put(p, g_xuid);
      SendTo(p, g_server);
    }
    std::lock_guard lock(g_mutex);
    for (auto it = g_peers.begin(); it != g_peers.end();) {
      const uint32_t vip = it->first;
      Peer& peer = it->second;
      if (now - peer.start > kKeepFor && now - peer.last_data > kQuietFor) {
        REXLOG_INFO("[direct] {}: done ({} sent, {} received direct)", Ip(vip), peer.sent, peer.received);
        it = g_peers.erase(it);
        continue;
      }
      if (!peer.reported && now - peer.start >= kProbeFor) Report(peer, vip);
      const bool active = now - peer.last_data <= kActiveFor;
      const auto every = now - peer.start < kProbeFor ? kFastPing : active ? kActivePing : kIdlePing;
      if (!peer.cut && now - peer.last_ping >= every) Ping(peer, vip, now);
      // Rigs: the direct path dies after a while of direct game traffic.
      if (!peer.cut && peer.direct && Opts().cut_after_s >= 0 &&
          now - peer.direct_since >= std::chrono::seconds(Opts().cut_after_s)) {
        peer.cut = true;
        REXLOG_WARN("[direct] {}: direct path cut (NHL_DIRECT_CUT_AFTER={})", Ip(vip), Opts().cut_after_s);
      }
      const bool direct = UseDirect(peer, now);
      if (direct != peer.direct) {
        peer.direct = direct;
        if (direct) peer.direct_since = now;
        if (direct)
          REXLOG_INFO("[direct] {}: game traffic direct (direct {} ms, tunnel {} ms)", Ip(vip), peer.rtt_ms,
                      TunnelMs(peer));
        else
          REXLOG_WARN("[direct] {}: game traffic back through the tunnel (last answer {} ms ago, direct {} ms, "
                      "tunnel {} ms)",
                      Ip(vip),
                      peer.pong ? std::chrono::duration_cast<milliseconds>(now - peer.last_pong).count() : -1,
                      peer.rtt_ms, TunnelMs(peer));
      }
      if (active && now - peer.last_stats >= std::chrono::seconds(10)) {
        peer.last_stats = now;
        REXLOG_INFO("[direct] {}: {} via {} (direct {} ms, tunnel {} ms; {} sent, {} received direct)", Ip(vip),
                    Ep(peer.ep), peer.direct ? "direct" : "tunnel", peer.rtt_ms, TunnelMs(peer), peer.sent,
                    peer.received);
      }
      ++it;
    }
  }
}

}  // namespace

void Start(const Hooks& hooks, uint32_t server_ip, uint16_t server_port, uint64_t xuid, uint32_t bind_ip) {
  static std::once_flag once;
  if (Opts().off) return;
  std::call_once(once, [&] {
    SOCKET s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return;
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = bind_ip;
    if (::bind(s, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0) {
      local.sin_addr.s_addr = INADDR_ANY;
      if (::bind(s, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0) {
        ::closesocket(s);
        REXLOG_WARN("[direct] no direct socket: bind failed ({})", WSAGetLastError());
        return;
      }
    }
#ifdef _WIN32
    // An ICMP port unreachable from a send must not make the next recvfrom fail (Windows).
    BOOL off = FALSE;
    DWORD returned = 0;
    ::WSAIoctl(s, _WSAIOW(IOC_VENDOR, 12) /* SIO_UDP_CONNRESET */, &off, sizeof(off), nullptr, 0, &returned, nullptr,
               nullptr);
#endif
    g_sock = s;
    g_hooks = hooks;
    g_xuid = xuid;
    g_server.sin_family = AF_INET;
    g_server.sin_addr.s_addr = server_ip;
    g_server.sin_port = htons(server_port);
    SocketLength len = sizeof(local);
    ::getsockname(s, reinterpret_cast<sockaddr*>(&local), &len);
    REXLOG_INFO("[direct] direct socket {}{}", Ep(local), Opts().force ? " (NHL_DIRECT=force)" : "");
#ifdef __APPLE__
    const timeval timeout{0, 200000};
    ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    detail::StartWorker(Receive);
    detail::StartWorker(Tick);
#else
    std::thread(Receive).detach();
    std::thread(Tick).detach();
#endif
  });
}

void OnProbeStart(const char* p, int n) {
  if (g_sock == INVALID_SOCKET || n < 28) return;
  const uint32_t vip = Get<uint32_t>(p + 16);
  Peer peer;
  std::memcpy(peer.token, p + 8, 8);
  peer.ep.sin_family = AF_INET;
  std::memcpy(&peer.ep.sin_addr, p + 20, 4);
  peer.ep.sin_port = htons(Get<uint16_t>(p + 24));
  const auto now = Clock::now();
  peer.start = now;
  peer.last_data = now - kActiveFor - std::chrono::seconds(1);
  peer.last_ping = Clock::time_point{};
  std::lock_guard lock(g_mutex);
  REXLOG_INFO("[direct] probe: pinging {} at {}", Ip(vip), Ep(peer.ep));
  g_peers[vip] = peer;  // a new probe with the same player replaces the old pair
}

bool Send(uint32_t dest_vip, uint16_t dport, uint16_t sport, const uint8_t* data, uint32_t n) {
  if (g_sock == INVALID_SOCKET) return false;
  std::vector<char> p;
  sockaddr_in to{};
  {
    std::lock_guard lock(g_mutex);
    auto it = g_peers.find(dest_vip);
    if (it == g_peers.end()) return false;
    Peer& peer = it->second;
    const auto now = Clock::now();
    peer.last_data = now;
    if (!peer.direct) return false;
    Head(p, 21);
    p.insert(p.end(), peer.token, peer.token + 8);
    Put(p, g_hooks.my_vip ? g_hooks.my_vip() : 0u);
    Put(p, sport);
    Put(p, dport);
    p.insert(p.end(), reinterpret_cast<const char*>(data), reinterpret_cast<const char*>(data) + n);
    to = peer.ep;
    ++peer.sent;
  }
  return ::sendto(g_sock, p.data(), int(p.size()), 0, reinterpret_cast<const sockaddr*>(&to), sizeof(to)) >= 0;
}

void SendRoster(uint32_t vip, const uint8_t* data, size_t size) {
  std::lock_guard lock(g_mutex);
  auto it = g_peers.find(vip);
  if (it == g_peers.end() || !it->second.pong || it->second.cut || size > 1200) return;
  const Peer& peer = it->second;
  std::vector<char> packet;
  Head(packet, 22);
  packet.insert(packet.end(), peer.token, peer.token + 8);
  Put(packet, g_hooks.my_vip());
  packet.insert(packet.end(), data, data + size);
  SendTo(packet, peer.ep);
}

int PeerPingMs() {
  if (g_sock == INVALID_SOCKET) return -1;
  const auto now = Clock::now();
  std::lock_guard lock(g_mutex);
  int worst = -1;
  for (const auto& [vip, peer] : g_peers) {
    // A pair whose game went to a game server instead sees no game traffic: no peer match.
    if (now - peer.last_data > kActiveFor) continue;
    worst = (std::max)(worst, peer.direct ? peer.rtt_ms : TunnelMs(peer));
  }
  return worst;
}

}  // namespace nhl::online::direct
