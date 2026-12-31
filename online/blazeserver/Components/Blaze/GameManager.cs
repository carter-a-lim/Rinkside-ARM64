using System.Collections.Concurrent;
using System.Timers;
using Blaze3SDK;
using Blaze3SDK.Blaze;
using Blaze3SDK.Blaze.GameManager;
using Blaze3SDK.Components;
using BlazeCommon;
using NLog;
using ZProtocol;
using Timer = System.Timers.Timer;

namespace Zamboni3.Components.Blaze;

internal class GameManager : GameManagerBase.Server
{
    private static readonly Logger Logger = LogManager.GetCurrentClassLogger();
    private static readonly Timer Timer;

    static GameManager()
    {
        Timer = new Timer(5000);
        Timer.Elapsed += OnTimedEvent;
        Timer.AutoReset = true;
        Timer.Enabled = true;
    }

    private static void OnTimedEvent(object sender, ElapsedEventArgs e)
    {
        if (ServerManager.GetQueuedPlayers().IsEmpty || Slots.Draining) return;

        // A search first fills an open lobby of its mode (an Online Team Play game
        // takes up to 12; a host can make a Play With Friends lobby public).
        JoinOpenGames();
        if (ServerManager.GetQueuedPlayers().Count <= 1) return;

        // Same mode and, as the client demands (OSDK_matchExact), the same
        // roster: different rosters in one lockstep game desync. Online Team Play
        // and EASHL's Drop-In are both mode 3; ClubRules tells them apart.
        var grouped = ServerManager.GetQueuedPlayers().Values.GroupBy(u => string.Join("|", MatchRules.Select(r => Rule(u, r))) +
            // A club search also agrees on its format (3 on 3 or 5 on 5).
            (IsClubThreeOnThree(u.StartMatchmakingRequest) ? "|3" : "|"));

        foreach (var group in grouped)
        {
            var users = group.ToList();
            // A search whose game went away (crash, closed window) must not be matched.
            foreach (var dead in users.Where(u => !ServerManager.IsConnected(u.ServerPlayer)).ToList())
            {
                ServerManager.RemoveQueuedPlayerByUserId(dead.ServerPlayer.UserIdentification.mAccountId);
                users.Remove(dead);
            }

            while (users.Count >= 2)
            {
                var queuedPlayerA = users[0];
                // An EASHL club game is two different clubs (OSDK_clubIdInverse is the club).
                var club = Rule(queuedPlayerA, "OSDK_clubIdInverse");
                var queuedPlayerB = users.Skip(1).FirstOrDefault(u => club == "" || Rule(u, "OSDK_clubIdInverse") != club);
                if (queuedPlayerB == null)
                {
                    users.RemoveAt(0);
                    continue;
                }

                users.Remove(queuedPlayerA);
                users.Remove(queuedPlayerB);
                ServerManager.RemoveQueuedPlayerByUserId(queuedPlayerA.ServerPlayer.UserIdentification.mAccountId);
                ServerManager.RemoveQueuedPlayerByUserId(queuedPlayerB.ServerPlayer.UserIdentification.mAccountId);
                // An EASHL practice is one club's game: every member who searched goes into it
                // (each member searches on their own, all at once), not two by two.
                var rest = new List<QueuedPlayer>();
                if (Rule(queuedPlayerA, "ClubIDPractice") != "")
                {
                    rest.AddRange(users);
                    users.Clear();
                    foreach (var r in rest) ServerManager.RemoveQueuedPlayerByUserId(r.ServerPlayer.UserIdentification.mAccountId);
                }

                Logger.Info($"match: {queuedPlayerA.ServerPlayer.UserIdentification.mName} (host) vs " +
                            $"{queuedPlayerB.ServerPlayer.UserIdentification.mName}" +
                            string.Concat(rest.Select(r => ", " + r.ServerPlayer.UserIdentification.mName)) +
                            (IsClubThreeOnThree(queuedPlayerA.StartMatchmakingRequest) ? " (3v3 club game)" : ""));
                _ = SendToMatchMakingGame(queuedPlayerA, queuedPlayerB, queuedPlayerA.StartMatchmakingRequest, rest);
            }
        }
    }

    private static void JoinOpenGames()
    {
        var reserved = new Dictionary<ulong, int>();
        foreach (var queued in ServerManager.GetQueuedPlayers().Values.ToList())
        {
            if (!ServerManager.IsConnected(queued.ServerPlayer)) continue;
            var game = ServerManager.GetServerGames().Values.FirstOrDefault(g => IsOpenFor(g, queued, reserved));
            if (game == null) continue;

            var id = game.ReplicatedGameData.mGameId;
            reserved[id] = reserved.GetValueOrDefault(id) + queued.Size;
            ServerManager.RemoveQueuedPlayerByUserId(queued.ServerPlayer.UserIdentification.mAccountId);
            Logger.Info($"match: {queued.ServerPlayer.UserIdentification.mName} joins open game {id}");
            _ = JoinOpenGame(game, queued);
        }
    }

    private static bool IsOpenFor(ServerGame game, QueuedPlayer queued, Dictionary<ulong, int> reserved)
    {
        var data = game.ReplicatedGameData;
        if (!data.mGameSettings.HasFlag(GameSettings.OpenToMatchmaking)) return false;
        if (data.mGameState != GameState.INITIALIZING && data.mGameState != GameState.PRE_GAME) return false;
        // A club game is its two clubs' lobbies, never open to a third.
        if (Rule(queued, "OSDK_gameMode") == "5") return false;
        if (game.ServerPlayers.ContainsKey(queued.ServerPlayer.UserIdentification.mAccountId)) return false;
        if (RegionRefuses(game, queued.ServerPlayer)) return false;
        // A Versus lobby whose opponent left team select may have nobody at the controller.
        if (game.ServerPlayers.Values.Any(p => p.LeftInTeamSelectAt != null)) return false;
        if (data.mGameAttribs == null ||
            MatchRules.Any(r => Normal(r, data.mGameAttribs.GetValueOrDefault(r) ?? "") != Rule(queued, r)))
            return false;
        return game.ReplicatedGamePlayers.Count + reserved.GetValueOrDefault(data.mGameId) + queued.Size <= game.PlayerCapacity();
    }

    private static async Task JoinOpenGame(ServerGame game, QueuedPlayer queued)
    {
        try
        {
            await game.AddGameParticipant(queued.ServerPlayer,
                ServerGame.MatchmakingReason(queued.MatchmakingSessionId, MatchmakingResult.SUCCESS_JOINED_EXISTING_GAME));
            await AddCompanions(game, queued);
            UpdateGameLobbies();
        }
        catch (Exception e)
        {
            Logger.Warn($"{queued.ServerPlayer.UserIdentification.mName} could not join game {game.ReplicatedGameData.mGameId}: {e.Message}");
            SearchFailed(queued, game);
        }
    }

    // A search taken out of the queue whose game could not be made or joined ends as a cancelled
    // one does (EndSearches: the result the game already handles), unless its player got into the
    // game. It used to stay on Searching with no search behind it.
    private static void SearchFailed(QueuedPlayer queued, ServerGame? game)
    {
        if (game != null && game.ServerPlayers.ContainsKey(queued.ServerPlayer.UserIdentification.mAccountId)) return;
        _ = NotifyMatchmakingFailedAsync(queued.ServerPlayer.BlazeServerConnection, new NotifyMatchmakingFailed
        {
            mMatchmakingResult = MatchmakingResult.SESSION_TERMINATED,
            mSessionId = queued.MatchmakingSessionId
        }, true);
    }

    public override async Task<JoinGameResponse> ResetDedicatedServerAsync(CreateGameRequest request, BlazeRpcContext context)
    {
        var host = ServerManager.RequirePlayer(context);
        RefuseObserver(host);
        Slots.RefuseNewGame(host.UserIdentification.mName, "resetDedicatedServer");
        LeagueGameRules(request.mGameAttribs);
        request.mGameSettings = LobbyDropInSettings(request.mGameAttribs, request.mGameSettings);
        LogCreate("resetDedicatedServer", host, request);
        LeaveCurrentGames(host);

        var serverGame = await ServerGame.CreateAsync(host, request, ZamboniTopology.Dedicated);

        await serverGame.AddGameParticipant(host, ServerGame.ResetServerReason());
        UpdateGameLobbies();

        return new JoinGameResponse
        {
            mGameId = serverGame.ReplicatedGameData.mGameId
        };
    }

    // The rules two searches (or a search and an open game) must agree on. An EASHL
    // practice searches as a Drop-In (mode 3, ClubRules 1) with its club in ClubIDPractice:
    // it only meets the same club's practice, and a Drop-In never lands in a practice.
    private static readonly string[] MatchRules = { "OSDK_gameMode", "OSDK_rosterVersion", "ClubRules", "ClubIDPractice" };

    // A club search (mode 5) for 3 on 3. Any other Skaters value, or none (older games), is 5 on 5;
    // no other mode is searched by format.
    public static bool IsClubThreeOnThree(StartMatchmakingRequest request) =>
        Rule(request, "OSDK_gameMode") == "5" && Rule(request, "Skaters") == "3";

    private static string Rule(QueuedPlayer player, string name) => Rule(player.StartMatchmakingRequest, name);

    private static string Rule(StartMatchmakingRequest request, string name)
    {
        // ==, not Equals: a rule sent without a name must not throw in the queue's grouping (every tick).
        var prefs = request.mCriteriaData.mGenericRulePrefsList.Find(p => p.mRuleName == name);
        return Normal(name, prefs.mDesiredValues is { Count: > 0 } ? prefs.mDesiredValues[0] : "");
    }

    // No practice club is "" (a search may also say 0).
    private static string Normal(string rule, string value) => rule == "ClubIDPractice" && value == "0" ? "" : value;

    // A search asks for its topology: Online Team Play, EASHL Drop-In and club games ask
    // for a dedicated game server, which they get from the game server provider. Given a
    // peer host instead, the host never sends the match start to its clients past the
    // first and the game drops everyone once it loads. Every other online game (Versus,
    // Shootout, HUT, Play a Friend) plays on a game server too when VersusOnGameServer is
    // on, else with the configured topology (peer hosted). ServerGame falls back to a peer
    // host when no provider has an instance.
    private static ZamboniTopology TopologyFor(StartMatchmakingRequest request)
    {
        Enum.TryParse(Program.ZamboniConfig.ZamboniTopology, out ZamboniTopology configured);
        Logger.Debug($"topology asked {request.mNetworkTopology}, size {request.mCriteriaData.mGameSizeRulePrefs.mMaxPlayerCapacity}, mode {Rule(request, "OSDK_gameMode")}");
        if (request.mNetworkTopology == GameNetworkTopology.CLIENT_SERVER_DEDICATED &&
            request.mCriteriaData.mGameSizeRulePrefs.mMaxPlayerCapacity > 2)
            return ZamboniTopology.Dedicated;
        return OnGameServer(Rule(request, "OSDK_gameMode")) ? ZamboniTopology.Dedicated : configured;
    }

    // Every online game (any OSDK game mode: Versus 1 in all its forms, the Online Shootout,
    // HUT 6, Play a Friend and its co-op) plays on a dedicated game server like Online Team
    // Play when VersusOnGameServer is on. The 2-player comm still waits for a late input on
    // the game server unless both games repeat (online/client/match/versus_repeat.cpp, on by
    // default), which repeats that player's last input instead; never mix the two in one game.
    private static bool OnGameServer(string? mode) =>
        Program.ZamboniConfig.VersusOnGameServer && !string.IsNullOrEmpty(mode);

    // A head-to-head search (not a team mode's dedicated game) that plays on a game server.
    private static bool HeadToHead(StartMatchmakingRequest request) =>
        !(request.mNetworkTopology == GameNetworkTopology.CLIENT_SERVER_DEDICATED &&
          request.mCriteriaData.mGameSizeRulePrefs.mMaxPlayerCapacity > 2) &&
        OnGameServer(Rule(request, "OSDK_gameMode"));

    // PeerOnlyOutsideNorthAmerica keeps this player out of the game: a two-player game peer hosted
    // because both its players were outside North America (PeerIfFar), one of whom left. Another
    // player's place there is only for one who is outside it too.
    private static bool RegionRefuses(ServerGame game, ServerPlayer player) =>
        Program.ZamboniConfig.PeerOnlyOutsideNorthAmerica && game.AskedPeer && game.ReplicatedGameData.mMaxPlayerCapacity == 2 &&
        OnGameServer(game.ReplicatedGameData.mGameAttribs?.GetValueOrDefault("OSDK_gameMode")) &&
        !Regions.OutsideNorthAmerica(Regions.Of(player));

    // Peer hosted when both players are outside North America (PeerOnlyOutsideNorthAmerica), either is
    // far from the server (PeerWhenFaster, PeerFarMs) and the direct path is no longer than the way through it; else the game server. Takes up to a few seconds.
    private static async Task<ZamboniTopology> PeerIfFar(ServerPlayer a, ServerPlayer b, ZamboniTopology topology)
    {
        var config = Program.ZamboniConfig;
        if (!config.PeerWhenFaster || string.IsNullOrEmpty(config.MatchServerUrl)) return topology;
        var (nameA, nameB) = (a.UserIdentification.mName, b.UserIdentification.mName);
        var (regionA, regionB) = (Regions.Of(a), Regions.Of(b));
        if (config.PeerOnlyOutsideNorthAmerica && !(Regions.OutsideNorthAmerica(regionA) && Regions.OutsideNorthAmerica(regionB)))
        {
            Logger.Info($"match: {nameA} vs {nameB}: regions {regionA}/{regionB}, peer hosted only outside North America -> game server");
            return topology;
        }
        var probe = await ResultForwarder.PeerProbe(a.UserIdentification.mExternalId, b.UserIdentification.mExternalId);
        // No direct answer from a pair that would play peer hosted with one: the pings of one probe can all be lost
        // while the routers open. A second probe that cannot run leaves the first one's answer.
        if (probe.Ok && probe.Direct < 0 && PlaysDirect(0, probe.ServerA, probe.ServerB, config.PeerFarMs))
        {
            Logger.Info($"match: {nameA} vs {nameB}: no direct answer, probing again");
            var again = await ResultForwarder.PeerProbe(a.UserIdentification.mExternalId, b.UserIdentification.mExternalId);
            if (again.Ok) probe = again;
        }
        if (!probe.Ok)
        {
            Logger.Info($"match: {nameA} vs {nameB}: no direct probe ({probe.Why}), regions {regionA}/{regionB} -> game server");
            return topology;
        }
        var peer = PlaysDirect(probe.Direct, probe.ServerA, probe.ServerB, config.PeerFarMs);
        Logger.Info($"match: {nameA} vs {nameB}: direct {probe.Direct} ms, server {probe.ServerA}/{probe.ServerB} ms, " +
                    $"far {config.PeerFarMs}, regions {regionA}/{regionB} -> {(peer ? "peer hosted" : "game server")}");
        return peer ? ZamboniTopology.PeerHosted : topology;
    }

    private static bool PlaysDirect(int direct, int serverA, int serverB, int far) =>
        direct >= 0 && serverA >= 0 && serverB >= 0 && Math.Max(serverA, serverB) >= far && direct <= serverA + serverB;

    private static async Task SendToMatchMakingGame(QueuedPlayer host, QueuedPlayer notHost, StartMatchmakingRequest startMatchmakingRequest,
                                                    List<QueuedPlayer>? more = null)
    {
        ServerGame? serverGame = null;
        try
        {
            var zamboniTopology = TopologyFor(startMatchmakingRequest);
            if (zamboniTopology == ZamboniTopology.Dedicated && (more == null || more.Count == 0) &&
                HeadToHead(startMatchmakingRequest))
                zamboniTopology = await PeerIfFar(host.ServerPlayer, notHost.ServerPlayer, zamboniTopology);

            serverGame = await ServerGame.CreateAsync(host.ServerPlayer, startMatchmakingRequest, zamboniTopology);

            await serverGame.AddGameParticipant(host.ServerPlayer, ServerGame.MatchmakingReason(host.MatchmakingSessionId, MatchmakingResult.SUCCESS_CREATED_GAME));
            await Task.Delay(1000);
            await serverGame.AddGameParticipant(notHost.ServerPlayer, ServerGame.MatchmakingReason(notHost.MatchmakingSessionId, MatchmakingResult.SUCCESS_JOINED_EXISTING_GAME));
            await AddCompanions(serverGame, host);
            await AddCompanions(serverGame, notHost);
            foreach (var joiner in more ?? new List<QueuedPlayer>())
            {
                if (!ServerManager.IsConnected(joiner.ServerPlayer) || !serverGame.HasSpaceForPlayer()) continue;
                await Task.Delay(500);
                await serverGame.AddGameParticipant(joiner.ServerPlayer,
                    ServerGame.MatchmakingReason(joiner.MatchmakingSessionId, MatchmakingResult.SUCCESS_JOINED_EXISTING_GAME));
                await AddCompanions(serverGame, joiner);
            }
        }
        catch (Exception e)
        {
            Logger.Warn($"match: game for {host.ServerPlayer.UserIdentification.mName} failed: {e.Message}");
            foreach (var queued in new[] { host, notHost }.Concat(more ?? new List<QueuedPlayer>()))
                SearchFailed(queued, serverGame);
        }
        UpdateGameLobbies();
    }

    // The rest of a group whose leader found the game (an EASHL club lobby) follow
    // the leader in, told so as the group's members (indirect matchmaking).
    private static async Task AddCompanions(ServerGame game, QueuedPlayer leader)
    {
        foreach (var member in leader.Companions)
        {
            if (!ServerManager.IsConnected(member) ||
                game.ServerPlayers.ContainsKey(member.UserIdentification.mAccountId)) continue;
            ServerManager.GetServerGame(member)?.RemoveGameParticipant(member, PlayerRemovedReason.PLAYER_LEFT);
            Logger.Info($"match: {member.UserIdentification.mName} follows {leader.ServerPlayer.UserIdentification.mName}");
            await Task.Delay(500);
            await game.AddGameParticipant(member, ServerGame.GroupReason(leader));
        }
    }

    public override Task<StartMatchmakingResponse> StartMatchmakingAsync(StartMatchmakingRequest request, BlazeRpcContext context)
    {
        GenericRulePrefs genericRulePrefs = request.mCriteriaData.mGenericRulePrefsList.Find(prefs => prefs.mRuleName.Equals("OSDK_gameMode"));
        // Players are paired by OSDK_gameMode (see the queue grouping); the PS3
        // build only allowed mode 6, the Xbox build searches ranked as mode 1.

        var serverPlayer = ServerManager.RequirePlayer(context);
        RefuseObserver(serverPlayer);
        Slots.RefuseNewGame(serverPlayer.UserIdentification.mName, "startMatchmaking");
        // Searching again after a failed match: leave that game first.
        ServerManager.GetServerGame(serverPlayer)?.RemoveGameParticipant(serverPlayer, PlayerRemovedReason.PLAYER_LEFT);
        RefuseSearchAfterSplit(serverPlayer, request);
        RefuseBigThreeOnThreeParty(serverPlayer, request);
        Logger.Info($"{serverPlayer.UserIdentification.mName}: searching (mode {genericRulePrefs.mDesiredValues[0]}, " +
                    $"roster {Rule(request, "OSDK_rosterVersion")[..Math.Min(6, Rule(request, "OSDK_rosterVersion").Length)]})");

        var queuedPlayer = new QueuedPlayer(serverPlayer, request);
        if (queuedPlayer.Companions.Count > 0 || Rule(request, "ClubRules") is not ("" or "abstain"))
            Logger.Info($"{serverPlayer.UserIdentification.mName}: group {request.mGroupId.Id} brings {queuedPlayer.Companions.Count}, " +
                        $"attribs {string.Join(",", (request.mGameAttribs ?? new()).Select(a => a.Key + "=" + a.Value))}, " +
                        $"rules {string.Join(",", request.mCriteriaData.mGenericRulePrefsList.Select(r => r.mRuleName + "=" + string.Join("/", r.mDesiredValues ?? new())))}");

        return Task.FromResult(new StartMatchmakingResponse
        {
            mSessionId = queuedPlayer.MatchmakingSessionId
        });
    }

    // A search right after a team select split that left this player behind (ServerGame.NoteTeamSelectSplit;
    // about 5 s later on prod) is refused once: the game shows "No opponents found..." (Browse, Create,
    // Cancel) and stays there (tools/e2e/versus_afk_queue.ps1). The search after that is taken.
    private static readonly TimeSpan SearchAfterSplitWindow = TimeSpan.FromSeconds(30);

    private static void RefuseSearchAfterSplit(ServerPlayer player, StartMatchmakingRequest request)
    {
        if (player.LeftInTeamSelectAt is not DateTime left) return;
        player.LeftInTeamSelectAt = null;
        if (Rule(request, "OSDK_gameMode") != "1" || DateTime.UtcNow - left > SearchAfterSplitWindow) return;
        Logger.Info($"{player.UserIdentification.mName}: search refused, it followed a team select split by " +
                    $"{(DateTime.UtcNow - left).TotalSeconds:0.0} s");
        throw new BlazeRpcException(Blaze3RpcError.GAMEMANAGER_ERR_MATCHMAKING_NO_JOINABLE_GAMES);
    }

    // A goalie and three skaters a club: a bigger party has no place in the game (the game shows its
    // "no opponents" answer, as above).
    private const int ThreeOnThreeParty = 4;

    private static void RefuseBigThreeOnThreeParty(ServerPlayer player, StartMatchmakingRequest request)
    {
        if (!IsClubThreeOnThree(request)) return;
        var party = 1 + QueuedPlayer.CompanionsOf(player, request).Count;
        if (party <= ThreeOnThreeParty) return;
        Logger.Info($"{player.UserIdentification.mName}: 3v3 club search refused, a party of {party} (at most {ThreeOnThreeParty})");
        throw new BlazeRpcException(Blaze3RpcError.GAMEMANAGER_ERR_MATCHMAKING_NO_JOINABLE_GAMES);
    }

    public override Task<NullStruct> CancelMatchmakingAsync(CancelMatchmakingRequest request, BlazeRpcContext context)
    {
        var serverPlayer = ServerManager.GetServerPlayerByConnectionId(context.Connection.ID) ??
                           throw new BlazeRpcException(Blaze3RpcError.ERR_AUTHENTICATION_REQUIRED);
        var queuedPlayer = ServerManager.GetQueuedPlayer(serverPlayer);
        // No search left to cancel: the queue already let it go (matched and its game being made,
        // ended by draining, or refused). Answered with an error as before, minus the null reference.
        if (queuedPlayer == null)
        {
            Logger.Info($"{serverPlayer.UserIdentification.mName}: cancelMatchmaking {request.mMatchmakingSessionId}, no search queued");
            throw new BlazeRpcException(Blaze3RpcError.GAMEMANAGER_ERR_UNKNOWN_MATCHMAKING_SESSION_ID);
        }
        ServerManager.RemoveQueuedPlayerByUserId(queuedPlayer.ServerPlayer.UserIdentification.mAccountId);
        NotifyMatchmakingFailedAsync(context.BlazeConnection, new NotifyMatchmakingFailed
            {
                mMatchmakingResult = MatchmakingResult.SESSION_TERMINATED,
                mMaxPossibleFitScore = 0,
                mSessionId = queuedPlayer.MatchmakingSessionId,
                // mUserSessionId = (uint)serverPlayer.SessionInfo.mBlazeUserId
            }, true
        );
        return Task.FromResult(new NullStruct());
    }

    // Draining (Slots): the searches still waiting end as a cancelled search does.
    public static void EndSearches()
    {
        foreach (var queued in ServerManager.GetQueuedPlayers().Values.ToList())
        {
            ServerManager.RemoveQueuedPlayerByUserId(queued.ServerPlayer.UserIdentification.mAccountId);
            Logger.Info($"{queued.ServerPlayer.UserIdentification.mName}: search ended (draining)");
            _ = NotifyMatchmakingFailedAsync(queued.ServerPlayer.BlazeServerConnection, new NotifyMatchmakingFailed
            {
                mMatchmakingResult = MatchmakingResult.SESSION_TERMINATED,
                mSessionId = queued.MatchmakingSessionId
            }, true);
        }
    }

    public override async Task<JoinGameResponse> JoinGameAsync(JoinGameRequest request, BlazeRpcContext context)
    {
        // An observer joins the game its ticket names, whichever it asked for.
        if (ObserverCaller(context) is { } observer)
        {
            var observed = ServerManager.GetServerGame(observer.Observer!.GameId) ??
                           throw new BlazeRpcException(Blaze3RpcError.GAMEMANAGER_ERR_INVALID_GAME_ID);
            observed.AddObserver(observer, Program.ZamboniConfig.ObserverAliasSlot);
            return new JoinGameResponse { mGameId = observed.ReplicatedGameData.mGameId, mJoinState = JoinState.JOINED_GAME };
        }
        var serverGame = ServerManager.GetServerGame(request.mGameId) ?? FindByInviter(request) ?? FindByXnetSession(request.mGameId);
        Logger.Info($"{context.Connection.ID}: joinGame {request.mGameId:X8} (method {request.mJoinMethod}, " +
                    $"user {request.mUser.mExternalId:X16}) -> {(serverGame == null ? "no such game" : "game " + serverGame.ReplicatedGameData.mGameId)}");
        if (serverGame == null) throw new BlazeRpcException(Blaze3RpcError.GAMEMANAGER_ERR_INVALID_GAME_ID);

        // C8: a player joining a match in progress that takes spectators watches it instead.
        var joiner = ServerManager.GetServerPlayerByConnectionId(context.Connection.ID);
        // A position asked for in an EASHL match in progress (RSSEAT, e.g. "H:LW"): held for the
        // player now, played from the next faceoff (MidMatch.cs). Until then they watch the match.
        if (joiner != null && request.mPlayerAttribs?.GetValueOrDefault("RSSEAT") is { } asked)
            return JoinSeat(serverGame, joiner, asked, request);
        // Rigs (scripts/otp_match.ps1; the lobby screens are not built): that player's Watch asks
        // for the position instead.
        if (joiner != null && ServerGame.TestSeat is { } test && test.Name == joiner.UserIdentification.mName &&
            serverGame.ReplicatedGameData.mGameState == GameState.IN_GAME)
            return JoinSeat(serverGame, joiner, test.Seat, request);
        if (joiner != null && ServerManager.GetServerGame(joiner) == null &&
            request.mGameProtocolVersionString == serverGame.ReplicatedGameData.mGameProtocolVersionString &&
            Observers.Spectatable(serverGame, Program.ZamboniConfig, DateTimeOffset.UtcNow))
            return Spectate(serverGame, joiner);
        Slots.RefuseNewGame(joiner?.UserIdentification.mName, "joinGame");
        if (joiner != null && RegionRefuses(serverGame, joiner))
        {
            Logger.Info($"{joiner.UserIdentification.mName}: joinGame {serverGame.ReplicatedGameData.mGameId} refused (region {Regions.Of(joiner)}, " +
                        "the game is peer hosted: only outside North America)");
            throw new BlazeRpcException(Blaze3RpcError.GAMEMANAGER_ERR_GAME_ENTRY_CRITERIA_FAILED);
        }

        // Joining a match in progress changes a relay game's roster mid-match, re-sends Ready and
        // restarts everyone's lag grace, yet the relay admits such a joiner on purpose (1448ff3).
        // Until the logged attempts show whether these joins happen and work, only
        // RefuseInGameJoins refuses them (security fix 2).
        var inGame = serverGame.ReplicatedGameData.mGameState == GameState.IN_GAME;
        if (inGame && Program.ZamboniConfig.RefuseInGameJoins)
        {
            LogInGameJoin(serverGame, request, "refused");
            throw new BlazeRpcException(Blaze3RpcError.GAMEMANAGER_ERR_GAME_IN_PROGRESS);
        }

        try
        {
            if (!request.mGameProtocolVersionString.Equals(serverGame.ReplicatedGameData.mGameProtocolVersionString)) throw new BlazeRpcException(Blaze3RpcError.GAMEMANAGER_ERR_GAME_PROTOCOL_VERSION_MISMATCH);

            var serverPlayer = ServerManager.RequirePlayer(context);

            if (!serverGame.HasSpaceForPlayer()) throw new BlazeRpcException(Blaze3RpcError.GAMEMANAGER_ERR_GAME_FULL);

            if (serverPlayer != null) LeaveCurrentGames(serverPlayer, serverGame);
            await serverGame.AddGameParticipant(serverPlayer, ServerGame.JoinedReason());
        }
        catch (Exception e) when (inGame)
        {
            LogInGameJoin(serverGame, request, "failed-" + (e is BlazeRpcException rpc ? ((Blaze3RpcError)rpc.ErrorCode).ToString() : e.GetType().Name));
            throw;
        }
        if (inGame) LogInGameJoin(serverGame, request, "joined");
        UpdateGameLobbies();
        return new JoinGameResponse
        {
            mGameId = serverGame.ReplicatedGameData.mGameId,
            mJoinState = JoinState.JOINED_GAME
        };
    }

    // One line per join attempt into a match in progress, for telemetry to count.
    private static void LogInGameJoin(ServerGame game, JoinGameRequest request, string outcome)
    {
        var data = game.ReplicatedGameData;
        Logger.Info($"ingame-join game={data.mGameId} mode={BlazePolicy.DigitsOnly(data.mGameAttribs?.GetValueOrDefault("OSDK_gameMode"))} " +
                    $"topology={data.mNetworkTopology} method={request.mJoinMethod} " +
                    $"players={game.ReplicatedGamePlayers.Count}/{data.mSlotCapacities.Sum(c => c)} outcome={outcome}");
    }

    // A friend's Xbox invite (or joining a friend) names the player, not the game:
    // no game id, mUser is the inviter (online/client: XInviteSend through the match server).
    // A website Watch (RequestSpectate) has no inviter: its accepted invite names the game id
    // with "RSWP" in the top half (online/client/social/friends_invites.cpp AcceptGameInvite).
    private const ulong GameIdInviterTag = 0x52535750;

    private static ServerGame? FindByInviter(JoinGameRequest request)
    {
        if (request.mGameId != 0 || (request.mJoinMethod != JoinMethod.JOIN_BY_INVITES &&
                                     request.mJoinMethod != JoinMethod.JOIN_BY_PLAYER)) return null;
        var user = request.mUser;
        if (user.mExternalId >> 32 == GameIdInviterTag) return ServerManager.GetServerGame((uint)user.mExternalId);
        foreach (var player in ServerManager.GetServerPlayers().Values)
        {
            var id = player.UserIdentification;
            if ((user.mExternalId != 0 && id.mExternalId == user.mExternalId) ||
                (user.mBlazeId != 0 && id.mBlazeId == user.mBlazeId))
                return ServerManager.GetServerGame(player);
        }
        return null;
    }

    // A friend's invite carries the host's Xbox session (XSESSION_INFO, which the
    // host gave the game as mXnetSession); a game joining from one may name the
    // game by part of that session's XNKID.
    private static ServerGame? FindByXnetSession(uint id)
    {
        foreach (var game in ServerManager.GetServerGames().Values)
        {
            var s = game.ReplicatedGameData.mXnetSession;
            if (s == null || s.Length < 8) continue;
            for (var at = 0; at + 4 <= 8; at += 4)
            {
                var be = (uint)(s[at] << 24 | s[at + 1] << 16 | s[at + 2] << 8 | s[at + 3]);
                var le = (uint)(s[at + 3] << 24 | s[at + 2] << 16 | s[at + 1] << 8 | s[at]);
                if (be == id || le == id) return game;
            }
        }
        return null;
    }

    // A game list (the game browser, EASHL's club and practice rooms looking for their club's
    // game): each subscription is its own list, told only of the open games its criteria
    // take (see Matches), as Blaze does. Every list used to get every open game on the server
    // (an EASHL room asking for its own club's game got strangers' Drop-In lobbies).
    private sealed class GameList
    {
        public uint Id;
        public ServerPlayer Player = null!;
        public GetGameListRequest Request;
        // A user set's list (getUserSetGameListSubscription): the games of the set's users,
        // a lobby room's members (component 21), started or not. 0: a criteria list.
        public ulong RoomId;
        public HashSet<ulong> Sent = new();
    }

    // A lobby room's game list (Community > Lobby): the games its members are in, kept up to
    // date like the other lists. The SDK gives this command no response type, so
    // ZamboniCoreServer answers it (a GetGameListResponse) with this.
    public static GetGameListResponse SubscribeUserSet(ServerPlayer owner, GetUserSetGameListSubscriptionRequest request)
    {
        var set = request.mUserSetId;
        GameList list;
        lock (ListLock)
        {
            list = new GameList
            {
                Player = owner,
                RoomId = set.Type.Component == RoomsComponentBase.Id ? (ulong)set.Id : ulong.MaxValue
            };
            AddList(list);
        }
        var games = Matching(list).ToList();
        Logger.Info($"{owner.UserIdentification.mName}: game list {list.Id} of user set {set.Type}:{set.Id}: {games.Count} games");
        _ = Task.Run(async () =>
        {
            await Task.Delay(100);  // after the answer
            SendList(list, games);
        });
        return new GetGameListResponse
        {
            mListId = list.Id,
            mMaxPossibleFitScore = 10,
            mNumberOfGamesToBeDownloaded = (uint)games.Count
        };
    }

    private static readonly object ListLock = new();
    private static readonly Dictionary<uint, GameList> Lists = new();
    private static uint _nextListId = 1;

    // Every lobby pass matches every list against every game, so one player's lists are capped:
    // past MaxListsPerPlayer the oldest goes (a list the game still shows stops updating).
    private const int MaxListsPerPlayer = 16;

    // Under ListLock.
    private static void AddList(GameList list)
    {
        list.Id = _nextListId++;
        var own = Lists.Values.Where(l => ReferenceEquals(l.Player, list.Player)).OrderBy(l => l.Id).ToList();
        foreach (var old in own.Take(own.Count - MaxListsPerPlayer + 1)) Lists.Remove(old.Id);
        Lists[list.Id] = list;
    }

    public override Task<GetGameListResponse> GetGameListSubscriptionAsync(GetGameListRequest request, BlazeRpcContext context)
    {
        var player = ServerManager.GetServerPlayerByConnectionId(context.Connection.ID);
        if (player == null) throw new BlazeRpcException(Blaze3RpcError.ERR_AUTHENTICATION_REQUIRED);
        GameList list;
        lock (ListLock)
        {
            list = new GameList { Player = player, Request = request };
            AddList(list);
        }
        var games = Matching(list).Take(Math.Max(1, (int)request.mListCapacity)).ToList();
        Logger.Debug($"{player.UserIdentification.mName}: game list {list.Id} ({ListRules(request)}): {games.Count} games");
        // The list's contents follow the answer, as one final update.
        _ = Task.Run(async () =>
        {
            await Task.Delay(50);
            SendList(list, games);
        });
        return Task.FromResult(new GetGameListResponse
        {
            mListId = list.Id,
            mMaxPossibleFitScore = 10,
            mNumberOfGamesToBeDownloaded = (uint)games.Count
        });
    }

    public override Task<NullStruct> DestroyGameListAsync(DestroyGameListRequest request, BlazeRpcContext context)
    {
        var player = ServerManager.GetServerPlayerByConnectionId(context.Connection.ID);
        if (player == null) throw new BlazeRpcException(Blaze3RpcError.ERR_AUTHENTICATION_REQUIRED);
        // Only the caller's own list: ids count up from 1, so anyone could stop everyone's lists.
        lock (ListLock)
            if (Lists.TryGetValue(request.mListId, out var list) && ReferenceEquals(list.Player, player))
                Lists.Remove(request.mListId);
        return Task.FromResult(new NullStruct());
    }

    // A player who signs off: their game lists go.
    public static void PlayerLeft(ServerPlayer player)
    {
        lock (ListLock)
            foreach (var id in Lists.Values.Where(l => ReferenceEquals(l.Player, player)).Select(l => l.Id).ToList())
                Lists.Remove(id);
    }

    private static string ListRules(GetGameListRequest request) =>
        string.Join(",", (request.mListCriteria.mGenericRulePrefsList ?? new())
            .Where(r => r.mMinFitThresholdName == "OSDK_matchExact")
            .Select(r => r.mRuleName + "=" + string.Join("/", r.mDesiredValues ?? new())));

    // An open game a list takes: same protocol, joinable, and for every rule the list asks to
    // match exactly (OSDK_matchExact: the mode, a club's id, a room), the game has that value.
    // A lobby room's list (RoomId) takes every game one of the room's members is in, but an
    // invite-only one (Create Game Session's Private: not open to browsing), which only the
    // players invited to it see. roomMembers: the room's members' account ids, read once per
    // list (a room list's filter).
    private static bool Matches(GameList list, ServerGame game, HashSet<long>? roomMembers)
    {
        var data = game.ReplicatedGameData;
        // An observer's lists hold its ticket's game only, in any state (C4: the first entry is
        // the game it walks to).
        if (list.Player.Observer is { } ticket) return data.mGameId == ticket.GameId;
        if (list.RoomId != 0)
        {
            // A match made from this room stays on its list while it is played: its players left
            // the room when it started, so no member is in it, yet it can be watched and, with
            // open positions, joined (documentation/online/mid-match-join.md, "The lobby"). A match in progress is
            // never OpenToBrowsing; Spectatable goes by the lobby's settings (a private one is out).
            if (FromRoomInProgress(game, list.RoomId)) return true;
            if (!data.mGameSettings.HasFlag(GameSettings.OpenToBrowsing) &&
                !game.ServerPlayers.ContainsKey(list.Player.UserIdentification.mAccountId)) return false;
            var members = roomMembers ?? RoomMembers(list.RoomId);
            foreach (var id in game.ServerPlayers.Keys)
                if (members.Contains(id)) return true;
            return false;
        }
        // C8: a match in progress that takes spectators is listed too; joining it watches it.
        bool watchable = data.mGameState == GameState.IN_GAME && Observers.Spectatable(game, Program.ZamboniConfig, DateTimeOffset.UtcNow);
        if (!watchable && (data.mGameState != GameState.PRE_GAME && data.mGameState != GameState.INITIALIZING || !game.HasSpaceForPlayer()))
            return false;
        var request = list.Request;
        if (!string.IsNullOrEmpty(request.mGameProtocolVersionString) &&
            request.mGameProtocolVersionString != data.mGameProtocolVersionString) return false;
        foreach (var rule in request.mListCriteria.mGenericRulePrefsList ?? new())
        {
            if (rule.mMinFitThresholdName != "OSDK_matchExact" || rule.mDesiredValues is not { Count: > 0 }) continue;
            var have = Normal(rule.mRuleName, data.mGameAttribs?.GetValueOrDefault(rule.mRuleName) ?? "");
            if (!rule.mDesiredValues.Any(v => Normal(rule.mRuleName, v) == have)) return false;
        }
        return true;
    }

    // The players of each room's matches in progress (FromRoomInProgress), by room id
    // (RoomsComponent.RefreshPlaying lists them in the room).
    public static Dictionary<uint, List<ServerPlayer>> InProgressByRoom()
    {
        var byRoom = new Dictionary<uint, List<ServerPlayer>>();
        foreach (var game in ServerManager.GetServerGames().Values)
        {
            if (!uint.TryParse(game.ReplicatedGameData.mGameAttribs?.GetValueOrDefault("OSDK_roomId"), out var room) ||
                room == 0 || !FromRoomInProgress(game, room)) continue;
            if (!byRoom.TryGetValue(room, out var list)) byRoom[room] = list = new();
            list.AddRange(game.ServerPlayers.Values);
        }
        return byRoom;
    }

    // A match in progress made from the room (its OSDK_roomId), on a relay that takes spectators.
    private static bool FromRoomInProgress(ServerGame game, ulong roomId) =>
        game.ReplicatedGameData.mGameState == GameState.IN_GAME &&
        game.ReplicatedGameData.mGameAttribs?.GetValueOrDefault("OSDK_roomId") == roomId.ToString() &&
        Observers.Spectatable(game, Program.ZamboniConfig, DateTimeOffset.UtcNow);

    private static HashSet<long> RoomMembers(ulong roomId) =>
        RoomsComponent.PlayersOf(roomId).Select(p => p.UserIdentification.mAccountId).ToHashSet();

    private static IEnumerable<ServerGame> Matching(GameList list)
    {
        var members = list.RoomId != 0 && list.Player.Observer == null ? RoomMembers(list.RoomId) : null;
        return ServerManager.GetServerGames().Values.Where(g => Matches(list, g, members));
    }

    // cache: one pass's entries by game and fit score, shared by every list that shows the game.
    private static void SendList(GameList list, List<ServerGame> games, Dictionary<(ulong, uint), GameBrowserMatchData>? cache = null)
    {
        List<ulong> removed;
        lock (ListLock)
        {
            var now = games.Select(g => g.ReplicatedGameData.mGameId).ToHashSet();
            removed = list.Sent.Where(id => !now.Contains(id)).ToList();
            list.Sent = now;
        }
        NotifyGameListUpdateAsync(list.Player.BlazeServerConnection, new NotifyGameListUpdate
        {
            mIsFinalUpdate = 1,
            mListId = list.Id,
            mRemovedGameList = removed,
            mUpdatedGames = games.Select(g => BrowserData(g, list.Player, cache)).ToList()
        }, true);
    }

    public override Task<NullStruct> FinalizeGameCreationAsync(UpdateGameSessionRequest request, BlazeRpcContext context)
    {
        if (ObserverCaller(context) != null) return Task.FromResult(new NullStruct());
        var serverGame = ServerManager.GetServerGame(request.mGameId);
        if (serverGame == null) return Task.FromResult(new NullStruct());
        CheckHostOnly("FinalizeGameCreation", serverGame, context);

        var replicatedGameData = serverGame.ReplicatedGameData;
        replicatedGameData.mXnetNonce = request.mXnetNonce;
        replicatedGameData.mXnetSession = request.mXnetSession;
        Logger.Info($"game {request.mGameId:X8}: xbox session {Convert.ToHexString(request.mXnetSession ?? Array.Empty<byte>())}");

        serverGame.ReplicatedGameData = replicatedGameData;

        foreach (var serverPlayer in serverGame.Watchers())
            NotifyGameSessionUpdatedAsync(serverPlayer.BlazeServerConnection, new GameSessionUpdatedNotification
            {
                mGameId = request.mGameId,
                mXnetNonce = request.mXnetNonce,
                mXnetSession = request.mXnetSession
            });
        return Task.FromResult(new NullStruct());
    }

    public override Task<NullStruct> AdvanceGameStateAsync(AdvanceGameStateRequest request, BlazeRpcContext context)
    {
        if (ObserverCaller(context) != null) return Task.FromResult(new NullStruct());
        var serverGame = ServerManager.GetServerGame(request.mGameId);
        if (serverGame == null) return Task.FromResult(new NullStruct());
        CheckHostOnly("AdvanceGameState", serverGame, context);

        var replicatedGameData = serverGame.ReplicatedGameData;
        serverGame.NoteState(replicatedGameData.mGameState, request.mNewGameState);
        replicatedGameData.mGameState = request.mNewGameState;

        serverGame.ReplicatedGameData = replicatedGameData;
        if (request.mNewGameState == GameState.IN_GAME) serverGame.InGameSince ??= DateTime.UtcNow;
        else
        {
            serverGame.LastPlayedSeconds = serverGame.PlayedSeconds() ?? serverGame.LastPlayedSeconds;
            serverGame.InGameSince = null;
            serverGame.MatchStartedAt = null;
        }

        foreach (var serverPlayer in serverGame.Watchers())
        {
            NotifyGameStateChangeAsync(serverPlayer.BlazeServerConnection, new NotifyGameStateChange
            {
                mGameId = request.mGameId,
                mNewGameState = request.mNewGameState
            }, true);
        }
        // A game that started (or went back to its lobby) leaves (or rejoins) game browsers.
        UpdateGameLobbies();

        return Task.FromResult(new NullStruct());
    }


    public override Task<NullStruct> SetPlayerAttributesAsync(SetPlayerAttributesRequest request, BlazeRpcContext context)
    {
        if (ObserverCaller(context) is { } observer)
        {
            ObserverAttributes(observer, request);
            return Task.FromResult(new NullStruct());
        }
        var caller = SignedIn(context);
        var serverGame = ServerManager.GetServerGame(request.mGameId);
        if (serverGame == null) throw new BlazeRpcException(Blaze3RpcError.GAMEMANAGER_ERR_INVALID_GAME_ID);
        var (callerId, member, privileged) = Standing(serverGame, caller);
        if (Refused("SetPlayerAttributes", serverGame, BlazePolicy.PlayerAttributes(callerId, request.mPlayerId, member, privileged)))
            throw new BlazeRpcException(Blaze3RpcError.GAMEMANAGER_ERR_PERMISSION_DENIED);
        var serverGameReplicatedGamePlayer = serverGame.ReplicatedGamePlayers[request.mPlayerId];
        var attributes = RankedPlayerDisplay.PreserveAttribute(
            serverGameReplicatedGamePlayer.mPlayerAttribs, request.mPlayerAttributes);
        serverGameReplicatedGamePlayer.mPlayerAttribs = attributes;
        serverGame.ReplicatedGamePlayers[request.mPlayerId] = serverGameReplicatedGamePlayer;

        foreach (var participant in serverGame.Watchers())
            NotifyPlayerAttribChangeAsync(participant.BlazeServerConnection, new NotifyPlayerAttribChange
            {
                mGameId = serverGame.ReplicatedGameData.mGameId,
                mPlayerAttribs = attributes,
                mPlayerId = request.mPlayerId
            });

        return Task.FromResult(new NullStruct());
    }

    public override async Task<NullStruct> UpdateMeshConnectionAsync(UpdateMeshConnectionRequest request, BlazeRpcContext context)
    {
        var serverPlayer = SignedIn(context);
        if (serverPlayer.Observer != null)
        {
            ObserverMesh(serverPlayer, request);
            return new NullStruct();
        }
        var serverGame = ServerManager.GetServerGame(request.mGameId);
        if (serverGame == null) return new NullStruct();
        var (senderId, member, _) = Standing(serverGame, serverPlayer);

        foreach (var playerConnectionStatus in request.mMeshConnectionStatusList)
        {
            var target = playerConnectionStatus.mTargetPlayer == 123 ? serverPlayer.UserIdentification.mBlazeId : playerConnectionStatus.mTargetPlayer;
            if (Refused("UpdateMeshConnection", serverGame, BlazePolicy.MeshReport(senderId, target,
                    serverGame.ReplicatedGameData.mTopologyHostInfo.mPlayerId, member,
                    playerConnectionStatus.mPlayerNetConnectionStatus == PlayerNetConnectionStatus.DISCONNECTED)))
                continue;
            Logger.Info($"{serverPlayer?.UserIdentification.mName}: connection to " +
                        $"{ServerManager.GetServerPlayerByUserId(target)?.UserIdentification.mName ?? target.ToString()} " +
                        $"{playerConnectionStatus.mPlayerNetConnectionStatus} (game {request.mGameId})");
            // var target =  playerConnectionStatus.mTargetPlayer;

            switch (playerConnectionStatus.mPlayerNetConnectionStatus)
            {
                case PlayerNetConnectionStatus.CONNECTED:
                {
                    var statePacket = new NotifyGamePlayerStateChange
                    {
                        mGameId = request.mGameId,
                        mPlayerId = target,
                        mPlayerState = PlayerState.ACTIVE_CONNECTED
                    };
                    if (serverGame.ReplicatedGamePlayers.TryGetValue(target, out var realPlayer))
                    {
                        realPlayer.mPlayerState = PlayerState.ACTIVE_CONNECTED;
                        serverGame.ReplicatedGamePlayers[realPlayer.mPlayerId] = realPlayer;
                        serverGame.Watchers().ToList().ForEach(participant => NotifyGamePlayerStateChangeAsync(participant.BlazeServerConnection, statePacket));
                    }

                    var joinCompletedPacket = new NotifyPlayerJoinCompleted
                    {
                        mGameId = request.mGameId,
                        mPlayerId = target
                    };
                    serverGame.Watchers().ToList().ForEach(participant => NotifyPlayerJoinCompletedAsync(participant.BlazeServerConnection, joinCompletedPacket));
                    break;
                }
                case PlayerNetConnectionStatus.ESTABLISHING_CONNECTION:
                {
                    var statePacket = new NotifyGamePlayerStateChange
                    {
                        mGameId = request.mGameId,
                        mPlayerId = target,
                        mPlayerState = PlayerState.ACTIVE_CONNECTING
                    };
                    serverGame.Watchers().ToList().ForEach(participant => NotifyGamePlayerStateChangeAsync(participant.BlazeServerConnection, statePacket));
                    break;
                }
                case PlayerNetConnectionStatus.DISCONNECTED:
                {
                    // On a dedicated server a player's links all go through the server, so one
                    // player's failed link says nothing about the other player: removing that one
                    // dropped a lobby's host whenever a joiner failed to connect ("connection to
                    // your opponent lost" in side select). The dedicated server drops players that
                    // really go silent, and a closed Blaze connection removes its player; a player
                    // whose own link is down (its report about itself) is still removed.
                    if (serverGame.ZamboniTopology == ZamboniTopology.Dedicated &&
                        serverPlayer != null && target != serverPlayer.UserIdentification.mBlazeId)
                    {
                        Logger.Info($"game {request.mGameId}: ignored, a dedicated game's players are not linked to each other");
                        break;
                    }
                    var lost = ServerManager.GetServerPlayerByUserId(target);
                    if (lost != null) serverGame.RemoveGameParticipant(lost, PlayerRemovedReason.PLAYER_CONN_LOST);
                    break;
                }
                default:
                    Logger.Debug("Unknown player connection status: " + playerConnectionStatus.mPlayerNetConnectionStatus);
                    break;
            }
        }


        return new NullStruct();
    }


    public override async Task<NullStruct> RemovePlayerAsync(RemovePlayerRequest request, BlazeRpcContext context)
    {
        var sender = SignedIn(context);
        if (sender.Observer is { } ticket)
        {
            // It may only leave, and only it hears that it did.
            if (request.mPlayerId != sender.UserIdentification.mBlazeId) throw new BlazeRpcException(Blaze3RpcError.GAMEMANAGER_ERR_PERMISSION_DENIED);
            if (Observers.Leave(sender))
                NotifyPlayerRemovedAsync(sender.BlazeServerConnection, new NotifyPlayerRemoved
                {
                    mPlayerRemovedTitleContext = 0,
                    mGameId = ticket.GameId,
                    mPlayerId = request.mPlayerId,
                    mPlayerRemovedReason = request.mPlayerRemovedReason
                });
            return new NullStruct();
        }
        var serverGame = ServerManager.GetServerGame(request.mGameId);
        var target = ServerManager.GetServerPlayerByUserId(request.mPlayerId);

        if (serverGame == null)
        {
            NotifyPlayerRemovedAsync(sender.BlazeServerConnection, new NotifyPlayerRemoved
            {
                mPlayerRemovedTitleContext = 0,
                mGameId = request.mGameId,
                mPlayerId = request.mPlayerId,
                mPlayerRemovedReason = request.mPlayerRemovedReason
            });
            throw new BlazeRpcException(Blaze3RpcError.GAMEMANAGER_ERR_INVALID_GAME_ID);
        }
        var (senderId, member, privileged) = Standing(serverGame, sender);
        // Leaving a game the player is already out of (the server took it out first: a link
        // report, a new game): told so, as for a game that is gone, so its leave completes.
        if (!member && request.mPlayerId == senderId)
        {
            NotifyPlayerRemovedAsync(sender.BlazeServerConnection, new NotifyPlayerRemoved
            {
                mPlayerRemovedTitleContext = 0,
                mGameId = request.mGameId,
                mPlayerId = request.mPlayerId,
                mPlayerRemovedReason = request.mPlayerRemovedReason
            });
            return new NullStruct();
        }
        if (Refused("RemovePlayer", serverGame, BlazePolicy.RemovePlayer(senderId, request.mPlayerId, member, privileged)))
            throw new BlazeRpcException(Blaze3RpcError.GAMEMANAGER_ERR_PERMISSION_DENIED);

        // A player removed by someone else is not charged with leaving (ServerGame: no forfeit).
        serverGame.RemoveGameParticipant(target, request.mPlayerRemovedReason, kicked: request.mPlayerId != senderId);

        UpdateGameLobbies();
        return new NullStruct();
    }

    public override Task<NullStruct> UpdateGameSessionAsync(UpdateGameSessionRequest request, BlazeRpcContext context)
    {
        if (ObserverCaller(context) != null) return Task.FromResult(new NullStruct());
        var serverGame = ServerManager.GetServerGame(request.mGameId);
        if (serverGame == null) return Task.FromResult(new NullStruct());
        CheckHostOnly("UpdateGameSession", serverGame, context);

        var replicatedGameData = serverGame.ReplicatedGameData;
        replicatedGameData.mXnetNonce = request.mXnetNonce;
        replicatedGameData.mXnetSession = request.mXnetSession;

        serverGame.ReplicatedGameData = replicatedGameData;

        foreach (var serverPlayer in serverGame.Watchers())
            NotifyGameSessionUpdatedAsync(serverPlayer.BlazeServerConnection, new GameSessionUpdatedNotification
            {
                mGameId = request.mGameId,
                mXnetNonce = request.mXnetNonce,
                mXnetSession = request.mXnetSession
            });
        return Task.FromResult(new NullStruct());
    }


    public override Task<NullStruct> SetGameSettingsAsync(SetGameSettingsRequest request, BlazeRpcContext context)
    {
        if (ObserverCaller(context) != null) return Task.FromResult(new NullStruct());
        var serverGame = ServerManager.GetServerGame(request.mGameId);
        if (serverGame == null) return Task.FromResult(new NullStruct());
        CheckHostOnly("SetGameSettings", serverGame, context);

        var replicatedGameData = serverGame.ReplicatedGameData;
        request.mGameSettings = LobbyDropInSettings(replicatedGameData.mGameAttribs, request.mGameSettings);
        replicatedGameData.mGameSettings = request.mGameSettings;
        serverGame.NoteSettings(request.mGameSettings);

        serverGame.ReplicatedGameData = replicatedGameData;

        foreach (var serverPlayer in serverGame.Watchers())
            NotifyGameSettingsChangeAsync(serverPlayer.BlazeServerConnection, new NotifyGameSettingsChange
            {
                mGameSettings = serverPlayer.Observer != null
                    ? ServerGame.ObserverSettings(request.mGameSettings)
                    : request.mGameSettings,
                mGameId = request.mGameId
            });
        UpdateGameLobbies();
        return Task.FromResult(new NullStruct());
    }

    // C8: the player watches the match from its own game as an observer: '@'+gamertag in its own
    // setup, which alone carries its relay stream (RSOBS token, RSREL address, RSDLY delay, RSMODE).
    // The answers a refused seat gets, for the lobby's message: the match ended, the position was
    // taken first, or the player may not play there.
    public static Blaze3RpcError SeatRefusal(ClaimResult result) => result switch
    {
        ClaimResult.MatchOver => Blaze3RpcError.GAMEMANAGER_ERR_INVALID_GAME_STATE_ACTION,
        ClaimResult.Taken => Blaze3RpcError.GAMEMANAGER_ERR_SLOT_OCCUPIED,
        ClaimResult.AlreadyIn => Blaze3RpcError.GAMEMANAGER_ERR_ALREADY_GAME_MEMBER,
        ClaimResult.WrongClub => Blaze3RpcError.GAMEMANAGER_ERR_GAME_ENTRY_CRITERIA_FAILED,
        _ => Blaze3RpcError.GAMEMANAGER_ERR_JOIN_PLAYER_FAILED
    };

    private static JoinGameResponse JoinSeat(ServerGame game, ServerPlayer player, string asked, JoinGameRequest request)
    {
        var id = player.UserIdentification.mAccountId;
        if (!SeatId.TryParse(asked, out var seat)) throw new BlazeRpcException(Blaze3RpcError.GAMEMANAGER_ERR_JOIN_PLAYER_FAILED);
        if (ServerManager.GetServerGame(player) != null || player.Observer != null)
            throw new BlazeRpcException(Blaze3RpcError.GAMEMANAGER_ERR_ALREADY_GAME_MEMBER);
        if (request.mGameProtocolVersionString != game.ReplicatedGameData.mGameProtocolVersionString)
            throw new BlazeRpcException(Blaze3RpcError.GAMEMANAGER_ERR_GAME_PROTOCOL_VERSION_MISMATCH);
        // Checked again here, at the confirm: the list the player chose from may be seconds old.
        var result = ClaimSeat(game, player, seat, move: false);
        if (result != ClaimResult.Queued) throw new BlazeRpcException(SeatRefusal(result));
        try
        {
            // ClaimSeat has announced RSJOIN before the spectate answer, which carries it to the
            // joiner's copy.
            var answer = Spectate(game, player, seat);
            return answer;
        }
        catch
        {
            game.MidMatch.Leave(id);
            game.MidMatchFlow.Cancelled(game, id);
            throw;
        }
    }

    // The stream request is already a spectator; JoinSeat uses the same validation before it
    // builds that spectator's answer.
    public static ClaimResult ClaimSeat(ServerGame game, ServerPlayer player, SeatId seat, bool move)
    {
        var id = player.UserIdentification.mAccountId;
        var result = game.ReplicatedGameData.mGameState == GameState.IN_GAME && game.TakesMidMatchJoins()
            ? (move ? game.MidMatch.MoveClaim(id, seat, team => game.MayPlayFor(id, team))
                    : game.MidMatch.Claim(id, seat, team => game.MayPlayFor(id, team)))
            : ClaimResult.MatchOver;
        Logger.Info($"midmatch-join game={game.ReplicatedGameData.mGameId} player={player.UserIdentification.mName} seat={seat} outcome={result}");
        if (result == ClaimResult.Queued)
        {
            game.MidMatchFlow.Next(game);
            UpdateGameLobbies();
        }
        return result;
    }

    private static JoinGameResponse Spectate(ServerGame game, ServerPlayer player, SeatId? seat = null)
    {
        var config = Program.ZamboniConfig;
        var gameId = game.ReplicatedGameData.mGameId;
        ObserverTicket ticket;
        lock (Observers.MintLock)
        {
            if (Observers.Refusal(game, config.MaxObserversPerGame, config.ObserverAliasSlot, DateTimeOffset.UtcNow) != null)
                throw new BlazeRpcException(Blaze3RpcError.GAMEMANAGER_ERR_GAME_FULL);
            ticket = Observers.Mint(config.ObserverKey, gameId, DateTimeOffset.UtcNow, "@" + player.UserIdentification.mName, spectator: true);
        }
        game.ObserverRelay(out var relay);
        var delay = Observers.DelaySeconds;
        player.Observer = ticket;
        Observers.Sessions[player.BlazeServerConnection.ProtoFireConnection.ID] = player;
        try
        {
            var connection = new Dictionary<string, string>
            {
                ["RSOBS"] = ticket.Token,
                ["RSREL"] = $"{Util.GetUIntAsIPAddress(relay.mIp)}:{relay.mPort}",
                ["RSDLY"] = delay.ToString(),
                ["RSMODE"] = Observers.Mode(game)
            };
            // The position that is theirs at the next faceoff (src/online: the join's role).
            if (seat != null) connection["RSSEAT"] = seat.Value.ToString();
            // Who joins next (MidMatchFlow): a change pushed while this copy still joins is lost.
            if (game.ReplicatedGameData.mGameAttribs?.GetValueOrDefault("RSJOIN") is { Length: > 0 } join) connection["RSJOIN"] = join;
            game.AddObserver(player, config.ObserverAliasSlot, connection);
        }
        catch (BlazeRpcException)
        {
            player.Observer = null;
            Observers.Forget(player);
            throw;
        }
        Logger.Info($"{player.UserIdentification.mName}: spectating game {gameId} ({delay} s behind)");
        return new JoinGameResponse { mGameId = gameId, mJoinState = JoinState.JOINED_GAME };
    }

    // Observers (Observers.cs; observer-spec.md 4.4) change nothing about a game and are never
    // named to its players.
    private static ServerPlayer? ObserverCaller(BlazeRpcContext context) =>
        Observers.Sessions.TryGetValue(context.Connection.ID, out var observer) && observer.Observer != null ? observer : null;

    private static void RefuseObserver(ServerPlayer? caller)
    {
        if (caller?.Observer != null) throw new BlazeRpcException(Blaze3RpcError.GAMEMANAGER_ERR_PERMISSION_DENIED);
    }

    // Its own entry only, its side staying pinned; only it hears of the change.
    private static void ObserverAttributes(ServerPlayer observer, SetPlayerAttributesRequest request)
    {
        var id = observer.UserIdentification.mAccountId;
        var game = ServerManager.GetServerGame(observer.Observer!.GameId);
        if (game == null || request.mPlayerId != observer.UserIdentification.mBlazeId || !game.Observers.TryGetValue(id, out var own)) return;
        var attributes = new SortedDictionary<string, string>(request.mPlayerAttributes ?? new()) { ["_GI"] = "1" };
        own.Entry.mPlayerAttribs = attributes;
        game.Observers[id] = own;
        NotifyPlayerAttribChangeAsync(observer.BlazeServerConnection, new NotifyPlayerAttribChange
        {
            mGameId = game.ReplicatedGameData.mGameId,
            mPlayerAttribs = attributes,
            mPlayerId = request.mPlayerId
        });
    }

    // Its own connection (to itself, or to the game server 123) only: CONNECTED completes its
    // join, which only it hears; nothing it reports removes anyone.
    private static void ObserverMesh(ServerPlayer observer, UpdateMeshConnectionRequest request)
    {
        var self = observer.UserIdentification.mBlazeId;
        var game = ServerManager.GetServerGame(observer.Observer!.GameId);
        if (game == null || !game.Observers.TryGetValue(observer.UserIdentification.mAccountId, out var own)) return;
        foreach (var status in request.mMeshConnectionStatusList)
        {
            var target = status.mTargetPlayer == 123 ? self : status.mTargetPlayer;
            if (target != self || status.mPlayerNetConnectionStatus != PlayerNetConnectionStatus.CONNECTED) continue;
            own.Entry.mPlayerState = PlayerState.ACTIVE_CONNECTED;
            game.Observers[observer.UserIdentification.mAccountId] = own;
            var gameId = (uint)game.ReplicatedGameData.mGameId;
            NotifyGamePlayerStateChangeAsync(observer.BlazeServerConnection, new NotifyGamePlayerStateChange
            {
                mGameId = gameId, mPlayerId = self, mPlayerState = PlayerState.ACTIVE_CONNECTED
            });
            NotifyPlayerJoinCompletedAsync(observer.BlazeServerConnection, new NotifyPlayerJoinCompleted { mGameId = gameId, mPlayerId = self });
            // Joined mid-match: what the players heard after their lobby, in order, as it came
            // after the players' own joins completed: state changes, and players who left or
            // joined since. HYPOTHESIS: its game then walks setup and loads as theirs did, and
            // drops a departed player from its roster where a copy there from the start did.
            var ticket = observer.Observer!;
            List<ServerGame.GameEvent>? replay;
            lock (ticket) (replay, ticket.Replay) = (ticket.Replay, null);
            foreach (var e in replay ?? new())
                switch (e)
                {
                    case ServerGame.StateChanged s:
                        NotifyGameStateChangeAsync(observer.BlazeServerConnection, new NotifyGameStateChange { mGameId = gameId, mNewGameState = s.To }, true);
                        break;
                    case ServerGame.PlayerLeft l:
                        NotifyPlayerRemovedAsync(observer.BlazeServerConnection, new NotifyPlayerRemoved
                        {
                            mPlayerRemovedTitleContext = 0, mGameId = gameId, mPlayerId = l.PlayerId, mPlayerRemovedReason = l.Reason
                        }, true);
                        break;
                    // HYPOTHESIS: joining and its completion back to back stand for what the
                    // players heard over that player's connect.
                    case ServerGame.PlayerJoined j:
                        NotifyPlayerJoiningAsync(observer.BlazeServerConnection, new NotifyPlayerJoining { mGameId = gameId, mJoiningPlayer = j.Player }, true);
                        NotifyPlayerJoinCompletedAsync(observer.BlazeServerConnection, new NotifyPlayerJoinCompleted { mGameId = gameId, mPlayerId = j.Player.mPlayerId }, true);
                        break;
                }
        }
    }

    // The caller's account id, whether it is in the game, and whether it is the game's host or
    // one of its admins (a dedicated game's host is its game server, 123, which never calls).
    private static (long id, bool member, bool privileged) Standing(ServerGame game, ServerPlayer caller)
    {
        if (caller == null) return (0, false, false);
        var id = caller.UserIdentification.mAccountId;
        var data = game.ReplicatedGameData;
        return (id, game.ServerPlayers.ContainsKey(id),
            BlazePolicy.Privileged(id, data.mAdminPlayerList, data.mTopologyHostInfo.mPlayerId, data.mPlatformHostInfo.mPlayerId));
    }

    // Security fix 1: a call the rules refuse is logged, without names or addresses. One from
    // outside the game ("not-member") is always refused: the game only changes games its player is
    // in (a player already out of one is answered by RemovePlayer's own path), and Blaze refused
    // these too. One from a member who is not the host or an admin is refused only with
    // EnforceGameManagerRoles, until the logs show no legitimate caller trips those rules (which
    // member advances a dedicated lobby after its creator left, say).
    private static bool Refused(string rpc, ServerGame game, string reason)
    {
        if (reason == null) return false;
        var enforce = reason == "not-member" || Program.ZamboniConfig.EnforceGameManagerRoles;
        Logger.Warn($"gm-auth rpc={rpc} game={game.ReplicatedGameData.mGameId} reason={reason} action={(enforce ? "refused" : "logged")}");
        return enforce;
    }

    private static void CheckHostOnly(string rpc, ServerGame game, BlazeRpcContext context)
    {
        var (_, member, privileged) = Standing(game, SignedIn(context));
        if (Refused(rpc, game, BlazePolicy.HostOnly(member, privileged)))
            throw new BlazeRpcException(Blaze3RpcError.GAMEMANAGER_ERR_PERMISSION_DENIED);
    }

    // No call that changes a game comes legitimately from a connection that never signed in.
    private static ServerPlayer SignedIn(BlazeRpcContext context) =>
        ServerManager.GetServerPlayerByConnectionId(context.Connection.ID) ??
        throw new BlazeRpcException(Blaze3RpcError.ERR_AUTHENTICATION_REQUIRED);

    // A player is in one game at a time: making or joining another leaves the ones they are in, as
    // a new search does. Each call used to add a game (a dedicated one holds a relay port), and a
    // disconnect took the player out of only one.
    private static void LeaveCurrentGames(ServerPlayer player, ServerGame? except = null)
    {
        foreach (var game in ServerManager.GamesOf(player).Where(g => g != except).ToList())
            game.RemoveGameParticipant(player, PlayerRemovedReason.PLAYER_LEFT);
    }

    public override async Task<CreateGameResponse> CreateGameAsync(CreateGameRequest request, BlazeRpcContext context)
    {
        var host = ServerManager.RequirePlayer(context);
        RefuseObserver(host);
        Slots.RefuseNewGame(host.UserIdentification.mName, "createGame");
        LeagueGameRules(request.mGameAttribs);
        request.mGameSettings = LobbyDropInSettings(request.mGameAttribs, request.mGameSettings);
        LogCreate("createGame", host, request);
        if (host != null) LeaveCurrentGames(host);
        Enum.TryParse(Program.ZamboniConfig.ZamboniTopology, out ZamboniTopology zamboniTopology);
        if (request.mGameAttribs != null && request.mGameAttribs.TryGetValue("OSDK_gameMode", out var mode) &&
            OnGameServer(mode))
            zamboniTopology = ZamboniTopology.Dedicated;
        var serverGame = await ServerGame.CreateAsync(host, request, zamboniTopology);

        await serverGame.AddGameParticipant(host, ServerGame.CreatedReason());

        UpdateGameLobbies();
        return new CreateGameResponse
        {
            mGameId = serverGame.ReplicatedGameData.mGameId
        };
    }

    // A Team Play session made in the EASHL lobby with OTP Club Rules on (mode 3, ClubRules
    // "1") is the lobby's drop-in, so it plays as EASHL's Drop-In did. Drop-In searches were
    // ranked, and the game only runs the drop-in game setup for a ranked game with club rules
    // (nhlsideselectscreen: mIsOTPRankedGames = IsClubRulesEnabled() && gameRanked; the
    // session and arbitrator are then NHLRankedOTPSession / NHLRankedOTPArbitrator): once a
    // team's players are ready its captain readies the team, and the game moves on when both
    // captains have. Unranked, it moved on as soon as every player was ready. Nothing here
    // rates Team Play (ResultForwarder.IsRanked is head-to-head only).
    // A GM Connected league game (MudCompetitionId: the league's id) plays as the game makes it:
    // Online Team Play with OTP Club Rules off, so each side is the league team's own players,
    // and standard penalties. GM Connected makes its session from Team Play's settings without
    // showing them, so it got the defaults RinkSide gives a Create Game Session
    // (online/client/lobby/session_settings.cpp: Club Rules on, Ejections off): every copy then played
    // the GMs' EASHL pros as a lobby drop-in, and the copies split at the first faceoff (prod
    // game 3917, league 69, 2026-11-17).
    private static void LeagueGameRules(IDictionary<string, string>? attribs)
    {
        if (attribs == null || !attribs.TryGetValue("MudCompetitionId", out var league) ||
            league is "" or "0" || !attribs.TryGetValue("OSDK_gameMode", out var mode) || mode != "3")
            return;
        if (attribs.TryGetValue("ClubRules", out var rules) && rules == "1") attribs["ClubRules"] = "0";
        if (attribs.TryGetValue("Ejections", out var ejections) && ejections == "0") attribs["Ejections"] = "1";
    }

    private static GameSettings LobbyDropInSettings(IDictionary<string, string>? attribs, GameSettings settings) =>
        attribs != null && attribs.TryGetValue("OSDK_gameMode", out var mode) && mode == "3" &&
        attribs.TryGetValue("ClubRules", out var rules) && rules == "1" &&
        (!attribs.TryGetValue("ClubIDPractice", out var practice) || practice is "" or "0")
            ? settings | GameSettings.Ranked
            : settings;

    // EASHL 3 on 3 (online/client/match/three_on_three.cpp): a lobby Team Play session with OTP Club Rules on
    // and Skaters "3" has three skaters and a goalie a side, so at most 8 players (ServerGame.PlayerCapacity:
    // joins past 8 are refused as a full game's; cutting the session's slots instead crashed the host's
    // game when the next player joined). An EASHL club game (mode 5) with Skaters "3" is one too.
    public const int ThreeOnThreePlayers = 8;

    public static bool IsArcadeDropIn(IDictionary<string, string>? attribs) =>
        attribs != null && attribs.TryGetValue("OSDK_gameMode", out var mode) && mode == "3" &&
        attribs.TryGetValue("ClubRules", out var rules) && rules == "1" &&
        attribs.TryGetValue("Skaters", out var skaters) && skaters == "33" &&
        (!attribs.TryGetValue("ClubIDPractice", out var practice) || practice is "" or "0");

    public static bool IsThreeOnThree(IDictionary<string, string>? attribs) =>
        IsArcadeDropIn(attribs) ||
        attribs != null && attribs.TryGetValue("OSDK_gameMode", out var mode) &&
        (mode == "5" || (mode == "3" && attribs.TryGetValue("ClubRules", out var rules) && rules == "1")) &&
        attribs.TryGetValue("Skaters", out var skaters) && skaters == "3";

    private static void LogCreate(string rpc, ServerPlayer? host, CreateGameRequest request)
    {
        Logger.Info($"{host?.UserIdentification.mName}: {rpc} (topology {request.mNetworkTopology}, " +
                    $"slots {string.Join("/", request.mSlotCapacities ?? new())}, settings {request.mGameSettings}, " +
                    $"attribs {string.Join(",", (request.mGameAttribs ?? new()).Select(a => a.Key + "=" + a.Value))})");
    }

    // Every open list hears of the games that now match it and of those that no longer do.
    // Calls within LobbyPassDelayMs share one pass (a join, a room change and a state change
    // often come together), so a list may update up to that much later than the change.
    public const int LobbyPassDelayMs = 100;
    private static int _lobbyPassPending;

    public static void UpdateGameLobbies()
    {
        if (Interlocked.Exchange(ref _lobbyPassPending, 1) == 1) return;
        _ = Task.Delay(LobbyPassDelayMs).ContinueWith(_ =>
        {
            // Cleared first: a change during the pass gets a pass of its own after it.
            Volatile.Write(ref _lobbyPassPending, 0);
            try { UpdateGameLobbiesNow(); }
            catch (Exception e) { Logger.Warn($"game lists: {e.Message}"); }
        });
    }

    private static void UpdateGameLobbiesNow()
    {
        var cache = new Dictionary<(ulong, uint), GameBrowserMatchData>();
        List<GameList> lists;
        lock (ListLock)
        {
            foreach (var gone in Lists.Values.Where(l => !ServerManager.IsConnected(l.Player)).ToList())
                Lists.Remove(gone.Id);
            lists = Lists.Values.ToList();
        }
        foreach (var list in lists)
        {
            try { SendList(list, list.RoomId != 0 ? Matching(list).ToList() : Matching(list).Take(Math.Max(1, (int)list.Request.mListCapacity)).ToList(), cache); }
            catch (Exception e) { Logger.Warn($"game list {list.Id}: {e.Message}"); }
        }
        // A room's matches in progress: their players listed in the room (RoomsComponent).
        try { RoomsComponent.RefreshPlaying(); }
        catch (Exception e) { Logger.Warn($"rooms' matches in progress: {e.Message}"); }
        // The open positions and held claims inside each match too (MidMatchFlow.PushSeats);
        // only changed values are sent.
        foreach (var game in ServerManager.GetServerGames().Values)
        {
            try { MidMatchFlow.PushSeats(game); }
            catch (Exception e) { Logger.Warn($"game {game.ReplicatedGameData.mGameId} seats: {e.Message}"); }
        }
    }

    // C9: a match in progress that takes spectators is marked for the game's menus: RSLIVE "1",
    // RSMODE, RSWCH (team names: Blaze has none to give). A Team Play game (mode 3 or 5) gets "band",
    // "Arcade", "3v3" or "5v5": a lobby room shows it beside the controller icon of a member in that game
    // (tools/content/ui_patch.py ROOM; "band" because the room script can only name strings it already has).
    private static SortedDictionary<string, string>? ListedAttributes(ServerGame game)
    {
        var attributes = game.ReplicatedGameData.mGameAttribs;
        var mode = attributes?.GetValueOrDefault("OSDK_gameMode");
        var teamPlay = mode is "3" or "5";
        var addLabel = teamPlay && attributes?.ContainsKey("band") != true;
        var spectator = game.ReplicatedGameData.mGameState == GameState.IN_GAME &&
            Observers.Spectatable(game, Program.ZamboniConfig, DateTimeOffset.UtcNow);
        if (!addLabel && !spectator) return attributes;

        var listed = new SortedDictionary<string, string>(attributes ?? new());
        if (addLabel)
            listed["band"] = IsArcadeDropIn(attributes) ? "Arcade" : attributes?.GetValueOrDefault("Skaters") == "3" ? "3v3" : "5v5";
        if (spectator)
        {
            listed["RSLIVE"] = "1";
            listed["RSMODE"] = Observers.Mode(game);
            listed["RSWCH"] = game.Observers.Count.ToString();
        }
        // A match that takes joins (RSMID "1") shows how many positions are open now (RSNOPEN; "0":
        // full, it can only be watched) and which (RSOPEN, "H:LW,A:G"; MidMatch.cs). The game
        // browser's row reads "Mid-Game" with them (spectate_ui_assets.inc WithLiveGames).
        // (Not before the game's first lineup reached the server: nothing is known to be open yet.)
        if (spectator && game.TakesMidMatchJoins() && game.MidMatch.LineupKnown)
        {
            var vacant = game.MidMatch.Vacant();
            listed["RSMID"] = "1";
            listed["RSNOPEN"] = game.MidMatch.OpenCount().ToString();
            if (vacant.Count > 0) listed["RSOPEN"] = string.Join(",", vacant);
        }
        return listed;
    }

    private static bool Watchable(ServerGame game) =>
        game.ReplicatedGameData.mGameState == GameState.IN_GAME &&
        Observers.Spectatable(game, Program.ZamboniConfig, DateTimeOffset.UtcNow);

    private static GameBrowserMatchData BrowserData(ServerGame serverGame, ServerPlayer searcher,
                                                    Dictionary<(ulong, uint), GameBrowserMatchData>? cache)
    {
        uint fit = (uint)(serverGame.ReplicatedGameData.mPingSiteAlias == searcher.ExtendedData.mBestPingSiteAlias ? 10 : 1);
        var key = (serverGame.ReplicatedGameData.mGameId, fit);
        if (cache != null && cache.TryGetValue(key, out var built)) return built;
        built = BuildBrowserData(serverGame, fit);
        if (cache != null) cache[key] = built;
        return built;
    }

    private static GameBrowserMatchData BuildBrowserData(ServerGame serverGame, uint fit)
    {
        var participants = new List<GameBrowserPlayerData>();
        foreach (var gamePlayer in serverGame.ReplicatedGamePlayers.Values)
            participants.Add(new GameBrowserPlayerData
            {
                mAccountLocale = gamePlayer.mAccountLocale,
                mExternalId = gamePlayer.mExternalId,
                mPlayerAttribs = gamePlayer.mPlayerAttribs,
                mPlayerId = gamePlayer.mPlayerId,
                mPlayerName = gamePlayer.mPlayerName,
                mPlayerState = gamePlayer.mPlayerState,
                mTeamIndex = gamePlayer.mTeamIndex
            });

        return new GameBrowserMatchData
        {
            mFitScore = fit,
            mGameData = new GameBrowserGameData
            {
                mAdminPlayerList = serverGame.ReplicatedGameData.mAdminPlayerList,
                mEntryCriteriaMap = serverGame.ReplicatedGameData.mEntryCriteriaMap,
                mGameAttribs = ListedAttributes(serverGame),
                mGameId = serverGame.ReplicatedGameData.mGameId,
                mGameName = serverGame.ReplicatedGameData.mGameName,
                mGameProtocolVersionString = serverGame.ReplicatedGameData.mGameProtocolVersionString,
                mGameRoster = participants,
                // A match in progress closes itself to browsing and joining; listed for watching
                // or a mid-match join, it shows its lobby's settings (the room screen's Join Game
                // Session refused it as "no longer available" before asking Blaze).
                mGameSettings = Watchable(serverGame) ? serverGame.LobbySettings : serverGame.ReplicatedGameData.mGameSettings,
                mGameState = serverGame.ReplicatedGameData.mGameState,
                mHostId = serverGame.ReplicatedGameData.mPlatformHostInfo.mPlayerId,
                mHostNetworkAddressList = serverGame.ReplicatedGameData.mHostNetworkAddressList,
                mNetworkTopology = serverGame.ReplicatedGameData.mNetworkTopology,
                mPersistedGameId = serverGame.ReplicatedGameData.mPersistedGameId,
                mPingSiteAlias = serverGame.ReplicatedGameData.mPingSiteAlias,
                mPlayerCounts = new List<ushort>
                {
                    (ushort)serverGame.ReplicatedGamePlayers.Count
                },
                mPresenceMode = serverGame.ReplicatedGameData.mPresenceMode,
                mQueueCapacity = serverGame.ReplicatedGameData.mQueueCapacity,
                mQueueCount = serverGame.ReplicatedGameData.mQueueCapacity,
                mSlotCapacities = serverGame.ReplicatedGameData.mSlotCapacities,
                mVoipTopology = VoipTopology.VOIP_DISABLED
            }
        };
    }
}
