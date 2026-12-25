// The game's own input schedule (versus_phase.cpp, unchanged) as a DLL for team_phase.py.
#include "../../../online/client/netplay/versus_phase.cpp"

extern "C" {
__declspec(dllexport) double due_in() { return nhl::versus_phase::Active() ? nhl::versus_phase::DueInMs() : -1e9; }
__declspec(dllexport) int active() { return nhl::versus_phase::Team(); }
__declspec(dllexport) void on_send(unsigned entry) { nhl::versus_phase::OnTeamSend(entry, true); }
__declspec(dllexport) void on_round(unsigned consumed, int entry) { nhl::versus_phase::OnRound(consumed, entry); }
}
