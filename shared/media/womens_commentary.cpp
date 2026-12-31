#include "shared/media/womens_commentary.h"
#include "online/client/match/match_rules.h"

#include <rex/hook.h>
#include <rex/logging.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <unordered_map>
#include <utility>
#include <vector>

#include "generated/default/nhllegacy_init.h"
#include "shared/runtime/guest_memory.h"

REX_EXTERN(sub_83614B28);

namespace {
constexpr char kBank[] = "audio/speech/pbp_women.sbs";
constexpr char kEnglish[] = "audio/speech/pbp_eng_samples.sbs";

// The player bio encodes this choice through headid. The extra custom models
// occupy non-contiguous slots interleaved with other players' heads.
constexpr uint16_t kFemaleHeads[] = {
    10716, 10717, 10718, 10719, 10767, 10768, 10769, 10770, 10794, 10795,
    10805, 10822, 10834, 10835, 10915, 10916, 10918, 10920, 10922, 10923,
    10965, 11014, 11015, 11016, 11017, 11018, 11019, 11077, 11078, 11133,
    11158, 11162, 11170, 11178, 11195, 11204, 11237, 11240, 11252, 11275,
    11302, 11322, 11330, 11331, 11334, 11336, 11339, 11343, 11344, 11345,
    11358, 11364, 11376, 11394, 11398, 11404, 11423, 11424, 11435, 30100,
    30102,
};

struct Edit {
  uint32_t argument, offset;
};
using Bank = std::unordered_map<uint64_t, Edit>;
Bank bank;
bool trace;

// The directory pairs the context trigger with the original sample offset.
// A single multipart sentence can contain names, silence and multiple speakers.
bool ParseBank(const std::vector<uint8_t>& data, Bank& result) {
  auto word = [&](size_t i) { return nhl::guest::LoadBE32(data.data() + i); };
  if (data.size() < 16 || std::memcmp(data.data(), "SBKSRSW2", 8) || word(8) != data.size())
    return false;
  const auto count = word(12);
  if (!count || count > 16384 || 16ull + 16ull * count > data.size()) return false;
  size_t next = 16 + 16 * count;
  for (size_t p = 16; p < 16 + 16 * count; p += 16) {
    const auto key = nhl::guest::LoadBE64(data.data() + p);
    const Edit edit{word(p + 8), word(p + 12)};
    if (edit.argument >= 64 || edit.offset != next || next + 12 > data.size() ||
        !result.emplace(key, edit).second) return false;

    // Validate the streamed SPS header and every PCM block before playback.
    if (word(next) != 0x4800000c || word(next + 4) != (0x12000000 | 44100)) return false;
    const auto samples = word(next + 8);
    if (samples <= 0x40000000 || samples > 0x40000000 + 30 * 44100) return false;
    next += 12;
    for (auto left = samples - 0x40000000; left;) {
      const auto frames = std::min(left, 4096u);
      const auto size = 8 + frames * 2;
      if (next + size > data.size() || word(next) != (0x44000000 | size) ||
          word(next + 4) != frames) return false;
      next += size;
      left -= frames;
    }
    if (next + 4 > data.size() || word(next) != 0x45000004) return false;
    next = (next + 4 + 15) & ~size_t{15};
  }
  return next == data.size();
}

bool PlayByPlay(uint8_t* base, uint32_t module) {
  return (REX_LOAD_U32(module + 4) >> 16) == 0x79b7;
}

// Only use arguments from the event currently building this sentence.
struct Event {
  uint32_t trigger, arguments, count;
};
thread_local Event pending{};

Event CurrentEvent(PPCContext& ctx, uint8_t* base) {
  if (bank.empty() || !ctx.r3.u32 || !ctx.r4.u32 || !ctx.r5.u32) return {};
  if (!PlayByPlay(base, ctx.r3.u32)) return {};  // English play-by-play
  const auto trigger = REX_LOAD_U32(ctx.r4.u32 + 364);
  if (!trigger || REX_LOAD_U32(trigger + 4) != ctx.r5.u32) return {};
  const auto descriptor = REX_LOAD_U32(trigger);
  if (!descriptor) return {};
  return {REX_LOAD_U32(descriptor + 20), ctx.r5.u32, REX_LOAD_U32(descriptor + 4)};
}

bool FemalePlayer(PPCContext& ctx, uint8_t* base, uint32_t player) {
  if (player >= 40) return false;
  // sub_83613290 indexes the live render players. The guest accessor picks
  // the active equipment set, including alternate lineups and edited players.
  const uint32_t entry = 0x83d1f7e0 + 76 * player;
  if (!REX_LOAD_U32(entry + 4) || REX_LOAD_U32(entry + 12) >= 20) return false;
  rex::CallFrame call(ctx);
  call.ctx.r1.u32 -= 0x100;
  call.ctx.r3.u64 = entry;
  sub_83614B28(call.ctx, base);
  const auto head = call.ctx.r3.u32;
  const bool female = std::binary_search(std::begin(kFemaleHeads), std::end(kFemaleHeads), head);
  if (trace) REXLOG_INFO("[commentary] player={} head={} female={}", player, head, female);
  return female;
}

uint32_t BankPath(uint8_t* base) {
  static const uint32_t path = [base] {
    const auto address = nhl::guest::GuestAlloc(sizeof(kBank));
    if (address) std::memcpy(base + address, kBank, sizeof(kBank));
    return address;
  }();
  return path;
}
}  // namespace

void nhl::commentary::Initialize(const std::filesystem::path& game) {
  trace = std::getenv("NHL_WOMENS_COMMENTARY_TRACE") != nullptr;
  bank = {};
  std::ifstream file(game / "_mods" / kBank, std::ios::binary | std::ios::ate);
  if (!file) return;
  const auto size = file.tellg();
  Bank loaded;
  if (size > 0 && size <= 256 * 1024 * 1024) {
    std::vector<uint8_t> data(static_cast<size_t>(size));
    if (file.seekg(0).read(reinterpret_cast<char*>(data.data()), size) && ParseBank(data, loaded)) {
      bank = std::move(loaded);
      REXLOG_INFO("[commentary] Loaded {} pronoun edits", bank.size());
      return;
    }
  }
  REXLOG_WARN("[commentary] Invalid {}, keeping original audio", kBank);
}

REX_EXTERN(__imp__sub_82460570);
REX_HOOK_RAW(sub_82460570) {
  // The broadcast and arena announcer have different speech modules.
  // Decline the broadcast just as a failed sentence lookup does. The
  // dispatcher (8245D4EC) checks +228 before starting a voice.
  if (nhl::online::ArcadeThrees() && ctx.r3.u32 && ctx.r4.u32 &&
      PlayByPlay(base, ctx.r3.u32)) {
    REX_STORE_U8(ctx.r4.u32 + 228, 0);
    return;
  }
  auto previous = std::exchange(pending, CurrentEvent(ctx, base));
  __imp__sub_82460570(ctx, base);
  pending = previous;
}

// Only redirect the exact recorded fragment containing the pronoun. Leave
// the sentence vector, sample IDs, name calls and all other fragments intact.
REX_EXTERN(__imp__sub_8275D938);
REX_HOOK_RAW(sub_8275D938) {
  const auto out = ctx.r3.u32;
  const bool sentence = pending.trigger && ctx.lr == 0x82792FD4;
  __imp__sub_8275D938(ctx, base);
  if (!sentence || !out || REX_LOAD_U32(out + 8)) return;
  const auto original = REX_LOAD_U32(out + 12);
  const auto it = bank.find((uint64_t{pending.trigger} << 32) | original);
  if (it == bank.end() || it->second.argument >= pending.count) return;
  const auto path = REX_LOAD_U32(out + 4);
  if (!path || std::memcmp(base + path, kEnglish, sizeof(kEnglish))) return;
  const auto player = REX_LOAD_U32(pending.arguments + 4 * it->second.argument);
  if (!FemalePlayer(ctx, base, player)) return;
  const auto alternate = BankPath(base);
  if (!alternate) return;
  REX_STORE_U32(out + 4, alternate);
  REX_STORE_U32(out + 12, it->second.offset);
  if (trace) {
    REXLOG_INFO("[commentary] trigger={:08x} original={} replacement={}",
                pending.trigger, original, it->second.offset);
  }
}
