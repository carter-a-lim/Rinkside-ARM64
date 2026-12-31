using System.Timers;
using Blaze3SDK.Blaze.GameManager;
using NLog;
using Timer = System.Timers.Timer;

namespace Zamboni3;

// What each signed-in player is doing ("In menus", "Queue: Ranked", "Playing Team Play"),
// for the in-game leaderboard's Status column (StatsComponent) and, sent to the match
// server every few seconds, for the F1 menu, RinkSide and the website (/api/online); the
// lobby rooms and who is in them go with it (the website's Lobbies, /api/lobbies).
public static class Presence
{
    private static readonly Logger Logger = LogManager.GetCurrentClassLogger();
    private static readonly HttpClient Http = Slots.MatchServerHttp(TimeSpan.FromSeconds(5), Program.ZamboniConfig.Slot);
    private static readonly Timer Timer;
    private static string _lastSent = "";
    private static DateTime _lastSentAt = DateTime.MinValue;

    // The match server drops statuses it hasn't heard again for a while (PRESENCE_TTL there).
    private static readonly TimeSpan Resend = TimeSpan.FromSeconds(20);

    static Presence()
    {
        Timer = new Timer(5000);
        Timer.Elapsed += (_, _) =>
        {
            try { Components.Blaze.RoomsComponent.RefreshPlaying(); }
            catch (Exception e) { Logger.Warn($"rooms' matches in progress: {e.Message}"); }
            try { Components.Blaze.RoomsComponent.RefreshPopulation(); }
            catch (Exception e) { Logger.Warn($"presence: room populations: {e.Message}"); }
            _ = Push();
        };
        Timer.AutoReset = true;
    }

    public static void Start() => Timer.Enabled = true;

    // A search's or a game's mode, from its OSDK_gameMode (and ClubRules, which EASHL's
    // searches set and Online Team Play leaves "abstain"; both are mode 3). A game's EASHL
    // Drop-In says its format from its Skaters attribute (a lobby session made with Skaters 3
    // plays 3 on 3; every other is 5 on 5); a search's (skaters null) says none. A
    // club game and its search say 3v3; "EASHL Club" alone is 5v5.
    private static string ModeName(string mode, string clubRules, bool ranked, string? skaters = null) => mode switch
    {
        "1" => ranked ? "Ranked" : "Versus",
        "3" when clubRules is "" or "abstain" => "Team Play",
        "3" when clubRules == "1" && skaters == "33" => "EASHL Drop-In (Arcade Threes)",
        "3" => skaters == null ? "EASHL Drop-In" : skaters == "3" ? "EASHL Drop-In (3v3)" : "EASHL Drop-In (5v5)",
        "5" => skaters == "3" ? "EASHL Club (3v3)" : "EASHL Club",
        "6" => "HUT",
        _ => "Online"
    };

    private static string Rule(StartMatchmakingRequest request, string name)
    {
        var prefs = request.mCriteriaData.mGenericRulePrefsList.Find(p => p.mRuleName.Equals(name));
        return prefs.mDesiredValues is { Count: > 0 } ? prefs.mDesiredValues[0] : "";
    }

    // A signed-in player's status.
    public static string StatusOf(ServerPlayer player)
    {
        if (ServerManager.GetQueuedPlayer(player) is { } queued)
        {
            var search = queued.StartMatchmakingRequest;
            return "Queue: " + ModeName(Rule(search, "OSDK_gameMode"), Rule(search, "ClubRules"),
                                         search.mGameSettings.HasFlag(GameSettings.Ranked),
                                         Components.Blaze.GameManager.IsClubThreeOnThree(search) ? "3" : null);
        }
        if (ServerManager.GetServerGame(player) is { } game)
        {
            var attribs = game.ReplicatedGameData.mGameAttribs;
            var mode = ModeName(attribs?.GetValueOrDefault("OSDK_gameMode") ?? "",
                                attribs?.GetValueOrDefault("ClubRules") ?? "", ResultForwarder.IsRanked(game),
                                attribs?.GetValueOrDefault("Skaters") ?? "");
            return game.ReplicatedGameData.mGameState == GameState.IN_GAME ? "Playing " + mode : "Lobby: " + mode;
        }
        return "In menus";
    }

    // The games going on (Versus, Team Play, EASHL, HUT): their mode, whether they're being
    // set up or played, and who is in them. The sides players pick travel between the games
    // (and their game server), not through here; an EASHL club game's sides are its clubs, so
    // its players come grouped by club.
    // A club game's players grouped by club (two database reads) are reused while the game has
    // the same players, for up to ClubGroupsFor: every 5 s per club game before.
    private static readonly System.Collections.Concurrent.ConcurrentDictionary<ulong, (string Players, DateTime At, List<object> Clubs)> ClubGroups = new();
    private static readonly TimeSpan ClubGroupsFor = TimeSpan.FromSeconds(60);

    private static List<object> Games()
    {
        var list = new List<object>();
        var now = DateTime.UtcNow;
        foreach (var gameId in ClubGroups.Keys)
            if (ServerManager.GetServerGame(gameId) == null) ClubGroups.TryRemove(gameId, out _);
        foreach (var game in ServerManager.GetServerGames().Values)
        {
            var data = game.ReplicatedGameData;
            var players = game.ReplicatedGamePlayers.Values
                .Where(p => !string.IsNullOrEmpty(p.mPlayerName))
                .Select(p => (Id: p.mPlayerId, Name: p.mPlayerName)).ToList();
            if (players.Count == 0) continue;
            var attribs = data.mGameAttribs;
            var modeId = attribs?.GetValueOrDefault("OSDK_gameMode") ?? "";
            var mode = ModeName(modeId, attribs?.GetValueOrDefault("ClubRules") ?? "", ResultForwarder.IsRanked(game),
                                attribs?.GetValueOrDefault("Skaters") ?? "");
            List<object>? clubs = null;
            var playersKey = modeId == "5" ? string.Join(",", players.Select(p => p.Id + ":" + p.Name).Order(StringComparer.Ordinal)) : "";
            if (modeId == "5" && Clubs.Enabled && ClubGroups.TryGetValue(data.mGameId, out var cached) &&
                cached.Players == playersKey && now - cached.At < ClubGroupsFor)
                clubs = cached.Clubs;
            else if (modeId == "5" && Clubs.Enabled)
            {
                try
                {
                    var members = Clubs.MembersOf(players.Select(p => p.Id)).ToDictionary(m => m.UserId, m => m.ClubId);
                    var names = Clubs.Get(members.Values.Distinct()).ToDictionary(c => (uint)c.mClubId, c => c.mName);
                    clubs = players.GroupBy(p => members.GetValueOrDefault(p.Id))
                        .OrderBy(g => g.Key == 0).ThenBy(g => g.Key)
                        .Select(g => (object)new
                        {
                            name = g.Key != 0 ? names.GetValueOrDefault(g.Key, "") : "",
                            players = g.Select(p => p.Name).OrderBy(n => n, StringComparer.OrdinalIgnoreCase).ToList()
                        }).ToList();
                    ClubGroups[data.mGameId] = (playersKey, now, clubs);
                }
                catch (Exception e)
                {
                    Logger.Warn($"presence: clubs of game {data.mGameId} not read: {e.Message}");
                }
            }
            list.Add(new
            {
                id = data.mGameId.ToString(),
                mode,
                playing = data.mGameState == GameState.IN_GAME,
                minutes = game.InGameSince is { } since ? (int)(DateTime.UtcNow - since).TotalMinutes : 0,
                // Its spots (public and private slots): open ones are a drop-in still filling.
                capacity = Components.Blaze.GameManager.IsArcadeDropIn(attribs) ? game.PlayerCapacity() :
                    data.mSlotCapacities is { Count: > 0 } caps ? caps.Sum(c => (int)c) : (int)data.mMaxPlayerCapacity,
                players = players.Select(p => p.Name).OrderBy(n => n, StringComparer.OrdinalIgnoreCase).ToList(),
                clubs
            });
        }
        return list;
    }

    // The status of the signed-in player with this name, else null.
    public static string? StatusOf(string name) =>
        ServerManager.GetServerPlayerByName(name) is { } player ? StatusOf(player) : null;

    // Online is only for the newest release: the match server names the games signed in
    // from an older one ("outdated", once a new release is published), and the accounts an
    // admin banned ("banned", Moderation). They are signed out here, not in the middle of a
    // game: one in a game goes once it ends. Signing in again is refused (/api/server/verify):
    // an outdated game restarts RinkSide, which updates.
    private static void SignOutListed(string reply)
    {
        try
        {
            var outdated = Moderation.Names(reply, "outdated");
            var banned = Moderation.Names(reply, "banned");
            foreach (var name in outdated.Union(banned, StringComparer.OrdinalIgnoreCase))
                SignOut(name, banned.Contains(name) ? "the account is banned" : "a newer release of RinkSide is out");
        }
        catch (Exception e)
        {
            Logger.Warn($"presence: listed games not signed out: {e.Message}");
        }
    }

    private static void SignOut(string name, string why)
    {
        if (ServerManager.GetServerPlayerByName(name) is not { } player) return;
        if (ServerManager.GetServerGame(player) is { } game &&
            game.ReplicatedGameData.mGameState == GameState.IN_GAME) return;
        Logger.Info($"{name}: signed out, {why}");
        var connection = player.BlazeServerConnection;
        _ = Task.Run(async () =>
        {
            // The game's own "signed out" (it takes the player out of online), then
            // the connection: closing it alone, the game dials again unnoticed.
            try
            {
                await Blaze3SDK.Components.UserSessionsBase.Server.NotifyUserSessionDisconnectedAsync(connection,
                    new Blaze3SDK.Blaze.UserSessionDisconnectReason
                    {
                        mDisconnectReason = Blaze3SDK.Blaze.UserSessionDisconnectReason.DisconnectReason.DUPLICATE_LOGIN
                    });
            }
            catch (Exception e)
            {
                Logger.Warn($"{name}: sign-out notice not sent: {e.Message}");
            }
            await Task.Delay(2000);
            connection.ProtoFireConnection.Disconnect();
        });
    }

    private static async Task Push()
    {
        var config = Program.ZamboniConfig;
        if (string.IsNullOrEmpty(config.MatchServerUrl) || string.IsNullOrEmpty(config.MatchServerKey)) return;
        try
        {
            var players = new SortedDictionary<string, string>(StringComparer.OrdinalIgnoreCase);
            foreach (var player in ServerManager.GetServerPlayers().Values)
                // Observers are no players: who watches is C2's list (Api).
                if (!string.IsNullOrEmpty(player.UserIdentification.mName) && !BlazePolicy.IsReservedName(player.UserIdentification.mName))
                    players[player.UserIdentification.mName] = StatusOf(player);
            // With the lobby rooms and their members and the games going on, for the website.
            var rooms = Components.Blaze.RoomsComponent.Snapshot();
            var games = Games();
            var body = System.Text.Json.JsonSerializer.Serialize(new { players, rooms, games, slot = config.Slot, draining = Slots.Draining });
            if (body == _lastSent && DateTime.UtcNow - _lastSentAt < Resend) return;
            using var message = new HttpRequestMessage(HttpMethod.Post,
                config.MatchServerUrl.TrimEnd('/') + "/api/server/presence")
            {
                Content = new StringContent(body, System.Text.Encoding.UTF8, "application/json")
            };
            message.Headers.Add("X-Server-Key", config.MatchServerKey);
            var response = await Http.SendAsync(message);
            if (!response.IsSuccessStatusCode)
            {
                Logger.Warn($"presence: match server answered {(int)response.StatusCode}");
                return;
            }
            _lastSent = body;
            _lastSentAt = DateTime.UtcNow;
            var reply = await response.Content.ReadAsStringAsync();
            Slots.SetOutdated(reply);
            Moderation.Set(reply);
            SignOutListed(reply);
        }
        catch (Exception e)
        {
            Logger.Warn($"presence not sent: {e.Message}");
        }
    }
}
