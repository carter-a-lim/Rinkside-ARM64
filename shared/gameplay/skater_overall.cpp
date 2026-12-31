// Skater overalls for all modes. Keep the guest's attribute selection and per-attribute
// weights, including changes made in Edit Player. Only the two six-part skater
// tables use this composition. Game files and roster saves stay untouched.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "shared/gameplay/skater_overall.h"
#include "shared/rosters/tdb.h"

REX_EXTERN(__imp__sub_82A61210);
REX_EXTERN(__imp__sub_82A5D530);

namespace {
constexpr int kForward = 9, kDefense = 6;
// Each category has a low, high, percent and up to five (one-based slot, weight) pairs.
constexpr int kCategories[][13] = {
#include "skater_categories.inc"
};
static_assert(std::size(kCategories) == 12);

constexpr auto& Scale(int table, int index) {
  return kCategories[(table == kForward ? 0 : 6) + index];
}
// Return addresses of the six calls in sub_82A61210, in category order.
constexpr uint32_t kReturns[] = {0x82A615C8, 0x82A615E8, 0x82A61608, 0x82A6163C, 0x82A6165C, 0x82A6167C};

bool Enabled() {
  static const bool enabled = [] {
    const char* online = std::getenv("NHL_ONLINE");
    const char* setting = std::getenv("NHL_SKATER_OVR");
    // The stock comparison switch is offline only. Peers must use the same scoring.
    return (online && *online && std::strcmp(online, "0") != 0) || !(setting && *setting == '0');
  }();
  return enabled;
}

struct Category {
  int sum, weight, score;
};

struct Calculation {
  int table;
  unsigned count = 0;
  std::array<Category, 6> parts{};
};

// The guest calls the scorer synchronously. Keep separate, nested frames so
// another thread or a nested calculation cannot contribute to this player.
thread_local Calculation* current = nullptr;

int Score(int table, int index, int sum, int weight) {
  const auto& scale = Scale(table, index);
  const int low = scale[0], high = scale[1];
  const bool overflow = (index == 1 || index == 3) && sum > high * weight;
  const int score = (sum - low * weight) * 1000 / ((high - low) * weight);
  return overflow ? score : std::clamp(score, 0, 999);
}

void Trace(const Calculation& calc, int tenths) {
  static const bool trace = [] {
    const char* value = std::getenv("NHL_SKATER_OVR_TRACE");
    return value && *value == '1';
  }();
  if (!trace) return;
  const auto& p = calc.parts;
  REXLOG_INFO("[skater-ovr] {} {}/{} {}/{} {}/{} {}/{} {}/{} {}/{} => {}", calc.table,
              p[0].sum, p[0].weight, p[1].sum, p[1].weight, p[2].sum, p[2].weight,
              p[3].sum, p[3].weight, p[4].sum, p[4].weight, p[5].sum, p[5].weight, tenths);
}
}  // namespace

REX_HOOK_RAW(sub_82A5D530) {
  auto* calc = current;
  if (!calc || calc->count >= calc->parts.size() || ctx.lr != kReturns[calc->count] ||
      ctx.r4.u8 != calc->table || ctx.r7.u32 != 6 || ctx.r8.u32 != 2 * calc->count || ctx.r6.s32 <= 0)
    return __imp__sub_82A5D530(ctx, base);

  const int sum = ctx.r5.s32, weight = ctx.r6.s32;
  __imp__sub_82A5D530(ctx, base);
  const int index = calc->count++;
  calc->parts[index] = {sum, weight, Score(calc->table, index, sum, weight)};
}

REX_HOOK_RAW(sub_82A61210) {
  const int table = ctx.r4.u8;
  const uint32_t breakdown = ctx.r8.u32;
  // r9 selects stored (offset by 36) or absolute attributes. The guest
  // converts either representation before the six scorer calls.
  const bool skater = (table == kForward || table == kDefense) && Enabled();
  Calculation calc{table};
  auto* outer = current;
  current = skater ? &calc : nullptr;
  __imp__sub_82A61210(ctx, base);
  current = outer;
  if (calc.count != calc.parts.size()) return;

  int total = 0;
  for (unsigned i = 0; i < calc.parts.size(); ++i) {
    total += Scale(table, i)[2] * calc.parts[i].score;
    // Extra credit affects OVR only. Category display bytes stay in range.
    if (breakdown) REX_STORE_U8(breakdown + 1 + i, std::min(99, calc.parts[i].score / 10));
  }
  // The caller can request tenths. It takes the integer part for a card.
  const int tenths = std::clamp(total / 100, 360, 999);
  ctx.r3.u64 = tenths;
  if (breakdown) REX_STORE_U8(breakdown, tenths / 10);
  Trace(calc, tenths);
}

// Some screens read c_overall directly. Refresh just that field on the synchronized
// copy, using the same categories as the live scorer. Leave the player's own save alone.
bool nhl::rosters::RefreshSkaterOveralls(std::vector<uint8_t>& roster) {
  using namespace nhl::tdb;
  Db db;
  if (!Parse(roster, db, nullptr) || !ChainOk(db)) return false;
  auto* bio = db.find("cPbu");
  auto* sk = db.find("yvSd");
  if (!bio || !sk || !bio->fields.contains("zIBw") || !bio->fields.contains("aljv") ||
      !sk->fields.contains("zIBw") || !sk->fields.contains("FUWe")) return false;
  // c_acceleration through c_wristshotpower in the game's slot order.
  constexpr const char* tags[] = {
      "ckxF", "oskO", "pyYq", "YqOX", "oisw", "OTvp", "iCvN", "ShqX", "seUB", "kIjD",
      "KrwV", "gUBy", "ujcW", "VlLd", "oRUd", "fRaZ", "YqXz", "zRrS", "KQBB", "DCvJ",
      "bEdA", "TUty", "POYr", "ObeE", "Hvje"};
  std::array<Field, std::size(tags)> fields;
  for (size_t i = 0; i < fields.size(); ++i) {
    auto it = sk->fields.find(tags[i]);
    if (it == sk->fields.end() || it->second.bits != 6) return false;
    fields[i] = it->second;
  }
  std::map<uint32_t, int> tables;
  for (unsigned i = 0; i < bio->rows; ++i) {
    const auto* row = Rec(db, *bio, i);
    const auto pos = GetInt(row, bio->fields.at("aljv"));
    if (pos <= 3) tables[GetInt(row, bio->fields.at("zIBw"))] = pos == 3 ? kDefense : kForward;
  }
  const auto& overall = sk->fields.at("FUWe");
  unsigned changed = 0;
  for (unsigned i = 0; i < sk->rows; ++i) {
    auto* row = Rec(db, *sk, i);
    auto it = tables.find(GetInt(row, sk->fields.at("zIBw")));
    if (it == tables.end()) continue;
    int total = 0;
    for (int j = 0; j < 6; ++j) {
      const auto& scale = Scale(it->second, j);
      int sum = 0;
      for (int k = 3; k < 13 && scale[k]; k += 2)
        sum += (36 + int(GetInt(row, fields[scale[k] - 1]))) * scale[k + 1];
      total += scale[2] * Score(it->second, j, sum, 100);
    }
    const auto value = uint32_t(std::clamp(total / 1000, 36, 99) - 36);
    if (value != GetInt(row, overall)) {
      SetInt(row, overall, value);
      ++changed;
    }
  }
  if (changed) Seal(db);
  REXLOG_INFO("[online] roster: refreshed {} cached skater overalls", changed);
  return true;
}
