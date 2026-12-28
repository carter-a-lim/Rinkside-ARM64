#ifdef __APPLE__
#include "shared/app/macos/network_workers.h"
#endif
#include "online/client/network/live_imports.h"
#include <algorithm>
#include <atomic>
#include <fmt/format.h>
#include <map>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#ifdef __APPLE__
#include <rex/kernel/object/event_object.h>
#include <rex/kernel/object/object_table.h>
#include <xam/socket_object.h>
#else
#include <rex/system/xevent.h>
#include <rex/kernel/xboxkrnl/threading.h>
#include "shared/diagnostics/dev_watch.h"
#endif
#include "online/client/social/voice.h"
#include "online/client/match/private_roster.h"
#include "online/client/network/direct_path.h"
#include "online/client/network/peer_address.h"
#include "online/client/spectating/observer.h"

// xsocket.h declares enums named like winsock's AF_INET / SOCK_* macros.
#pragma push_macro("AF_INET")
#pragma push_macro("SOCK_STREAM")
#pragma push_macro("SOCK_DGRAM")
#undef AF_INET
#undef SOCK_STREAM
#undef SOCK_DGRAM
#ifndef __APPLE__
#include <rex/system/xsocket.h>
#endif
#pragma pop_macro("SOCK_DGRAM")
#pragma pop_macro("SOCK_STREAM")
#pragma pop_macro("AF_INET")
#include <rex/types.h>

using nhl::online::detail::Cfg;

using nhl::guest::LoadBE32;
using nhl::guest::StoreBE16;
using nhl::guest::StoreBE32;
using nhl::guest::StackArg;

using nhl::online::LocalAddr;

namespace nhl::online::detail {
#ifdef __APPLE__
auto LookupSocket(uint32_t handle) {
  return REX_RUNTIME()->GetObjectTable().Get<rex::xam::SocketObject>(handle);
}
SOCKET SocketHandle(const auto& socket) { return socket->socket.GetHandle(); }
using RecvEvent = std::shared_ptr<rex::kernel::Pinned<rex::kernel::IGuestEvent>>;
RecvEvent GetRecvEvent(uint32_t handle) {
  auto pin = REX_RUNTIME()->GetObjectTable().Get<rex::kernel::IGuestEvent>(handle);
  return pin ? std::make_shared<decltype(pin)>(std::move(pin)) : nullptr;
}
void Wake(const RecvEvent& event) { (*event)->Set(); }
#else
auto LookupSocket(uint32_t handle) {
  return REX_KERNEL_OBJECTS()->LookupObject<rex::system::XSocket>(handle);
}
SOCKET SocketHandle(const auto& socket) { return SOCKET(socket->native_handle()); }
using RecvEvent = rex::system::object_ref<rex::system::XEvent>;
RecvEvent GetRecvEvent(uint32_t handle) {
  return REX_KERNEL_OBJECTS()->LookupObject<rex::system::XEvent>(handle);
}
void Wake(const RecvEvent& event) { event->Set(0, false); }
#endif
// The last remote peer, from XNetXnAddrToInAddr or an arriving datagram
// (network order).
std::atomic<uint32_t> g_last_peer{0};
// The peer XNetXnAddrToInAddr resolved for this game (0: none). A joiner resolves its host and
// keeps sending there: an arriving datagram (anyone on the tunnel can send one, and the last
// game's opponent may still be sending) sets g_last_peer only on a console that resolved nobody,
// a host, which never resolves its joiner and learns it from its first packets. Cleared when the
// game is left (SetInGame) and when this console creates a session to host (OnSessionRequest).
std::atomic<uint32_t> g_resolved_peer{0};

// An arriving datagram's sender (see g_resolved_peer).
void LearnLastPeer(uint32_t ip) {
  if (!g_resolved_peer.load()) g_last_peer.store(ip);
}

// ProtoTunnel's client ids -> their addresses (network order). With one peer the
// last one is right; a host with two or more clients sends each packet to the client
// its tunnel names (sub_82595A78). A client's first packets carry its client id in the
// clear (ProtoTunnel's connect header), so the first packets from each address are
// kept and searched for the ids the host's tunnels name.
thread_local uint32_t t_tunnel_client = 0;  // the client id of the tunnel sending now, 0: none
std::mutex g_peer_mutex;
std::unordered_map<uint32_t, uint32_t> g_peer_of_client;            // under g_peer_mutex
std::unordered_map<uint32_t, std::vector<std::vector<uint8_t>>> g_first_packets;  // by address

constexpr size_t kPeerPackets = 24, kPeerBytes = 48;

void LearnPeer(const uint8_t* data, int length, uint32_t ip) {
  // QoS / dedicated-relay replies are not player addresses. Remembering the
  // server here redirects a later XLSP-addressed friend packet back to it and
  // also lets server payloads pollute ProtoTunnel's client-id address lookup.
  if (length <= 0 || !nhl::online::ShouldLearnDatagramPeer(
                         ip, LocalAddr(), Cfg().server, htonl(INADDR_LOOPBACK))) return;
  LearnLastPeer(ip);
  std::lock_guard lock(g_peer_mutex);
  auto& kept = g_first_packets[ip];
  if (kept.size() < kPeerPackets) kept.emplace_back(data, data + std::min<size_t>(size_t(length), kPeerBytes));
}

// The address of the peer whose ProtoTunnel client id is `client` (0: not known yet).
uint32_t PeerFor(uint32_t client) {
  std::lock_guard lock(g_peer_mutex);
  if (auto it = g_peer_of_client.find(client); it != g_peer_of_client.end()) return it->second;
  const uint8_t id[4] = {uint8_t(client >> 24), uint8_t(client >> 16), uint8_t(client >> 8), uint8_t(client)};
  for (const auto& [ip, packets] : g_first_packets)
    for (const auto& packet : packets)
      if (std::search(packet.begin(), packet.end(), id, id + 4) != packet.end()) {
        g_peer_of_client[client] = ip;
        if (Cfg().trace) REXLOG_INFO("[online] tunnel client {:08X} is {}", client, IpStr(ip));
        return ip;
      }
  if (Cfg().trace) {  // once per client: what was searched
    static std::set<uint32_t> missed;
    if (missed.insert(client).second) {
      size_t n = 0;
      for (const auto& kv : g_first_packets) n += kv.second.size();
      REXLOG_INFO("[online] tunnel client {:08X}: not in the first packets of {} addresses ({} packets)", client,
                  g_first_packets.size(), n);
    }
  }
  return 0;
}


void ResolvePeer(uint32_t ip) {
  g_last_peer.store(ip);
  g_resolved_peer.store(ip);
}

void ResetPeer(bool end_game) {
  g_resolved_peer.store(0);
  if (end_game) {
    // The first packets kept to find tunnel clients (PeerFor) are this game's; the clients
    // already found stay in g_peer_of_client.
    std::lock_guard peers(g_peer_mutex);
    g_first_packets.clear();
  }
}

// bind(caller, s, sockaddr_in*, len): with a pinned local address, INADDR_ANY
// binds to it so each local copy owns its own address.
// UDP: the game's peer sockets, which two copies on one PC must keep apart. TCP
// (the Blaze connection) keeps the default route, or a copy pinned to
// 127.0.0.x could not reach a server on the internet.
bool IsUdpSocket(uint32_t socket) {
  auto object = LookupSocket(socket);
  if (!object) return false;
  int type = 0;
  SocketLength len = sizeof(type);
  return ::getsockopt(SocketHandle(object), SOL_SOCKET, SO_TYPE,
                      reinterpret_cast<char*>(&type), &len) == 0 &&
         type == SOCK_DGRAM;
}

// The port a socket stands for in the tunnel when the system could not give it the one the
// game asked for (see bind). LocalPort reports it instead of the real one.
std::mutex g_tunnel_port_mutex;
std::unordered_map<SOCKET, uint16_t> g_tunnel_port;  // native socket -> asked port

void SetTunnelPort(SOCKET native, uint16_t port) {
  std::lock_guard lock(g_tunnel_port_mutex);
  if (port) g_tunnel_port[native] = port; else g_tunnel_port.erase(native);
}

bool TunnelPortOf(SOCKET native, uint16_t& port) {
  std::lock_guard lock(g_tunnel_port_mutex);
  auto it = g_tunnel_port.find(native);
  if (it == g_tunnel_port.end()) return false;
  port = it->second;
  return true;
}

void NoteBound(uint32_t socket, SOCKET native);

NHL_SERVICE_HOOK(__imp__NetDll_bind) {
  NHL_SDK(NetDll_bind);
  const uint32_t sock = ctx.r4.u32, name = ctx.r5.u32;
  uint8_t* sa = name ? base + name : nullptr;
  uint32_t orig_ip = 0;
  if (sa) std::memcpy(&orig_ip, sa + 4, 4);
  const bool swap = Cfg().enabled && Cfg().bind && sa && orig_ip == 0 && IsUdpSocket(sock);
  if (swap) std::memcpy(sa + 4, &Cfg().bind, 4);
  auto object = LookupSocket(sock);
  const SOCKET native = object ? SocketHandle(object) : INVALID_SOCKET;
  if (native != INVALID_SOCKET) SetTunnelPort(native, 0);  // a reused handle starts clean
  const PPCContext before = ctx;
  WSASetLastError(0);
  CallSdk();
  int error = WSAGetLastError();
  // The peer socket asks for port 1000, which Linux keeps for root: under Wine/Proton the
  // bind fails (WSAEACCES) and the socket ends up on a port of the system's choosing. The
  // tunnel delivers peer datagrams by port, so neither side's datagrams ever reached the
  // other: no peer-hosted game (Online Versus) connected on Linux, while Team Play (to the
  // server) did. Through the tunnel the real port doesn't matter: bind any port and keep
  // the asked one as the socket's tunnel port (LocalPort). Also covers a port another
  // program holds.
  const uint16_t asked = sa ? uint16_t((sa[2] << 8) | sa[3]) : 0;
  if (ctx.r3.u32 != 0 && asked != 0 && native != INVALID_SOCKET && Cfg().enabled &&
      Cfg().tunnel != INVALID_SOCKET && IsUdpSocket(sock)) {
    ctx = before;
    sa[2] = sa[3] = 0;
    WSASetLastError(0);
    CallSdk();
    sa[2] = uint8_t(asked >> 8);
    sa[3] = uint8_t(asked);
    if (ctx.r3.u32 == 0) {
      SetTunnelPort(native, asked);
      sockaddr_in local{};
      SocketLength len = sizeof(local);
      ::getsockname(native, reinterpret_cast<sockaddr*>(&local), &len);
      REXLOG_WARN("[online] bind to port {} failed (error {}): bound port {} instead; the tunnel "
                  "still carries it as {}", asked, error, ntohs(local.sin_port), asked);
    }
    error = WSAGetLastError();
  }
  if (ctx.r3.u32 == 0 && native != INVALID_SOCKET && Cfg().enabled) NoteBound(sock, native);
  ForwardWsaError(ctx, base, error);
  if (swap) std::memcpy(sa + 4, &orig_ip, 4);
  if (Cfg().trace && sa) {
    REXLOG_INFO("[online] bind(sock {:08X}, {}:{}) -> {:08X}", sock,
                IpStr(swap ? Cfg().bind : orig_ip), (sa[2] << 8) | sa[3], ctx.r3.u32);
  }
}

// --- Datagram sockets --------------------------------------------------------
// Peer game traffic (DirtySock CommUDP / VDP) is UDP, and the SDK's UDP path
// cannot carry it: XSocket::SendTo turns the big-endian guest address into a
// byte-swapped host one, WSARecvFrom is a stub that always fails, and
// getsockname is unimplemented. Online, datagram sockets bypass the SDK and use
// their native handles; overlapped receives are completed by a watcher thread
// that signals the guest event once the socket is readable. Adapted from
// 3on3ArcadeRecomp's nhl3on3_net.cpp (MIT, startupandhold), which hit the same
// SDK gaps.

constexpr uint32_t kWsaIoIncomplete = 996;
constexpr uint32_t kWsaIoPending = 997;
constexpr uint32_t kWsaEWouldBlock = 10035;
constexpr uint32_t kWsaEConnReset = 10054;

struct PendingRecv {
  uint32_t socket;
  SOCKET native;
  uint32_t buffer, length, from, fromlen;
  // Held, not the handle: DirtySock closes the event before the socket, and a handle looked up
  // again after that could name a new event someone else waits on.
  RecvEvent event;
  bool signaled = false;
  uint16_t port = 0;  // local port, for datagrams from the tunnel
};

// Datagrams the tunnel delivered, by the local port they are for.
struct TunnelPacket {
  uint32_t ip;     // sender's virtual address, network order
  uint16_t port;   // sender's port
  std::vector<uint8_t> data;
};
std::unordered_map<uint16_t, std::deque<TunnelPacket>> g_tunnel_in;  // under g_dgram_mutex

std::mutex g_dgram_mutex;
std::condition_variable g_dgram_cv;
std::unordered_set<uint32_t> g_dgram_sockets;
std::unordered_map<uint32_t, PendingRecv> g_pending_recvs;  // by guest OVERLAPPED
std::unordered_map<uint32_t, uint16_t> g_dgram_port;  // datagram socket -> its LocalPort, once known

#ifdef __APPLE__
void StopNetwork() {
  std::vector<std::thread> pending;
  {
    std::scoped_lock lock(g_dgram_mutex, workers_mutex);
    stopping = true;
    pending.swap(workers);
  }
  g_dgram_cv.notify_all();
  for (auto& worker : pending) worker.join();
  std::lock_guard lock(g_dgram_mutex);
  g_pending_recvs.clear();
}
#endif

void SetGuestError(PPCContext& ctx, uint8_t* base, uint32_t error) {
  static const PPCFn set_error = SdkImport("__imp__NetDll_WSASetLastError");
  if (!set_error) return;
  const uint64_t ret = ctx.r3.u64;
  ctx.r3.u64 = error;
  set_error(ctx, base);
  ctx.r3.u64 = ret;
}

bool IsDatagram(uint32_t socket) {
  std::lock_guard lock(g_dgram_mutex);
  return g_dgram_sockets.count(socket) != 0;
}

bool NativeHandle(uint32_t socket, SOCKET& out) {
  auto object = LookupSocket(socket);
  if (!object) return false;
  out = SocketHandle(object);
#ifdef __APPLE__
  // Darwin indexes fd_set by descriptor, unlike Winsock.
  return out >= 0 && out < FD_SETSIZE;
#else
  return true;
#endif
}

bool IsTunnelAddress(uint32_t ip) { return (ntohl(ip) >> 16) == 0x0A42; }

uint16_t LocalPort(SOCKET native) {
  if (uint16_t port; TunnelPortOf(native, port)) return port;
  sockaddr_in local{};
  SocketLength len = sizeof(local);
  return ::getsockname(native, reinterpret_cast<sockaddr*>(&local), &len) == 0 ? ntohs(local.sin_port) : 0;
}

// A datagram socket's LocalPort, kept once it has one (a bound socket keeps its port), so the
// packet paths don't ask the system each time. Under g_dgram_mutex.
uint16_t PortOf(uint32_t socket, SOCKET native) {
  if (auto it = g_dgram_port.find(socket); it != g_dgram_port.end()) return it->second;
  const uint16_t port = LocalPort(native);
  if (port) g_dgram_port[socket] = port;
  return port;
}

// Whether a datagram socket stands for `port` (one not bound yet stands for 0, as its
// LocalPort says). Under g_dgram_mutex.
bool PortInUse(uint16_t port) {
  return std::any_of(g_dgram_sockets.begin(), g_dgram_sockets.end(), [&](uint32_t socket) {
    const auto it = g_dgram_port.find(socket);
    return (it == g_dgram_port.end() ? 0 : it->second) == port;
  });
}

void NoteBound(uint32_t socket, SOCKET native) {
  std::lock_guard lock(g_dgram_mutex);
  if (!g_dgram_sockets.count(socket)) return;
  g_dgram_port.erase(socket);
  PortOf(socket, native);
}


void TunnelReceive() {
  std::vector<char> buf(4096);
  for (;;) {
#ifdef __APPLE__
    if (stopping) return;
#endif
    const int n = ::recv(Cfg().tunnel, buf.data(), int(buf.size()), 0);
    if (n < 0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      continue;
    }
    if (n < 8 || std::memcmp(buf.data(), "NHLT", 4) != 0) continue;
    if (buf[4] == 2) {
      OnTunnelWelcome(buf.data(), n);
      continue;
    }
    if (buf[4] == 6 || buf[4] == 8 || buf[4] == 9 || buf[4] == 15) {
      OnTunnelLive(buf.data(), n);
      continue;
    }
    if (buf[4] == 11 || buf[4] == 13) {  // voice chat (online/client/social/voice.h)
      nhl::voice::OnTunnelPacket(buf.data(), n);
      continue;
    }
    if (buf[4] == 17) {  // PROBE-START: ping a player directly (online/client/network/direct_path.h)
      nhl::online::direct::OnProbeStart(buf.data(), n);
      continue;
    }
    if (n < 16 || buf[4] != 4) continue;
    uint32_t ip;
    uint16_t port, dport;
    std::memcpy(&ip, buf.data() + 8, 4);
    std::memcpy(&port, buf.data() + 12, 2);
    std::memcpy(&dport, buf.data() + 14, 2);
    if (port == custom::kPort && dport == custom::kPort && n == 25) {
      custom::Signal(ip, {reinterpret_cast<const uint8_t*>(buf.data() + 16), 9});
      continue;
    }
    DeliverTunnelDatagram(ip, port, dport, buf.data() + 16, n - 16);
  }
}

void DeliverTunnelDatagram(uint32_t ip, uint16_t port, uint16_t dport, const char* data, int n) {
  TunnelPacket packet;
  packet.ip = ip;
  packet.port = port;
  packet.data.assign(data, data + n);
  // Wake the receives waiting on this port now, as WatchPendingRecvs would after its
  // select (up to 5 ms later). It still catches a receive posted after this.
  std::vector<RecvEvent> events;
  {
    std::lock_guard lock(g_dgram_mutex);
    // Only for a port a socket stands for: a queue nobody reads (any port someone on the tunnel
    // names, a closed game's late packets) would be kept for good, or read by the next game.
    if (!PortInUse(dport)) return;
    auto& queue = g_tunnel_in[dport];
    if (queue.size() < 512) queue.push_back(std::move(packet));
    for (auto& [overlapped, op] : g_pending_recvs) {
      if (!op.signaled && op.port && op.port == dport) {
        op.signaled = true;
        if (op.event) events.push_back(op.event);
      }
    }
  }
  for (const auto& event : events) Wake(event);
}

void StartTunnelReceiver() {
  static std::once_flag once;
  if (Tunneled()) std::call_once(once, [] {
#ifdef __APPLE__
    StartWorker(TunnelReceive);
#else
    std::thread(TunnelReceive).detach();
#endif
  });
}

bool TunnelPending(uint16_t port) {
  auto it = g_tunnel_in.find(port);
  return it != g_tunnel_in.end() && !it->second.empty();
}

// DirtySock ProtoTunnel's send (r3 module, r4 tunnel: remote client id +0, remote
// address +4, port +44). An Online Team Play / EASHL host sends its packets to the
// XLSP relay address, the Blaze server, whatever +4 says (FFFFFFFF until a client is
// heard from); SendDatagram sends each to the client the tunnel is for (PeerFor).
REX_EXTERN(__imp__sub_82595A78);
extern "C" REX_FUNC(sub_82595A78) {
  const uint32_t tunnel = ctx.r4.u32;
  const uint32_t remote = tunnel ? LoadBE32(base + tunnel + 4) : 0;
  t_tunnel_client = tunnel ? LoadBE32(base + tunnel) : 0;
  if (Cfg().trace && tunnel) {
    static std::set<uint32_t> seen;
    static std::mutex m;
    std::lock_guard lock(m);
    if (seen.insert(tunnel).second)
      REXLOG_INFO("[online] tunnel {:08X}: client {:08X} at {}", tunnel, LoadBE32(base + tunnel), IpStr(std::byteswap(remote)));
  }
  __imp__sub_82595A78(ctx, base);
  t_tunnel_client = 0;
}

// ProtoTunnel's buffering of one packet before encryption (r4 tunnel, r5 data, r6
// length, r7 the tunnel port: one per virtual connection). NHL_TUNNEL_DUMP=1 logs the
// first packets of each, to see which connection a game's traffic goes quiet on.
REX_EXTERN(__imp__sub_82595D48);
extern "C" REX_FUNC(sub_82595D48) {
  static const bool dump = [] {
    const char* v = std::getenv("NHL_TUNNEL_DUMP");
    return v && *v && *v != '0';
  }();
  if (dump && ctx.r4.u32 && ctx.r5.u32) {
    static std::atomic<uint32_t> logged{0};
    if (++logged <= 4000) {
      const uint32_t length = ctx.r6.u32;
      std::string hex;
      for (uint32_t i = 0; i < std::min<uint32_t>(length, 256); ++i) {
        const uint8_t c = base[ctx.r5.u32 + i];
        hex += i < 8 || length <= 90 ? fmt::format("{:02x}", c) : std::string(1, c >= 32 && c < 127 ? char(c) : '.');
      }
      REXLOG_INFO("[tunnel-tx] client {:08X} port {} len {} {}", LoadBE32(base + ctx.r4.u32), ctx.r7.u32, length, hex);
    }
  }
  __imp__sub_82595D48(ctx, base);
}


bool Readable(SOCKET native) {
  fd_set set;
  FD_ZERO(&set);
  FD_SET(native, &set);
  timeval timeout{};
  return ::select(FD_SETSIZE, &set, nullptr, nullptr, &timeout) > 0;
}

// Logs the first few datagrams per socket and direction, then every
// power-of-two count.
void CountDatagram(const char* what, uint32_t socket, uint32_t ip, uint16_t port, int length) {
  if (!Cfg().trace) return;
  static std::mutex mutex;
  static std::unordered_map<uint64_t, uint32_t> counts;
  uint32_t n;
  {
    std::lock_guard lock(mutex);
    // Per socket, direction and remote address: each peer of a 3+ player game is counted apart.
    n = ++counts[(uint64_t(socket) << 49) ^ (uint64_t(ip) << 17) ^ (uint64_t(port) << 1) ^ (what[0] == 'r')];
    // Once a second: the packets and bytes each way per address, to see a link go quiet.
    static std::map<std::pair<std::string, uint32_t>, std::pair<uint32_t, uint64_t>> second;
    static auto since = std::chrono::steady_clock::now();
    auto& [packets, bytes] = second[{what, ip}];
    ++packets;
    bytes += uint64_t(std::max(length, 0));
    if (const auto now = std::chrono::steady_clock::now(); now - since >= std::chrono::seconds(1)) {
      std::string line;
      for (const auto& [key, value] : second)
        line += fmt::format(" | {} {} {}p {}B", key.first, IpStr(key.second), value.first, value.second);
      REXLOG_INFO("[udp-rate]{}", line);
      second.clear();
      since = now;
    }
  }
  if (Cfg().trace && (n <= 8 || (n & (n - 1)) == 0))
    REXLOG_INFO("[udp] {} {:08X} #{} {} {}:{} len {}", what, socket, n,
                what[0] == 'r' ? "from" : "to", IpStr(ip), port, length);
}

// Guest XSOCKADDR_IN: be16 family, be16 port, IN_ADDR (network order).
void StoreFrom(uint8_t* base, uint32_t from, uint32_t fromlen, const sockaddr_in& addr) {
  if (from) {
    uint8_t* sa = base + from;
    StoreBE16(sa, AF_INET);
    std::memcpy(sa + 2, &addr.sin_port, 2);
    std::memcpy(sa + 4, &addr.sin_addr, 4);
    std::memset(sa + 8, 0, 8);
  }
  if (fromlen) StoreBE32(base + fromlen, 16);
}

// One pending datagram without blocking; the length, or -1 with `error` set.
int ReceiveDatagram(uint8_t* base, uint32_t socket, SOCKET native, uint32_t buffer, uint32_t length,
                    uint32_t from, uint32_t fromlen, uint32_t& error) {
  if (Tunneled()) {
    TunnelPacket packet;
    bool have = false;
    {
      std::lock_guard lock(g_dgram_mutex);
      auto it = g_tunnel_in.find(PortOf(socket, native));
      if (it != g_tunnel_in.end() && !it->second.empty()) {
        packet = std::move(it->second.front());
        it->second.pop_front();
        have = true;
      }
    }
    if (have) {
      const int n = int(std::min<size_t>(length, packet.data.size()));
      std::memcpy(base + buffer, packet.data.data(), size_t(n));
      sockaddr_in addr{};
      addr.sin_family = AF_INET;
      addr.sin_port = htons(packet.port);
      addr.sin_addr.s_addr = packet.ip;
      CountDatagram("recv", socket, packet.ip, packet.port, n);
      LearnPeer(packet.data.data(), int(packet.data.size()), packet.ip);
      StoreFrom(base, from, fromlen, addr);
      return n;
    }
  }
  for (;;) {
    if (!Readable(native)) {
      error = kWsaEWouldBlock;
      return -1;
    }
    sockaddr_in addr{};
    SocketLength addr_len = sizeof(addr);
    const int n = ::recvfrom(native, reinterpret_cast<char*>(base + buffer), int(length), 0,
                             reinterpret_cast<sockaddr*>(&addr), &addr_len);
    if (n < 0) {
      error = uint32_t(WSAGetLastError());
      // An ICMP port-unreachable from an earlier send, not a receive failure.
      if (error == kWsaEConnReset) continue;
      return -1;
    }
    CountDatagram("recv", socket, addr.sin_addr.s_addr, ntohs(addr.sin_port), n);
    // The host never resolves the joiner's XNADDR, so learn the peer from
    // player traffic (SendDatagram's XLSP redirect needs it).
    LearnPeer(base + buffer, n, addr.sin_addr.s_addr);
    StoreFrom(base, from, fromlen, addr);
    return n;
  }
}

int SendDatagram(uint8_t* base, uint32_t socket, SOCKET native, const uint8_t* data, uint32_t length,
                 uint32_t to) {
  // Rig only (NHL_TEST_DROP_FIRST_DATAGRAM=1): a joiner's first packet is lost, as when it reaches the
  // relay before the relay knows the joiner (online/client/spectating/late_start.cpp).
  static const bool drop_first = [] {
    const char* v = std::getenv("NHL_TEST_DROP_FIRST_DATAGRAM");
    return v && *v == '1';
  }();
  if (drop_first && nhl::observer::On()) {
    static std::atomic<uint32_t> dropped{0};
    if (dropped.exchange(socket) != socket) {
      REXLOG_WARN("[udp] test: first packet of {:08X} dropped", socket);
      return int(length);
    }
  }
  const uint8_t* sa = base + to;
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  std::memcpy(&addr.sin_port, sa + 2, 2);
  std::memcpy(&addr.sin_addr, sa + 4, 4);
  // DirtySock reaches its peer through the XLSP mapping (XNetServerToInAddr),
  // so the address on the wire is the Blaze server's (127.0.0.1 with a local
  // server), not the peer's: game traffic goes to the actual peer instead (the
  // server has no game port). Copies sharing one PC live on their own loopback
  // address, so 127.0.0.1 is never a peer either.
  const uint32_t loopback = htonl(INADDR_LOOPBACK), peer = g_last_peer.load();
  const uint32_t dest = addr.sin_addr.s_addr;
  const uint16_t dport = ntohs(addr.sin_port);
  const bool server_port = nhl::online::IsServerPort(dport);
  if ((dest == loopback || dest == Cfg().server) && dest != LocalAddr() && peer && !server_port) {
    const uint32_t client = t_tunnel_client ? PeerFor(t_tunnel_client) : 0;
    addr.sin_addr.s_addr = client ? client : peer;
    if (Cfg().trace) {
      static std::atomic<uint32_t> redirected{0};
      const uint32_t n = ++redirected;
      if (n <= 8 || (n & (n - 1)) == 0)
        REXLOG_INFO("[udp] redirect #{} {}:{} -> {} {}", n, IpStr(dest), dport, client ? "tunnel client" : "last peer",
                    IpStr(addr.sin_addr.s_addr));
    }
  }
  if (Tunneled() && IsTunnelAddress(addr.sin_addr.s_addr)) {
    std::vector<char> packet(16 + length);
    std::memcpy(packet.data(), "NHLT\x04\0\0\0", 8);
    std::memcpy(packet.data() + 8, &addr.sin_addr.s_addr, 4);
    uint16_t sport;
    {
      std::lock_guard lock(g_dgram_mutex);
      sport = PortOf(socket, native);
    }
    // Straight to the player when the direct path is up and faster (online/client/network/direct_path.h).
    if (nhl::online::direct::Send(addr.sin_addr.s_addr, dport, sport, data, length)) {
      CountDatagram("send", socket, addr.sin_addr.s_addr, dport, int(length));
      return int(length);
    }
    std::memcpy(packet.data() + 12, &dport, 2);
    std::memcpy(packet.data() + 14, &sport, 2);
    std::memcpy(packet.data() + 16, data, length);
    if (::send(Cfg().tunnel, packet.data(), int(packet.size()), 0) < 0) {
      const int error = WSAGetLastError();
      CountDatagram("send FAILED (tunnel)", socket, addr.sin_addr.s_addr, dport, error);
      WSASetLastError(error);
      return -1;
    }
    CountDatagram("send", socket, addr.sin_addr.s_addr, dport, int(length));
    return int(length);
  }
  const int n = ::sendto(native, reinterpret_cast<const char*>(data), int(length), 0,
                         reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
  if (n >= 0) {
    CountDatagram("send", socket, addr.sin_addr.s_addr, ntohs(addr.sin_port), n);
  } else {
    const int error = WSAGetLastError();
    CountDatagram("send FAILED", socket, addr.sin_addr.s_addr, ntohs(addr.sin_port), error);
    WSASetLastError(error);
  }
  return n;
}

void WatchPendingRecvs() {
  for (;;) {
    std::vector<std::pair<uint32_t, SOCKET>> armed;
    std::vector<RecvEvent> tunnel_events;
    {
      std::unique_lock lock(g_dgram_mutex);
      g_dgram_cv.wait(lock, [&] {
#ifdef __APPLE__
        if (stopping) return true;
#endif
        armed.clear();
        for (const auto& [overlapped, op] : g_pending_recvs)
          if (!op.signaled) armed.emplace_back(overlapped, op.native);
        return !armed.empty();
      });
#ifdef __APPLE__
      if (stopping) return;
#endif
      for (auto& [overlapped, op] : g_pending_recvs) {
        if (!op.signaled && op.port && TunnelPending(op.port)) {
          op.signaled = true;
          if (op.event) tunnel_events.push_back(op.event);
        }
      }
    }
    for (const auto& event : tunnel_events) Wake(event);
    fd_set set;
    FD_ZERO(&set);
    for (const auto& [overlapped, native] : armed) FD_SET(native, &set);
    timeval timeout{0, 5000};
    const int ready = ::select(FD_SETSIZE, &set, nullptr, nullptr, &timeout);
    if (ready < 0) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    if (ready <= 0) continue;
    std::vector<RecvEvent> events;
    {
      std::lock_guard lock(g_dgram_mutex);
      for (const auto& [overlapped, native] : armed) {
        auto it = g_pending_recvs.find(overlapped);
        if (FD_ISSET(native, &set) && it != g_pending_recvs.end() && !it->second.signaled &&
            it->second.native == native) {
          it->second.signaled = true;
          if (it->second.event) events.push_back(it->second.event);
        }
      }
    }
    for (const auto& event : events) Wake(event);
  }
}

void StartRecvWatcher() {
  static std::once_flag once;
  std::call_once(once, [] {
#ifdef __APPLE__
    StartWorker(WatchPendingRecvs);
#else
    std::thread(WatchPendingRecvs).detach();
#endif
  });
}
}  // namespace nhl::online::detail

using namespace nhl::online::detail;


// SOCKET socket(caller, af, type, protocol)
NHL_SERVICE_HOOK(__imp__NetDll_socket) {
  NHL_SDK(NetDll_socket);
  const uint32_t a[6] = {ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32, ctx.r8.u32};
  const uint32_t type = ctx.r5.u32;
  CallSdk();
  if (Cfg().enabled && type == SOCK_DGRAM && ctx.r3.u32 != 0xFFFFFFFFu) {
    {
      std::lock_guard lock(g_dgram_mutex);
      g_dgram_sockets.insert(ctx.r3.u32);
    }
    StartTunnelReceiver();
  }
  if (Cfg().trace) {
    TraceCall("NetDll_socket", a, ctx.r3.u32);
#ifndef __APPLE__
    REXLOG_INFO("[online]   socket from {}", nhl::dev::GuestCallers(20));
#endif
  }
}

NHL_SERVICE_HOOK(__imp__NetDll_closesocket) {
  NHL_SDK(NetDll_closesocket);
  const uint32_t socket = ctx.r4.u32;
  {
    std::lock_guard lock(g_dgram_mutex);
    uint16_t port = 0;
    if (auto it = g_dgram_port.find(socket); it != g_dgram_port.end()) {
      port = it->second;
      g_dgram_port.erase(it);
    }
    const bool datagram = g_dgram_sockets.erase(socket) != 0;
    std::erase_if(g_pending_recvs, [&](const auto& kv) { return kv.second.socket == socket; });
    // What is still queued for its port is nobody's now (TunnelReceive drops what comes next).
    if (datagram && !PortInUse(port)) g_tunnel_in.erase(port);
  }
  CallSdk();
  if (Cfg().trace) REXLOG_INFO("[online] closesocket({:08X})", socket);
}

// int getsockname(caller, socket, sockaddr* name, int* namelen): the SDK's is a
// stub. CommUDP reads the bound port to share one socket between peers.
NHL_SERVICE_HOOK(__imp__NetDll_getsockname) {
  const uint32_t socket = ctx.r4.u32, name = ctx.r5.u32, namelen = ctx.r6.u32;
  SOCKET native;
  sockaddr_in local{};
  SocketLength len = sizeof(local);
  if (!name || !namelen || LoadBE32(base + namelen) < 16 || !NativeHandle(socket, native) ||
      ::getsockname(native, reinterpret_cast<sockaddr*>(&local), &len) != 0) {
    SetGuestError(ctx, base, 10022);  // WSAEINVAL
    ctx.r3.u64 = 0xFFFFFFFF;
    return;
  }
  // A socket that could not have the port it asked for (bind) reports that port: the game
  // sends to its peers on its own port number, as on the Xbox every copy has the same one.
  if (uint16_t port; TunnelPortOf(native, port)) local.sin_port = htons(port);
  StoreFrom(base, name, namelen, local);
  if (Cfg().trace)
    REXLOG_INFO("[online] getsockname({:08X}) -> {}:{}", socket, IpStr(local.sin_addr.s_addr),
                ntohs(local.sin_port));
  ctx.r3.u64 = 0;
}

// int sendto(caller, socket, buffer, length, flags, const sockaddr* to, tolen)
NHL_SERVICE_HOOK(__imp__NetDll_sendto) {
  NHL_SDK(NetDll_sendto);
  const uint32_t socket = ctx.r4.u32, buffer = ctx.r5.u32, length = ctx.r6.u32, to = ctx.r8.u32;
  SOCKET native;
  if (!Cfg().enabled || !to || !IsDatagram(socket) || !NativeHandle(socket, native)) {
    if (Cfg().enabled && Cfg().trace && to)
      REXLOG_WARN("[udp] sendto on untracked socket {:08X} (SDK path)", socket);
    WSASetLastError(0);
    CallSdk();
    return ForwardWsaError(ctx, base, WSAGetLastError());
  }
  const int n = SendDatagram(base, socket, native, base + buffer, length, to);
  if (n < 0) SetGuestError(ctx, base, uint32_t(WSAGetLastError()));
  ctx.r3.u64 = uint32_t(n);
}

// int WSASendTo(caller, socket, WSABUF* buffers, count, DWORD* sent, flags,
//               const sockaddr* to, tolen, [stack] OVERLAPPED*, completion)
// VDP sockets pass the game-data length and the data as separate buffers;
// they go out concatenated, and the peer's VDP receive reads the same layout.
NHL_SERVICE_HOOK(__imp__NetDll_WSASendTo) {
  NHL_SDK(NetDll_WSASendTo);
  const uint32_t socket = ctx.r4.u32, buffers = ctx.r5.u32, count = ctx.r6.u32,
                 sent = ctx.r7.u32, to = ctx.r9.u32;
  SOCKET native;
  if (!Cfg().enabled || !to || !IsDatagram(socket) || !NativeHandle(socket, native)) {
    if (Cfg().enabled && Cfg().trace && to)
      REXLOG_WARN("[udp] WSASendTo on untracked socket {:08X} (SDK path)", socket);
    return CallSdk();
  }
  std::vector<uint8_t> data;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t len = LoadBE32(base + buffers + i * 8), buf = LoadBE32(base + buffers + i * 8 + 4);
    data.insert(data.end(), base + buf, base + buf + len);
  }
  const int n = SendDatagram(base, socket, native, data.data(), uint32_t(data.size()), to);
  if (n < 0) {
    SetGuestError(ctx, base, uint32_t(WSAGetLastError()));
    ctx.r3.u64 = 0xFFFFFFFF;
    return;
  }
  if (sent) StoreBE32(base + sent, uint32_t(n));
  const uint32_t overlapped = StackArg(ctx, base, 8);
  if (overlapped) {
    StoreBE32(base + overlapped, 0);
    StoreBE32(base + overlapped + 4, uint32_t(n));
    SignalEvent(LoadBE32(base + overlapped + 16));
  }
  ctx.r3.u64 = 0;
}

// int recvfrom(caller, socket, buffer, length, flags, sockaddr* from, int* fromlen)
NHL_SERVICE_HOOK(__imp__NetDll_recvfrom) {
  NHL_SDK(NetDll_recvfrom);
  const uint32_t socket = ctx.r4.u32;
  SOCKET native;
  if (!Cfg().enabled || !IsDatagram(socket) || !NativeHandle(socket, native)) {
    WSASetLastError(0);
    CallSdk();
    return ForwardWsaError(ctx, base, WSAGetLastError());
  }
  uint32_t error = 0;
  const int n = ReceiveDatagram(base, socket, native, ctx.r5.u32, ctx.r6.u32, ctx.r8.u32,
                                ctx.r9.u32, error);
  if (n < 0) SetGuestError(ctx, base, error);
  ctx.r3.u64 = uint32_t(n);
}

// int WSARecvFrom(caller, socket, WSABUF* buffers, count, DWORD* received,
//                 DWORD* flags, sockaddr* from, int* fromlen, [stack] OVERLAPPED*,
//                 completion). OVERLAPPED: +4 bytes transferred, +16 event.
NHL_SERVICE_HOOK(__imp__NetDll_WSARecvFrom) {
  NHL_SDK(NetDll_WSARecvFrom);
  const uint32_t socket = ctx.r4.u32, buffers = ctx.r5.u32, count = ctx.r6.u32,
                 received = ctx.r7.u32, flags = ctx.r8.u32, from = ctx.r9.u32,
                 fromlen = ctx.r10.u32;
  const uint32_t overlapped = StackArg(ctx, base, 8);
  SOCKET native;
  if (!Cfg().enabled || !IsDatagram(socket) || !count || !NativeHandle(socket, native))
    return CallSdk();
  const uint32_t length = LoadBE32(base + buffers), buffer = LoadBE32(base + buffers + 4);
  const uint32_t event = overlapped ? LoadBE32(base + overlapped + 16) : 0;
  uint32_t error = 0;
  const int n = ReceiveDatagram(base, socket, native, buffer, length, from, fromlen, error);
  if (n >= 0) {
    if (received) StoreBE32(base + received, uint32_t(n));
    if (flags) StoreBE32(base + flags, 0);
    if (overlapped) StoreBE32(base + overlapped + 4, uint32_t(n));
    SignalEvent(event);
    ctx.r3.u64 = 0;
    return;
  }
  if (error != kWsaEWouldBlock || !overlapped) {
    SetGuestError(ctx, base, error);
    ctx.r3.u64 = 0xFFFFFFFF;
    return;
  }
  {
    std::lock_guard lock(g_dgram_mutex);
#ifdef __APPLE__
    if (stopping) {
      ctx.r3.u64 = 0xFFFFFFFF;
      return;
    }
#endif
    g_pending_recvs[overlapped] = {socket, native, buffer, length, from, fromlen,
                                   GetRecvEvent(event), false,
                                   Tunneled() ? PortOf(socket, native) : uint16_t(0)};
  }
  StartRecvWatcher();
  g_dgram_cv.notify_one();
  SetGuestError(ctx, base, kWsaIoPending);
  ctx.r3.u64 = 0xFFFFFFFF;
}

// BOOL WSAGetOverlappedResult(caller, socket, OVERLAPPED*, DWORD* transferred,
//                             wait, DWORD* flags)
NHL_SERVICE_HOOK(__imp__NetDll_WSAGetOverlappedResult) {
  NHL_SDK(NetDll_WSAGetOverlappedResult);
  const uint32_t overlapped = ctx.r5.u32, transferred = ctx.r6.u32, flags = ctx.r8.u32;
  PendingRecv op;
  {
    std::lock_guard lock(g_dgram_mutex);
    auto it = g_pending_recvs.find(overlapped);
    if (it == g_pending_recvs.end()) return CallSdk();
    op = it->second;
  }
  uint32_t error = 0;
  const int n =
      ReceiveDatagram(base, op.socket, op.native, op.buffer, op.length, op.from, op.fromlen, error);
  {
    std::lock_guard lock(g_dgram_mutex);
    auto it = g_pending_recvs.find(overlapped);
    if (it != g_pending_recvs.end()) {
      if (n < 0 && error == kWsaEWouldBlock)
        it->second.signaled = false;
      else
        g_pending_recvs.erase(it);
    }
  }
  if (n >= 0) {
    if (transferred) StoreBE32(base + transferred, uint32_t(n));
    if (flags) StoreBE32(base + flags, 0);
    StoreBE32(base + overlapped + 4, uint32_t(n));
    ctx.r3.u64 = 1;
    return;
  }
  g_dgram_cv.notify_one();
  SetGuestError(ctx, base, error == kWsaEWouldBlock ? kWsaIoIncomplete : error);
  ctx.r3.u64 = 0;
}

#ifdef __APPLE__
// The Metal SDK handles relative timeouts, but passes the Winsock BOOL
// directly to WaitGuestObjects (NT WaitAll = 0, WaitAny = 1). DirtySock
// needs a single relay socket to wake the receive thread on its own.
NHL_SERVICE_HOOK(__imp__NetDll_WSAWaitForMultipleEvents) {
  NHL_SDK(NetDll_WSAWaitForMultipleEvents);
  const auto wait_all = ctx.r5.u64;
  ctx.r5.u64 = ctx.r5.u32 ? 0 : 1;
  CallSdk();
  ctx.r5.u64 = wait_all;
}
#else
// DWORD WSAWaitForMultipleEvents(count, WSAEVENT* events, wait_all, timeout_ms,
// alertable). The SDK passes wait_all straight through as the NT wait type
// (0 = WaitAll), so waiting for any one event sleeps until all fire, and it
// passes finite timeouts as absolute times.
NHL_SERVICE_HOOK(__imp__NetDll_WSAWaitForMultipleEvents) {
  constexpr uint32_t kWaitAll = 0, kWaitAny = 1, kUserMode = 1, kStatusAlerted = 0x101;
  const uint32_t count = ctx.r3.u32, events = ctx.r4.u32, wait_all = ctx.r5.u32,
                 timeout_ms = ctx.r6.u32, alertable = ctx.r7.u32;
  if (count == 0 || count > 64 || !events) {
    SetGuestError(ctx, base, 87);
    ctx.r3.u64 = 0xFFFFFFFF;
    return;
  }
  uint64_t timeout = uint64_t(-int64_t(timeout_ms) * 10000);
  uint32_t status;
  do {
    status = rex::kernel::xboxkrnl::xeNtWaitForMultipleObjectsEx(
        count, reinterpret_cast<rex::be<uint32_t>*>(base + events), wait_all ? kWaitAll : kWaitAny,
        kUserMode, alertable, timeout_ms == 0xFFFFFFFF ? nullptr : &timeout);
  } while (status == kStatusAlerted);
  if (status >= 0x40000000 && status != 0x102) {  // not STATUS_TIMEOUT
    SetGuestError(ctx, base, 87);
    ctx.r3.u64 = 0xFFFFFFFF;
    return;
  }
  ctx.r3.u64 = status;
}

#endif
