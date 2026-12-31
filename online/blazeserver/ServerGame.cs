using System.Collections.Concurrent;
using System.Text;
using Blaze3SDK;
using Blaze3SDK.Blaze;
using Blaze3SDK.Blaze.GameManager;
using Blaze3SDK.Components;
using BlazeCommon;
using NLog;
using Zamboni3.Components.Blaze;
using ZProtocol;

namespace Zamboni3;

public class ServerGame
{
    private static readonly Logger Logger = LogManager.GetCurrentClassLogger();
    public ConcurrentDictionary<long, ServerPlayer> ServerPlayers { get; } = new();
    public ReplicatedGameData ReplicatedGameData { get; set; }
    public ConcurrentDictionary<long, ReplicatedGamePlayer> ReplicatedGamePlayers { get; set; } = new();
    // Observers (Observers.cs) by account id, with the entry their own setup named them by. Never
    // players: no slot, head count, relay slot, report, stats or session game list.
    public ConcurrentDictionary<long, (ServerPlayer Player, ReplicatedGamePlayer Entry)> Observers { get; } = new();

    // Who hears about the game and its players: the players and the observers. (Game chat and
    // everything about an observer goes to players only, or to that observer only.)
    public IEnumerable<ServerPlayer> Watchers() => ServerPlayers.Values.Concat(Observers.Values.Select(o => o.Player));

    // The settings an observer is told: always open. The host closes the game (settings 0) to go
    // to lineups, and the game framework leaves a game it finds locked when its local player's
    // join comes through (_OnPreGameEvent LOCAL_PLAYER_JOINED, framework.big), which for an
    // observer can be after that.
    public static GameSettings ObserverSettings(GameSettings settings) =>
        settings | GameSettings.OpenToBrowsing | GameSettings.OpenToMatchmaking | GameSettings.OpenToInvites |
        GameSettings.OpenToJoinByPlayer;

    // What the members heard about the game after their setup, oldest first: state changes
    // (AdvanceGameState) and players joining and leaving. An observer joining mid-match is set up
    // as the game was when it last left its lobby, with that roster, then hears every event since
    // in order, as a copy there from the start did (AddObserver, GameManager.ObserverMesh). The
    // relay replays every round from the first, so its roster then lines up with the inputs.
    public abstract record GameEvent;
    // Roster: the players when the game left its lobby (set on that change only).
    public sealed record StateChanged(GameState From, GameState To, List<ReplicatedGamePlayer>? Roster = null) : GameEvent;
    public sealed record PlayerJoined(ReplicatedGamePlayer Player) : GameEvent;
    public sealed record PlayerLeft(long PlayerId, PlayerRemovedReason Reason) : GameEvent;
    // Bounded: only the events since the match began are ever replayed, so leaving the lobby
    // starts the log afresh, and at most MaxEvents are kept.
    private readonly List<GameEvent> _events = new();
    private const int MaxEvents = 256;

    private static bool Lobby(GameState s) => s is GameState.INITIALIZING or GameState.PRE_GAME;

    public void NoteState(GameState from, GameState to)
    {
        bool start = Lobby(from) && !Lobby(to);
        var roster = start ? ReplicatedGamePlayers.Values.ToList() : null;
        lock (_events)
        {
            if (start) _events.Clear();
            Add(new StateChanged(from, to, roster));
        }
        var id = ReplicatedGameData.mGameId;
        // Each match its own record: a game that plays again starts afresh.
        if (to == GameState.IN_GAME && from != GameState.IN_GAME)
        {
            MidMatch = new MidMatch(GameManager.IsThreeOnThree(ReplicatedGameData.mGameAttribs));
            MidMatchFlow = new MidMatchFlow();
            if (TakesMidMatchJoins()) MidMatch.Begin(ServerPlayers.Keys.ToList());
        }
        else if (from == GameState.IN_GAME && to != GameState.IN_GAME) EndMatch();
        if (to == GameState.IN_GAME && ObserverRelay(out _)) Zamboni3.Observers.InPlay[id] = this;
        else Zamboni3.Observers.InPlay.TryRemove(id, out _);
    }

    // Joining the match in progress (MidMatch.cs): an EASHL game on a relay with an input stream.
    public MidMatch MidMatch { get; private set; } = new();
    // Its joins' way to the copies and the relay (MidMatchFlow.cs).
    public MidMatchFlow MidMatchFlow { get; private set; } = new();

    // Only position-locked games (OTP Club Rules on, 5 on 5 or 3 on 3): the hand-over gives the
    // joiner a lineup entry and its position's skater (online/client/spectating/midjoin.cpp Give). 3 on 3 has
    // its own seats (MidMatch.ThreeOnThree). Club Rules off has no locked positions.
    public bool TakesMidMatchJoins() =>
        Program.ZamboniConfig is { ObserverKey.Length: > 0 } && (Program.ZamboniConfig.MidMatchJoins || TestSeat != null) &&
        (IsPositionLocked(ReplicatedGameData.mGameAttribs) || TestSeat != null) && ObserverRelay(out _);

    public static bool IsPositionLocked(IDictionary<string, string>? attribs) =>
        attribs != null && attribs.TryGetValue("ClubRules", out var rules) && rules == "1";

    // RINKSIDE_TEST_SEAT=<gamertag>:<position> (rigs, e.g. "Player3:H:RW"): mid-match joins on in any
    // relay mode, and that player's Watch asks for the position (GameManager.JoinGame).
    public static readonly (string Name, string Seat)? TestSeat =
        Environment.GetEnvironmentVariable("RINKSIDE_TEST_SEAT")?.Split(':', 2) is [{ Length: > 0 } name, { Length: > 0 } seat]
            ? (name, seat) : null;

    // The match is over (it left IN_GAME, or the game is gone): waiting joins are cancelled and
    // each player's part is stored, once (MidMatchResults).
    private void EndMatch()
    {
        var waiting = MidMatch.End();
        if (waiting.Count > 0)
            Logger.Info($"game {ReplicatedGameData.mGameId}: the match ended with {waiting.Count} joins waiting; cancelled");
        if (MidMatch.TrySettle(out var outcomes)) MidMatchResults.Save(ReplicatedGameData.mGameId, outcomes);
    }

    // A club game: only a member of the club that plays for the team may take a seat on it.
    public bool MayPlayFor(long player, byte team)
    {
        if (ReplicatedGameData.mGameAttribs?.GetValueOrDefault("OSDK_gameMode") != "5") return true;
        var club = Clubs.MemberOf(player)?.ClubId;
        return club != null && MidMatch.PlayersOf(team).Any(p => Clubs.MemberOf(p)?.ClubId == club);
    }

    private void Note(GameEvent e)
    {
        lock (_events) Add(e);
    }

    // Under lock (_events).
    private void Add(GameEvent e)
    {
        if (_events.Count >= MaxEvents) _events.RemoveAt(0);
        _events.Add(e);
    }

    // Minted copies' names not signed in yet, with when they were minted (Observers.Taken).
    public ConcurrentDictionary<string, DateTimeOffset> PendingObservers { get; } = new();

    // A relay with an input stream (a dedicated game server): only its games take observers. A
    // relayed game's relay only forwards packets.
    public bool ObserverRelay(out IpAddress relay)
    {
        relay = Instance ?? default;
        return ZamboniTopology == ZamboniTopology.Dedicated && Instance != null;
    }

    // The game index an observer gets: the last slot, or with the alias (A2-12) 12, which no
    // player can have.
    public byte ObserverSlot(bool alias) => alias ? (byte)12 : (byte)(ReplicatedGameData.mSlotCapacities.Sum(x => x) - 1);

    // Slots players may take: never one an observer is in (C7).
    private HashSet<byte> ObserverSlots() => Observers.Values.Select(o => o.Entry.mSlotId).ToHashSet();
    public ZamboniTopology ZamboniTopology { get; private set; }
    // The game server instance (ZamboniGameServerProvider) of a relayed / dedicated game.
    public IpAddress? Instance { get; private set; }

    // The Xbox client reaches a dedicated server as an XLSP server: the site it found with
    // XTitleServerCreateEnumerator (online/client/network/xnet.cpp names the Blaze server's site "gos-core") and
    // the service id DirtySock passes to XNetServerToInAddr. It ignores a plain IP address.
    private const string XlspSite = "gos-core";
    private const uint XlspServiceId = 1161889797;

    // When the game last entered IN_GAME (null outside play): a player leaving
    // during play is reported as a forfeit (ResultForwarder.Forfeit).
    public DateTime? InGameSince { get; set; }
    // When play began on the game's dedicated server: the puck dropped after loading and the
    // intro (GameServerProvider.PlayStarted). IN_GAME comes as the games start loading.
    public DateTime? MatchStartedAt { get; set; }
    // PlayedSeconds when the match last left IN_GAME: a player quitting from the pause menu
    // ends it (post-game, both games report the quitter QUIT) before they leave the game.
    public double? LastPlayedSeconds { get; set; }

    // Real seconds of play so far (forfeits: leaving early voids a ranked match). On a
    // dedicated server run by this Blaze server or a node they count from the puck drop (0 while the
    // games load and play the intro). A peer-hosted game, which no server watches, counts
    // from IN_GAME less PeerLoadAndIntroSeconds.
    public double? PlayedSeconds()
    {
        if (InGameSince is not DateTime inGame) return null;
        if (ZamboniTopology == ZamboniTopology.Dedicated &&
            (Program.ZamboniConfig.StartLocalGameServerProvider || Program.ZamboniConfig.ProviderLink == ProviderLinkMode.NodeLink))
            return MatchStartedAt is DateTime started ? (DateTime.UtcNow - started).TotalSeconds : 0;
        return Math.Max(0, (DateTime.UtcNow - inGame).TotalSeconds - PeerLoadAndIntroSeconds);
    }

    // From IN_GAME to the puck drop of a peer-hosted Versus game: loading and the intro
    // (measured 47 s on the 2-copy rig: 10 s loading, 37 s intro; skipping the intro is quicker).
    public const double PeerLoadAndIntroSeconds = 45;
    // Made by matchmaking (not a hosted or invited game): HUT Online Seasons' games.
    public bool Matchmade { get; private set; }
    // Made peer hosted, not for want of a game server instance (CreateAsync).
    public bool AskedPeer { get; private set; }
    private int _topologyReported;

    public static async Task<ServerGame> CreateAsync(ServerPlayer creator, CreateGameRequest request, ZamboniTopology zamboniTopology)
    {
        var game = new ServerGame(creator, request, zamboniTopology);
        game.AskedPeer = zamboniTopology == ZamboniTopology.PeerHosted;
        if (game.AskedPeer) return game;

        var reserveResponse = await GameServerCommunicator.Link.ReserveInstance(creator, new ReserveInstanceCommand(new ReserveRequest(game.ReplicatedGameData.mGameId, Guid.Parse(game.ReplicatedGameData.mUUID), zamboniTopology, request.mGameProtocolVersionString, request.mSlotCapacities[0] + request.mSlotCapacities[1], Program.ZamboniConfig.CoreServerZProtocolPort)));

        var updated = game.ReplicatedGameData;
        if (reserveResponse is not null)
        {
            game.Instance = new IpAddress
            {
                mIp = Util.GetIPAddressAsUInt(reserveResponse.GameInstanceInfo.Host),
                mPort = reserveResponse.GameInstanceInfo.Port
            };
            updated.mHostNetworkAddressList = new List<NetworkAddress>
            {
                zamboniTopology == ZamboniTopology.Dedicated
                    ? new NetworkAddress
                    {
                        XboxServerAddress = new XboxServerAddress
                        {
                            mPort = reserveResponse.GameInstanceInfo.Port,
                            mSid = XlspServiceId,
                            mSiteName = XlspSite
                        }
                    }
                    : new NetworkAddress { IpAddress = game.Instance }
            };

            if (zamboniTopology == ZamboniTopology.Dedicated)
            {
                updated.mAdminPlayerList = new List<long>
                {
                    123, creator.UserIdentification.mBlazeId
                };
                updated.mTopologyHostInfo = new HostInfo
                {
                    mPlayerId = 123,
                    mSlotId = Byte.MaxValue
                };
                updated.mTopologyHostSessionId = 123;
                updated.mGameState = GameState.PRE_GAME;
                // Players' games send faceoff checkpoints to the relay's observer port
                // (documentation/online/spectating-live-join.md section 4); spectators get RSREL with their token.
                updated.mGameAttribs = new SortedDictionary<string, string>(updated.mGameAttribs ?? new())
                {
                    ["RSREL"] = $"{reserveResponse.GameInstanceInfo.Host}:{reserveResponse.GameInstanceInfo.Port}"
                };
            }
        }
        else
        {
            // No game server: the creator hosts. The data was made for the asked topology, so its
            // topology, host slot and host address are made over: left as dedicated, the creator
            // waited for a server that never came (Play a Friend stuck before team select).
            Logger.Warn($"game {game.ReplicatedGameData.mGameId}: no game server instance, peer hosted by {creator.UserIdentification.mName}");
            game.ZamboniTopology = ZamboniTopology.PeerHosted;
            updated.mNetworkTopology = ToBlazeNetworkTopology(ZamboniTopology.PeerHosted);
            updated.mHostNetworkAddressList = creator.ExtendedData.mAddress != null
                ? new List<NetworkAddress> { creator.ExtendedData.mAddress }
                : new List<NetworkAddress>();
            updated.mTopologyHostInfo = new HostInfo
            {
                mPlayerId = creator.UserIdentification.mAccountId,
                mSlotId = HostSlot(ZamboniTopology.PeerHosted)
            };
        }

        game.ReplicatedGameData = updated;
        return game;
    }

    public static async Task<ServerGame> CreateAsync(ServerPlayer creator, StartMatchmakingRequest request, ZamboniTopology zamboniTopology)
    {
        var game = await CreateMatchmadeAsync(creator, request, zamboniTopology);
        game.Matchmade = true;
        return game;
    }

    private static async Task<ServerGame> CreateMatchmadeAsync(ServerPlayer creator, StartMatchmakingRequest request, ZamboniTopology zamboniTopology)
    {
        var attribs = ToStringDictionary(request.mCriteriaData);
        // The size the search asks for: 2 for Versus, up to 12 for Online Team Play
        // and EASHL Drop-In (more searchers join it as an open game).
        var slots = Math.Max((ushort)2, request.mCriteriaData.mGameSizeRulePrefs.mMaxPlayerCapacity);
        if (attribs.GetValueOrDefault("OSDK_gameMode") == "5")
        {
            if (GameManager.IsClubThreeOnThree(request))
            {
                // As a 3 on 3 lobby session has: 8 players. Its periods are a 5 on 5 club game's.
                slots = Math.Min(slots, (ushort)GameManager.ThreeOnThreePlayers);
            }
            else if (attribs.ContainsKey("Skaters")) attribs["Skaters"] = "5"; // "abstain" too
        }
        return await CreateAsync(creator, new CreateGameRequest
        {
            mEntryCriteriaMap = request.mEntryCriteriaMap,
            mGameAttribs = attribs,
            mGameEntryType = request.mGameEntryType,
            mGameProtocolVersionString = request.mGameProtocolVersionString,
            mGameSettings = request.mGameSettings,
            mHostNetworkAddressList = new List<NetworkAddress>(),
            mIgnoreEntryCriteriaWithInvite = request.mIgnoreEntryCriteriaWithInvite,
            mJoiningSlotType = SlotType.SLOT_PUBLIC,
            mMaxPlayerCapacity = request.mMaxPlayerCapacity,
            mMeshAttribs = new SortedDictionary<string, string>(),
            mNetworkTopology = ToBlazeNetworkTopology(zamboniTopology),
            mPresenceMode = PresenceMode.PRESENCE_MODE_STANDARD,
            mQueueCapacity = 0,
            mSlotCapacities = new List<ushort> { 0, slots },
            mVoipNetwork = VoipTopology.VOIP_DISABLED
        }, zamboniTopology);
    }


    private static GameNetworkTopology ToBlazeNetworkTopology(ZamboniTopology zamboniTopology)
    {
        switch (zamboniTopology)
        {
            case ZamboniTopology.PeerHosted:
            case ZamboniTopology.Relayed:
                return GameNetworkTopology.CLIENT_SERVER_PEER_HOSTED;
            case ZamboniTopology.Dedicated:
                return GameNetworkTopology.CLIENT_SERVER_DEDICATED;
            default:
                throw new ArgumentOutOfRangeException(nameof(zamboniTopology), zamboniTopology, null);
        }
    }

    private static byte HostSlot(ZamboniTopology topology) => topology == ZamboniTopology.PeerHosted ? (byte)0 : (byte)1;

    private ServerGame(ServerPlayer host, CreateGameRequest request, ZamboniTopology zamboniTopology)
    {
        var gameId = Program.Database.GetNextGameId();

        ReplicatedGameData = new ReplicatedGameData
        {
            mAdminPlayerList = new List<long>
            {
                host.UserIdentification.mAccountId
            },
            mEntryCriteriaMap = request.mEntryCriteriaMap,
            mGameAttribs = WithRuleValues(request.mGameAttribs),
            mGameId = gameId,
            mGameName = "game" + gameId,
            mGameProtocolVersionHash = GetGameProtocolVersionHash(request.mGameProtocolVersionString),
            mGameProtocolVersionString = request.mGameProtocolVersionString,
            mGameReportingId = gameId,
            mGameSettings = request.mGameSettings,
            mGameState = GameState.INITIALIZING,
            mGameTypeName = request.mGameTypeName,
            // Peer hosted: clients connect to the host's own address.
            mHostNetworkAddressList = zamboniTopology == ZamboniTopology.PeerHosted && host.ExtendedData.mAddress != null
                ? new List<NetworkAddress> { host.ExtendedData.mAddress }
                : new List<NetworkAddress>(),
            mIgnoreEntryCriteriaWithInvite = request.mIgnoreEntryCriteriaWithInvite,
            mMaxPlayerCapacity = (ushort)(request.mSlotCapacities[0] + request.mSlotCapacities[1]),
            mMeshAttribs = request.mMeshAttribs,
            mNetworkQosData = host.ExtendedData.mQosData,
            mNetworkTopology = ToBlazeNetworkTopology(zamboniTopology),
            mPingSiteAlias = host.ExtendedData.mBestPingSiteAlias,
            // The host joins first, so it sits in slot 0; clients pick the host
            // by this slot, and slot 1 made the joiner act as host. A dedicated
            // game's creator waits for its own slot here before it connects.
            mPlatformHostInfo = new HostInfo
            {
                mPlayerId = host.UserIdentification.mBlazeId,
                mSlotId = 0
            },
            mPresenceMode = request.mPresenceMode,
            mQueueCapacity = 3,
            mServerNotResetable = request.mServerNotResetable,
            mSharedSeed = (uint)gameId,
            mSlotCapacities = request.mSlotCapacities,
            mTeamCapacity = default,
            mTeamIds = request.mTeamIds,
            mTopologyHostInfo = new HostInfo
            {
                mPlayerId = host.UserIdentification.mAccountId,
                mSlotId = HostSlot(zamboniTopology)
            },
            mTopologyHostSessionId = (ulong)host.UserIdentification.mAccountId,
            mUUID = Guid.NewGuid().ToString(),
            mVoipNetwork = VoipTopology.VOIP_DISABLED,
            mXnetNonce = new byte[]
            {
            },
            mXnetSession = new byte[]
            {
            },
        };
        ZamboniTopology = zamboniTopology;
        LobbySettings = request.mGameSettings;
        ServerManager.AddServerGame(gameId, this);
    }

    // The settings as the lobby had them: the host closes every game (settings 0) to go to
    // lineups, so a match in progress is never open now; this keeps the last ones before that.
    public GameSettings LobbySettings { get; set; }

    // A settings change (SetGameSettings): the lobby's, unless it closes the game. A close is no
    // OpenTo* flag, not always 0: a lobby Drop-In keeps Ranked in it (LobbyDropInSettings).
    public void NoteSettings(GameSettings settings)
    {
        const GameSettings open = GameSettings.OpenToBrowsing | GameSettings.OpenToMatchmaking |
                                  GameSettings.OpenToInvites | GameSettings.OpenToJoinByPlayer;
        if ((settings & open) != 0) LobbySettings = settings;
    }

    // How a player came to the game, which the client checks against what it
    // asked for: a matchmaking result only completes a matchmaking session, and
    // a game made with createGame/joinGame needs the matching dataless context.
    public static GameSetupReason CreatedReason() => new() { DatalessSetupContext = new DatalessSetupContext { mSetupContext = DatalessContext.CREATE_GAME_SETUP_CONTEXT } };
    // The creator of a dedicated game it asked for with resetDedicatedServer (an EASHL club
    // lobby, a Team Play host): told the server was reset.
    public static GameSetupReason ResetServerReason() => new() { ResetDedicatedServerSetupContext = new ResetDedicatedServerSetupContext() };
    public static GameSetupReason JoinedReason() => new() { DatalessSetupContext = new DatalessSetupContext { mSetupContext = DatalessContext.JOIN_GAME_SETUP_CONTEXT } };

    public static GameSetupReason MatchmakingReason(uint sessionId, MatchmakingResult result) => new()
    {
        MatchmakingSetupContext = new MatchmakingSetupContext
        {
            mFitScore = 10,
            mMatchmakingResult = result,
            mMaxPossibleFitScore = 10,
            mSessionId = sessionId,
            mUserSessionId = 0
        }
    };

    public static GameSetupReason GroupReason(QueuedPlayer leader) => new()
    {
        IndirectMatchmakingSetupContext = new IndirectMatchmakingSetupContext
        {
            mFitScore = 10,
            mMatchmakingResult = MatchmakingResult.SUCCESS_JOINED_EXISTING_GAME,
            mMaxPossibleFitScore = 10,
            mSessionId = leader.MatchmakingSessionId,
            mUserGroupId = leader.StartMatchmakingRequest.mGroupId,
            mUserSessionId = 0
        }
    };

    public async Task AddGameParticipant(ServerPlayer serverPlayer, GameSetupReason setupReason)
    {
        // Complete the bounded lookup before reserving a slot. The label is
        // published in both setup and player-joining notifications, never in identity.
        RankedPlayerDisplay.Display? rankedDisplay = null;
        if (ResultForwarder.IsRanked(this))  // the games whose results count as ranked
            rankedDisplay = await RankedPlayerDisplay.FetchAsync(
                Program.ZamboniConfig.MatchServerUrl, serverPlayer.UserIdentification.mName);

        if (Interlocked.Exchange(ref _topologyReported, 1) == 0) TelemetryForwarder.Created(this, ZamboniTopology, Matchmade);
        ReplicatedGamePlayer replicatedGamePlayer = default;
        // Before the join: GetServerGame must find the game as soon as it holds the player.
        serverPlayer.Games[this] = 0;
        try
        {
        await GameJoin.AddAsync(ServerPlayers, ReplicatedGamePlayers, serverPlayer.UserIdentification.mAccountId, serverPlayer,
            joined => ServerManager.SetUserGame(serverPlayer, ReplicatedGameData.mGameId, joined),
            () =>
            {
                switch (ZamboniTopology)
                {
                    case ZamboniTopology.PeerHosted:
                        replicatedGamePlayer = serverPlayer.ToReplicatedGamePlayer(FirstFreeSlotId(), ReplicatedGameData.mGameId, false);
                        break;
                    case ZamboniTopology.Relayed:
                        replicatedGamePlayer = serverPlayer.ToReplicatedGamePlayer(FirstFreeSlotId(), ReplicatedGameData.mGameId, false, new NetworkAddress
                        {
                            IpAddress = new IpAddress
                            {
                                mIp = Instance!.Value.mIp,
                                mPort = Instance!.Value.mPort,
                            },
                        });
                        break;
                    case ZamboniTopology.Dedicated:
                        replicatedGamePlayer = serverPlayer.ToReplicatedGamePlayer(FirstFreeSlotId(), ReplicatedGameData.mGameId, true);
                        break;
                    default:
                        throw new ArgumentOutOfRangeException();
                }

                rankedDisplay?.ApplyTo(replicatedGamePlayer.mPlayerAttribs);
                return replicatedGamePlayer;
            },
            async () =>
            {
                if (ZamboniTopology.Equals(ZamboniTopology.Relayed) || ZamboniTopology.Equals(ZamboniTopology.Dedicated))
                {
                    var response = await GameServerCommunicator.Link.InformPlayerJoining(this, serverPlayer);
                    if (response.Status == Status.Error) throw new BlazeRpcException(Blaze3RpcError.GAMEMANAGER_ERR_GAME_FULL);
                }
            },
            Program.ZamboniConfig.RollBackFailedJoins, RemoveGame);
        }
        catch
        {
            if (!(ServerPlayers.TryGetValue(serverPlayer.UserIdentification.mAccountId, out var member) && ReferenceEquals(member, serverPlayer)))
                serverPlayer.Games.TryRemove(this, out _);
            throw;
        }
        ReportTrust.Note(ReplicatedGameData.mGameId, serverPlayer.UserIdentification.mAccountId);

        // Each player hears why they are in the game as they asked for it: the creator of a
        // dedicated game it asked for (resetDedicatedServer) that the server was reset, the
        // creator of a friend's Versus game (createGame, also on a dedicated server) that it
        // created it, a player matchmaking found the game for its matchmaking result (else it
        // leaves the game it did not ask for).
        var roster = ReplicatedGamePlayers.Values.ToList();
        GameManagerBase.Server.NotifyGameSetupAsync(serverPlayer.BlazeServerConnection, new NotifyGameSetup
        {
            mGameData = ReplicatedGameData,
            mGameRoster = roster,
            mGameSetupReason = setupReason
        }, true);
        TelemetryForwarder.Joined(this, replicatedGamePlayer.mSlotId, roster);

        Note(new PlayerJoined(replicatedGamePlayer));
        Watchers().Where(par => par.UserIdentification.mAccountId != serverPlayer.UserIdentification.mAccountId).ToList().ForEach(participant => GameManagerBase.Server.NotifyPlayerJoiningAsync(participant.BlazeServerConnection, new NotifyPlayerJoining
        {
            mGameId = ReplicatedGameData.mGameId,
            mJoiningPlayer = replicatedGamePlayer
        }, true));
        // Game browsers (a lobby room's games) show the new head count, or drop a full game.
        GameManager.UpdateGameLobbies();
    }

    // An observer joins the game its ticket names, in the last slot (or the alias index 12), its
    // side pinned to the first (_GI "1"). Only it hears of it: one NotifyGameSetup with the players
    // by slot, then itself. Joining a match in progress, it is set up as the lobby was; the state
    // changes since follow once its own join completes (GameManager.ObserverMesh).
    // An in-game spectator's setup (C8) also carries `connection`, its relay stream details, in
    // the game attributes it alone gets.
    public void AddObserver(ServerPlayer observer, bool aliasSlot, IDictionary<string, string>? connection = null)
    {
        if (!ObserverRelay(out _)) throw new BlazeRpcException(Blaze3RpcError.GAMEMANAGER_ERR_PERMISSION_DENIED);
        var slot = ObserverSlot(aliasSlot);
        // A player there would share the observer's game index.
        if (ReplicatedGamePlayers.Values.Any(p => p.mSlotId == slot)) throw new BlazeRpcException(Blaze3RpcError.GAMEMANAGER_ERR_GAME_FULL);
        // Security fix 11: no addresses (a dedicated game's entries carry none).
        var entry = observer.ToReplicatedGamePlayer(slot, ReplicatedGameData.mGameId, true);
        entry.mPlayerAttribs = new SortedDictionary<string, string> { ["_GI"] = "1" };
        // The name its game's '@' filter takes for the hidden member; its session keeps its own.
        entry.mPlayerName = observer.Observer!.Name;
        var data = ReplicatedGameData;
        data.mGameSettings = ObserverSettings(data.mGameSettings);
        data.mGameAttribs = new SortedDictionary<string, string>(data.mGameAttribs ?? new());
        if (connection != null)
            foreach (var (k, v) in connection) data.mGameAttribs[k] = v;
        // A match in progress: its game goes straight to the match's loading screen (RSGO, read by
        // nhl::observer::GoToMatch). Its lobby screens would drop it, as a member who is not ready.
        if (data.mGameState == GameState.IN_GAME) data.mGameAttribs["RSGO"] = "1";
        var replay = SinceLobby(data.mGameState);
        var roster = ReplicatedGamePlayers.Values.ToList();
        if (replay.Count > 0 && replay[0] is StateChanged { Roster: { } atStart } start)
        {
            data.mGameState = start.From;
            roster = atStart;
        }
        observer.Observer!.Replay = replay;
        Observers[observer.UserIdentification.mAccountId] = (observer, entry);
        Logger.Info($"game {data.mGameId}: observer {observer.UserIdentification.mName} joined in slot {slot}" +
                    (replay.Count > 0 ? $", set up as {data.mGameState} with {roster.Count} players and {replay.Count} events to follow" : ""));
        GameManagerBase.Server.NotifyGameSetupAsync(observer.BlazeServerConnection, new NotifyGameSetup
        {
            mGameData = data,
            mGameRoster = Zamboni3.Observers.Roster(roster, p => p.mSlotId, entry),
            mGameSetupReason = JoinedReason()
        }, true);
        WatchCountChanged();
    }

    // C9: RSWCH, how many watch, as a game attribute; every member hears the change as any
    // attribute change, at most once a second per game (changes within the second go together).
    // HYPOTHESIS: stock clients ignore attributes they do not know.
    private int _watchPushPending;

    public void WatchCountChanged()
    {
        if (Interlocked.Exchange(ref _watchPushPending, 1) == 1) return;
        _ = Task.Delay(1000).ContinueWith(_ =>
        {
            Volatile.Write(ref _watchPushPending, 0);
            if (ServerManager.GetServerGame(ReplicatedGameData.mGameId) == this) PushWatchCount();
        });
    }

    private void PushWatchCount()
    {
        var data = ReplicatedGameData;
        var count = Observers.Count.ToString();
        if (data.mGameAttribs?.GetValueOrDefault("RSWCH") == count) return;
        data.mGameAttribs = new SortedDictionary<string, string>(data.mGameAttribs ?? new()) { ["RSWCH"] = count };
        ReplicatedGameData = data;
        foreach (var member in Watchers().ToList())
            GameManagerBase.Server.NotifyGameAttribChangeAsync(member.BlazeServerConnection, new NotifyGameAttribChange
            {
                mGameId = (uint)data.mGameId,
                mGameAttribs = new SortedDictionary<string, string> { ["RSWCH"] = count }
            });
    }

    // The events since the game last left its lobby (INITIALIZING or PRE_GAME), that change
    // first; none while it is in its lobby.
    public List<GameEvent> SinceLobby(GameState now)
    {
        if (Lobby(now)) return new();
        lock (_events)
        {
            int i = _events.FindLastIndex(e => e is StateChanged { Roster: not null });
            return i < 0 ? new() : _events.Skip(i).ToList();
        }
    }

    private byte FirstFreeSlotId()
    {
        var usedSlots = ReplicatedGamePlayers.Values.Select(p => p.mSlotId).Concat(ObserverSlots()).ToHashSet();
        int capacity = ReplicatedGameData.mSlotCapacities.Sum(x => x);

        for (int i = 0; i < capacity; i++)
        {
            if (!usedSlots.Contains((byte)i))
            {
                return (byte)i;
            }
        }

        throw new BlazeRpcException(Blaze3RpcError.GAMEMANAGER_ERR_GAME_FULL);
    }

    public bool HasSpaceForPlayer()
    {
        return PlayerCapacity() > ReplicatedGamePlayers.Count;
    }

    // Places for players: the slots less any an observer is in.
    public int PlayerCapacity()
    {
        int capacity = ReplicatedGameData.mSlotCapacities.Sum(x => x);
        int players = capacity - ObserverSlots().Count(s => s < capacity);
        // EASHL 3 on 3 (GameManager.IsThreeOnThree): 8 players at most, whatever the slots (the game made
        // the session for its own count, and its slots stay as it made them).
        return GameManager.IsThreeOnThree(ReplicatedGameData.mGameAttribs)
            ? Math.Min(players, GameManager.ThreeOnThreePlayers) : players;
    }

    // kicked: another player's RemovePlayer took the leaver out (a host's kick). The other player
    // would win a ranked match that way, so the match is left without a forfeit.
    public void RemoveGameParticipant(ServerPlayer leaver, PlayerRemovedReason reason, bool kicked = false)
    {
        try { RemoveParticipant(leaver, reason, kicked); }
        // Game browsers (a lobby room's games) show the freed place, or drop the ended game.
        finally { GameManager.UpdateGameLobbies(); }
    }

    private void RemoveParticipant(ServerPlayer leaver, PlayerRemovedReason reason, bool kicked)
    {
        TelemetryForwarder.Left(this, leaver.UserIdentification.mAccountId, reason);
        NoteTeamSelectSplit(leaver, reason);
        bool wasInMatch = InGameSince != null && ServerPlayers.ContainsKey(leaver.UserIdentification.mAccountId);
        if (PlayedSeconds() is double played && ServerPlayers.Count == 2 &&
            ServerPlayers.ContainsKey(leaver.UserIdentification.mAccountId))
        {
            var opponent = ServerPlayers.Values.First(p => p.UserIdentification.mAccountId != leaver.UserIdentification.mAccountId);
            Logger.Info($"game {ReplicatedGameData.mGameId}: {leaver.UserIdentification.mName} {(kicked ? "removed by" : "left")} " +
                        $"{opponent.UserIdentification.mName} after {played:0.0} s of play{(kicked ? ", no forfeit" : "")}");
            if (!kicked) ResultForwarder.Forfeit(this, leaver.UserIdentification.mName, opponent, played);
            InGameSince = null;  // the remaining player leaving afterwards is not a second forfeit
            MatchStartedAt = null;
        }

        var left = MidMatch.Leave(leaver.UserIdentification.mAccountId);
        if (left != LeaveKind.None)
            Logger.Info($"game {ReplicatedGameData.mGameId}: {leaver.UserIdentification.mName} " +
                        (left == LeaveKind.CancelledQueue ? "left before entering; the join is cancelled" : "left the match in progress"));
        Note(new PlayerLeft(leaver.UserIdentification.mBlazeId, reason));
        Watchers().ToList().ForEach(participant => GameManagerBase.Server.NotifyPlayerRemovedAsync(participant.BlazeServerConnection, new NotifyPlayerRemoved
        {
            mPlayerRemovedTitleContext = 0,
            mGameId = ReplicatedGameData.mGameId,
            mPlayerId = leaver.UserIdentification.mBlazeId,
            mPlayerRemovedReason = reason
        }));

        ServerPlayers.TryRemove(leaver.UserIdentification.mAccountId, out _);
        leaver.Games.TryRemove(this, out _);
        ReplicatedGamePlayers.Remove(leaver.UserIdentification.mAccountId, out _);
        ServerManager.SetUserGame(leaver, ReplicatedGameData.mGameId, false);
        Components.Blaze.VoteKick.Left(this, leaver.UserIdentification.mAccountId);

        // A dedicated game (Online Team Play, EASHL) is hosted by its game server, not by a
        // player, so it goes on until the last player leaves. It used to end when its creator
        // left outside IN_GAME (the lobby, loading into the match): the creator is still named
        // as the platform host, and ending the game stops the game server, which disconnects
        // everyone.
        if (ZamboniTopology == ZamboniTopology.Dedicated)
        {
            // A Versus match (two players) that lost one during play is over: its game server
            // stops it (Dedicated.RemovePlayer) and the remaining player is sent back as when
            // a peer host leaves. Left on its own in the match, the game crashed.
            if (ServerPlayers.IsEmpty || (wasInMatch && ReplicatedGameData.mMaxPlayerCapacity <= 2))
            {
                if (!ServerPlayers.IsEmpty)
                    Logger.Info($"game {ReplicatedGameData.mGameId}: {leaver.UserIdentification.mName} left the Versus match, ending it");
                RemoveGame();
            }
            else HandOverAdmin(leaver);
            return;
        }

        if (ServerPlayers.IsEmpty || leaver.UserIdentification.mBlazeId == ReplicatedGameData.mPlatformHostInfo.mPlayerId)
        {
            RemoveGame();
        }
    }

    // A matchmade Versus game that splits before the match (team select): the player left behind
    // is marked. A host left alone stays in its lobby, which matchmaking used to fill again; a guest
    // left behind searched again about 5 s after the split on prod (after the host's link report).
    // So a player away from the game was matched with one opponent after another. GameManager
    // refuses that quick search and fills no lobby of a marked player. Leaving on one's own (Back, a new
    // search, a closed game) marks the other player; being dropped (the other's link report, a
    // kick) marks the dropped one.
    private void NoteTeamSelectSplit(ServerPlayer leaver, PlayerRemovedReason reason)
    {
        var data = ReplicatedGameData;
        if (!Matchmade || data.mMaxPlayerCapacity > 2 || data.mGameAttribs?.GetValueOrDefault("OSDK_gameMode") != "1" ||
            data.mGameState is not (GameState.INITIALIZING or GameState.PRE_GAME) ||
            ServerPlayers.Count != 2 || !ServerPlayers.ContainsKey(leaver.UserIdentification.mAccountId))
            return;
        var other = ServerPlayers.Values.First(p => p.UserIdentification.mAccountId != leaver.UserIdentification.mAccountId);
        var dropped = reason is PlayerRemovedReason.PLAYER_CONN_LOST or PlayerRemovedReason.PLAYER_KICKED or
            PlayerRemovedReason.PLAYER_KICKED_WITH_BAN or PlayerRemovedReason.HOST_EJECTED;
        var left = dropped ? leaver : other;
        left.LeftInTeamSelectAt = DateTime.UtcNow;
        Logger.Info($"game {data.mGameId}: Versus split in team select ({leaver.UserIdentification.mName} {reason}), " +
                    $"{left.UserIdentification.mName} is not searched for again");
    }

    // A leaving admin's rights (starting the match, the game's settings) pass to the player in
    // the lowest slot when no other player has them, so the lobby can still start.
    private void HandOverAdmin(ServerPlayer leaver)
    {
        var data = ReplicatedGameData;
        var admins = data.mAdminPlayerList;
        long[] leaverIds = [leaver.UserIdentification.mBlazeId, leaver.UserIdentification.mAccountId];
        if (admins == null || admins.RemoveAll(id => leaverIds.Contains(id)) == 0) return;

        bool IsAdmin(ServerPlayer p) =>
            admins.Contains(p.UserIdentification.mBlazeId) || admins.Contains(p.UserIdentification.mAccountId);
        var next = ServerPlayers.Values.Any(IsAdmin)
            ? null
            : ServerPlayers.Values
                .OrderBy(p => ReplicatedGamePlayers.TryGetValue(p.UserIdentification.mAccountId, out var r) ? r.mSlotId : byte.MaxValue)
                .FirstOrDefault();
        if (next != null) admins.Add(next.UserIdentification.mBlazeId);
        data.mAdminPlayerList = admins;
        ReplicatedGameData = data;

        var change = new NotifyAdminListChange
        {
            mGameId = (uint)ReplicatedGameData.mGameId,
            mAdminPlayerId = next?.UserIdentification.mBlazeId ?? leaver.UserIdentification.mBlazeId,
            mOperation = next != null ? UpdateAdminListOperation.GM_ADMIN_MIGRATED : UpdateAdminListOperation.GM_ADMIN_REMOVED,
            mUpdaterPlayerId = leaver.UserIdentification.mBlazeId
        };
        if (next != null)
            Logger.Info($"game {ReplicatedGameData.mGameId}: {leaver.UserIdentification.mName} left, {next.UserIdentification.mName} is admin now");
        Watchers().ToList().ForEach(participant =>
            GameManagerBase.Server.NotifyAdminListChangeAsync(participant.BlazeServerConnection, change));
    }

    private void RemoveGame()
    {
        EndMatch();
        TelemetryForwarder.Ended(this);
        _ = GameServerCommunicator.Link.DestroyInstance(this);

        Watchers().ToList().ForEach(participant => GameManagerBase.Server.NotifyGameRemovedAsync(participant.BlazeServerConnection, new NotifyGameRemoved()
        {
            mGameId = ReplicatedGameData.mGameId,
            mDestructionReason = GameDestructionReason.SYS_GAME_ENDING
        }));

        Watchers().ToList().ForEach(participant => GameManagerBase.Server.NotifyPlayerRemovedAsync(participant.BlazeServerConnection, new NotifyPlayerRemoved
        {
            mGameId = ReplicatedGameData.mGameId,
            mPlayerId = participant.UserIdentification.mBlazeId,
            mPlayerRemovedReason = PlayerRemovedReason.GAME_DESTROYED,
            mPlayerRemovedTitleContext = 0
        }));

        ServerManager.RemoveServerGame(ReplicatedGameData.mGameId);
        Zamboni3.Observers.InPlay.TryRemove(ReplicatedGameData.mGameId, out _);
        foreach (var member in ServerPlayers.Values) member.Games.TryRemove(this, out _);
        foreach (var participant in ServerPlayers.Values.ToList())
            ServerManager.SetUserGame(participant, ReplicatedGameData.mGameId, false);
        GameManager.UpdateGameLobbies();
    }

    // A search that takes any value of a game rule sends "abstain" for it (Online Team
    // Play and EASHL do for the rules below), and the game reads that as 0. A period
    // length of 0 made the clock lose a second every frame (30 game seconds a real
    // second on the dedicated servers) and the other rules were off. Such games get the
    // values a Versus search sends.
    private static readonly Dictionary<string, string> AbstainedRuleValues = new()
    {
        ["PeriodLength"] = "5",
        ["Rules"] = "1",
        ["Injuries"] = "1",
        ["Fighting"] = "1",
        ["Penalties"] = "1",
    };

    // NHL_TEST_PERIOD_LENGTH=<minutes> (test rigs only): every game's period length, whatever
    // was asked, so a whole match fits a short run (1: a period is about a minute of play).
    private static readonly string? TestPeriodLength =
        int.TryParse(Environment.GetEnvironmentVariable("NHL_TEST_PERIOD_LENGTH"), out var minutes) && minutes > 0
            ? minutes.ToString() : null;

    private static SortedDictionary<string, string>? WithRuleValues(SortedDictionary<string, string>? attributes)
    {
        if (attributes == null) return null;
        var resolved = new SortedDictionary<string, string>(attributes);
        foreach (var (rule, value) in AbstainedRuleValues)
            if (resolved.TryGetValue(rule, out var asked) && asked == "abstain") resolved[rule] = value;
        if (GameManager.IsArcadeDropIn(resolved))
            resolved["PeriodLength"] = "3";
        if (TestPeriodLength != null && resolved.ContainsKey("PeriodLength")) resolved["PeriodLength"] = TestPeriodLength;
        return resolved;
    }

    private static SortedDictionary<string, string> ToStringDictionary(MatchmakingCriteriaData matchmakingCriteriaData)
    {
        SortedDictionary<string, string> returningList = new();
        // A rule named twice, unnamed or with no value used to throw and lose both searches.
        foreach (var variable in matchmakingCriteriaData.mGenericRulePrefsList)
        {
            if (variable.mRuleName != null && variable.mDesiredValues is { Count: > 0 })
                returningList.TryAdd(variable.mRuleName, variable.mDesiredValues[0]);
        }

        return returningList;
    }

    public static ulong GetGameProtocolVersionHash(string protocolVersion)
    {
        protocolVersion ??= string.Empty;
        //FNV1 HASH - the same hashing logic is used in ea blaze for game protocol versions
        var buf = Encoding.UTF8.GetBytes(protocolVersion);
        var hash = 2166136261UL;
        foreach (var c in buf)
            hash = (hash * 16777619) ^ c;
        return hash;
    }

    public override string ToString()
    {
        return "Players: " +
               string.Join(", ", ServerPlayers.Values.Select(serverPlayer => serverPlayer.UserIdentification.mName)) +
               " gameId:" + ReplicatedGameData.mGameId +
               " state: " + ReplicatedGameData.mGameState +
               " OSDK_gameMode: " + ReplicatedGameData.mGameAttribs["OSDK_gameMode"] +
               " ZamboniTopology: " + ZamboniTopology;
    }
}