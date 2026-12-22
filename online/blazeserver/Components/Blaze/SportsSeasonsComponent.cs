using System.Text.Json;
using Blaze3SDK;
using BlazeCommon;
using NLog;
using Tdf;
using static ZamboniCommonComponents.Bases.SportsSeasonsComponentBase;

namespace Zamboni3.Components.Blaze;

// Hockey Ultimate Team Online Seasons (the game's SportsSeasons component, 2070): ten
// divisions of ten-game seasons; enough points hold a division, more promote, the most
// win its title. ZamboniCommonComponents only has a stub (no replies); the messages here
// are NHL Legacy's (their members read from the game's TDF tables). A club's record is a
// user setting ("HutSeason").
internal class SportsSeasonsComponent : BlazeServerComponent<SportsSeasonsComponentCommand,
    SportsSeasonsComponentNotification, Blaze3RpcError>
{
    private static readonly Logger Logger = LogManager.GetCurrentClassLogger();

    public const int SeasonId = 1;
    public const int GamesPerSeason = 10;
    public const int Divisions = 10;
    public const int PointsWin = 2, PointsOvertimeLoss = 1, PointsTie = 1, PointsLoss = 0;
    public const string SettingKey = "HutSeason";

    public SportsSeasonsComponent() : base(ZamboniCommonComponents.Bases.SportsSeasonsComponentBase.Id, ZamboniCommonComponents.Bases.SportsSeasonsComponentBase.Name)
    {
    }

    // Division 1 is the top. Points (of the season's 20) to stay, to go up, to win the title;
    // coins for each (more in the higher divisions).
    // The id the client gets for a division: it takes a higher id as the better division (the hub
    // bar's "Div N Promotion" is id + 1, sub_83189D88), so division 1 (the top) goes as 10. -1
    // (no finish yet) and 0 stay.
    public static int Wire(int division) => division > 0 ? Divisions + 1 - division : division;

    public static Division DivisionOf(int id) => new()
    {
        mId = Wire(id),
        mName = $"Division {id}",
        mShortName = $"Div {id}",
        mAbbreviation = $"{id}",  // the number in the division shield (overallstatsdisplay.big)
        mSortName = $"{id:00}",
        mGroupId = 1,
        mCupId = 0,
        mNextId = id > 1 ? Wire(id - 1) : 0,
        mPreviousId = id < Divisions ? Wire(id + 1) : 0,
        mHoldPoints = id == Divisions ? 0 : 8,
        mPromotionPoints = id == 1 ? 0 : 12,
        mTitlePoints = 16,
        mLastTitle = id == 1,
        mRewardHold = 500 + (Divisions - id) * 100,
        mRewardPromotion = 1000 + (Divisions - id) * 150,
        mRewardTitle = 2000 + (Divisions - id) * 250,
        mRewardRelegation = 0,
    };

    [BlazeCommand((ushort)SportsSeasonsComponentCommand.getSeasonConfig)]
    public Task<SeasonConfig> GetSeasonConfigAsync(SeasonConfigRequest request, BlazeRpcContext context)
    {
        return Task.FromResult(new SeasonConfig
        {
            mSeasonId = SeasonId,
            mMemberType = 0,
            mMaxGames = GamesPerSeason,
            mMatchesPerGame = 1,
            mPointsWin = PointsWin,
            mPointsOvertimeLoss = PointsOvertimeLoss,
            mPointsTie = PointsTie,
            mPointsLoss = PointsLoss,
            // Worst division first: the hub bar takes the first and last entries' ids as its bounds
            // (relegation = max(id - 1, first), promotion = min(id + 1, last); guest 0x831D9BAC).
            mDivisions = Enumerable.Range(1, Divisions).Reverse().Select(DivisionOf).ToList(),
            // COL tints the division shield (0 drew it black; 0xFFFFFF keeps the art), ASS is the title
            // trophy (seasons/trophy/t<ASS>_1); LASS the division 1 title one.
            mGroups = new List<DivisionGroup> { new() { mId = 1, mName = "Hockey Ultimate Team", mColor = 0xFFFFFF, mAssetId = 1 } },
            mLeagueAssetId = 2,
            mCups = new List<DivisionGroup>(),
            mTrophies = new List<SeasonTrophy>(),
        });
    }

    [BlazeCommand((ushort)SportsSeasonsComponentCommand.getCurrentSeasonInfo)]
    public async Task<CurrentSeasonInfo> GetCurrentSeasonInfoAsync(SeasonMemberRequest request, BlazeRpcContext context)
    {
        if (ClubRecord(request) is { } club) return club.Info();
        var record = await Load(MemberId(request, context));
        return record.Info();
    }

    // The club's career: the hub's Career History (promotions, titles, relegations), Best Season
    // Finish (BDIV/BPTS) and the end of the last season (STA) for the result panel.
    [BlazeCommand((ushort)SportsSeasonsComponentCommand.getOverallSeasonInfo)]
    public async Task<OverallSeasonInfo> GetOverallSeasonInfoAsync(SeasonMemberRequest request, BlazeRpcContext context)
    {
        if (ClubRecord(request) is { } club) return club.Overall();
        var record = await Load(MemberId(request, context));
        return record.Overall();
    }

    [BlazeCommand((ushort)SportsSeasonsComponentCommand.getRecentGames)]
    public Task<RecentGames> GetRecentGamesAsync(SeasonMemberRequest request, BlazeRpcContext context)
    {
        return Task.FromResult(new RecentGames { mGames = new List<RecentGame>() });
    }

    // How many clubs each division holds: the Leaderboards item's World Table draws it (the
    // hub asks for it too). Every HUT club counts, one with no season game yet in the bottom
    // division, where it starts.
    [BlazeCommand((ushort)SportsSeasonsComponentCommand.getDivisionSizes)]
    public async Task<DivisionSizes> GetDivisionSizesAsync(DivisionSizesRequest request, BlazeRpcContext context)
    {
        var sizes = new SortedDictionary<int, int>();
        for (var id = 1; id <= Divisions; ++id) sizes[Wire(id)] = 0;
        foreach (var club in await Standings())
            if (sizes.ContainsKey(Wire(club.Season.Division))) sizes[Wire(club.Season.Division)]++;
        return new DivisionSizes { mDivisionSizes = sizes };
    }

    // A HUT club in the standings: its name, this season's record and its all-time one.
    public record Standing(long UserId, string Name, Record Season, int Wins, int Losses, int OvertimeLosses);

    // Every HUT club (hut_gamer_info: made at its first visit), best first: the top division
    // first, then season points, goal difference and all-time wins.
    public static async Task<List<Standing>> Standings()
    {
        var all = new List<Standing>();
        if (!Program.Database.isEnabled) return all;
        var seasons = new Dictionary<long, Record>();
        foreach (var (userId, json) in await Database.GetUserSettingForAll(SettingKey))
        {
            try
            {
                if (JsonSerializer.Deserialize<Record>(json) is { } record) seasons[userId] = record;
            }
            catch (JsonException)
            {
            }
        }
        try
        {
            await using var conn = new Npgsql.NpgsqlConnection(Database.ConnectionString);
            await conn.OpenAsync();
            // hut_general_info.stats: index 8 wins, 9 losses, 10 OTL (HutHelper.IncrementGeneralInfo;
            // SQL arrays count from 1).
            await using var cmd = new Npgsql.NpgsqlCommand(
                "SELECT g.user_id, COALESCE(NULLIF(g.team_name, ''), g.user_id::text), " +
                "COALESCE(i.stats[9], 0), COALESCE(i.stats[10], 0), COALESCE(i.stats[11], 0) " +
                "FROM hut_gamer_info g LEFT JOIN hut_general_info i ON i.user_id = g.user_id", conn);
            await using var reader = await cmd.ExecuteReaderAsync();
            while (await reader.ReadAsync())
            {
                var id = reader.GetInt64(0);
                all.Add(new Standing(id, reader.GetString(1), seasons.GetValueOrDefault(id) ?? new Record(),
                    reader.GetInt32(2), reader.GetInt32(3), reader.GetInt32(4)));
            }
        }
        catch (Npgsql.PostgresException e) when (e.SqlState == "42P01")
        {
            // HUT's tables are not there (Hockey Ultimate Team off): no clubs.
        }
        return all.OrderBy(c => c.Season.Division).ThenByDescending(c => c.Season.Points)
            .ThenByDescending(c => c.Season.GoalsFor - c.Season.GoalsAgainst).ThenByDescending(c => c.Wins)
            .ThenBy(c => c.UserId).ToList();
    }

    [BlazeCommand((ushort)SportsSeasonsComponentCommand.registerMember)]
    public Task<NullStruct> RegisterMemberAsync(NullStruct request, BlazeRpcContext context) =>
        Task.FromResult(new NullStruct());

    [BlazeCommand((ushort)SportsSeasonsComponentCommand.deregisterMember)]
    public Task<NullStruct> DeregisterMemberAsync(NullStruct request, BlazeRpcContext context) =>
        Task.FromResult(new NullStruct());

    [BlazeCommand((ushort)SportsSeasonsComponentCommand.reportGameResult)]
    public Task<NullStruct> ReportGameResultAsync(NullStruct request, BlazeRpcContext context) =>
        Task.FromResult(new NullStruct());

    // A season game's goals, from its HUT game report (which comes before the result), by
    // the club's Blaze id.
    private static readonly System.Collections.Concurrent.ConcurrentDictionary<long, (int For, int Against)> Goals = new();

    // only: the one player whose goals the report may note (its reporter; null with ReportTrust Off).
    public static void NoteScores(IEnumerable<(long BlazeId, int Score)> lines, long? only = null)
    {
        var all = lines.ToList();
        if (all.Count != 2) return;
        if (only == null || only == all[0].BlazeId) Goals[all[0].BlazeId] = (all[0].Score, all[1].Score);
        if (only == null || only == all[1].BlazeId) Goals[all[1].BlazeId] = (all[1].Score, all[0].Score);
    }

    // A season game's result (ZamboniUltimateTeam's MatchResult: won 1, lost 2, a draw 4).
    // The tenth game ends the season: enough points hold the division (more go up, the
    // most win its title, too few go down), with that many coins.
    public static async Task RecordResult(long userId, int matchResult)
    {
        var record = await Load(userId);
        switch (matchResult)
        {
            case 1 or 3: record.Wins++; record.LastGamePoints = PointsWin; break;
            case 2 or 5: record.Losses++; record.LastGamePoints = PointsLoss; break;
            case 4: record.OvertimeLosses++; record.LastGamePoints = PointsOvertimeLoss; break;
            default: return;
        }
        if (Goals.TryRemove(userId, out var goals))
        {
            record.GoalsFor += goals.For;
            record.GoalsAgainst += goals.Against;
        }
        var reward = 0;
        if (record.Games >= GamesPerSeason)
        {
            var division = DivisionOf(record.Division);
            var points = record.Points;
            var next = record.Division;
            var title = points >= division.mTitlePoints;
            if (title) reward = division.mRewardTitle;
            if (division.mPromotionPoints > 0 && points >= division.mPromotionPoints)
            {
                next = record.Division - 1;
                reward = Math.Max(reward, division.mRewardPromotion);
            }
            else if (points >= division.mHoldPoints) reward = Math.Max(reward, division.mRewardHold);
            else if (record.Division < Divisions) next = record.Division + 1;
            // The guest's SeasonState (enum table 0x821618B0): title 2, promoted 4, relegated 6, held 8.
            var state = title ? 2 : next < record.Division ? 4 : next > record.Division ? 6 : 8;
            var better = record.BestDivision < 0 || record.Division < record.BestDivision ||
                         (record.Division == record.BestDivision && points > record.BestPoints);
            record = new Record
            {
                Season = record.Season + 1, Division = next,
                PrevSeason = record.Season, PrevDivision = record.Division, PrevPoints = points,
                PrevWins = record.Wins, PrevLosses = record.Losses,
                PrevOvertimeLosses = record.OvertimeLosses, PrevTies = record.Ties,
                LastGamePoints = record.LastGamePoints, LastState = state,
                Promotions = record.Promotions + (next < record.Division ? 1 : 0),
                Relegations = record.Relegations + (next > record.Division ? 1 : 0),
                Holds = record.Holds + (next == record.Division && !title ? 1 : 0),
                Titles = record.Titles + (title ? 1 : 0),
                LeaguesWon = record.LeaguesWon + (title && record.Division == 1 ? 1 : 0),
                BestDivision = better ? record.Division : record.BestDivision,
                BestPoints = better ? points : record.BestPoints,
                PastWins = record.PastWins + record.Wins, PastLosses = record.PastLosses + record.Losses,
                PastOvertimeLosses = record.PastOvertimeLosses + record.OvertimeLosses,
                PastTies = record.PastTies + record.Ties,
                PastGoalsFor = record.PastGoalsFor + record.GoalsFor,
                PastGoalsAgainst = record.PastGoalsAgainst + record.GoalsAgainst,
            };
        }
        await Save(userId, record);
        if (reward > 0) await ZamboniUltimateTeam.HutHelper.Deposit(userId, reward);
        Logger.Info($"HUT season: {userId} {(reward > 0 ? $"season over, {reward} coins, " : "")}" +
                    $"season {record.Season} division {record.Division} {record.Wins}-{record.Losses}-{record.OvertimeLosses}");
    }

    // EASHL asks for a club by its club id (HUT by the player's Blaze id): the club's record.
    private static Record? ClubRecord(SeasonMemberRequest request)
    {
        if (request.mMemberId <= 0 || request.mMemberId > uint.MaxValue || Clubs.Get((uint)request.mMemberId) == null)
            return null;
        var (wins, losses, otl) = Clubs.Record((uint)request.mMemberId);
        return new Record { Wins = wins, Losses = losses, OvertimeLosses = otl };
    }

    private static long MemberId(SeasonMemberRequest request, BlazeRpcContext context) =>
        request.mMemberId != 0
            ? request.mMemberId
            : ServerManager.GetServerPlayerByConnectionId(context.Connection.ID)?.UserIdentification.mBlazeId ?? 0;

    // A club's season: the current one's games and goals, and how the last one ended.
    public class Record
    {
        public int Season { get; set; } = 1;
        public int Division { get; set; } = Divisions;
        public int Wins { get; set; }
        public int Losses { get; set; }
        public int OvertimeLosses { get; set; }
        public int Ties { get; set; }
        public int GoalsFor { get; set; }
        public int GoalsAgainst { get; set; }
        public int PrevSeason { get; set; }
        public int PrevWins { get; set; }
        public int PrevLosses { get; set; }
        public int PrevOvertimeLosses { get; set; }
        public int PrevTies { get; set; }
        public int PrevPoints { get; set; }
        public int PrevDivision { get; set; }
        // The points of the club's latest game (the post-game bar grows from before it).
        public int LastGamePoints { get; set; }
        // The career, for getOverallSeasonInfo: how the last season ended (SeasonState, 0 = none
        // yet), promotions, relegations, holds, titles (LeaguesWon: titles of division 1), the
        // best finish (-1 = no season finished) and the finished seasons' totals.
        public int LastState { get; set; }
        public int Promotions { get; set; }
        public int Relegations { get; set; }
        public int Holds { get; set; }
        public int Titles { get; set; }
        public int LeaguesWon { get; set; }
        public int BestDivision { get; set; } = -1;
        public int BestPoints { get; set; }
        public int PastWins { get; set; }
        public int PastLosses { get; set; }
        public int PastOvertimeLosses { get; set; }
        public int PastTies { get; set; }
        public int PastGoalsFor { get; set; }
        public int PastGoalsAgainst { get; set; }

        public int Games => Wins + Losses + OvertimeLosses + Ties;
        public int Points => Wins * PointsWin + OvertimeLosses * PointsOvertimeLoss + Ties * PointsTie + Losses * PointsLoss;

        // The season's points at its pace (the hub's "Projected"); -1 = N/A (no game yet).
        private static int Projected(int points, int games) => games > 0 ? points * GamesPerSeason / games : -1;

        public CurrentSeasonInfo Info()
        {
            var before = Games > 0 ? Points - LastGamePoints : 0;
            return new CurrentSeasonInfo
            {
                mSeason = Season,
                mDivision = Wire(Division),
                mWins = Wins,
                mLosses = Losses,
                mOvertimeLosses = OvertimeLosses,
                mTies = Ties,
                mGamesPlayed = Games,
                mGoalsFor = GoalsFor,
                mGoalsAgainst = GoalsAgainst,
                mSeasonPoints = Points,
                mRankingPoints = Points,
                mProjectedPoints = Projected(Points, Games),
                mPrevPoints = before,
                mPrevProjectedPoints = Projected(before, Games - 1),
                mPrevWins = PrevWins,
                mPrevLosses = PrevLosses,
                mPrevOvertimeLosses = PrevOvertimeLosses,
                mPrevTies = PrevTies,
            };
        }

        public OverallSeasonInfo Overall() => new()
        {
            mTitlesWon = Titles,
            mLeaguesWon = LeaguesWon,
            mPromotions = Promotions,
            mHolds = Holds,
            mRelegations = Relegations,
            mRankingPoints = Points,
            mDivision = Wire(Division),
            mPrevDivision = Wire(PrevDivision),
            mBestDivision = Wire(BestDivision),
            mBestPoints = BestPoints,
            // The last season's end while the next has no game yet (the result panel), else mid-season.
            mState = Games == 0 ? LastState : 0,
            mSeason = Season,
            mWins = PastWins + Wins,
            mLosses = PastLosses + Losses,
            mTies = PastTies + Ties,
            mOvertimeLosses = PastOvertimeLosses + OvertimeLosses,
            mPrevWins = PrevWins,
            mPrevLosses = PrevLosses,
            mPrevTies = PrevTies,
            mPrevOvertimeLosses = PrevOvertimeLosses,
            mGoalsFor = PastGoalsFor + GoalsFor,
            mGoalsAgainst = PastGoalsAgainst + GoalsAgainst,
            mStarLevel = 0,
            mGroupTitles = new SortedDictionary<int, int> { [1] = Titles },
            mCupResults = new SortedDictionary<int, CupResults>(),
        };

        // A record from before the career fields (2026-11-28) that already finished a season: its
        // last season is known (Prev*), the ones before it are not.
        public void Backfill()
        {
            if (PrevSeason <= 0 || BestDivision >= 0) return;
            BestDivision = PrevDivision;
            BestPoints = PrevPoints;
            PastWins = PrevWins;
            PastLosses = PrevLosses;
            PastOvertimeLosses = PrevOvertimeLosses;
            PastTies = PrevTies;
            var title = PrevPoints >= DivisionOf(PrevDivision).mTitlePoints;
            if (title) Titles = 1;
            if (title && PrevDivision == 1) LeaguesWon = 1;
            if (Division < PrevDivision) Promotions = 1;
            else if (Division > PrevDivision) Relegations = 1;
            else if (!title) Holds = 1;
            LastState = title ? 2 : Division < PrevDivision ? 4 : Division > PrevDivision ? 6 : 8;
        }
    }

    public static async Task<Record> Load(long userId)
    {
        if (userId == 0 || !Program.Database.isEnabled) return new Record();
        var json = await Database.GetUserSetting(userId, SettingKey);
        try
        {
            var record = string.IsNullOrEmpty(json) ? new Record() : JsonSerializer.Deserialize<Record>(json) ?? new Record();
            record.Backfill();
            return record;
        }
        catch (JsonException)
        {
            return new Record();
        }
    }

    public static Task Save(long userId, Record record) =>
        userId == 0 || !Program.Database.isEnabled
            ? Task.CompletedTask
            : Database.SetUserSetting(userId, SettingKey, JsonSerializer.Serialize(record));

    public override Type GetCommandRequestType(SportsSeasonsComponentCommand command) => command switch
    {
        SportsSeasonsComponentCommand.getSeasonConfig => typeof(SeasonConfigRequest),
        SportsSeasonsComponentCommand.getCurrentSeasonInfo => typeof(SeasonMemberRequest),
        SportsSeasonsComponentCommand.getOverallSeasonInfo => typeof(SeasonMemberRequest),
        SportsSeasonsComponentCommand.getRecentGames => typeof(SeasonMemberRequest),
        SportsSeasonsComponentCommand.getDivisionSizes => typeof(DivisionSizesRequest),
        _ => typeof(NullStruct)
    };

    public override Type GetCommandResponseType(SportsSeasonsComponentCommand command) => command switch
    {
        SportsSeasonsComponentCommand.getSeasonConfig => typeof(SeasonConfig),
        SportsSeasonsComponentCommand.getCurrentSeasonInfo => typeof(CurrentSeasonInfo),
        SportsSeasonsComponentCommand.getOverallSeasonInfo => typeof(OverallSeasonInfo),
        SportsSeasonsComponentCommand.getRecentGames => typeof(RecentGames),
        SportsSeasonsComponentCommand.getDivisionSizes => typeof(DivisionSizes),
        _ => typeof(NullStruct)
    };

    public override Type GetCommandErrorResponseType(SportsSeasonsComponentCommand command) => typeof(NullStruct);

    public override Type GetNotificationType(SportsSeasonsComponentNotification notification) => typeof(NullStruct);
}

[TdfStruct]
public struct SeasonConfigRequest
{
    [TdfMember("SEAS")] public int mSeason;
}

[TdfStruct]
public struct SeasonMemberRequest
{
    [TdfMember("MID")] public long mMemberId;  // the club (its Blaze id)
    [TdfMember("SEAS")] public int mSeason;
}

[TdfStruct]
public struct CurrentSeasonInfo
{
    [TdfMember("CDIV")] public int mDivision;
    [TdfMember("GA")] public int mGoalsAgainst;
    [TdfMember("GL")] public int mGoalsFor;
    [TdfMember("GP")] public int mGamesPlayed;
    [TdfMember("LOSS")] public int mLosses;
    [TdfMember("OTL")] public int mOvertimeLosses;
    [TdfMember("PLOS")] public int mPrevLosses;
    [TdfMember("POTL")] public int mPrevOvertimeLosses;
    [TdfMember("PPPT")] public int mPrevProjectedPoints;  // projected before the latest game
    [TdfMember("PPTS")] public int mProjectedPoints;      // the hub's "Projected" (guest projPoints; -1 = N/A)
    [TdfMember("PSEA")] public int mPrevPoints;           // points before the latest game (guest prevPoints)
    [TdfMember("PTIE")] public int mPrevTies;
    [TdfMember("PWIN")] public int mPrevWins;
    [TdfMember("RPTS")] public int mRankingPoints;
    [TdfMember("SEA")] public int mSeason;
    [TdfMember("SPTS")] public int mSeasonPoints;
    [TdfMember("TIE")] public int mTies;
    [TdfMember("WIN")] public int mWins;
}

[TdfStruct]
public struct Division
{
    [TdfMember("ABBR")] public string mAbbreviation;
    [TdfMember("CID")] public int mCupId;
    [TdfMember("DID")] public int mId;
    [TdfMember("DNAM")] public string mName;
    [TdfMember("GID")] public int mGroupId;
    [TdfMember("HPTS")] public int mHoldPoints;
    [TdfMember("LTIT")] public bool mLastTitle;
    [TdfMember("NDID")] public int mNextId;
    [TdfMember("PDID")] public int mPreviousId;
    [TdfMember("PPTS")] public int mPromotionPoints;
    [TdfMember("RWTH")] public int mRewardHold;
    [TdfMember("RWTP")] public int mRewardPromotion;
    [TdfMember("RWTR")] public int mRewardRelegation;
    [TdfMember("RWTT")] public int mRewardTitle;
    [TdfMember("SNAM")] public string mShortName;
    [TdfMember("SORN")] public string mSortName;
    [TdfMember("TPTS")] public int mTitlePoints;
}

// A division group, and a cup (the same members).
[TdfStruct]
public struct DivisionGroup
{
    [TdfMember("ASS")] public int mAssetId;
    [TdfMember("COL")] public int mColor;
    [TdfMember("ID")] public int mId;
    [TdfMember("NAM")] public string mName;
}

[TdfStruct]
public struct SeasonTrophy
{
    [TdfMember("ASS")] public int mAssetId;
    [TdfMember("DESC")] public string mDescription;
    [TdfMember("ID")] public int mId;
    [TdfMember("NAM")] public string mName;
    [TdfMember("PRIO")] public int mPriority;
    [TdfMember("STAT")] public string mStatus;
}

[TdfStruct]
public struct SeasonConfig
{
    [TdfMember("CUPL")] public List<DivisionGroup> mCups;
    [TdfMember("DIVL")] public List<Division> mDivisions;
    [TdfMember("GRPL")] public List<DivisionGroup> mGroups;
    [TdfMember("LASS")] public int mLeagueAssetId;
    [TdfMember("LSID")] public uint mLeagueSeasonId;
    [TdfMember("MGMS")] public int mMaxGames;
    [TdfMember("MPG")] public int mMatchesPerGame;
    [TdfMember("MTYP")] public int mMemberType;
    [TdfMember("NRCT")] public int mRecentCount;
    [TdfMember("PTSL")] public int mPointsLoss;
    [TdfMember("PTSO")] public int mPointsOvertimeLoss;
    [TdfMember("PTST")] public int mPointsTie;
    [TdfMember("PTSW")] public int mPointsWin;
    [TdfMember("RTHR")] public int mRelegationThreshold;
    [TdfMember("SID")] public int mSeasonId;
    [TdfMember("TRCT")] public bool mTrackCups;
    [TdfMember("TROL")] public List<SeasonTrophy> mTrophies;
    [TdfMember("ULA")] public bool mUseLeagueAsset;
    [TdfMember("UREW")] public bool mUseRewards;
}

// GetDivisionSizesRequest / Response (the game's member tables at 0x82161BEC, 0x82161BF8).
[TdfStruct]
public struct DivisionSizesRequest
{
    [TdfMember("SID")] public int mSeasonId;
}

[TdfStruct]
public struct DivisionSizes
{
    [TdfMember("DMAP")] public SortedDictionary<int, int> mDivisionSizes;  // division id -> clubs
}

// GAML is a list of RecentGame structs (guest response table 0x82161BE0, RecentGame 0x83A75000);
// an int list, even empty, carries the wrong element type on the wire.
[TdfStruct]
public struct RecentGames
{
    [TdfMember("GAML")] public List<RecentGame> mGames;
}

[TdfStruct]
public struct RecentGame
{
    [TdfMember("GRES")] public int mResult;
    [TdfMember("OID")] public long mOpponentId;
    [TdfMember("SCO")] public string mScore;
}

// getOverallSeasonInfo's reply (guest OverallSeasonInfo, member table 0x83A75060, sub_83109050;
// published by sub_831DD878, drawn by overallstatsdisplay.big).
[TdfStruct]
public struct OverallSeasonInfo
{
    [TdfMember("BDIV")] public int mBestDivision;  // -1 = no season finished yet
    [TdfMember("BPTS")] public int mBestPoints;
    [TdfMember("CDIV")] public int mDivision;
    [TdfMember("CRES")] public SortedDictionary<int, CupResults> mCupResults;  // by cup id (no cups run)
    [TdfMember("GA")] public int mGoalsAgainst;
    [TdfMember("GL")] public int mGoalsFor;
    [TdfMember("GRT")] public SortedDictionary<int, int> mGroupTitles;  // titles by division group
    [TdfMember("HOL")] public int mHolds;
    [TdfMember("LEAW")] public int mLeaguesWon;
    [TdfMember("LOSS")] public int mLosses;
    [TdfMember("OTL")] public int mOvertimeLosses;
    [TdfMember("PDIV")] public int mPrevDivision;
    [TdfMember("PLOS")] public int mPrevLosses;
    [TdfMember("POTL")] public int mPrevOvertimeLosses;
    [TdfMember("PRO")] public int mPromotions;
    [TdfMember("PTIE")] public int mPrevTies;
    [TdfMember("PWIN")] public int mPrevWins;
    [TdfMember("REL")] public int mRelegations;
    [TdfMember("RPTS")] public int mRankingPoints;
    [TdfMember("SEA")] public int mSeason;
    [TdfMember("SRAT")] public int mStarLevel;
    [TdfMember("STA")] public int mState;  // SeasonState: 0 mid-season, 2 title, 4 promoted, 6 relegated, 8 held
    [TdfMember("TIE")] public int mTies;
    [TdfMember("TITW")] public int mTitlesWon;
    [TdfMember("WIN")] public int mWins;
}

// A cup's results (guest member table 0x82161A48): times won, times eliminated.
[TdfStruct]
public struct CupResults
{
    [TdfMember("TELI")] public int mTimesEliminated;
    [TdfMember("TWON")] public int mTimesWon;
}
