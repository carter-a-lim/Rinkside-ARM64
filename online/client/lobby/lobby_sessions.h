#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

struct PPCContext;

namespace nhl::online {

void EnableFormatBoard();
int NativeFormatPlayers();
void SetFormatBoard(int players);
bool FormatHost();
int FormatPlayers();
bool RequestFormat(int skaters);
std::string FormatMessage(uint64_t game_id);

// Lobby sessions' positions (online/client/lobby/lobby_positions.cpp): the lineups in the log, and the
// front end's trace lines, which carry each player's pick as the game starts.
void LogLineup(uint8_t *base, const char *why);
void NotePosition(uint8_t *base);  // at a faceoff: the player's own position, for the live score
void LogLineupChange(uint8_t *base, const char *why);
void OnAptTrace(std::string_view text);
inline constexpr int kRoomColumns = 3;
struct RoomSession {
  uint64_t id;
  int players, capacity;
  bool three, arcade;
  bool live = false;   // a match in progress: joining takes an open position from its next faceoff
  int open = 0;        // positions open now
  std::string state;   // the label after the format: "2/12", or a match's "2nd 12:34"
};
struct RoomGrid {
  std::vector<RoomSession> games;
  int selected = 0;
  int regular = 0;  // Arcade sessions follow regular ones, sorted by game ID within each group.
  bool split() const { return regular > 0 && regular < int(games.size()); }
  bool loaded = false, open = false;
};
enum class RoomForm { None, Create, Password };
struct LobbyRow { std::string name; int index; bool locked; };
RoomForm CurrentRoomForm();
void SubmitRoomForm(bool cancel, std::string name, std::string password);
LobbyRow LobbyInfo(const std::string& name);
// select: the main menu's Y handler only selects the item (RSgrid:?select), without opening it.
void PointAt(std::string_view query, int index, bool select = false);
// Play Now Select Teams: controller id's side, 0 home, 1 away, 2 neutral (from the screen's trace).
int ControllerSide(int id);
bool PickSession(uint64_t id);
bool TakeRoomText(std::string& text);
RoomGrid RoomSessions();
void ShowRoomGrid(bool active, bool full);
int TakeRoomReply();

// Create Game Session's Ejections setting (online/client/lobby/session_settings.cpp), around each
// online setting's registration (sub_831ECC80's hook in online/client/match/period_length.cpp).
void BeforeSettingRegistered(PPCContext &ctx, uint8_t *base);

}  // namespace nhl::online
