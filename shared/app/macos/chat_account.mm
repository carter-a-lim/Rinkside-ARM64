// Community HTTP calls stay in the Swift helper. The game has no account token.
#import <Foundation/Foundation.h>
#include <sys/socket.h>
#include <unistd.h>
#include <mutex>
#include "shared/app/macos/community.h"
#include "online/client/profile/account.h"
#include "online/client/social/chat.h"

namespace nhl::account {
namespace {
// Only called by worker threads. A single request is in flight at a time.
// A broken frame closes the stream so a late reply never enters another room.
NSDictionary* Request(NSDictionary* request) {
  static std::mutex lock;
  std::lock_guard guard(lock);
  if (!Available()) return nil;
  NSMutableData* data = [[NSJSONSerialization dataWithJSONObject:request options:0 error:nil] mutableCopy];
  if (!data || data.length > 4 * 1024 * 1024) return nil;
  [data appendBytes:"\n" length:1];
  const int fd = STDIN_FILENO;
  auto fail = [fd]() -> NSDictionary* { shutdown(fd, SHUT_RDWR); return nil; };
  timeval timeout{35, 0};
  const int on = 1;
  setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
  for (size_t offset = 0; offset < data.length;) {
    ssize_t n = send(fd, (const char*)data.bytes + offset, data.length - offset, 0);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return fail();
    offset += n;
  }
  data.length = 0;
  while (data.length < 1024 * 1024) {
    char buffer[8192];
    ssize_t n = recv(fd, buffer, sizeof(buffer), 0);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return fail();
    [data appendBytes:buffer length:n];
    if (buffer[n - 1] == '\n') {
      id json = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
      return [json isKindOfClass:NSDictionary.class] ? json : fail();
    }
  }
  return fail();
}
}

}  // namespace nhl::account

namespace nhl::mac {
uint32_t CommunityRequest(const std::wstring& method, const std::wstring& route,
                          const std::string& body, std::string& result) {
  @autoreleasepool {
    const std::string verb(method.begin(), method.end()), path(route.begin(), route.end());
    auto response = account::Request(@{@"game": @0, @"method": @(verb.c_str()), @"route": @(path.c_str()),
                                       @"body": @(body.c_str())});
    if (![response[@"status"] isKindOfClass:NSNumber.class]) return 0;
    if ([response[@"body"] isKindOfClass:NSString.class]) result = [response[@"body"] UTF8String];
    return [response[@"status"] unsignedIntValue];
  }
}
}  // namespace nhl::mac

namespace nhl::account {
std::string LobbySummary() {
  @autoreleasepool {
    NSDictionary* response = Request(@{@"lobbies": @YES, @"game": @0});
    return response[@"summary"] ? [response[@"summary"] UTF8String] : "Lobbies unavailable";
  }
}
}  // namespace nhl::account
