#include "online/client/network/live_imports.h"
#include <atomic>
#include <fmt/format.h>
#include <mutex>
#include <set>
#ifdef __APPLE__
#include <rex/kernel/object/event_object.h>
#include <rex/kernel/object/object_table.h>
#include <rex/kernel/types/io.h>
#else
#include <rex/system/xevent.h>
#include <rex/kernel/xboxkrnl/threading.h>
#endif
#include "online/client/lobby/lobby_pictures.h"

using nhl::online::detail::Cfg;
using nhl::online::detail::TraceCall;
using nhl::online::detail::TraceCaller;
using nhl::online::detail::ForwardWsaError;
using nhl::online::detail::OnSessionRequest;

using nhl::guest::LoadBE32;

namespace nhl::online::detail {
// The SDK's own implementation of a guest import, from rexruntime's exports.
PPCFn SdkImport(const char* name) {
#ifdef __APPLE__
  return KernelImport(name);
#else
  // Dev builds link the RelWithDebInfo runtime, release builds the Release one.
  static HMODULE runtime = [] {
    HMODULE m = GetModuleHandleA("rexruntimerd.dll");
    return m ? m : GetModuleHandleA("rexruntime.dll");
  }();
  auto fn = runtime ? reinterpret_cast<PPCFn>(GetProcAddress(runtime, name)) : nullptr;
  if (!fn) REXLOG_ERROR("[online] rexruntime does not export {}", name);
  return fn;
#endif
}

void SignalEvent(uint32_t handle) {
  if (!handle) return;
#ifdef __APPLE__
  if (auto ev = REX_RUNTIME()->GetObjectTable().Get<rex::kernel::IGuestEvent>(handle)) ev->Set();
#else
  if (auto ev = REX_KERNEL_OBJECTS()->LookupObject<rex::system::XEvent>(handle)) ev->Set(0, false);
#endif
}

void CompleteRequest(uint32_t address, uint32_t result, uint32_t error, uint32_t length) {
#ifdef __APPLE__
  auto span = REX_GUEST_MEMORY()->GetWritableSpan(address, sizeof(rex::kernel::XOVERLAPPED));
  if (!span) return;
  void* op = span->data();
  const auto event = rex::kernel::XOverlappedGetEvent(op);
  rex::kernel::XOverlappedSetLength(op, length);
  rex::kernel::XOverlappedSetExtendedError(op, error);
  rex::kernel::XOverlappedSetResult(op, result);
  SignalEvent(event);
#else
  REX_KERNEL_STATE()->CompleteOverlappedImmediateEx(address, result, error, length);
#endif
}

// Trace helper for pass-through imports.
// Each import's callers, the first time each one calls (trace 1): what a stuck screen
// keeps calling, without per-call logging.
void TraceCaller(const char* name, uint32_t lr) {
  if (!Cfg().trace) return;
  static std::mutex m;
  static std::set<std::pair<const char*, uint32_t>> seen;
  {
    std::lock_guard lock(m);
    if (!seen.emplace(name, lr).second) return;
  }
  REXLOG_INFO("[online] caller {:08X} -> {}", lr, name);
}

void TraceCall(const char* name, const uint32_t (&a)[6], uint32_t ret) {
  REXLOG_INFO("[online] {}({:08X}, {:08X}, {:08X}, {:08X}, {:08X}, {:08X}) -> {:08X}", name, a[0],
              a[1], a[2], a[3], a[4], a[5], ret);
}

// NHL_ONLINE_TRACE>=2, for the per-packet calls).
// The SDK's sockets return SOCKET_ERROR without setting the guest's last error
// (or set ERROR_GEN_FAILURE), so a non-blocking connect/recv looks like a hard
// failure instead of WSAEWOULDBLOCK. Winsock error codes match the 360's, so
// hand the host's error to the guest. Clearing first keeps errors the SDK
// raises itself (WSAENOTSOCK...) when it never reached host winsock.
void ForwardWsaError(PPCContext& ctx, uint8_t* base, int host_error) {
  static const PPCFn set_error = SdkImport("__imp__NetDll_WSASetLastError");
  if (ctx.r3.u32 != 0xFFFFFFFFu || !host_error || !set_error) return;
  const uint64_t ret = ctx.r3.u64;
  ctx.r3.u64 = uint32_t(host_error);
  set_error(ctx, base);
  ctx.r3.u64 = ret;
}
}  // namespace nhl::online::detail


// Pass-through with trace (level 1 = always, level 2 = only with
#define NHL_TRACE_IMPORT(fn, level)                                                         \
  NHL_SERVICE_HOOK(__imp__##fn) {                                                               \
    NHL_SDK(fn);                                                                            \
    const uint32_t a[6] = {ctx.r3.u32, ctx.r4.u32, ctx.r5.u32,                              \
                           ctx.r6.u32, ctx.r7.u32, ctx.r8.u32};                             \
    TraceCaller(#fn, uint32_t(ctx.lr));                                                     \
    CallSdk();                                                                              \
    if (Cfg().trace >= (level)) TraceCall(#fn, a, ctx.r3.u32);                              \
  }

// NHL_TRACE_IMPORT for calls that end in host winsock (see ForwardWsaError).
#define NHL_SOCKET_IMPORT(fn, level)                                                        \
  NHL_SERVICE_HOOK(__imp__##fn) {                                                               \
    NHL_SDK(fn);                                                                            \
    const uint32_t a[6] = {ctx.r3.u32, ctx.r4.u32, ctx.r5.u32,                              \
                           ctx.r6.u32, ctx.r7.u32, ctx.r8.u32};                             \
    WSASetLastError(0);                                                                     \
    CallSdk();                                                                              \
    ForwardWsaError(ctx, base, WSAGetLastError());                                          \
    if (Cfg().trace >= (level)) TraceCall(#fn, a, ctx.r3.u32);                              \
  }

NHL_TRACE_IMPORT(NetDll_WSAStartup, 1)
NHL_TRACE_IMPORT(NetDll_WSACleanup, 1)
NHL_TRACE_IMPORT(NetDll_XNetStartup, 1)
NHL_TRACE_IMPORT(NetDll_XNetCleanup, 1)
NHL_SOCKET_IMPORT(NetDll_shutdown, 1)
NHL_SOCKET_IMPORT(NetDll_setsockopt, 1)
NHL_SOCKET_IMPORT(NetDll_getsockopt, 1)
NHL_SOCKET_IMPORT(NetDll_ioctlsocket, 2)
NHL_SOCKET_IMPORT(NetDll_listen, 1)
NHL_SOCKET_IMPORT(NetDll_accept, 2)
NHL_SOCKET_IMPORT(NetDll_getpeername, 1)
NHL_SOCKET_IMPORT(NetDll_select, 2)
// recv and WSARecv also show the lobby pictures (online/client/lobby/lobby_pictures.h) which online
// players' names this game received.
NHL_SERVICE_HOOK(__imp__NetDll_recv) {
  NHL_SDK(NetDll_recv);
  const uint32_t a[6] = {ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32, ctx.r8.u32};
  WSASetLastError(0);
  CallSdk();
  ForwardWsaError(ctx, base, WSAGetLastError());
  // (xnet, socket, buffer, length, flags)
  if (ctx.r3.s32 > 0 && uint32_t(ctx.r3.s32) <= a[3] && a[2]) {
    if (ctx.r3.u32 >= 1024 && !(a[4] & MSG_PEEK)) nhl::online::detail::NoteLeagueRead(a[1]);
    nhl::lobby_pictures::SawNetworkData(base + a[2], ctx.r3.u32);
  }
  if (Cfg().trace >= 2) TraceCall("NetDll_recv", a, ctx.r3.u32);
}
NHL_SERVICE_HOOK(__imp__NetDll_WSARecv) {
  NHL_SDK(NetDll_WSARecv);
  // (xnet, socket, buffers, count, bytes received, flags, overlapped, ...)
  const uint32_t a[6] = {ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32, ctx.r8.u32};
  TraceCaller("NetDll_WSARecv", uint32_t(ctx.lr));
  CallSdk();
  // Finished right away: the buffers ({length, address} each) hold *bytes received.
  if (ctx.r3.u32 == 0 && a[2] && a[4] && a[3] && a[3] < 64) {
    uint32_t left = REX_LOAD_U32(a[4]);
    for (uint32_t i = 0; i < a[3] && left; ++i) {
      const uint32_t len = REX_LOAD_U32(a[2] + 8 * i), at = REX_LOAD_U32(a[2] + 8 * i + 4);
      const uint32_t n = std::min(len, left);
      if (at && n) nhl::lobby_pictures::SawNetworkData(base + at, n);
      left -= n;
    }
  }
  if (Cfg().trace >= 2) TraceCall("NetDll_WSARecv", a, ctx.r3.u32);
}
NHL_TRACE_IMPORT(NetDll_XNetDnsRelease, 1)
NHL_TRACE_IMPORT(NetDll_XNetQosListen, 1)
NHL_TRACE_IMPORT(NetDll_XNetQosRelease, 1)

// XLIVEBASE (0xFC) requests are the Live services; traced, and at level 2 with
// their caller and data (a pointer to the game's marshalled request comes first).
void TraceLiveRequest(const char* name, PPCContext& ctx, uint8_t* base, const uint32_t (&a)[6]) {
  if (a[0] != 0xFC || !Cfg().trace) {
    if (Cfg().trace >= 2) TraceCall(name, a, ctx.r3.u32);
    return;
  }
  TraceCall(name, a, ctx.r3.u32);
  if (Cfg().trace < 2) return;
  auto dump = [&](const char* what, uint32_t addr, uint32_t len) {
    if (addr < 0x10000 || addr >= 0xF0000000u) return;
    std::string hex;
    for (uint32_t i = 0; i < len; ++i) hex += fmt::format("{:02X}{}", base[addr + i], (i % 16 == 15) ? " | " : " ");
    REXLOG_INFO("[online]   {} @{:08X}: {}", what, addr, hex);
  };
  REXLOG_INFO("[online]   caller {:08X}", uint32_t(ctx.lr));
  dump("buffer", a[3], std::min<uint32_t>(a[4] ? a[4] : 64, 64));
  if (a[3] >= 0x10000 && a[3] < 0xF0000000u) dump("request", LoadBE32(base + a[3]), 512);
}

constexpr uint32_t kStringVerify = 0x5000C;  // XLIVEBASE message
constexpr uint32_t kArbitrationRegister = 0xB001A;  // XGI message

NHL_SERVICE_HOOK(__imp__XMsgStartIORequest) {
  NHL_SDK(XMsgStartIORequest);
  const uint32_t a[6] = {ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32, ctx.r8.u32};
  if (Cfg().enabled && a[0] == 0xFB) OnSessionRequest(base, a[1], a[3]);
  // XSessionArbitrationRegister: the SDK reports it done without writing the results, and the
  // session manager (sub_825A0740) then reads the registrant count from its uncleared buffer. The
  // request (sub_830D96A8 builds it) holds the results size at +20 (at least 3592, the wrapper
  // checks) and the buffer at +24, which starts XSESSION_REGISTRATION_RESULTS {count,
  // registrants*}: none registered, so the game retries as it does on a short count.
  if (Cfg().enabled && a[0] == 0xFB && a[1] == kArbitrationRegister && a[3]) {
    const uint32_t size = LoadBE32(base + a[3] + 20), results = LoadBE32(base + a[3] + 24);
    if (results && size >= 8) std::memset(base + results, 0, 8);
  }
  // XStringVerify (Live's text check, e.g. a new Ultimate Team club's name):
  // every string passes. The SDK leaves the request failing, which the game
  // shows as a prohibited name. The request block (first word of the message)
  // holds the result buffer at +0x2C and its size (6 + 4 per string) at +0x30;
  // the result is packed: WORD count, HRESULT* results (at +2), the HRESULTs at +6.
  if (Cfg().enabled && a[0] == 0xFC && a[1] == kStringVerify && a[3]) {
    const uint32_t block = LoadBE32(base + a[3]);
    const uint32_t results = LoadBE32(base + block + 0x2C), size = LoadBE32(base + block + 0x30);
    const uint32_t count = size >= 6 ? (size - 6) / 4 : 0;
    if (results && count) {
      std::memset(base + results, 0, size);  // S_OK for each string
      base[results] = uint8_t(count >> 8);
      base[results + 1] = uint8_t(count);
      const uint32_t array = results + 6;
      for (int i = 0; i < 4; ++i) base[results + 2 + i] = uint8_t(array >> (24 - 8 * i));
    }
    if (a[2]) nhl::online::detail::CompleteRequest(a[2], 0, 0, size);  // length: the result
    if (Cfg().trace) REXLOG_INFO("[online] XStringVerify: {} string(s) pass", count);
    ctx.r3.u64 = a[2] ? 997 : 0;  // ERROR_IO_PENDING with an overlapped, as Live answers
    return;
  }
  const uint64_t lr = ctx.lr;
  CallSdk();
  ctx.lr = lr;
  TraceLiveRequest("XMsgStartIORequest", ctx, base, a);
}
NHL_SERVICE_HOOK(__imp__XMsgStartIORequestEx) {
  NHL_SDK(XMsgStartIORequestEx);
  const uint32_t a[6] = {ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32, ctx.r8.u32};
  if (Cfg().enabled && a[0] == 0xFB) OnSessionRequest(base, a[1], a[3]);
  const uint64_t lr = ctx.lr;
  CallSdk();
  ctx.lr = lr;
  TraceLiveRequest("XMsgStartIORequestEx", ctx, base, a);
}
// The SDK never cancels anything: with wait = 1 it waits on the request's event
// whatever state the request is in, so a request still pending (one this layer
// never completes), or one whose event was already consumed, blocks the caller
// for good: the host of a Play a Friend game froze its online thread at the puck
// drop, lost Blaze 8 s later and the game was torn down. XAM completes a pending
// request with ERROR_CANCELLED (which signals its event) and has nothing to wait
// for on a finished one.
NHL_SERVICE_HOOK(__imp__XMsgCancelIORequest) {
  const uint32_t a[6] = {ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32, ctx.r8.u32};
  TraceCaller("XMsgCancelIORequest", uint32_t(ctx.lr));
  const uint32_t result = a[0] ? LoadBE32(base + a[0]) : 0;
  if (Cfg().trace) {
    REXLOG_INFO("[online] XMsgCancelIORequest({:08X}): result {:08X}, event {:08X}", a[0], result,
                a[0] ? LoadBE32(base + a[0] + 0xC) : 0);
  }
  if (result == 997) {  // ERROR_IO_PENDING
    nhl::online::detail::CompleteRequest(a[0], 1223, 1223, 0);  // ERROR_CANCELLED
  }
  ctx.r3.u64 = 0;
}
NHL_TRACE_IMPORT(XamShowMessageBoxUI, 1)
NHL_TRACE_IMPORT(XamShowMessageBoxUIEx, 1)
NHL_TRACE_IMPORT(XamUserAreUsersFriends, 1)
NHL_TRACE_IMPORT(XamUserGetMembershipTierFromXUID, 1)
NHL_TRACE_IMPORT(XamUserGetOnlineCountryFromXUID, 1)
NHL_TRACE_IMPORT(XexCheckExecutablePrivilege, 1)
