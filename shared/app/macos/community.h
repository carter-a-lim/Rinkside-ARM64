#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace nhl::mac {
// The Swift helper authenticates requests. The game only sees status and JSON.
uint32_t CommunityRequest(const std::wstring& method, const std::wstring& route,
                          const std::string& body, std::string& result);
std::string PublicGet(const std::string& url, long timeout_ms, size_t limit, uint32_t& status);
std::vector<uint8_t> DecodeImage(const std::vector<uint8_t>& bytes, unsigned side);
std::vector<uint8_t> BrandingImage(unsigned id, unsigned side);
}
