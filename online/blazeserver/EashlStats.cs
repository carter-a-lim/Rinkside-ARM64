using System.Runtime.CompilerServices;
using Blaze3SDK.Blaze.Stats;
using BlazeCommon;
using NLog;
using Npgsql;
using Tdf;

namespace Zamboni3;

// EA SPORTS Hockey League's stats: the stat groups the game asks for by name (the layouts
// are ZamboniDevelopment/Zamboni3's eashl-impl work for this game). Each group is 70 stats
// wide; a stat's index is what the game reads, its name only labels it. They are counted
// from the OTP game reports (reports_otp: a column per report field, made as reports come).
//
// The game asks for a group once per position, in its own order and without saying which
// (key scope "pos": 0 goalie, 1 defence, 3 left wing, 4 centre, 5 right wing, 9 every skater).
public static class EashlStats
{
    private static readonly Logger Logger = LogManager.GetCurrentClassLogger();

    private static readonly BlazeObjectType User = new(0x7802, 1);
    private const int Width = 70;
    private const int AllSkaters = 9;

    // A stat: its index and name, and how it is counted from the player's OTP club games: the
    // games, the sum of a report column, the games a condition on the report holds in (Column is
    // the condition), the pro's wins (Column says the pro won) and losses (the games at Scope where
    // Column, the test for no win, holds), both by the pro's part in the match (MidMatchResults: a
    // leaver lost, a pro who came in during it cannot lose), or (Last10) its average over the last 10 games at Pos.
    // Xp: the player level's XP (Level below), summed over the games since EashlLevelSince; LastXp: one
    // part of the latest such game's XP (Column: "id" its game id, "game", "win", "grade", "stats").
    private enum Kind { Games, Sum, Wins, Losses, Where, Last10, Xp, LastXp }

    private record Stat(int Index, string Name, Kind Kind, string Column = "", int Pos = 0, string Scope = "");

    // Unscoped: asked for by club, not position (the club roster), counted over every skater position.
    // Ranked: only the ranked (true) or unranked (false) games; null = every game.
    // TeamPlay: every team game in reports_otp (Online Team Play with Club Rules on or off, Drop-In,
    // club games) in place of only the EASHL ones (eashl_games, Club Rules on). The game type does
    // not tell them apart: a Team Play lobby game with Club Rules on reports gameType5, as a club
    // game does; gameType3 is Team Play with Club Rules off.
    private record StatGroup(int[] PosOrder, Stat[] Stats, int Width = Width, bool Unscoped = false, bool? Ranked = null,
                             bool TeamPlay = false);

    private static Stat Sum(int index, string name, string column) => new(index, name, Kind.Sum, column);
    private static Stat Games(int index, string name) => new(index, name, Kind.Games);
    private static Stat Where(int index, string name, string condition) => new(index, name, Kind.Where, condition);
    private static Stat Wins(int index, string name, string column) => new(index, name, Kind.Wins, column);
    private static Stat Losses(int index, string name, string scope, string winless) => new(index, name, Kind.Losses, winless, Scope: scope);

    // The game reports a win (swin, gwin, got for a goalie's overtime loss) but never a loss:
    // slos and glos are always 0. A loss is a counted game the pro did not win.
    private const string SkaterWinless = "COALESCE(swin, 0) = 0";
    private const string GoalieWinless = "COALESCE(gwin, 0) = 0 AND COALESCE(got, 0) = 0";
    private const string SkaterLoss = "post <> 0 AND " + SkaterWinless;
    private const string GoalieLoss = "post = 0 AND " + GoalieWinless;

    private static readonly Stat[] Tracker =
    {
        Games(0, "SkaterGamesPlayed"), Wins(5, "SkaterWins", "swin"), Losses(6, "SkaterLosses", "post <> 0", SkaterWinless),
        Sum(7, "Goals", "sgls"), Sum(8, "Assists", "sass"), Sum(9, "GameWinningGoals", "sgwg"),
        Sum(10, "PowerplayGoals", "sppg"), Sum(11, "ShorthandedGoals", "sshg"), Sum(12, "PlusMinus", "splu"),
        Sum(13, "PenaltyMinutes", "spim"), Sum(14, "Offsides", "soff"), Sum(15, "Fights", "sfgt"),
        Sum(16, "FightsWon", "sftw"), Sum(17, "Faceoffs", "sfot"), Sum(18, "FaceoffWins", "sfow"),
        Sum(19, "Hits", "shit"), Sum(20, "BlockedShots", "sbs"), Sum(21, "Shots", "ssht"),
        Sum(22, "DekeAttempts", "sdkm"), Sum(23, "SuccessfulDekes", "sdek"), Sum(24, "Turnovers", "sgva"),
        Sum(25, "Takeaways", "stak"), Sum(26, "GoodShots", "sscc"), Sum(27, "GoalsScreeningGoalie", "sscg"),
        Games(28, "GoalieGamesPlayed"), Wins(33, "GoalieWins", "gwin"), Losses(34, "GoalieLosses", "post = 0", GoalieWinless),
        Sum(35, "OvertimeLosses", "got"), Sum(36, "ShotsAgainst", "gsht"), Sum(37, "Saves", "gsav"),
        Sum(38, "Shutouts", "gso"), Sum(39, "ShutoutPeriods", "gsop"), Sum(40, "GoalieMinutes", "gmin"),
        Sum(41, "DesperationSaves", "gdsv"), Sum(42, "BreakawayShots", "gbsh"), Sum(43, "BreakawaySaves", "gbsv"),
        Sum(44, "PenaltyShots", "gpns"), Sum(45, "PenaltyShotSaves", "gpsv"),
    };

    // The club rules ratings: the average of the last 10 games' grades at that position.
    private static Stat[] Ratings()
    {
        var stats = new List<Stat>();
        void Add(int index, string what, (string Overall, string Position, string TeamPlay, string Stats) cols, int pos)
        {
            var names = new[] { "Overall", "Position", "TeamPlay", "Stats" };
            var columns = new[] { cols.Overall, cols.Position, cols.TeamPlay, cols.Stats };
            for (var i = 0; i < 4; ++i)
                stats.Add(new Stat(index + i, $"Rating_{what}_{names[i]}", Kind.Last10, columns[i], pos));
        }
        var skater = ("sovr", "spos", "stem", "ssta");
        Add(2, "Skater", skater, AllSkaters);
        Add(8, "Goalie", ("govr", "gpos", "gtem", "gsta"), 0);
        Add(12, "LW", skater, 3);
        Add(16, "RW", skater, 5);
        Add(20, "C", skater, 4);
        Add(24, "D", skater, 1);
        return stats.ToArray();
    }

    private static readonly int[] Positions = { 4, 3, 5, 1, 2, 0, 9 };

    private static readonly Dictionary<string, StatGroup> Groups = new()
    {
        // The Performance Tracker shows these two added together (its career): each game in one of them
        // (both counting every game showed every stat twice).
        ["StatPerformanceTracker"] = new StatGroup(Positions, Tracker, Ranked: false),
        ["StatPerformanceTrackerRankedOTP"] = new StatGroup(Positions, Tracker, Ranked: true),
        ["StatClubRulesPlayer"] = new StatGroup(new[] { AllSkaters }, Ratings()),
        // The club roster's columns: each member's skater career.
        ["ClubMemberStats"] = new StatGroup(new[] { AllSkaters }, new[]
        {
            Games(0, "SkaterGamesPlayed"), Sum(1, "Goals", "sgls"), Sum(2, "Assists", "sass"),
            Sum(3, "PlusMinus", "splu"), Sum(4, "PenaltyMinutes", "spim"), Sum(5, "Hits", "shit"),
        }, 6, Unscoped: true),
        ["StatClubRulesPlayerPrev"] = new StatGroup(new[] { AllSkaters }, Ratings()),
        // The hub's "EASHL games played to date": asked for entity 0, with no position.
        // The hub's "EASHL games played to date" and active clubs: asked for entity 0, no position;
        // the game looks the stats up by these names.
        ["GlobalStats"] = new StatGroup(Array.Empty<int>(), new[] { Games(0, "TotalClubGames"), Games(1, "TotalActiveClubs") }, 3),
    };

    private static readonly Dictionary<string, string[]> Columns = new()
    {
        ["ClubMemberStats"] = new[] { "GP", "G", "A", "+/-", "PIM", "HITS" },
    };

    public static KeyScopes KeyScopes() => new()
    {
        mKeyScopesMap = new SortedDictionary<string, KeyScopeItem>
        {
            ["pos"] = new KeyScopeItem
            {
                mAggregateKeyValue = 0, mEnableAggregation = false,
                mKeyScopeValues = new SortedDictionary<long, long> { { 0, 10 } }
            },
            // The club roster's member stats are kept per club (the game fills in the club id).
            ["club"] = new KeyScopeItem
            {
                mAggregateKeyValue = 0, mEnableAggregation = false,
                mKeyScopeValues = new SortedDictionary<long, long> { { 0, int.MaxValue } }
            }
        }
    };

    public static IEnumerable<string> GroupNames => Groups.Keys;

    public static StatGroupResponse Group(string name)
    {
        Groups.TryGetValue(name, out var group);
        if (group == null) Logger.Warn($"EASHL: unknown stat group {name}");
        var stats = group?.Stats.ToDictionary(s => s.Index, s => s.Name) ?? new Dictionary<int, string>();
        return new StatGroupResponse
        {
            mName = name, mDesc = name, mCategoryName = name, mMetadata = name,
            mEntityType = group?.PosOrder.Length == 0 ? new BlazeObjectType() : User,
            mKeyScopeNameValueMap = Scopes(group),
            mStatDescs = Enumerable.Range(0, group?.Width ?? Width).Select(i =>
            {
                var statName = stats.TryGetValue(i, out var n) ? n : $"UNKNOWN_{i}";
                // A roster's columns (ClubMemberStats) are laid out from these, as a board's are.
                if (Columns.TryGetValue(name, out var cols) && i < cols.Length)
                    return new StatDescSummary
                    {
                        mCategory = name, mDefaultValue = "0", mDerived = false, mFormat = "%d",
                        mKind = "~num", mLongDesc = cols[i], mMetadata = "center|62", mName = statName, mShortDesc = cols[i],
                        mType = 0
                    };
                return new StatDescSummary
                {
                    mCategory = name, mDefaultValue = "0", mDerived = false, mFormat = "%d",
                    mKind = "", mLongDesc = statName, mMetadata = statName, mName = statName, mShortDesc = statName,
                    mType = 1
                };
            }).ToList()
        };
    }

    // The stats a group leaves undefined: 67, as the upstream work found the game wants them.
    private static long[] Unset()
    {
        var values = new long[Width];
        Array.Fill(values, 67);
        return values;
    }

    // A scope's value in a group: -2 = the caller must give it (the roster gives its club id;
    // the game counts these against the values it passes), -1 = it may.
    private static SortedDictionary<string, long> Scopes(StatGroup? group) =>
        group is { Unscoped: true } ? new() { { "club", -2 } } : new() { { "pos", -1 } };

    public static StatGroupList GroupList() => new()
    {
        mGroups = Groups.Select(g => new StatGroupSummary
        {
            mName = g.Key, mDesc = g.Key, mMetadata = g.Key,
            mKeyScopeNameValueMap = Scopes(g.Value)
        }).ToList()
    };

    private static readonly ConditionalWeakTable<BlazeServerConnection, Dictionary<string, int>> NextPos = new();

    // The position this request is for: the next in the group's order, per connection.
    private static int Position(BlazeServerConnection connection, string groupName, StatGroup group)
    {
        var counters = NextPos.GetOrCreateValue(connection);
        lock (counters)
        {
            counters.TryGetValue(groupName, out var ordinal);
            counters[groupName] = (ordinal + 1) % group.PosOrder.Length;
            return group.PosOrder[ordinal];
        }
    }

    // The most ids one stats request is answered for: a club's whole roster (Clubs.MaxMembers)
    // and some. Each id is a database query; the list is the client's.
    public const int MaxIds = 64;

    public static async Task<KeyScopedStatValues> Values(GetStatsByGroupRequest request, BlazeServerConnection connection)
    {
        var ids = (request.mEntityIds ?? new List<long>()).Take(MaxIds);
        Groups.TryGetValue(request.mGroupName ?? "", out var group);
        var pos = -1;
        int? scoped = request.mKeyScopeNameValueMap != null && request.mKeyScopeNameValueMap.TryGetValue("pos", out var p) ? (int)p : null;
        if (group is { PosOrder.Length: > 0, Unscoped: false }) pos = scoped ?? Position(connection, request.mGroupName!, group);

        var list = new List<EntityStats>();
        foreach (var id in ids)
        {
            var values = Unset();
            if (group != null)
            {
                try { values = group.PosOrder.Length == 0 ? await Global(group) : await Count(id, group.Unscoped ? AllSkaters : pos, group); }
                catch (Exception e) { Logger.Warn($"EASHL: stats {request.mGroupName} for {id}: {e.Message}"); }
            }
            TestOverride(request.mGroupName ?? "", values);
            list.Add(new EntityStats
            {
                mEntityId = id, mEntityType = group?.PosOrder.Length == 0 ? new BlazeObjectType() : User, mPeriodOffset = request.mPeriodOffset,
                mStatValues = values.Select(v => v.ToString()).ToList()
            });
        }
        return new KeyScopedStatValues
        {
            mGroupName = request.mGroupName, mKeyString = request.mKeyScopeNameValueMap != null && request.mKeyScopeNameValueMap.TryGetValue("club", out var club)
                ? "club=" + club : pos == -1 ? "No_Scope_Defined" : "pos=" + pos,
            mLast = true, mViewId = request.mViewId,
            mStatValues = new StatValues { mEntityAggrList = new List<EntityStatAggregates>(), mEntityStatsList = list }
        };
    }


    // Test switch RINKSIDE_TEST_STATS="Group:index=value,index=value;Group2:...": those values for every player.
    private static void TestOverride(string group, long[] values)
    {
        var spec = Environment.GetEnvironmentVariable("RINKSIDE_TEST_STATS");
        if (string.IsNullOrEmpty(spec)) return;
        foreach (var part in spec.Split(';'))
        {
            var colon = part.IndexOf(':');
            if (colon < 0 || part[..colon] != group) continue;
            foreach (var pair in part[(colon + 1)..].Split(','))
                if (pair.Split('=') is [var i, var v] && int.TryParse(i, out var index) && long.TryParse(v, out var value)
                    && index >= 0 && index < values.Length)
                    values[index] = value;
        }
    }

    // Every player's stats at once: GlobalStats counts the EASHL games (each game once) and the clubs.
    private static async Task<long[]> Global(StatGroup group)
    {
        var values = new long[group.Width];
        if (!Program.Database.isEnabled) return values;
        await using var conn = new NpgsqlConnection(Database.ConnectionString);
        await conn.OpenAsync();
        if ((await Database.Columns(conn, "reports_otp")).Contains("post"))
        {
            await using var cmd = new NpgsqlCommand(
                "SELECT COUNT(DISTINCT game_id) FROM reports_otp WHERE post IS NOT NULL " +
                "AND game_id IN (SELECT game_id FROM eashl_games)", conn);
            values[0] = Convert.ToInt64(await cmd.ExecuteScalarAsync() ?? 0L);
        }
        values[1] = Clubs.Counts().Clubs;
        return values;
    }

    // A skater's career line for the club screens' player boards: GP, G, A, PTS, +/-.
    public static async Task<long[]> Career(long userId)
    {
        var v = await Count(userId, AllSkaters, Groups["StatPerformanceTracker"] with { Ranked = null });
        return new[] { v[0], v[7], v[8], v[7] + v[8], v[12] };
    }

    // Every position, the goalie's too (the lobby player card's line).
    private const int AllPositions = 10;

    // A game that went to overtime or a shootout (games.ovrt / games.shoo, from its report). No
    // comma in it: Count's Where conditions name reports_otp columns before commas.
    private const string Overtime = "game_id IN (SELECT game_id FROM games WHERE ovrt > 0 OR shoo > 0)";

    // The lobby player card's line (online/client/profile/otp_card.cpp): the player's team games (Online Team
    // Play with Club Rules on or off, Drop-In, club games), every finished one, at every position. Not only the ranked ones: no
    // Team Play game is ranked (ResultForwarder.IsRanked rates matchmade Online Versus only), so a
    // ranked filter left every card at 0-0-0. A skater's game not won is an overtime loss when it
    // went to overtime or a shootout; a goalie's is when the report says so (got).
    // Goals and assists apart too: the EASHL scorer banner (online/client/scorer_banner.cpp).
    // The player level too (Level): one level for skating and goaltending, from the XP of the team
    // games since EashlLevelSince.
    // Last: the latest counted game's XP in parts (the post-match level card, online/client/profile/level_card.h).
    public record OtpLine(long Games, long Wins, long Losses, long OvertimeLosses, long Points, long Goals, long Assists,
                          long Xp, PlayerLevel Level, LastGameXp Last);

    // The latest game that gave XP: its id (0: none) and its XP for playing, winning, the grade, the stats.
    public record LastGameXp(long GameId, long Game, long Win, long Grade, long Stats);

    public static async Task<OtpLine> TeamPlayLine(long userId)
    {
        var overtime = Program.Database.isEnabled && await HasOvertimeColumns() ? Overtime : "FALSE";
        var line = new[]
        {
            Games(0, "GamesPlayed"), Sum(1, "SkaterWins", "swin"), Sum(2, "GoalieWins", "gwin"),
            Where(3, "SkaterLosses", SkaterLoss), Where(4, "SkaterOvertimeLosses", $"{SkaterLoss} AND {overtime}"),
            Where(5, "GoalieLosses", GoalieLoss), Sum(6, "GoalieOvertimeLosses", "got"),
            Sum(7, "Goals", "sgls"), Sum(8, "Assists", "sass"), new Stat(9, "LevelXp", Kind.Xp),
            new Stat(10, "LastGame", Kind.LastXp, "id"), new Stat(11, "LastXpGame", Kind.LastXp, "game"),
            new Stat(12, "LastXpWin", Kind.LastXp, "win"), new Stat(13, "LastXpGrade", Kind.LastXp, "grade"),
            new Stat(14, "LastXpStats", Kind.LastXp, "stats"),
        };
        var v = await Count(userId, AllPositions, new StatGroup(new[] { AllPositions }, line, TeamPlay: true));
        return new OtpLine(v[0], v[1] + v[2], v[3] - v[4] + v[5], v[4] + v[6], v[7] + v[8], v[7], v[8], v[9], Level(v[9]),
                           new LastGameXp(v[10], v[11], v[12], v[13], v[14]));
    }

    // ---- Player level (one per player, skater and goalie alike; levels 1..MaxLevel) ----
    // Every finished team game (the same games as the line above) played since EashlLevelSince gives
    // XP: 100 for the game, 50 for a win, the game's Club Rules overall grade (sovr / govr, 0..100) and
    // up to 100 for what the player did (a skater: goal 15, assist 10, hit 2; a goalie: save 1,
    // shutout 25). At most 350 a game. Level L to L+1 takes 400 + 20 (L - 1) XP: about 2 games for
    // level 2, 136,620 XP (some 650 games) for 100. The Rust port (eashl_stats.rs) and the docs
    // (documentation/servers/blaze.md "EASHL player level") keep the same numbers.
    public const int MaxLevel = 100;

    // Into = XP since this level began; Next = XP this level takes (0 at MaxLevel).
    public record PlayerLevel(int Number, long Into, long Next);

    public static long XpForLevel(int level) => 400 + 20L * (level - 1);

    public static PlayerLevel Level(long xp)
    {
        xp = Math.Max(0, xp);
        var level = 1;
        while (level < MaxLevel && xp >= XpForLevel(level))
        {
            xp -= XpForLevel(level);
            ++level;
        }
        return level == MaxLevel ? new PlayerLevel(level, 0, 0) : new PlayerLevel(level, xp, XpForLevel(level));
    }

    // The games from this moment on give XP (ZamboniConfig.EashlLevelSince, UTC; everyone starts at 1).
    private static string LevelSince()
    {
        var since = Program.ZamboniConfig.EashlLevelSince;
        if (!DateTime.TryParse(since, System.Globalization.CultureInfo.InvariantCulture,
                System.Globalization.DateTimeStyles.AdjustToUniversal | System.Globalization.DateTimeStyles.AssumeUniversal, out var at))
        {
            Logger.Warn($"EashlLevelSince \"{since}\" is not a date: no game gives level XP");
            at = DateTime.MaxValue.AddDays(-1);
        }
        return at.ToString("yyyy-MM-dd HH:mm:ss", System.Globalization.CultureInfo.InvariantCulture);
    }

    // One report row's XP (the rules above), on reports_otp's columns (col: 0 for one not made yet).
    private static string GameXp(Func<string, string> col) =>
        $"({GameXpPart(col, "game")} + {GameXpPart(col, "win")} + {GameXpPart(col, "grade")} + {GameXpPart(col, "stats")})";

    // One part of a report row's XP: "game" (100), "win" (50), "grade" (0..100), "stats" (0..100); "id" its game id.
    private static string GameXpPart(Func<string, string> col, string part)
    {
        string N(string c) => $"GREATEST(COALESCE({col(c)}, 0), 0)";
        return part switch
        {
            "game" => "100",
            "win" => $"CASE WHEN (CASE WHEN post = 0 THEN {N("gwin")} ELSE {N("swin")} END) > 0 THEN 50 ELSE 0 END",
            "grade" => $"LEAST(CASE WHEN post = 0 THEN {N("govr")} ELSE {N("sovr")} END, 100)",
            "stats" => $"CASE WHEN post = 0 THEN LEAST({N("gsav")} + 25 * {N("gso")}, 100) " +
                       $"ELSE LEAST(15 * {N("sgls")} + 10 * {N("sass")} + 2 * {N("shit")}, 100) END",
            _ => "game_id",
        };
    }

    private static async Task<bool> HasOvertimeColumns()
    {
        await using var conn = new NpgsqlConnection(Database.ConnectionString);
        await conn.OpenAsync();
        var columns = await Database.Columns(conn, "games");
        return columns.Contains("ovrt") && columns.Contains("shoo");
    }

    private static string AtPosition(int pos) => pos switch
    {
        AllPositions => "TRUE",
        AllSkaters => "post <> 0",
        0 or 1 or 3 or 4 or 5 => $"post = {pos}",
        _ => "FALSE"
    };

    // A player on the club screens' Player Stats boards: every pro with an EASHL game as a skater or
    // as a goalie. Ratings (overall, position, team play, stats) are the last 10 games' averages (0:
    // none); Xp is the player level's, every position's.
    public record BoardPlayer(long Id, string Name, string Club, long Games = 0, long Wins = 0, long Losses = 0, long Otl = 0,
                              long Goals = 0, long Assists = 0, long PlusMinus = 0, long ShotsAgainst = 0, long Saves = 0,
                              long Shutouts = 0, long Minutes = 0, long[]? Ratings = null, long Xp = 0);

    // Everyone's line for the Player Stats boards, by the same query as one player's (CountSql), so a
    // board and a career never disagree. The callers keep it a while (StatsComponent.BoardPlayers).
    public static async Task<List<BoardPlayer>> BoardPlayers(bool goalies)
    {
        var all = new List<BoardPlayer>();
        if (!Program.Database.isEnabled) return all;
        var overtime = await HasOvertimeColumns() ? Overtime : "FALSE";
        await using var conn = new NpgsqlConnection(Database.ConnectionString);
        await conn.OpenAsync();
        var columns = await Database.Columns(conn, "reports_otp");
        if (!columns.Contains("post") || !columns.Contains("swin")) return all;
        var pos = goalies ? 0 : AllSkaters;
        Stat Last(string column) => new(0, "", Kind.Last10, column, pos);
        // A skater's losses here count the overtime ones, a goalie's do not (TeamPlayLine).
        var stats = goalies
            ? new[]
            {
                Games(0, ""), Sum(0, "", "gwin"), Where(0, "", GoalieLoss), Sum(0, "", "got"), Sum(0, "", "sgls"), Sum(0, "", "sass"),
                Sum(0, "", "splu"), Sum(0, "", "gsht"), Sum(0, "", "gsav"), Sum(0, "", "gso"), Sum(0, "", "gmin"),
                Last("govr"), Last("gpos"), Last("gtem"), Last("gsta")
            }
            : new[]
            {
                Games(0, ""), Sum(0, "", "swin"), Where(0, "", SkaterLoss), Where(0, "", $"{SkaterLoss} AND {overtime}"), Sum(0, "", "sgls"),
                Sum(0, "", "sass"), Sum(0, "", "splu"), Last("sovr"), Last("spos"), Last("stem"), Last("ssta")
            };
        var one = await CountSql(conn, columns, pos, new StatGroup(new[] { pos }, stats), "u.user_id");
        var xp = await CountSql(conn, columns, AllPositions,
            new StatGroup(new[] { AllPositions }, new[] { new Stat(0, "", Kind.Xp) }, TeamPlay: true), "u.user_id");
        var names = string.Join(", ", stats.Select((_, i) => $"s{i}"));
        await using var query = new NpgsqlCommand(
            "SELECT CAST(u.user_id AS BIGINT), COALESCE(k.name, m.name, u.user_id::text), COALESCE(c.name, ''), l.xp, x.* " +
            $"FROM (SELECT DISTINCT user_id FROM reports_otp WHERE {AtPosition(pos)} AND game_id IN (SELECT game_id FROM eashl_games)) u " +
            "LEFT JOIN known_users k ON k.blaze_id = u.user_id LEFT JOIN club_members m ON m.user_id = u.user_id " +
            $"LEFT JOIN clubs c ON c.club_id = m.club_id CROSS JOIN LATERAL ({one}) AS x({names}) CROSS JOIN LATERAL ({xp}) AS l(xp)", conn);
        await using var rows = await query.ExecuteReaderAsync();
        while (await rows.ReadAsync())
        {
            long V(int i) => rows.GetInt64(4 + i);
            if (V(0) <= 0) continue;
            var player = new BoardPlayer(rows.GetInt64(0), rows.GetString(1), rows.GetString(2), V(0), V(1), V(2), V(3), V(4), V(5), V(6),
                Xp: rows.GetInt64(3));
            all.Add(goalies
                ? player with { ShotsAgainst = V(7), Saves = V(8), Shutouts = V(9), Minutes = V(10), Ratings = new[] { V(11), V(12), V(13), V(14) } }
                : player with { Losses = V(2) - V(3), Ratings = new[] { V(7), V(8), V(9), V(10) } });
        }
        return all;
    }

    private static async Task<long[]> Count(long userId, int pos, StatGroup group)
    {
        var values = Unset();
        foreach (var stat in group.Stats) values[stat.Index] = 0;
        if (!Program.Database.isEnabled) return values;
        await using var conn = new NpgsqlConnection(Database.ConnectionString);
        await conn.OpenAsync();
        var columns = await Database.Columns(conn, "reports_otp");
        // No game has reported these yet: nothing to count.
        if (!columns.Contains("post") || !columns.Contains("swin")) return values;
        await using var query = new NpgsqlCommand(await CountSql(conn, columns, pos, group, "@uid"), conn);
        query.Parameters.AddWithValue("uid", (decimal)userId);
        await using var rows = await query.ExecuteReaderAsync();
        if (!await rows.ReadAsync()) return values;
        for (var i = 0; i < group.Stats.Length; ++i) values[group.Stats[i].Index] = rows.GetInt64(i);
        return values;
    }

    // The query for a group's stats of one player (user: the SQL that names them), in the stats' order.
    private static async Task<string> CountSql(NpgsqlConnection conn, IReadOnlySet<string> columns, int pos, StatGroup group, string user)
    {
        string Col(string c) => columns.Contains(c) ? c : "0";
        string Cond(string condition) => System.Text.RegularExpressions.Regex.Replace(condition, "[a-z]+(?=,)", m => Col(m.Value));
        // An EASHL game's report counts for every pro in it, won or lost (club games, Drop-In and
        // lobby games with club rules on, ranked or not), once it has the pro's position (post)
        // and the game was played to the end: gendphase 0 on the rows of the players who sent the
        // report. A game that never reached its end (a crash or a desync wrecking the lobby: only
        // gendphase 1 or 3, gresult 11/12) counts for no one: its reports give the copies still
        // connected a win (or everyone, after a desync) and every pro who dropped a loss.
        // Reports from before gendphase was stored: someone in the game won.
        var result = columns.Contains("gendphase")
            ? "gendphase = 0"
            : $"COALESCE({Col("swin")}, 0) + COALESCE({Col("gwin")}, 0) >= 1";
        // A pro who dropped out of a game that went on (quit or disc: crashes show up as either)
        // has no result in it, even when their club won, so the game does not count for them.
        var finished = $" AND COALESCE({Col("quit")}, 0) = 0 AND COALESCE({Col("disc")}, 0) = 0";
        // A game is ranked by its report (games.rank).
        var rankedGames = "SELECT game_id FROM games WHERE COALESCE(rank, FALSE)";
        if (group.Ranked != null && !(await Database.Columns(conn, "games")).Contains("rank"))
            rankedGames = "SELECT NULL::numeric WHERE FALSE";
        var rankFilter = group.Ranked switch
        {
            true => $" AND game_id IN ({rankedGames})",
            false => $" AND game_id NOT IN ({rankedGames})",
            _ => ""
        };
        var eashl = group.TeamPlay ? "" : "game_id IN (SELECT game_id FROM eashl_games) AND ";
        var played = $"{eashl}post IS NOT NULL{finished} AND game_id IN " +
                     $"(SELECT game_id FROM reports_otp WHERE post IS NOT NULL AND {result}){rankFilter}";

        var select = group.Stats.Select(s => s.Kind switch
        {
            Kind.Games => "COUNT(*)",
            Kind.Sum => $"COALESCE(SUM({Col(s.Column)}), 0)",
            Kind.Wins => MidMatchResults.Wins(Col(s.Column)),
            Kind.Losses => MidMatchResults.Losses(s.Scope, Cond(s.Column)),
            Kind.Where => $"COUNT(*) FILTER (WHERE {Cond(s.Column)})",
            Kind.Xp => $"COALESCE(SUM({GameXp(Col)}) FILTER (WHERE created_at >= TIMESTAMP '{LevelSince()}'), 0)",
            Kind.LastXp => $"COALESCE((SELECT {GameXpPart(Col, s.Column)} FROM reports_otp WHERE user_id = {user} AND {played} " +
                           $"AND {AtPosition(pos)} AND created_at >= TIMESTAMP '{LevelSince()}' ORDER BY created_at DESC, game_id DESC LIMIT 1), 0)",
            // A grade outside 0..100 is left out: the game reports one that is no number as 0x80000000,
            // and crashes on an average made from it (#538).
            _ => $"COALESCE(ROUND((SELECT AVG({Col(s.Column)}) FROM (SELECT {Col(s.Column)} FROM reports_otp " +
                 $"WHERE user_id = {user} AND {played} AND {AtPosition(s.Pos)} AND COALESCE({Col(s.Column)}, 0) BETWEEN 0 AND 100 ORDER BY created_at DESC LIMIT 10) w)), 0)"
        });
        return $"SELECT {string.Join(", ", select.Select(x => $"CAST({x} AS BIGINT)"))} FROM reports_otp " +
               $"WHERE user_id = {user} AND {played} AND {AtPosition(pos)}";
    }
}
