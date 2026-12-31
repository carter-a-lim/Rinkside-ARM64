// Hockey Ultimate Team for the F1 menu's HUT page: what the website's HUT tab shows and does (documentation/servers/zamboni-hut.md,
// "The website's HUT tab"), asked of the match server on a thread of its own. The menu reads the newest Site and draws it.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace nhl::hut_site {

enum class Kind { kPlayers, kCoaches, kJerseys, kLogos, kTraining, kHealing, kArenas, kOther };
constexpr int kKinds = 8;
extern const char* const kKindNames[kKinds];

// A card: the server's numbers, with its names from the card site's list.
struct Card {
  int db = 0, id = 0, sub_type = 0, rating = 0, team = -1, mark = 0;  // mark: 1 up for auction, 2 New Items, 3 Trade Pile
  int tier = 1, set = 0;                                             // 1 bronze to 3 gold; 1 Legacy, 2 Legend
  Kind kind = Kind::kOther;
  bool rare = false;
  std::string name, last, about, league, team_name, team_short;
  uint32_t team_color = 0x77776F;
  std::string picture, team_picture;  // paths on the match server ("" without one)
  std::string text;                   // what a search looks in: lower case, without accents
  double worth = 0;                   // the best first
};

struct Club {
  std::string team, player, abbr;
  int logo = -1, w = 0, l = 0, otl = 0;  // online games
  int cups = 0, lineup = 0, cards = 0;
  bool Played() const { return w + l + otl > 0; }
};
struct Auction {
  int id = 0, start = 0, bid = 0, buy = 0, bids = 0;
  int64_t ends = 0;
  std::string seller;
  Card card;
  int Price() const { return bid ? bid : start; }
};
struct Pack {
  int id = 0, cost = 0, art = 0, cards = 0;
  std::string name, about;
};
struct MyBid {
  int id = 0, bid = 0;
  bool leading = false;
};
// The player's own: their team, coins and auctions.
struct Me {
  bool loaded = false, club = false;
  std::string team, abbr;
  int logo = -1, coins = 0, new_items = 0, new_items_max = 0, bid_step = 1;
  std::vector<int> listed;
  std::vector<MyBid> bids;
};
// A team's cards.
struct Team {
  std::string asked, player, name;
  bool missing = false;  // nobody has that team
  std::vector<Card> cards;
  std::vector<int> lineup, scratches;  // indexes of `cards`
  int coach = -1;
};

struct LineupCard {
  Card card;
  int uses = 0, hurt = 0, salary = 0, type = 0;
  std::array<int, 5> attrs{}, training{};
};
struct Lineup {
  bool loaded = false;
  std::string version, live;  // live: "playing", "open" or ""
  std::array<int, 30> places{};
  std::array<int, 59> lines{};
  int coach = 0, salary = 0, chemistry = 0, offence = 0, defence = 0, goalies = 0, star = 0;
  std::array<int, 7> line_chemistry{};
  std::array<std::array<int, 3>, 7> links{};
  std::array<int, 10> boosts{};
  std::map<int, LineupCard> cards;
  int At(int slot) const { return lines[size_t(slot)] < 0 ? 0 : places[size_t(lines[size_t(slot)])]; }
  // The place of a card, -1 when it isn't in the squad.
  int PlaceOf(int card) const;
};

struct Site {
  bool clubs_loaded = false, auctions_loaded = false, packs_loaded = false;
  std::vector<Club> clubs;
  std::vector<Auction> auctions;
  int auctions_total = 0;
  std::vector<Pack> packs;
  Me me;
  Team team;
  Lineup lineup;
  std::string trouble;   // why nothing new comes ("" when it does)
};

enum class View { kTeams, kAuctions, kPacks, kTeam };

// The menu is on this view: what it shows is kept fresh while this is called each frame. `team` is the player whose team is looked
// at (kTeam).
void Look(View view, const std::string& team = "");
std::shared_ptr<const Site> Get();

// What an auction of a card may ask, and what the game pays for it.
struct Quote {
  std::string why, quick_why;  // why it can't be listed, or quick sold ("" when it can)
  int step = 1, min = 0, min_buy = 0, max = 0, average = 0, last = 0, up = 0, cheapest = 0, quick = 0;
  std::vector<int> hours;
};
struct Pulled {
  Card card;
  bool held = false;  // the collection has it already
};
struct Result {
  bool ok = false;
  std::string error;  // why not, for the player
  bool bought = false;
  int coins = 0, moved = 0;
  Quote quote;
  std::vector<Pulled> pulled;  // a pack's cards, the best last
};
// One thing at a time: a ticket to Take() the result with, 0 while another is under way.
int Dress(const std::string& op, int a, int b);  // "swap" slots a, b; "put", "reserve" card b at a; "remove", "coach" card b; "best"
int Bid(int auction, int credits, bool buy);
int OpenPack(int pack, int cost);
int Keep(int card);  // New Items to the collection: one card, or all for 0
int AskQuote(int card);
int Sell(int card, int start, int price, int hours);
int QuickSell(int card, int price);
int Rename(const std::string& name, const std::string& abbr);
bool Busy();
bool Take(int ticket, Result* out);

// Text without accents and case, as Card::text.
std::string Fold(const std::string& utf8);
// Best first, as the website lists cards.
bool Better(const Card& a, const Card& b);

}  // namespace nhl::hut_site
