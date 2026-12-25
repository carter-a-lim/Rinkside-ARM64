#pragma once
// POSIX transport for the same relay and checkpoint frames as the Winsock client.
#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cstdint>
using SOCKET = int;
inline constexpr SOCKET INVALID_SOCKET = -1;
inline int closesocket(SOCKET s) {
  shutdown(s, SHUT_RDWR);
  return close(s);
}
inline void StreamTimeout(SOCKET s, int direction, uint32_t ms) {
  const timeval timeout{ms / 1000, static_cast<int>(ms % 1000) * 1000};
  setsockopt(s, SOL_SOCKET, direction, &timeout, sizeof(timeout));
}
inline SOCKET StreamSocket() {
  const auto s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  const int on = 1;
  if (s >= 0 && setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on))) {
    close(s);
    return INVALID_SOCKET;
  }
  return s;
}
