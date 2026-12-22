using System.Text;
using Blaze3SDK;
using Blaze3SDK.Blaze.Stats;
using Blaze3SDK.Components;
using BlazeCommon;
using Tdf;

namespace Zamboni3.Components.Blaze;

internal class StatsComponent : StatsComponentBase.Server
{
    // Community > Leaderboards: one board, every account by Elo rating (the match
    // server's, the same as the website's), with its record.
    private const string Folder = "main";
    private const string Board = "RinkSide_Elo";
    private const int BoardId = 1;

    public override Task<KeyScopes> GetKeyScopesMapAsync(NullStruct request, BlazeRpcContext context)
    {
        return Task.FromResult(EashlStats.KeyScopes());
    }

    public override Task<StatGroupList> GetStatGroupListAsync(NullStruct request, BlazeRpcContext context)
    {
        return Task.FromResult(EashlStats.GroupList());
    }

    // EA SPORTS Hockey League's stat groups (StatPerformanceTracker, StatClubProgress, ...).
    public override Task<StatGroupResponse> GetStatGroupAsync(GetStatGroupRequest request, BlazeRpcContext context)
    {
        return Task.FromResult(EashlStats.Group(request.mName));
    }

    public override Task<NullStruct> GetStatsByGroupAsync(GetStatsByGroupRequest request, BlazeRpcContext context)
    {
        return GetStatsByGroupAsyncAsync(request, context);
    }

    // The values come as a notification after the (empty) answer.
    public override Task<NullStruct> GetStatsByGroupAsyncAsync(GetStatsByGroupRequest request, BlazeRpcContext context)
    {
        SignedIn(context);
        var connection = context.BlazeConnection;
        _ = Task.Run(async () =>
        {
            var values = await EashlStats.Values(request, connection);
            await Task.Delay(50);
            await NotifyGetStatsAsyncNotificationAsync(connection, values);
        });
        return Task.FromResult(new NullStruct());
    }

    // The per-player stats run database queries for every id asked: only for a signed-in player.
    private static void SignedIn(BlazeRpcContext context)
    {
        if (ServerManager.GetServerPlayerByConnectionId(context.Connection.ID) == null)
            throw new BlazeRpcException(Blaze3RpcError.ERR_AUTHENTICATION_REQUIRED);
    }

    // EASHL's club boards, in the "Club" folder: every club by points (the season board is the
    // same table: there are no seasons yet).
    private const string ClubFolder = "Club";
    private static readonly string[] ClubBoards = { "ClubRankLB", "ClubRankSeasonalLB" };

    private static bool IsClubBoard(string? name) => ClubBoards.Contains(name);

    // Hockey Ultimate Team's Online Seasons > Leaderboards asks for the "HUTSeasonalPlay"
    // folder: every HUT club by division, then season points (SportsSeasonsComponent.Standings).
    private const string HutFolder = "HUTSeasonalPlay";
    private const string HutBoard = "HUTSeasonRankLB";

    // A leaderboard screen asks for its folder's tree, then for the default group (no board
    // name, id -1) and shows the board that answer names: the default is the board of the
    // folder this connection asked for last.
    private static readonly System.Collections.Concurrent.ConcurrentDictionary<long, string> LastFolder = new();

    // The club screens' player boards (ClubInviteLB: who asked to join): asked for by the
    // players' ids, each a row with their EASHL career, zeros for a new player.
    private static bool IsPlayerBoard(string? name) =>
        name != null && name.StartsWith("Club") && !IsClubBoard(name);

    private static async Task<Entry> PlayerEntry(long id)
    {
        var name = ServerManager.GetServerPlayerByUserId(id)?.UserIdentification.mName
                   ?? Clubs.MembersOf(new[] { id }).FirstOrDefault()?.Name
                   ?? Clubs.Messages("m.sender_id = @u", ("u", id)).FirstOrDefault()?.SenderName ?? id.ToString();
        long[] career = { 0, 0, 0, 0, 0 };
        try { career = await EashlStats.Career(id); }
        catch (Exception) { /* no reports yet */ }
        return new Entry(id, name, career[3].ToString(), career.Select(v => v.ToString()).ToArray());
    }

    // The tree comes as notifications after the (empty) answer: the folder, then its boards.
    public override Task<NullStruct> GetLeaderboardTreeAsyncAsync(GetLeaderboardTreeRequest request, BlazeRpcContext context)
    {
        var connection = context.BlazeConnection;
        LastFolder[context.Connection.ID] = request.mFolderName ?? "";
        var (folder, boards, desc) = request.mFolderName switch
        {
            ClubFolder => (ClubFolder, ClubBoards, new[] { "Club rankings", "Club season rankings" }),
            HutFolder => (HutFolder, new[] { HutBoard }, new[] { "Online Seasons" }),
            _ => (Folder, new[] { Board }, new[] { "Elo rating" })
        };
        _ = Task.Run(async () =>
        {
            await Task.Delay(50);
            await NotifyGetLeaderboardTreeNotificationAsync(connection, new LeaderboardTreeNode
            {
                mNodeId = 1, mNodeName = folder, mRootName = folder, mShortDesc = "RinkSide",
                mFirstChild = 2, mNext2Last = (uint)(1 + boards.Length), mLastNode = false
            });
            for (var i = 0; i < boards.Length; ++i)
                await NotifyGetLeaderboardTreeNotificationAsync(connection, new LeaderboardTreeNode
                {
                    mNodeId = (uint)(2 + i), mNodeName = boards[i], mRootName = folder, mShortDesc = desc[i],
                    mFirstChild = 0, mNext2Last = 0, mLastNode = i == boards.Length - 1
                });
        });
        return Task.FromResult(new NullStruct());
    }

    // mKind is the column kind the game's leaderboard adaptor knows ("~num", "~nam", ...);
    // mMetadata is "alignment|width" (the adaptor splits it at "|").
    private static StatDescSummary Column(string name, string desc, string kind = "~num", int width = 62,
                                          string align = "center") => new()
    {
        mName = name, mShortDesc = desc, mLongDesc = desc, mCategory = "RinkSide", mDefaultValue = "0",
        mFormat = "%d", mKind = kind, mMetadata = $"{align}|{width}", mType = 0
    };

    public override async Task<LeaderboardGroupResponse> GetLeaderboardGroupAsync(LeaderboardGroupRequest request, BlazeRpcContext context)
    {
        if (IsClubBoard(request.mBoardName))
            return new LeaderboardGroupResponse
            {
                mBoardName = request.mBoardName, mName = "Club rankings", mDesc = "Club rankings", mMetadata = "",
                mStatName = "points", mAscending = false, mLeaderboardSize = Clubs.Enabled ? (int)Clubs.Counts().Clubs : 0,
                mEntityType = ClubsComponent.ClubType,
                mKeyScopeNameValueListMap = new SortedDictionary<string, ScopeValues>(),
                mStatKeyColumns = new List<StatDescSummary>
                {
                    Column("rank", "#", "~rnk", 50), Column("name", "Club", "~nam", 200, "left"),
                    Column("points", "PTS"), Column("wins", "W"), Column("losses", "L"),
                    Column("otl", "OTL"), Column("games", "GP")
                }
            };
        if (string.IsNullOrEmpty(request.mBoardName) && LastFolder.TryGetValue(context.Connection.ID, out var last) &&
            last == HutFolder)
            request.mBoardName = HutBoard;
        if (request.mBoardName == HutBoard)
            return new LeaderboardGroupResponse
            {
                mBoardName = HutBoard, mName = "Online Seasons", mDesc = "HUT Online Seasons", mMetadata = "",
                mStatName = "points", mAscending = false, mLeaderboardSize = (await SportsSeasonsComponent.Standings()).Count,
                mEntityType = new BlazeObjectType(0x7802, 1),
                mKeyScopeNameValueListMap = new SortedDictionary<string, ScopeValues>(),
                mStatKeyColumns = new List<StatDescSummary>
                {
                    Column("rank", "#", "~rnk", 44), Column("name", "Team", "~nam", 170, "left"),
                    Column("division", "DIV", width: 52), Column("points", "PTS", width: 52),
                    Column("record", "Season", "~nam", 90), Column("goals", "GF-GA", "~nam", 70),
                    Column("overall", "Overall", "~nam", 100)
                }
            };
        if (IsPlayerBoard(request.mBoardName))
            return new LeaderboardGroupResponse
            {
                mBoardName = request.mBoardName, mName = "Players", mDesc = "EASHL players", mMetadata = "",
                mStatName = "points", mAscending = false, mLeaderboardSize = 0,
                mEntityType = new BlazeObjectType(0x7802, 1),
                mKeyScopeNameValueListMap = new SortedDictionary<string, ScopeValues>(),
                mStatKeyColumns = new List<StatDescSummary>
                {
                    Column("rank", "#", "~rnk", 50), Column("name", "Player", "~nam", 200, "left"),
                    Column("games", "GP"), Column("goals", "G"), Column("assists", "A"),
                    Column("points", "PTS"), Column("plusminus", "+/-")
                }
            };
        var players = await MatchServerClient.Players();
        return new LeaderboardGroupResponse
        {
            mBoardName = Board, mName = "RinkSide Elo", mDesc = "Elo rating", mMetadata = "",
            mStatName = "rating", mAscending = false, mLeaderboardSize = players.Count,
            mEntityType = new BlazeObjectType(0x7802, 1),
            mKeyScopeNameValueListMap = new SortedDictionary<string, ScopeValues>(),
            mStatKeyColumns = new List<StatDescSummary>
            {
                // The board shows at most 8 columns: no draws (rare; on the website).
                Column("rank", "#", "~rnk", 44), Column("name", "Player", "~nam", 140, "left"),
                Column("status", "Status", "~nam", 130, "left"),
                Column("tier", "Rank", "~nam", 110, "left"),
                Column("rating", "Elo", width: 56), Column("wins", "W", width: 52), Column("losses", "L", width: 52),
                Column("games", "GP", width: 56)
            }
        };
    }

    // An online player's own id; otherwise a stable one made from the name.
    private static long EntityId(string name)
    {
        var online = ServerManager.GetServerPlayerByName(name);
        if (online != null) return online.UserIdentification.mBlazeId;
        uint hash = 2166136261;
        foreach (var b in Encoding.UTF8.GetBytes(name.ToLowerInvariant())) hash = (hash ^ b) * 16777619;
        return 0x0001_0000_0000_0000L | hash;
    }

    // A board's entries, best first: an entity, its name, its ranked stat and the other columns.
    private record Entry(long Id, string Name, string Ranked, string[] Stats);

    private static async Task<List<Entry>> Entries(string? board)
    {
        if (board == HutBoard)
            return (await SportsSeasonsComponent.Standings()).Select(c => new Entry(c.UserId, c.Name,
                c.Season.Points.ToString(), new[]
                {
                    c.Season.Division.ToString(), c.Season.Points.ToString(),
                    $"{c.Season.Wins}-{c.Season.Losses}-{c.Season.OvertimeLosses}",
                    $"{c.Season.GoalsFor}-{c.Season.GoalsAgainst}", $"{c.Wins}-{c.Losses}-{c.OvertimeLosses}"
                })).ToList();
        if (IsClubBoard(board))
            return Clubs.Standings().Select(c => new Entry(c.ClubId, c.Name, c.Points.ToString(),
                new[] { c.Points, c.Wins, c.Losses, c.Otl, c.Games }.Select(v => v.ToString()).ToArray())).ToList();
        // The leaderboard's player card (shared/frontend/branding_assets.cpp, WithRankCard) reads the Elo
        // board's cells by position: rank, player, then these. Keep this order.
        // Status: what a signed-in player is doing now (Presence), else the match server's
        // (RinkSide open), else Offline.
        return (await MatchServerClient.Players()).Select(p => new Entry(EntityId(p.Name), p.Name, p.Rating.ToString(),
            new[] { Presence.StatusOf(p.Name) ?? p.Status ?? "Offline", p.Rank }
                .Concat(new[] { p.Rating, p.Wins, p.Losses, p.Games }.Select(v => v.ToString())).ToArray())).ToList();
    }

    private static LeaderboardStatValuesRow Row(Entry e, int rank) => new()
    {
        mEntityId = e.Id, mEntityName = e.Name, mRank = rank, mRankedStat = e.Ranked,
        mOtherStats = new[] { rank.ToString(), e.Name }.Concat(e.Stats).ToList(),
        mOtherRawStats = new List<StatRawValue>()
    };

    private static LeaderboardStatValues Rows(List<Entry> entries, int first, int count)
    {
        first = Math.Clamp(first, 0, entries.Count);
        count = Math.Clamp(count <= 0 ? 50 : count, 0, entries.Count - first);
        return new LeaderboardStatValues
        {
            mRows = entries.Skip(first).Take(count).Select((e, i) => Row(e, first + i + 1)).ToList()
        };
    }

    public override async Task<LeaderboardStatValues> GetLeaderboardAsync(LeaderboardStatsRequest request, BlazeRpcContext context)
    {
        // Ranks start at 1 (0 also means the top).
        return Rows(await Entries(request.mBoardName), Math.Max(0, request.mRankStart - 1), request.mCount);
    }

    public override async Task<LeaderboardStatValues> GetCenteredLeaderboardAsync(CenteredLeaderboardStatsRequest request, BlazeRpcContext context)
    {
        var entries = await Entries(request.mBoardName);
        var at = entries.FindIndex(e => e.Id == request.mCenter);
        if (at < 0) at = 0;
        var count = request.mCount <= 0 ? 10 : request.mCount;
        return Rows(entries, Math.Max(0, at - count / 2), count);
    }

    public override async Task<LeaderboardStatValues> GetFilteredLeaderboardAsync(FilteredLeaderboardStatsRequest request, BlazeRpcContext context)
    {
        if (IsPlayerBoard(request.mBoardName))
        {
            SignedIn(context);
            var rows = new List<LeaderboardStatValuesRow>();
            foreach (var id in (request.mListOfIds ?? new List<long>()).Take(EashlStats.MaxIds)) rows.Add(Row(await PlayerEntry(id), rows.Count + 1));
            return new LeaderboardStatValues { mRows = rows };
        }
        var entries = await Entries(request.mBoardName);
        var ids = request.mListOfIds?.ToHashSet() ?? new HashSet<long>();
        return new LeaderboardStatValues
        {
            mRows = entries.Select((e, i) => (e, i)).Where(x => ids.Contains(x.e.Id)).Select(x => Row(x.e, x.i + 1)).ToList()
        };
    }
}
