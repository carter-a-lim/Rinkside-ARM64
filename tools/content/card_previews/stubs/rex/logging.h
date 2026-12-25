// Stand-in for the SDK's logging (card_previews builds the backgrounds without the game).
#pragma once
template <typename... T>
inline void NoLog(const T&...) {}
#define REXLOG_INFO(...) NoLog(__VA_ARGS__)
#define REXLOG_WARN(...) NoLog(__VA_ARGS__)
