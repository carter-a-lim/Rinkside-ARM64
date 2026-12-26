#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace nhl::live {
struct Totals {
  int shots = 0, penalties = 0, minutes = 0, powerPlays = 0, powerPlayGoals = 0, shortHanded = 0, emptyNet = 0;
};
struct Game {
  int date, home, away, homeScore, awayScore;
  bool final, overtime, shootout;
  int id;
  Totals homeStats, awayStats;
  bool preseason = false;
};
struct Player {
  std::string name;
  int team, position, number;
  std::string birth;
};
struct Line {
  Player player;
  int id;
  std::array<int, 22> stats{};  // 1-based, as in leagueplayerseasonstats
};
struct Contract {
  std::string name;
  int rights, years, dollars, extension, extensionDollars;
  bool twoWay, extensionTwoWay, inactive;
};
struct Season {
  int date = 0;
  std::vector<Game> games;
  std::vector<Player> active;
  std::vector<Line> lines;
  std::vector<Contract> contracts;
};
using Progress = std::function<void(int)>;
Season Download(int today, const Progress& progress);
struct Report {
  int day = 0, finals = 0, players = 0, substitutes = 0, contracts = 0, lines = 0;
};
void Verify(std::vector<uint8_t>& expected, std::vector<uint8_t> actual);
Report Apply(const Season&, std::vector<uint8_t>& dynasty);
}  // namespace nhl::live
