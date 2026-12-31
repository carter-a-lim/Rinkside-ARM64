namespace Zamboni3;

public class ZamboniConfig
{
    public string CoreServerIp { get; set; } = "auto";
    public ushort CoreServerPort { get; set; } = 16767;
    // The address the core and redirector servers listen on: every one by default; one
    // loopback address (127.0.0.20) runs a second local server beside another.
    public string ListenIp { get; set; } = "0.0.0.0";
    public string LogLevel { get; set; } = "Debug";
    public string DatabaseConnectionString { get; set; } = "Host=localhost;Port=5432;Username=postgres;Password=password;Database=zamboni";
    public bool HostRedirectorInstance { get; set; } = true;
    public string ApiServerIdentifier { get; set; } = "nhl14";
    public string ApiServerPort { get; set; } = "8082";
    public string CertPath { get; set; } = "gosredirector_mod.pfx";
    public string CertPassword { get; set; } = "123456";
    public string TargetProtocol { get; set; } = "NHL16_1.00";
    public bool StartLocalGameServerProvider { get; set; } = false;  // dedicated servers (PS3); peer hosted needs none
    public ushort CoreServerZProtocolPort { get; set; } = 3939;
    // How games reach their game servers: ZProtocol (ZamboniGameServerProvider, as before) or
    // NodeLink (rinkside-node hosts dial in on NodeLinkPort, each with its key in NodeKeysFile:
    // "<node id> <64 hex characters>" per line, readable by this server only). Under NodeLink a
    // lost relay or host voids its games (no forfeit, no rating change).
    public ProviderLinkMode ProviderLink { get; set; } = ProviderLinkMode.ZProtocol;
    public ushort NodeLinkPort { get; set; } = 3940;
    public string NodeKeysFile { get; set; } = "node-keys.txt";

    // Blue/green slots (Slots.cs): "a" or "b", sent to the match server; "": no slots. Each slot
    // runs from its own folder (this file, game-server-provider-config.yml, ResultQueuePath, logs)
    // with its own CoreServerPort, ApiServerPort, CoreServerZProtocolPort and relay ports.
    public string Slot { get; set; } = "";
    // While this file exists the server drains: no new games; it exits 0 once its games, relays
    // and result posts are done, or DrainMaxMinutes after the file appeared. "": never.
    public string DrainFile { get; set; } = "";
    public int DrainMaxMinutes { get; set; } = 180;
    // Only the redirector (port 42124), answering with the core address in RedirectTargetFile
    // ("16768" or "ip:16768"), read on every redirect; missing or unreadable: CoreServerPort.
    public bool RedirectorOnly { get; set; } = false;
    public string RedirectTargetFile { get; set; } = "";

    public Dictionary<string, GameServerProviderConfig> GameServerProviders { get; set; } = new()
    {
        {
            "this", new GameServerProviderConfig
            {
                Ip = "auto",
                PingSitePort = 17502,
                ZProtocolPort = 3737
            }
        },
    };

    public SortedDictionary<string, string> Config { get; set; } = new()
    {
        {
            "OSDK_MAX_PER_OTP_SIDE", "6"
        }
    };

    // PeerHosted: the players' own games host (the Xbox build's netcode); Relayed / Dedicated need ZamboniGameServerProvider.
    public string ZamboniTopology { get; set; } = "PeerHosted";
    // Online Versus (ranked, unranked and friends' games) on a dedicated game server, like
    // Online Team Play: one player's lag slows only their own game. Off: Versus is peer
    // hosted, as before. On needs clients with the Versus repeat (versus_repeat.cpp, default on).
    public bool VersusOnGameServer { get; set; } = true;
    // A matched head-to-head pair (Versus, Shootout, HUT) plays peer hosted instead when either
    // player's round trip to the server is PeerFarMs or more: another continent, the far coast, a bad
    // route. The match server's tunnel has the two games ping each other (/api/server/peer-probe,
    // online/client/network/direct_path.cpp); the direct path must be no longer than the way through
    // the server. Two players near the server play on it: there a late input repeats, peer hosted it
    // freezes both games. Their traffic goes direct and back through the tunnel by itself if that stops.
    // The Rust server also makes createGame's two-player lobbies this way, by the host's own distance
    // (only with PeerOnlyOutsideNorthAmerica off: nobody knows yet who joins).
    public bool PeerWhenFaster { get; set; } = true;
    public int PeerFarMs { get; set; } = 60;
    // Peer hosted only when both players are known to be outside North America (Regions.cs, by the
    // address they signed in from); with a player in it, or of unknown region, the game server, whatever the pings.
    public bool PeerOnlyOutsideNorthAmerica { get; set; } = true;
    // A table in place of the built-in one (tools/content/ip_regions.py); empty: the built-in one.
    public string IpRegionsFile { get; set; } = "";

    // Relay and game telemetry to the match server (TelemetryForwarder; needs the URL and key below).
    public bool Telemetry { get; set; } = true;
    // Finished games go to the match server (ResultForwarder): its URL and --server-key.
    public string MatchServerUrl { get; set; } = "";
    public string MatchServerKey { get; set; } = "";
    // Result posts (ResultQueue) are sent again, waiting longer each time, until the match server
    // answers; it counts a repeat once. Waiting posts are kept in ResultQueuePath (empty: in
    // memory only) and sent after a restart. Off: each is sent once, as before.
    public bool ResultRetries { get; set; } = true;
    public string ResultQueuePath { get; set; } = "result-queue";
    // Who may report a game (ReportTrust): Off, Log (reports count as before; what Enforce would
    // refuse is logged) or Enforce.
    public ReportTrustMode GameReportTrust { get; set; } = ReportTrustMode.Log;
    // Only games the match server verified (a launcher's game ticket) may sign in, under
    // their account's name: nobody plays or reports results as someone else.
    public bool RequireVerifiedPlayers { get; set; } = false;
    // Names starting with '@' are kept for observers (referee and spectator copies), so a
    // sign-in under one is refused, verified or not. Off: any name signs in, as before.
    public bool RejectReservedNames { get; set; } = true;
    // Observers (Observers.cs; documentation/archive/netcode-research/observer-spec.md): the key the API's
    // POST /<ApiServerIdentifier>/observers wants (header X-Observer-Key) and the relays share
    // (NHL_DEDICATED_OBSERVER_KEY). Empty: no observers, '@' names stay refused.
    // Unset in the file: NHL_DEDICATED_OBSERVER_KEY from the environment (Program.InitConfig).
    public string ObserverKey { get; set; } = "";
    // Observers in one game at once: the mint answers 429 past it. A ticket not yet signed in
    // holds a place for Observers.PendingWindow.
    public int MaxObserversPerGame { get; set; } = 50;
    // A2-12: an observer takes game index 12, which no player can have, instead of the game's
    // last slot, so a full lobby (Versus, HUT, 12 players) can be watched. The observer's game
    // needs the alias hooks for this.
    public bool ObserverAliasSlot { get; set; }

    // Game changes (settings, state, the Xbox session, removing a player, connection reports,
    // player attributes) come only from the game's members, always (and never without sign-in).
    // On: those kept for its host or admins only from them too. Off: a member's call those rules
    // would refuse is only logged ("gm-auth ... action=logged").
    public bool EnforceGameManagerRoles { get; set; } = false;
    // Joining a match in progress (IN_GAME) is refused. Off: allowed, as the relay admits such
    // a joiner; every attempt is logged either way ("ingame-join ... outcome=...").
    public bool RefuseInGameJoins { get; set; } = false;
    // Joining an EASHL match in progress by taking an open position, in at the next faceoff
    // (MidMatch.cs; documentation/online/mid-match-join.md). Off: such a match can only be watched.
    public bool MidMatchJoins { get; set; } = false;
    // A join that fails (no free slot, the game server refusing it) takes the player back out
    // of the game. Off: the player stays half in the game, as before.
    public bool RollBackFailedJoins { get; set; } = true;

    // The news panel after connecting (Components/Blaze/NewsComponent.cs); empty text: none.
    public string NewsTitle { get; set; } = "RinkSide";
    public string NewsText { get; set; } = "Welcome! Ranked Quick Match pairs you with players who have the same rosters.";
    public string HutNewsText { get; set; } = "Ultimate Team with this season's players: earn coins in games, open packs and climb the Online Seasons divisions.";
    // Hockey Ultimate Team as a mode to mess around in: every club always has this many credits
    // (buying takes none, games pay none), contracts never run out. 0 (the default since
    // 2026-11-27): the economy below.
    public int HutSandboxCredits { get; set; } = 0;
    // Hockey Ultimate Team: credits a club never goes below (0: off, the club spends what it earns).
    public int HutMinimumCredits { get; set; } = 0;
    // The credits of a new club (a player's first): ZamboniUltimateTeam's 1000.
    public int HutStartingCredits { get; set; } = 1000;
    // The EASHL player level (EashlStats.Level): only team games from this UTC date (or date and
    // time) on give XP, so every player starts at level 1 when levels come in. Not a date: no XP.
    public string EashlLevelSince { get; set; } = "2026-12-13";
    // Unused since 2026-11-28 (kept so a zamboni-config.yml that names them still loads): a game pays
    // its Game Awards screen's total, which the client works out from hut-config.yml Awards.
    public int HutWinCredits { get; set; } = 600;
    public int HutDrawCredits { get; set; } = 400;
    public int HutLossCredits { get; set; } = 300;

    // The ticker along the bottom of the menus (Components/Blaze/TickerComponent.cs).
    public List<string> TickerMessages { get; set; } = new()
    {
        "Join the RinkSide Discord: zamboni.gg/discord",
        "Stats and leaderboard: zamboni.gg/rinkside"
    };
}