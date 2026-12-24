#import <Foundation/Foundation.h>
#import <ImageIO/ImageIO.h>
#include <rex/platform.h>
#if REX_PLATFORM_IOS
#include <dispatch/dispatch.h>
#else
#include <curl/curl.h>
#endif
#include <stdexcept>
#include "shared/app/macos/community.h"

namespace nhl::mac {
std::string PublicGet(const std::string& url, long timeout_ms, size_t limit, uint32_t& status) {
  status = 0;
#if REX_PLATFORM_IOS
  // iOS has no libcurl in the SDK; the same public HTTPS GETs go through
  // NSURLSession. The request timeout ends the wait, so the completion
  // handler always runs before the stack frame goes away.
  @autoreleasepool {
    NSURL* nsurl = [NSURL URLWithString:[NSString stringWithUTF8String:url.c_str()]];
    if (!nsurl) return {};
    NSMutableURLRequest* request = [NSMutableURLRequest requestWithURL:nsurl];
    request.timeoutInterval = timeout_ms / 1000.0;
    __block std::string data;
    __block uint32_t code = 0;
    __block bool too_large = false;
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    NSURLSessionDataTask* task = [[NSURLSession sharedSession]
        dataTaskWithRequest:request
                  completionHandler:^(NSData* body, NSURLResponse* response, NSError* error) {
                    if (!error) {
                      if ([response isKindOfClass:[NSHTTPURLResponse class]])
                        code = uint32_t([(NSHTTPURLResponse*)response statusCode]);
                      if (body.length > limit)
                        too_large = true;
                      else if (body.length)
                        data.assign(static_cast<const char*>(body.bytes), body.length);
                    }
                    dispatch_semaphore_signal(done);
                  }];
    [task resume];
    dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
    if (too_large) return {};
    status = code;
    return code == 200 ? std::move(data) : std::string{};
  }
#else
  static const auto initialized = curl_global_init(CURL_GLOBAL_DEFAULT);
  if (initialized != CURLE_OK) return {};
  auto* client = curl_easy_init();
  if (!client) return {};
  struct Buffer { std::string data; size_t limit; } buffer{{}, limit};
  curl_easy_setopt(client, CURLOPT_URL, url.c_str());
  curl_easy_setopt(client, CURLOPT_PROTOCOLS_STR, "https,http");
  curl_easy_setopt(client, CURLOPT_TIMEOUT_MS, timeout_ms);
  curl_easy_setopt(client, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(client, CURLOPT_WRITEDATA, &buffer);
  curl_easy_setopt(client, CURLOPT_WRITEFUNCTION, +[](char* bytes, size_t size, size_t count, void* user) -> size_t {
    auto& b = *static_cast<Buffer*>(user);
    if (!size || count > (b.limit - b.data.size()) / size) return 0;
    b.data.append(bytes, size * count);
    return size * count;
  });
  long code = 0;
  if (curl_easy_perform(client) == CURLE_OK) curl_easy_getinfo(client, CURLINFO_RESPONSE_CODE, &code);
  curl_easy_cleanup(client);
  status = uint32_t(code);
  return code == 200 ? std::move(buffer.data) : std::string{};
#endif
}

std::vector<uint8_t> DecodeImage(const std::vector<uint8_t>& bytes, unsigned side) {
  @autoreleasepool {
    if (bytes.empty()) return {};
    NSData* data = [NSData dataWithBytesNoCopy:const_cast<uint8_t*>(bytes.data()) length:bytes.size() freeWhenDone:NO];
    auto source = CGImageSourceCreateWithData((__bridge CFDataRef)data, nullptr);
    if (!source) return {};
    NSDictionary* options = @{(__bridge NSString*)kCGImageSourceCreateThumbnailFromImageAlways: @YES,
                              (__bridge NSString*)kCGImageSourceThumbnailMaxPixelSize: @(side)};
    auto image = CGImageSourceCreateThumbnailAtIndex(source, 0, (__bridge CFDictionaryRef)options);
    CFRelease(source);
    if (!image) return {};
    std::vector<uint8_t> pixels(side * side * 4);
    auto space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    auto bitmap = CGBitmapContextCreate(pixels.data(), side, side, 8, side * 4, space,
                                        kCGImageAlphaPremultipliedLast | uint32_t(kCGBitmapByteOrder32Big));
    CGColorSpaceRelease(space);
    if (bitmap) {
      CGContextDrawImage(bitmap, CGRectMake(0, 0, side, side), image);
      CGContextRelease(bitmap);
      for (size_t i = 0; i < pixels.size(); i += 4)
        if (unsigned a = pixels[i + 3]; a && a != 255)
          for (unsigned c = 0; c < 3; ++c) pixels[i+c] = std::min(255u, (pixels[i+c] * 255 + a / 2) / a);
    } else pixels.clear();
    CGImageRelease(image);
    return pixels;
  }
}

std::vector<uint8_t> BrandingImage(unsigned id, unsigned side) {
  @autoreleasepool {
    NSString* path = [NSBundle.mainBundle.resourcePath stringByAppendingFormat:@"/branding/%u", id];
    NSData* data = [NSData dataWithContentsOfFile:path];
    if (!data.length) throw std::runtime_error("Missing branding image");
    const auto* p = static_cast<const uint8_t*>(data.bytes);
    auto pixels = DecodeImage({p, p + data.length}, side);
    if (pixels.empty()) throw std::runtime_error("Invalid branding image");
    return pixels;
  }
}
}
