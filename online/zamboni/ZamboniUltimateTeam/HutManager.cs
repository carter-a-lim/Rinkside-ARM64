using System.Text;
using Blaze3SDK;
using BlazeCommon;
using NLog;
using Npgsql;
using ZamboniUltimateTeam.Requests;
using ZamboniUltimateTeam.Structs;

namespace ZamboniUltimateTeam;

public static class HutManager
{
    private static readonly Logger Logger = LogManager.GetCurrentClassLogger();

    public static async Task<GamerInfo?> GetGamerInfo(long userId)
    {
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        const string sql = "SELECT * FROM hut_gamer_info WHERE user_id = @uid;";

        await using var cmd = new NpgsqlCommand(sql, conn);
        cmd.Parameters.AddWithValue("uid", userId);

        await using var reader = await cmd.ExecuteReaderAsync();

        if (await reader.ReadAsync())
        {
            return new GamerInfo
            {
                mCustomTactics = reader.GetString(reader.GetOrdinal("custom_tactics")),
                mTeamFormation = (uint)reader.GetInt32(reader.GetOrdinal("team_formation")),
                mKickTakers = reader.GetString(reader.GetOrdinal("kick_takers")),
                mLineup = reader.GetString(reader.GetOrdinal("lineup")),
                mLogoUrl = reader.GetString(reader.GetOrdinal("logo_url")),
                mTeamName = reader.GetString(reader.GetOrdinal("team_name")),
                mPlayoffsQualified = (uint)reader.GetInt32(reader.GetOrdinal("playoffs_qualified")),
                mPlayoffWon = (uint)reader.GetInt32(reader.GetOrdinal("playoff_won")),
                mQuickTactics = reader.GetString(reader.GetOrdinal("quick_tactics")),
                mSpecialPacksBought = (uint)reader.GetInt32(reader.GetOrdinal("special_packs_bought")),
                mTeamAbbreviation = reader.GetString(reader.GetOrdinal("team_abbreviation")),
                mTournaments = reader.GetString(reader.GetOrdinal("tournaments")),
                mTPPL = (uint)reader.GetInt32(reader.GetOrdinal("tppl")),
                mTrophies = reader.GetString(reader.GetOrdinal("trophies"))
            };
        }

        return null;
    }

    public static async Task SetGamerInfo(GamerInfo gamerInfo, long userId)
    {
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        const string sql = @"
        INSERT INTO hut_gamer_info (
            user_id, custom_tactics, team_formation, kick_takers, lineup, 
            logo_url, team_name, playoffs_qualified, playoff_won, 
            quick_tactics, special_packs_bought, team_abbreviation, 
            tournaments, tppl, trophies
        ) 
        VALUES (
            @user_id, @custom_tactics, @team_formation, @kick_takers, @lineup, 
            @logo_url, @team_name, @playoffs_qualified, @playoff_won, 
            @quick_tactics, @special_packs_bought, @team_abbreviation, 
            @tournaments, @tppl, @trophies
        )
        ON CONFLICT (user_id) DO UPDATE SET
            custom_tactics = EXCLUDED.custom_tactics,
            team_formation = EXCLUDED.team_formation,
            kick_takers = EXCLUDED.kick_takers,
            lineup = EXCLUDED.lineup,
            logo_url = EXCLUDED.logo_url,
            team_name = EXCLUDED.team_name,
            playoffs_qualified = EXCLUDED.playoffs_qualified,
            playoff_won = EXCLUDED.playoff_won,
            quick_tactics = EXCLUDED.quick_tactics,
            special_packs_bought = EXCLUDED.special_packs_bought,
            team_abbreviation = EXCLUDED.team_abbreviation,
            tournaments = EXCLUDED.tournaments,
            tppl = EXCLUDED.tppl,
            trophies = EXCLUDED.trophies;";

        await using var cmd = new NpgsqlCommand(sql, conn);

        cmd.Parameters.AddWithValue("user_id", userId);
        cmd.Parameters.AddWithValue("custom_tactics", gamerInfo.mCustomTactics ?? "");
        cmd.Parameters.AddWithValue("team_formation", (int)gamerInfo.mTeamFormation);
        cmd.Parameters.AddWithValue("kick_takers", gamerInfo.mKickTakers);
        cmd.Parameters.AddWithValue("lineup", gamerInfo.mLineup);
        cmd.Parameters.AddWithValue("logo_url", gamerInfo.mLogoUrl ?? "");
        cmd.Parameters.AddWithValue("team_name", gamerInfo.mTeamName ?? "");
        cmd.Parameters.AddWithValue("playoffs_qualified", (int)gamerInfo.mPlayoffsQualified);
        cmd.Parameters.AddWithValue("playoff_won", (int)gamerInfo.mPlayoffWon);
        cmd.Parameters.AddWithValue("quick_tactics", gamerInfo.mQuickTactics);
        cmd.Parameters.AddWithValue("special_packs_bought", (int)gamerInfo.mSpecialPacksBought);
        cmd.Parameters.AddWithValue("team_abbreviation", gamerInfo.mTeamAbbreviation ?? "");
        cmd.Parameters.AddWithValue("tournaments", gamerInfo.mTournaments);
        cmd.Parameters.AddWithValue("tppl", (int)gamerInfo.mTPPL);
        cmd.Parameters.AddWithValue("trophies", gamerInfo.mTrophies);
        // RinkSide: a text field the game left out is stored empty (Npgsql needs a
        // value, and reading the row back takes every text field as a string).
        foreach (NpgsqlParameter parameter in cmd.Parameters)
            parameter.Value ??= "";

        await cmd.ExecuteNonQueryAsync();
    }

    public static async Task<GeneralInfo?> GetGeneralInfo(long userId)
    {
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        const string sql = "SELECT * FROM hut_general_info WHERE user_id = @uid;";

        await using var cmd = new NpgsqlCommand(sql, conn);
        cmd.Parameters.AddWithValue("uid", userId);

        await using var reader = await cmd.ExecuteReaderAsync();

        if (await reader.ReadAsync())
        {
            return new GeneralInfo
            {
                mCredits = UltimateTeam.Sandbox ? UltimateTeam.SandboxCredits
                    : Math.Max(reader.GetInt32(reader.GetOrdinal("pucks")), UltimateTeam.MinimumCredits),
                mStats = reader.GetFieldValue<int[]>(reader.GetOrdinal("stats")).ToList(),
            };
        }

        return null;
    }

    // The club's coins and stats, made on its first visit: the starting credits for a player's first
    // club only, once for good. Two requests at once both add what they were given (only one is given
    // the starting credits) and lose nothing paid in between.
    public static async Task<GeneralInfo> GetOrCreateGeneralInfo(long userId)
    {
        if (await GetGeneralInfo(userId) is { } known) return known;
        var generalInfo = new GeneralInfo
        {
            mCredits = await IsFirstTeam(userId) && await ClaimStartingCredits(userId) ? UltimateTeam.StartingCredits : 0,
            mStats = new List<int>()
            {
                0, //CARDHOUSE_GIS_BRONZE_PACK_BOUGHT
                0, //CARDHOUSE_GIS_SILVER_PACK_BOUGHT
                0, //CARDHOUSE_GIS_GOLD_PACK_BOUGHT
                0, //CARDHOUSE_GIS_GAMES_PLAYED
                0, //CARDHOUSE_GIS_CUPS_WON
                0, //CARDHOUSE_GIS_RESERVED_X
                0, //CARDHOUSE_GIS_RESERVED_Y
                (int)UltimateTeam.TimeNowSeconds(), //CARDHOUSE_GIS_EST_DATE
                0, //CARDHOUSE_GIS_GAMES_WON
                0, //CARDHOUSE_GIS_GAMES_LOST
                0, //CARDHOUSE_GIS_GAMES_DRAW
                0, //CARDHOUSE_GIS_PLAYER_CARDS
                0, //CARDHOUSE_GIS_NUM_STATS
            }
        };

        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        const string sql = @"
        INSERT INTO hut_general_info (
            user_id, pucks, stats
        ) 
        VALUES (
            @user_id, @pucks, @stats
        )
        ON CONFLICT (user_id) DO UPDATE SET
            pucks = hut_general_info.pucks + EXCLUDED.pucks;";

        await using var cmd = new NpgsqlCommand(sql, conn);

        cmd.Parameters.AddWithValue("user_id", userId);
        cmd.Parameters.AddWithValue("pucks", generalInfo.mCredits);
        cmd.Parameters.AddWithValue("stats", generalInfo.mStats.ToArray());

        await cmd.ExecuteNonQueryAsync();

        await IncrementVersionInfo(userId, VersionType.General);

        return await GetGeneralInfo(userId) ?? generalInfo;
    }

    // Adds delta to the club's pucks in one statement, so two changes at once (a pack opened
    // while a card sells) both count. A balance under the minimum counts as the minimum, as
    // GetGeneralInfo shows it. False, and nothing changes, when the club has no record or a
    // withdrawal is more than it has.
    public static async Task<bool> AddPucks(long userId, int delta, NpgsqlConnection? conn = null, NpgsqlTransaction? tx = null)
    {
        NpgsqlConnection? own = null;
        if (conn == null)
        {
            own = new NpgsqlConnection(UltimateDatabase.ConnectionString);
            await own.OpenAsync();
            conn = own;
        }

        try
        {
            const string sql = @"
            UPDATE hut_general_info SET pucks = GREATEST(pucks, @min) + @delta
            WHERE user_id = @uid AND GREATEST(pucks, @min) + @delta >= 0;";

            await using var cmd = new NpgsqlCommand(sql, conn, tx);
            cmd.Parameters.AddWithValue("uid", userId);
            cmd.Parameters.AddWithValue("min", UltimateTeam.MinimumCredits);
            cmd.Parameters.AddWithValue("delta", delta);
            return await cmd.ExecuteNonQueryAsync() == 1;
        }
        finally
        {
            if (own != null) await own.DisposeAsync();
        }
    }

    // Adds one to a club stat (wins, losses...) without rewriting the pucks beside it.
    public static async Task IncrementStat(long userId, int index)
    {
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        // Postgres arrays count from 1.
        const string sql = @"
        UPDATE hut_general_info SET stats[@i] = stats[@i] + 1
        WHERE user_id = @uid AND array_length(stats, 1) >= @i;";

        await using var cmd = new NpgsqlCommand(sql, conn);
        cmd.Parameters.AddWithValue("uid", userId);
        cmd.Parameters.AddWithValue("i", index + 1);
        await cmd.ExecuteNonQueryAsync();
    }

    private static int chngDebugCounter = 0;

    // The club's squads in brief, the active one first (a whole squad is GetSquad: its cards cost
    // a query each).
    public static async Task<List<SquadSmall>> GetSquadList(long userId)
    {
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        List<SquadSmall> squadList = new();

        const string sql = @"
            SELECT s.squad_id, s.squad_name, s.chemistry, s.formation_id, s.star_rating
            FROM hut_squad_info AS s
            INNER JOIN hut_gamer_info AS g ON s.user_id = g.user_id
            WHERE s.user_id = @user_id
            ORDER BY s.active DESC;";

        await using var cmd = new NpgsqlCommand(sql, conn);
        cmd.Parameters.AddWithValue("user_id", userId);

        await using var reader = await cmd.ExecuteReaderAsync();
        while (await reader.ReadAsync())
        {
            squadList.Add(new SquadSmall
            {
                mSquadId = reader.GetInt32(0),
                mSquadName = reader.GetString(1),
                mChemistry = (uint)reader.GetInt32(2),
                mFormation = (uint)reader.GetInt32(3),
                mRating = (uint)reader.GetInt32(4),
            });
        }

        return squadList;
    }

    public static async Task<SquadInfo?> GetSquad(long userId, int squadId, bool makeActive)
    {
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        const string sql = @"
            WITH updated AS (
                UPDATE hut_squad_info
                SET active = (squad_id = @squad_id)
                WHERE user_id = @user_id
                AND @make_active = true
                -- Only a squad of the user's: another id left every squad inactive (and the club out
                -- of Single Player's opponents).
                AND EXISTS (SELECT 1 FROM hut_squad_info o WHERE o.user_id = @user_id AND o.squad_id = @squad_id)
            )
            SELECT s.*, g.team_abbreviation 
            FROM hut_squad_info AS s 
            INNER JOIN hut_gamer_info AS g ON s.user_id = g.user_id 
            WHERE s.user_id = @user_id
            AND s.squad_id = @squad_id;";

        await using var cmd = new NpgsqlCommand(sql, conn);
        cmd.Parameters.AddWithValue("user_id", userId);
        cmd.Parameters.AddWithValue("squad_id", squadId);
        cmd.Parameters.AddWithValue("make_active", makeActive);

        await using var reader = await cmd.ExecuteReaderAsync();
        if (await reader.ReadAsync())
        {
            var playerIds = reader.GetFieldValue<List<long>>(reader.GetOrdinal("players"));

            var playersOrdered = await GetCards(playerIds, userId, DeckType.CARDHOUSE_DECK_STICKERBOOK);

            var logoTask = GetCardList(userId, DeckType.CARDHOUSE_DECK_STICKERBOOK, CardState.CARDHOUSE_CARDSTATE_ACTIVE_BADGE);
            var homeJerseyTask = GetCardList(userId, DeckType.CARDHOUSE_DECK_STICKERBOOK, CardState.CARDHOUSE_CARDSTATE_ACTIVE_HOME_KIT);
            var awayJerseyTask = GetCardList(userId, DeckType.CARDHOUSE_DECK_STICKERBOOK, CardState.CARDHOUSE_CARDSTATE_ACTIVE_AWAY_KIT);
            var stadiumTask = GetCardList(userId, DeckType.CARDHOUSE_DECK_STICKERBOOK, CardState.CARDHOUSE_CARDSTATE_ACTIVE_STADIUM);

            await Task.WhenAll(
                logoTask,
                homeJerseyTask,
                awayJerseyTask,
                stadiumTask
            );

            var logoCardDbId = (await logoTask).FirstOrDefault().mCardDbId;
            var homeJersey = (await homeJerseyTask).FirstOrDefault();
            var awayJersey = (await awayJerseyTask).FirstOrDefault();
            var homeJerseyDbId = homeJersey.mCardDbId;
            var awayJerseyDbId = awayJersey.mCardDbId;
            var stadiumDbId = (await stadiumTask).FirstOrDefault().mCardDbId;

            return new SquadInfo()
            {
                mChemistry = (uint)reader.GetInt32(reader.GetOrdinal("chemistry")),
                mCHNG = 0,
                mFormationId = (uint)reader.GetInt32(reader.GetOrdinal("formation_id")),
                mJerseyAwayDbId = awayJerseyDbId,
                mJerseyHomeDbId = homeJerseyDbId,
                mJerseyHomeAsset = UltimateTeam.UniformOf(homeJersey, away: false),
                mJerseyAwayAsset = UltimateTeam.UniformOf(awayJersey, away: true),
                mLines = reader.GetFieldValue<int[]>(reader.GetOrdinal("lines")).ToList(),
                mManager = (await GetCard(reader.GetInt64(reader.GetOrdinal("manager")), userId)).Card,
                mSquadName = reader.GetString(reader.GetOrdinal("squad_name")),
                mPlayers = playersOrdered,
                mStarRating = (uint)reader.GetInt32(reader.GetOrdinal("star_rating")),
                mSquadId = reader.GetInt32(reader.GetOrdinal("squad_id")),
                mStadiumDbId = stadiumDbId,
                mTeamAbbreviation = reader.GetString(reader.GetOrdinal("team_abbreviation")),
                mLogoCardDbId = logoCardDbId
            };
        }

        return null;
    }

    // A squad `s` of hut_squad_info that can take the ice. Its first 20 places are the game's lineup (18 skaters, then
    // the 2 goalies; the rest are scratches), and a card sold, quick sold or put on the Trade Pile stays there by its id:
    // the game gives such a place no player (guest sub_82F82DE0), so a club that sold its goalie played with six skaters.
    private const string FullLineup = @"(SELECT COUNT(DISTINCT c.card_id) FROM unnest(s.players[1:20]) WITH ORDINALITY AS p (card_id, place)
        JOIN hut_cards c ON c.card_id = p.card_id AND c.user_id = s.user_id AND c.deck_type = 7
        AND c.sub_type BETWEEN 0 AND 5 AND (c.sub_type = 5) = (p.place > 18)) = 20";

    // Whether a squad can take the ice (FullLineup).
    public static async Task<bool> HasFullLineup(long userId, int squadId)
    {
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();
        await using var cmd = new NpgsqlCommand("SELECT 1 FROM hut_squad_info s WHERE s.user_id = @u AND s.squad_id = @s AND " + FullLineup, conn);
        cmd.Parameters.AddWithValue("u", userId);
        cmd.Parameters.AddWithValue("s", squadId);
        return await cmd.ExecuteScalarAsync() != null;
    }

    public static async Task<List<OfflineOpponentTeam>> GetAllSquadsAsOfflineOpponents(long excludedUserId)
    {
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        // Ten other clubs at random, each with its active squad (or its first, if none is active) of those
        // that can take the ice (FullLineup). The clubs are shuffled first, so only the first few lineups are looked at.
        const string sql = "SELECT s.* FROM (SELECT user_id FROM (SELECT DISTINCT user_id FROM hut_squad_info WHERE user_id <> @user_id) d ORDER BY RANDOM()) u " +
                           "CROSS JOIN LATERAL (SELECT s.* FROM hut_squad_info s WHERE s.user_id = u.user_id AND " + FullLineup +
                           " ORDER BY s.active DESC, s.squad_id LIMIT 1) s LIMIT 10;";

        await using var cmd = new NpgsqlCommand(sql, conn);
        cmd.Parameters.AddWithValue("user_id", excludedUserId);
        await using var reader = await cmd.ExecuteReaderAsync();

        var offlineTeams = new List<OfflineOpponentTeam>();
        while (await reader.ReadAsync())
        {
            var loopUserId = reader.GetInt64(reader.GetOrdinal("user_id"));

            var logoCardResult = await GetCardList(loopUserId, DeckType.CARDHOUSE_DECK_STICKERBOOK, CardState.CARDHOUSE_CARDSTATE_ACTIVE_BADGE);
            var logoCardDbId = logoCardResult.FirstOrDefault().mCardDbId;

            var gamerInfo = await GetGamerInfo(loopUserId); //Do this more efficiently
            var abbreviation = gamerInfo?.mTeamAbbreviation;

            offlineTeams.Add(new OfflineOpponentTeam
            {
                mLogoDbId = UltimateTeam.LogoOf(logoCardDbId),
                mOpponentId = loopUserId,
                mRatingDefensive = (byte)reader.GetInt32(reader.GetOrdinal("rating_def")),
                mRatingGoalie = (byte)reader.GetInt32(reader.GetOrdinal("rating_gk")),
                mRatingOffensive = (byte)reader.GetInt32(reader.GetOrdinal("rating_off")),
                mStarRating = (byte)reader.GetInt32(reader.GetOrdinal("star_rating")),
                mSquadId = reader.GetInt32(reader.GetOrdinal("squad_id")),
                mTeamAbbreviation = abbreviation,
                mTeamName = gamerInfo?.mTeamName ?? reader.GetString(reader.GetOrdinal("squad_name")),
                mTOPT = 10 //What is this
            });
        }

        return offlineTeams;
    }

    public static async Task<VersionInfo?> GetVersionInfo(long userId)
    {
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        const string sql = "SELECT * FROM hut_version_info WHERE user_id = @user_id;";

        await using var cmd = new NpgsqlCommand(sql, conn);
        cmd.Parameters.AddWithValue("user_id", userId);

        await using var reader = await cmd.ExecuteReaderAsync();

        if (await reader.ReadAsync())
        {
            return new VersionInfo
            {
                mVersionEscrow = (uint)reader.GetInt32(reader.GetOrdinal("escrow_version")),
                mVersionGeneral = (uint)reader.GetInt32(reader.GetOrdinal("general_version")),
                mVersionUnassigned = (uint)reader.GetInt32(reader.GetOrdinal("unassigned_version")),
            };
        }

        return null;
    }

    public static async Task<VersionInfo> CreateVersionInfo(VersionInfo versionInfo, long userId)
    {
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        const string sql = @"
        INSERT INTO hut_version_info (
            user_id, escrow_version, general_version, unassigned_version
        ) 
        VALUES (
            @user_id, @escrow_version, @general_version, @unassigned_version
        );";

        await using var cmd = new NpgsqlCommand(sql, conn);

        cmd.Parameters.AddWithValue("user_id", userId);
        cmd.Parameters.AddWithValue("escrow_version", (int)versionInfo.mVersionEscrow);
        cmd.Parameters.AddWithValue("general_version", (int)versionInfo.mVersionGeneral);
        cmd.Parameters.AddWithValue("unassigned_version", (int)versionInfo.mVersionUnassigned);

        await cmd.ExecuteNonQueryAsync();
        return versionInfo;
    }

    public enum VersionType
    {
        Escrow,
        General,
        Unassigned
    }

    public static async Task<VersionInfo> IncrementVersionInfo(long userId, VersionType type)
    {
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        const string sql = @"
        INSERT INTO hut_version_info (user_id, escrow_version, general_version, unassigned_version)
        VALUES (@uid, 1, 1, 1)
        ON CONFLICT (user_id) DO UPDATE SET
            escrow_version = CASE WHEN @type = 'Escrow' THEN hut_version_info.escrow_version + 1 ELSE hut_version_info.escrow_version END,
            general_version = CASE WHEN @type = 'General' THEN hut_version_info.general_version + 1 ELSE hut_version_info.general_version END,
            unassigned_version = CASE WHEN @type = 'Unassigned' THEN hut_version_info.unassigned_version + 1 ELSE hut_version_info.unassigned_version END
        RETURNING escrow_version, general_version, unassigned_version;";

        await using var cmd = new NpgsqlCommand(sql, conn);
        cmd.Parameters.AddWithValue("uid", userId);
        cmd.Parameters.AddWithValue("type", type.ToString());

        await using var reader = await cmd.ExecuteReaderAsync();

        if (await reader.ReadAsync())
        {
            return new VersionInfo
            {
                mVersionEscrow = (uint)reader.GetInt32(reader.GetOrdinal("escrow_version")),
                mVersionGeneral = (uint)reader.GetInt32(reader.GetOrdinal("general_version")),
                mVersionUnassigned = (uint)reader.GetInt32(reader.GetOrdinal("unassigned_version"))
            };
        }

        return new VersionInfo { mVersionEscrow = 1, mVersionGeneral = 1, mVersionUnassigned = 1 };
    }

    public static async Task<List<CardData>> GetCardList(long userId, DeckType deckType, CardState cardState)
    {
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        const string sql = "SELECT * FROM hut_cards WHERE user_id = @user_id AND deck_type = @deck_type AND state_id = @state_id;";

        await using var cmd = new NpgsqlCommand(sql, conn);
        cmd.Parameters.AddWithValue("user_id", userId);
        cmd.Parameters.AddWithValue("deck_type", (int)deckType);
        cmd.Parameters.AddWithValue("state_id", (short)cardState);

        await using var reader = await cmd.ExecuteReaderAsync();

        List<CardData> cardDataList = new List<CardData>();

        while (await reader.ReadAsync())
        {
            cardDataList.Add(HutHelper.ReadCardData(reader));
        }

        return cardDataList;
    }

    public static async Task<List<FriendHistoryEntry>> QueryTeamStats(int limit)
    {
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        const string sql = @"
            SELECT g.user_id, g.stats, n.user_name
            FROM hut_general_info g
            LEFT JOIN hut_name_reservations n 
                ON g.user_id = n.user_id 
                AND n.deleted_at IS NULL
            ORDER BY g.stats[9] DESC
            LIMIT @limit
            ;";

        await using var cmd = new NpgsqlCommand(sql, conn);
        cmd.Parameters.AddWithValue("limit", limit);

        await using var reader = await cmd.ExecuteReaderAsync();

        List<FriendHistoryEntry> retList = new List<FriendHistoryEntry>();
        string format = "D" + limit.ToString().Length;

        int statsOrdinal = reader.GetOrdinal("stats");
        int userIdOrdinal = reader.GetOrdinal("user_id");
        int nameOrdinal = reader.GetOrdinal("user_name");

        int position = 1;

        while (await reader.ReadAsync())
        {
            int[] stats = reader.GetFieldValue<int[]>(statsOrdinal);

            string rawName = reader.IsDBNull(nameOrdinal) ? "Unknown User" : reader.GetString(nameOrdinal);

            retList.Add(new FriendHistoryEntry
            {
                mLosses = (short)stats[9],
                mOpponentId = (uint)reader.GetInt64(userIdOrdinal),
                mOpponentName = $"{position.ToString(format)}. {rawName}",
                mOverTimeLosses = (short)stats[10],
                mWins = (short)stats[8]
            });
            position++;
        }

        return retList;
    }

    public static async Task<List<FriendGameEntry>> QueryFriendGameList(long userId, GetFriendGameListRequest request)
    {
        var games = new List<FriendGameEntry>();

        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        const string sql = @"
        SELECT 
            mine.score, 
            opp.score as opp_score, 
            mine.disc,
            mine.quit,
            g.ot,
            g.shootout,
            mine.created_at
        FROM hut_reports_l mine
        INNER JOIN hut_reports_l opp ON mine.game_id = opp.game_id AND mine.user_id != opp.user_id
        INNER JOIN games_l g ON mine.game_id = g.game_id
        WHERE mine.user_id = @userId
          AND opp.user_id = @opponentId
          AND mine.score IS NOT NULL 
          AND opp.score IS NOT NULL
        ORDER BY mine.created_at DESC
        LIMIT @limit;";

        await using var cmd = new NpgsqlCommand(sql, conn);
        cmd.Parameters.AddWithValue("userId", userId);
        cmd.Parameters.AddWithValue("opponentId", request.mOpponentId);
        cmd.Parameters.AddWithValue("limit", (int)request.mMaxResults);

        await using var reader = await cmd.ExecuteReaderAsync();

        int myScoreOrd = reader.GetOrdinal("score");
        int oppScoreOrd = reader.GetOrdinal("opp_score");
        int discOrd = reader.GetOrdinal("disc");
        int quitOrd = reader.GetOrdinal("quit");
        int otOrd = reader.GetOrdinal("ot");
        int soOrd = reader.GetOrdinal("shootout");
        int timeOrd = reader.GetOrdinal("created_at");

        while (await reader.ReadAsync())
        {
            if (reader.IsDBNull(myScoreOrd) || reader.IsDBNull(oppScoreOrd)) continue;

            int myScore = reader.GetInt32(myScoreOrd);
            int oppScore = reader.GetInt32(oppScoreOrd);
            bool isDisc = reader.GetInt32(discOrd) == 1;
            bool isQuit = reader.GetInt32(quitOrd) == 1;
            bool wentOverTime = reader.GetInt32(otOrd) == 1 || reader.GetInt32(soOrd) == 1;

            CardHouseGameResult finalResult;

            if (isDisc)
                finalResult = CardHouseGameResult.GAME_RESULT_DISC;
            else if (isQuit)
                finalResult = CardHouseGameResult.GAME_RESULT_QUIT;
            else if (myScore > oppScore)
                finalResult = CardHouseGameResult.GAME_RESULT_WIN;
            else if (wentOverTime)
                finalResult = CardHouseGameResult.GAME_RESULT_OT;
            else
                finalResult = CardHouseGameResult.GAME_RESULT_LOSS;

            games.Add(new FriendGameEntry
            {
                mMyGoals = (byte)myScore,
                mOpponentsGoals = (byte)oppScore,
                mResult = finalResult,
                mPlayedAt = (uint)((DateTimeOffset)reader.GetDateTime(timeOrd)).ToUnixTimeSeconds()
            });
        }

        return games;
    }

    // One of the user's cards (an empty CardData with id 0 when it is not theirs).
    public static Task<(CardData Card, DeckType DeckType)> GetCard(long cardId, long userId, DeckType? searchDeckType = null) =>
        ReadCard(cardId, userId, searchDeckType);

    // A card whoever owns it, as the viewer's club would have it: only to show it (a listing), never to change it.
    public static Task<(CardData Card, DeckType DeckType)> GetAnyCard(long cardId, long viewer) => ReadCard(cardId, null, null, viewer);

    // Cards by id in one query, in the order asked (an empty CardData for one that is missing):
    // owner null for any owner (viewCards, offers), shown with the viewer's coach.
    public static async Task<List<CardData>> GetCards(IReadOnlyList<long> cardIds, long? userId, DeckType? deckType = null, long? viewer = null)
    {
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        var sql = new StringBuilder("SELECT * FROM hut_cards WHERE card_id = ANY(@ids)");
        if (userId.HasValue) sql.Append(" AND user_id = @user_id");
        if (deckType.HasValue) sql.Append(" AND deck_type = @deck_type");

        await using var cmd = new NpgsqlCommand(sql.ToString(), conn);
        cmd.Parameters.AddWithValue("ids", cardIds.ToArray());
        if (userId.HasValue) cmd.Parameters.AddWithValue("user_id", userId.Value);
        if (deckType.HasValue) cmd.Parameters.AddWithValue("deck_type", (int)deckType.Value);

        var found = new Dictionary<long, CardData>();
        await using var reader = await cmd.ExecuteReaderAsync();
        while (await reader.ReadAsync())
        {
            var card = HutHelper.ReadCardData(reader, viewer);
            found[card.mCardId] = card;
        }

        return cardIds.Select(id => found.TryGetValue(id, out var card) ? card : new CardData()).ToList();
    }

    private static async Task<(CardData Card, DeckType DeckType)> ReadCard(long cardId, long? userId, DeckType? searchDeckType, long? viewer = null)
    {
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        var sql = new StringBuilder(@"
        SELECT *, deck_type
        FROM hut_cards
        WHERE card_id = @card_id");

        if (userId.HasValue) sql.Append(" AND user_id = @user_id");
        if (searchDeckType.HasValue) sql.Append(" AND deck_type = @search_deck_type");

        await using var cmd = new NpgsqlCommand(sql.ToString(), conn);
        cmd.Parameters.AddWithValue("card_id", cardId);
        if (userId.HasValue) cmd.Parameters.AddWithValue("user_id", userId.Value);
        if (searchDeckType.HasValue) cmd.Parameters.AddWithValue("search_deck_type", (int)searchDeckType);

        await using var reader = await cmd.ExecuteReaderAsync();

        if (await reader.ReadAsync())
        {
            var card = HutHelper.ReadCardData(reader, viewer);
            DeckType deckType = (DeckType)reader.GetInt32(reader.GetOrdinal("deck_type"));

            return (card, deckType);
        }

        return (new CardData(), DeckType.CARDHOUSE_DECK_INVALID);
    }

    public static async Task<(CardData Card, DeckType DeckType)> GetCard(uint cardDbId, long userId)
    {
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        const string sql = @"
            SELECT *
            FROM hut_cards
            WHERE db_id = @db_id AND user_id = @user_id";

        await using var cmd = new NpgsqlCommand(sql, conn);
        cmd.Parameters.AddWithValue("db_id", (int)cardDbId);
        cmd.Parameters.AddWithValue("user_id", userId);

        await using var reader = await cmd.ExecuteReaderAsync();

        if (await reader.ReadAsync())
        {
            var card = HutHelper.ReadCardData(reader);
            DeckType deckType = (DeckType)reader.GetInt32(reader.GetOrdinal("deck_type"));

            return (card, deckType);
        }

        return (new CardData(), DeckType.CARDHOUSE_DECK_GENERAL);
    }

    public static async Task<int> RenameSquad(string name, long userId, int squadId)
    {
        const string query = @"
        UPDATE hut_squad_info
        SET squad_name = @name
        WHERE squad_id = @squad_id
        AND user_id = @user_id
        RETURNING squad_id";

        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        await using var cmd = new NpgsqlCommand(query, conn);
        cmd.Parameters.AddWithValue("name", name);
        cmd.Parameters.AddWithValue("squad_id", squadId);
        cmd.Parameters.AddWithValue("user_id", userId);

        return (int)await cmd.ExecuteScalarAsync();
    }

    public static async Task HardDeleteSquad(long userId, int squadId)
    {
        const string query = @"
        DELETE FROM hut_squad_info
        WHERE squad_id = @squad_id
        AND user_id = @user_id";

        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        await using var cmd = new NpgsqlCommand(query, conn);
        cmd.Parameters.AddWithValue("squad_id", squadId);
        cmd.Parameters.AddWithValue("user_id", userId);

        await cmd.ExecuteNonQueryAsync();
    }

    public static async Task<int> SaveSquadInfo(SquadSaveRequest request, long userId)
    {
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        await using var cmd = new NpgsqlCommand();
        cmd.Connection = conn;
        cmd.Parameters.AddWithValue("user_id", userId);

        if (request.mCopyCurrent == 1)
        {
            cmd.CommandText = @"
        INSERT INTO hut_squad_info (
            user_id, chemistry, formation_id, lines, 
            manager, squad_name, players, rating_def, rating_gk, rating_off, star_rating, active
        )
        SELECT 
            user_id, chemistry, formation_id, lines,
            manager, @squad_name, players, rating_def, rating_gk, rating_off, star_rating,
            false
        FROM hut_squad_info
        WHERE user_id = @user_id
        AND active = true
        RETURNING squad_id";

            cmd.Parameters.AddWithValue("squad_name", request.mSquadName);
        }
        else if (request.mSquadId == 0)
        {
            cmd.CommandText = @"
            INSERT INTO hut_squad_info (
                user_id, chemistry, formation_id, lines,
                manager, squad_name, players, rating_def, rating_gk, rating_off, star_rating, active
            )
            VALUES (
                @user_id, @chemistry, @formation_id, @lines,
                @manager, @squad_name, @players, @rating_def, @rating_gk, @rating_off, @star_rating,
                NOT EXISTS (SELECT 1 FROM hut_squad_info WHERE user_id = @user_id)
            )
            RETURNING squad_id";
        }
        else
        {
            // Only a squad of the caller's that exists: a new squad always takes the next id (an id
            // the client chose would later collide with another club's new squad).
            cmd.CommandText = @"
            UPDATE hut_squad_info SET
                chemistry    = @chemistry,
                formation_id = @formation_id,
                lines        = @lines,
                manager      = @manager,
                squad_name   = @squad_name,
                players      = @players,
                rating_def   = @rating_def,
                rating_gk    = @rating_gk,
                rating_off   = @rating_off,
                star_rating  = @star_rating
            WHERE squad_id = @squad_id AND user_id = @user_id
            RETURNING squad_id";

            cmd.Parameters.AddWithValue("squad_id", request.mSquadId);
        }

        if (request.mCopyCurrent != 1)
        {
            cmd.Parameters.AddWithValue("chemistry", (int)request.mChemistry);
            cmd.Parameters.AddWithValue("formation_id", (int)request.mFormation);
            cmd.Parameters.AddWithValue("lines", request.mLines);
            cmd.Parameters.AddWithValue("manager", request.mManager);
            cmd.Parameters.AddWithValue("squad_name", request.mSquadName);
            cmd.Parameters.AddWithValue("players", request.mPlayers != null ? request.mPlayers : new List<long>(new long[31]));
            cmd.Parameters.AddWithValue("rating_def", (int)request.mRatingDefensive);
            cmd.Parameters.AddWithValue("rating_gk", (int)request.mRatingGoalies);
            cmd.Parameters.AddWithValue("rating_off", (int)request.mRatingOffensive);
            cmd.Parameters.AddWithValue("star_rating", (int)request.mStarRating);
        }

        await using var reader = await cmd.ExecuteReaderAsync();
        // No row: not the caller's squad, or nothing active to copy.
        if (!await reader.ReadAsync()) throw new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_UNKNOWN);

        return reader.GetInt32(reader.GetOrdinal("squad_id"));
    }

    public static async Task<Dictionary<int, int>> GetTeamCardCountsAsync(long userId, int leagueId, DeckType deckType, params CardSubType[] subTypes)
    {
        var counts = new Dictionary<int, int>();

        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        string sql = @$"
            SELECT l.teamid, COUNT(*)
            FROM hut_cards h
            INNER JOIN fcc_leagues l ON {OwnTeam} = l.teamid
            WHERE h.user_id = @user_id 
            AND l.leagueid = @league_id 
            AND h.deck_type = @deck_type";

        if (subTypes.Length > 0)
        {
            sql += " AND h.sub_type = ANY(@sub_types)";
        }

        sql += " GROUP BY l.teamid";

        await using var cmd = new NpgsqlCommand(sql, conn);
        cmd.Parameters.AddWithValue("user_id", userId);
        cmd.Parameters.AddWithValue("league_id", leagueId);
        cmd.Parameters.AddWithValue("deck_type", (int)deckType);

        if (subTypes.Length > 0)
        {
            cmd.Parameters.AddWithValue("sub_types", subTypes.Select(s => (short)s).ToArray());
        }

        await using var reader = await cmd.ExecuteReaderAsync();
        while (await reader.ReadAsync())
        {
            counts[reader.GetInt32(0)] = (int)reader.GetInt64(1);
        }

        return counts;
    }

    // Each league's player, kit and badge cards at once (a league with none is missing).
    public static async Task<Dictionary<int, (int Players, int Kits, int Badges)>> GetLeagueCardCountsAsync(long userId, DeckType deckType, CardSubType[] playerTypes)
    {
        var counts = new Dictionary<int, (int, int, int)>();

        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        const string sql = @$"
            SELECT l.leagueid,
                COUNT(*) FILTER (WHERE h.sub_type = ANY(@player_types)),
                COUNT(*) FILTER (WHERE h.sub_type = @kit),
                COUNT(*) FILTER (WHERE h.sub_type = @badge)
            FROM hut_cards h
            INNER JOIN fcc_leagues l ON {OwnTeam} = l.teamid
            WHERE h.user_id = @user_id
            AND h.deck_type = @deck_type
            GROUP BY l.leagueid";

        await using var cmd = new NpgsqlCommand(sql, conn);
        cmd.Parameters.AddWithValue("user_id", userId);
        cmd.Parameters.AddWithValue("deck_type", (int)deckType);
        cmd.Parameters.AddWithValue("player_types", playerTypes.Select(s => (short)s).ToArray());
        cmd.Parameters.AddWithValue("kit", (short)CardSubType.CARDHOUSE_CARD_TYPE_CUSTOM_KIT);
        cmd.Parameters.AddWithValue("badge", (short)CardSubType.CARDHOUSE_CARD_TYPE_CUSTOM_BADGE);

        await using var reader = await cmd.ExecuteReaderAsync();
        while (await reader.ReadAsync())
        {
            counts[reader.GetInt32(0)] = ((int)reader.GetInt64(1), (int)reader.GetInt64(2), (int)reader.GetInt64(3));
        }

        return counts;
    }

    public static async Task<int> GetCardCountAsync(long userId, DeckType deckType, byte? formationId = null, bool onlyLegends = false, params CardSubType[] subTypes)
    {
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        string sql = "SELECT COUNT(*) FROM hut_cards WHERE user_id = @user_id";

        sql += " AND deck_type = @deck_type";

        if (formationId.HasValue) sql += " AND formation_id = @formationId";
        if (onlyLegends) sql += " AND (db_id >> 28) & 7 = 2";

        if (subTypes.Length > 0)
        {
            sql += " AND sub_type = ANY(@sub_types)";
        }

        await using var cmd = new NpgsqlCommand(sql, conn);
        cmd.Parameters.AddWithValue("user_id", userId);
        cmd.Parameters.AddWithValue("deck_type", (int)deckType);
        if (formationId.HasValue) cmd.Parameters.AddWithValue("formationId", (short)formationId.Value);

        if (subTypes.Length > 0)
        {
            cmd.Parameters.AddWithValue("sub_types", subTypes.Select(s => (short)s).ToArray());
        }

        var result = await cmd.ExecuteScalarAsync();
        return Convert.ToInt32(result);
    }

    // Any player card (sub types 0-5) at all.
    public static async Task<bool> HasPlayerCards(long userId)
    {
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        await using var cmd = new NpgsqlCommand(
            "SELECT EXISTS (SELECT 1 FROM hut_cards WHERE user_id = @user_id AND sub_type <= 5)", conn);
        cmd.Parameters.AddWithValue("user_id", userId);
        return (bool)(await cmd.ExecuteScalarAsync())!;
    }

    public static async Task<List<CardIdPair>> FindDuplicates(long userId, List<CardData> newCards)
    {
        int[] dbIdsToCheck = newCards.Select(c => (int)c.mCardDbId).ToArray();
        var duplicates = new List<CardIdPair>();

        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        string sql = @"
        SELECT card_id, db_id 
        FROM hut_cards 
        WHERE user_id = @user_id 
        AND db_id = ANY(@db_ids)
        AND deck_type = 7";

        await using var cmd = new NpgsqlCommand(sql, conn);
        cmd.Parameters.AddWithValue("user_id", userId);
        cmd.Parameters.AddWithValue("db_ids", dbIdsToCheck);

        await using var reader = await cmd.ExecuteReaderAsync();

        while (await reader.ReadAsync())
        {
            long existingCardId = reader.GetInt64(0);
            int foundDbId = reader.GetInt32(1);
            duplicates.Add(new CardIdPair
            {
                mCardId = newCards.FirstOrDefault(c => c.mCardDbId == foundDbId).mCardId,
                mDuplicateCardId = existingCardId
            });
        }

        return duplicates;
    }


    public static async Task<List<CardData>> GetCardList(long userId, StickerBookSearchRequest request)
    {
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        var sql = new StringBuilder(@$"
            SELECT h.* FROM hut_cards h
            INNER JOIN fcc_leagues l ON {OwnTeam} = l.teamid
            WHERE h.user_id = @user_id 
            AND h.deck_type = @deck_type");

        var deckType = DeckType.CARDHOUSE_DECK_STICKERBOOK;

        switch (request.mCollectionSearchCardType)
        {
            case CollectionSearchType.COLLECTION_SEARCH_TYPE_ALL: break;
            case CollectionSearchType.COLLECTION_SEARCH_TYPE_GOLDEN_TICKET: sql.Append(" AND false"); break; // there are none here
            case CollectionSearchType.COLLECTION_SEARCH_TYPE_HEADCOACH: sql.Append(" AND sub_type = " + (int)CardSubType.CARDHOUSE_CARD_TYPE_STAFF_HEADCOACH); break;
            case CollectionSearchType.COLLECTION_SEARCH_TYPE_BADGE: sql.Append(" AND sub_type = " + (int)CardSubType.CARDHOUSE_CARD_TYPE_CUSTOM_BADGE); break;
            case CollectionSearchType.COLLECTION_SEARCH_TYPE_STADIUM: sql.Append(" AND sub_type = " + (int)CardSubType.CARDHOUSE_CARD_TYPE_CUSTOM_STADIUM); break;
            case CollectionSearchType.COLLECTION_SEARCH_TYPE_PLAYER_C: sql.Append(" AND sub_type = " + (int)CardSubType.CARDHOUSE_CARD_TYPE_PLAYER_C); break;
            case CollectionSearchType.COLLECTION_SEARCH_TYPE_PLAYER_LW: sql.Append(" AND sub_type = " + (int)CardSubType.CARDHOUSE_CARD_TYPE_PLAYER_LW); break;
            case CollectionSearchType.COLLECTION_SEARCH_TYPE_PLAYER_RW: sql.Append(" AND sub_type = " + (int)CardSubType.CARDHOUSE_CARD_TYPE_PLAYER_RW); break;
            case CollectionSearchType.COLLECTION_SEARCH_TYPE_PLAYER_LD: sql.Append(" AND sub_type = " + (int)CardSubType.CARDHOUSE_CARD_TYPE_PLAYER_LD); break;
            case CollectionSearchType.COLLECTION_SEARCH_TYPE_PLAYER_RD: sql.Append(" AND sub_type = " + (int)CardSubType.CARDHOUSE_CARD_TYPE_PLAYER_RD); break;
            case CollectionSearchType.COLLECTION_SEARCH_TYPE_PLAYER_GK: sql.Append(" AND sub_type = " + (int)CardSubType.CARDHOUSE_CARD_TYPE_PLAYER_GK); break;
            case CollectionSearchType.COLLECTION_SEARCH_TYPE_PLAYER_ALL: sql.Append(" AND sub_type = ANY(@fieldPlayerTypes)"); break;
            case CollectionSearchType.COLLECTION_SEARCH_TYPE_PLAYER: sql.Append(" AND sub_type = ANY(@playerTypes)"); break;
            case CollectionSearchType.COLLECTION_SEARCH_TYPE_DEVELOPMENT: sql.Append(" AND sub_type = ANY(@consumableTypes)"); break;
            case CollectionSearchType.COLLECTION_SEARCH_TYPE_OFFLINE_TROPHY: sql.Append(" AND sub_type = " + (int)CardSubType.CARDHOUSE_CARD_TYPE_UNLOCKS_TROPHY_OFFLINE); break;
            case CollectionSearchType.COLLECTION_SEARCH_TYPE_ONLINE_TROPHY: sql.Append(" AND sub_type = " + (int)CardSubType.CARDHOUSE_CARD_TYPE_UNLOCKS_TROPHY_ONLINE); break;
            case CollectionSearchType.COLLECTION_SEARCH_TYPE_LIVE_TROPHY: sql.Append(" AND sub_type = " + (int)CardSubType.CARDHOUSE_CARD_TYPE_UNLOCKS_TROPHY_LIVE); break;
            case CollectionSearchType.COLLECTION_SEARCH_TYPE_PLAYOFF_TROPHY: sql.Append(" AND sub_type = " + (int)CardSubType.CARDHOUSE_CARD_TYPE_UNLOCKS_TROPHY_PLAYOFF); break;
            case CollectionSearchType.COLLECTION_SEARCH_TYPE_PLAYER_STAR_OF_THE_WEEK: sql.Append(" AND (db_id >> 28) & 7 = 1"); break; // the Legacy cards
            case CollectionSearchType.COLLECTION_SEARCH_TYPE_PLAYER_LEGEND: sql.Append(" AND (db_id >> 28) & 7 = 2"); break;
            default: throw new NotImplementedException();
        }

        if (request.mCardState != null)
        {
            switch (request.mCardState)
            {
                case CardState.CARDHOUSE_CARDSTATE_SEARCH_ACTIVE: sql.Append(" AND state_id = ANY(@activeStates)"); break;
            }
        }

        if (request.mLeagueId >= 0) sql.Append(" AND l.leagueid = @league_id");
        if (request.mTeamId >= 0) sql.Append(" AND l.teamid = @team_id");

        sql.Append(" ORDER BY rating DESC");
        if (request.mNumRetrieve > 0) sql.Append(" LIMIT " + request.mNumRetrieve);
        if (request.mStart > 0) sql.Append(" OFFSET " + request.mStart);

        await using var cmd = new NpgsqlCommand(sql.ToString(), conn);
        cmd.Parameters.AddWithValue("user_id", userId);
        cmd.Parameters.AddWithValue("deck_type", (int)deckType);

        if (request.mLeagueId >= 0) cmd.Parameters.AddWithValue("league_id", request.mLeagueId);
        if (request.mTeamId >= 0) cmd.Parameters.AddWithValue("team_id", request.mTeamId);
        if (request.mCollectionSearchCardType == CollectionSearchType.COLLECTION_SEARCH_TYPE_DEVELOPMENT) cmd.Parameters.AddWithValue("consumableTypes", CardHouseComponent.ConsumablesTypes.Select(x => (int)x).ToArray());
        if (request.mCollectionSearchCardType == CollectionSearchType.COLLECTION_SEARCH_TYPE_PLAYER) cmd.Parameters.AddWithValue("playerTypes", CardHouseComponent.PlayerTypes.Select(x => (int)x).ToArray());
        if (request.mCollectionSearchCardType == CollectionSearchType.COLLECTION_SEARCH_TYPE_PLAYER_ALL) cmd.Parameters.AddWithValue("fieldPlayerTypes", CardHouseComponent.FieldPlayerTypes.Select(x => (int)x).ToArray());
        if (request.mCardState != null && request.mCardState == CardState.CARDHOUSE_CARDSTATE_SEARCH_ACTIVE) cmd.Parameters.AddWithValue("activeStates", CardHouseComponent.ActiveStates.Select(x => (int)x).ToArray());

        await using var reader = await cmd.ExecuteReaderAsync();

        List<CardData> cardDataList = new List<CardData>();

        while (await reader.ReadAsync())
        {
            cardDataList.Add(HutHelper.ReadCardData(reader));
        }

        return cardDataList;
    }

    // RinkSide: the player's own reservation (a club creation that did not finish) does not count.
    public static async Task<bool> IsTeamNameAvailable(string teamName, long userId = 0)
    {
        const string query = @"
            SELECT COUNT(*) 
            FROM hut_name_reservations
            WHERE LOWER(team_name) = LOWER(@teamName)
              AND set_free = false
              AND user_id <> @userId";

        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        await using var cmd = new NpgsqlCommand(query, conn);
        cmd.Parameters.AddWithValue("teamName", teamName);
        cmd.Parameters.AddWithValue("userId", userId);

        var count = (long)(await cmd.ExecuteScalarAsync())!;
        return count == 0;
    }

    // A player card's own training (list_training_cards), without its coach's (HutCoach).
    public static async Task<List<int>> GetTraining(long cardId)
    {
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();
        await using var cmd = new NpgsqlCommand("SELECT list_training_cards FROM hut_cards WHERE card_id = @id", conn);
        cmd.Parameters.AddWithValue("id", cardId);
        return await cmd.ExecuteScalarAsync() is int[] list ? list.ToList() : new List<int>();
    }

    public static async Task SetTraining(long cardId, List<int> training)
    {
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();
        await using var cmd = new NpgsqlCommand("UPDATE hut_cards SET list_training_cards = @l WHERE card_id = @id", conn);
        cmd.Parameters.AddWithValue("l", training.ToArray());
        cmd.Parameters.AddWithValue("id", cardId);
        await cmd.ExecuteNonQueryAsync();
    }

    // A Change Team card used on a player card, both the user's and neither up for trade: the player
    // card is on the team (and stays on it when a new card set loads: UltimateTeamHost.LoadStaticTables)
    // and the consumable is gone, or nothing happens (false): the player is on that team already, or it
    // is no player card.
    public static async Task<bool> ChangeTeam(long userId, long cardId, long consumableId, int team)
    {
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();
        await using var cmd = new NpgsqlCommand(
            "WITH target AS (SELECT card_id FROM hut_cards WHERE card_id = @card AND user_id = @u " +
            "AND state_id <> 4 AND sub_type <= 5 AND team_id <> @team FOR UPDATE), " +
            "used AS (DELETE FROM hut_cards WHERE card_id = @consumable AND user_id = @u AND state_id <> 4 " +
            "AND EXISTS (SELECT 1 FROM target) RETURNING 1) " +
            "UPDATE hut_cards h SET team_id = @team, changed_team = @team FROM target " +
            "WHERE h.card_id = target.card_id AND EXISTS (SELECT 1 FROM used)", conn);
        cmd.Parameters.AddWithValue("u", userId);
        cmd.Parameters.AddWithValue("card", cardId);
        cmd.Parameters.AddWithValue("consumable", consumableId);
        cmd.Parameters.AddWithValue("team", team);
        return await cmd.ExecuteNonQueryAsync() == 1;
    }

    // The team a card h of hut_cards came with: its player's own, whatever team a Change Team card gave it
    // (a coach has none: his TMID is his picture). My Collection sorts by it: the game's help says such a
    // player stays in his original team's folder.
    private const string OwnTeam = "(CASE WHEN h.sub_type = 7 THEN 0 WHEN h.changed_team IS NULL THEN h.team_id ELSE " +
        "COALESCE((SELECT f.teamid FROM fcc_playercards f WHERE f.carddbid = h.db_id LIMIT 1), h.team_id) END)";

    // The club's cards that played a game lose their training (it lasts one game).
    public static async Task ClearTraining(long userId, ICollection<long> cardIds)
    {
        if (cardIds.Count == 0) return;
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();
        await using var cmd = new NpgsqlCommand(
            "UPDATE hut_cards SET list_training_cards = '{}' WHERE user_id = @u AND card_id = ANY(@ids) " +
            "AND cardinality(list_training_cards) > 0", conn);
        cmd.Parameters.AddWithValue("u", userId);
        cmd.Parameters.AddWithValue("ids", cardIds.ToArray());
        await cmd.ExecuteNonQueryAsync();
    }

    public static async Task<bool> IsFirstTeam(long userId)
    {
        const string query = @"
            SELECT COUNT(*) 
            FROM hut_name_reservations
            WHERE user_id = @user_id";

        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        await using var cmd = new NpgsqlCommand(query, conn);
        cmd.Parameters.AddWithValue("user_id", userId);

        var count = (long)(await cmd.ExecuteScalarAsync())!;
        return count <= 1;
    }

    // True the first time only, for good: resetUser keeps hut_credit_grants, so a club made
    // again after a reset starts without the starting credits.
    public static async Task<bool> ClaimStartingCredits(long userId)
    {
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        await using var cmd = new NpgsqlCommand(
            "INSERT INTO hut_credit_grants (user_id) VALUES (@user_id) ON CONFLICT (user_id) DO NOTHING", conn);
        cmd.Parameters.AddWithValue("user_id", userId);
        return await cmd.ExecuteNonQueryAsync() == 1;
    }

    public static async Task InsertNameReservation(long userId, string userName, string teamName, string teamAbbreviation)
    {
        const string query = @"
            INSERT INTO hut_name_reservations (user_id, user_name, team_name, team_abbreviation)
            VALUES (@userId, @userName, @teamName, @teamAbbreviation)";

        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        await using var cmd = new NpgsqlCommand(query, conn);
        cmd.Parameters.AddWithValue("userId", userId);
        cmd.Parameters.AddWithValue("userName", userName);
        cmd.Parameters.AddWithValue("teamName", teamName);
        cmd.Parameters.AddWithValue("teamAbbreviation", teamAbbreviation);

        await cmd.ExecuteNonQueryAsync();
    }

    public static async Task MarkTeamNameAsDeleted(string teamName)
    {
        const string query = @"
        UPDATE hut_name_reservations
        SET deleted_at = CURRENT_TIMESTAMP
        WHERE LOWER(team_name) = LOWER(@teamName)
          AND deleted_at IS NULL";

        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        await using var cmd = new NpgsqlCommand(query, conn);
        cmd.Parameters.AddWithValue("teamName", teamName);

        await cmd.ExecuteNonQueryAsync();
    }

    // A card: false when the user has no such card or it is up for trade. The user: false while
    // they have trades or offers open.
    public static async Task<bool> HardDelete(long userId, long? cardId = null)
    {
        await using var connection = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await connection.OpenAsync();
        await using var transaction = await connection.BeginTransactionAsync();

        try
        {
            if (cardId.HasValue)
            {
                if (!await DeleteCard(userId, cardId.Value, connection, transaction)) return false;
            }
            else
            {
                bool canDelete = await CanDeleteUser(userId, connection, transaction);
                if (!canDelete) return false;

                await DeleteUser(userId, connection, transaction);
            }

            await transaction.CommitAsync();
            return true;
        }
        catch (Exception)
        {
            await transaction.RollbackAsync();
            throw;
        }
    }

    private static async Task<bool> DeleteCard(long userId, long cardId, NpgsqlConnection conn, NpgsqlTransaction tx)
    {
        // A card up for trade (listed or offered, state 4) stays until its trade is settled.
        const string deleteCard = "DELETE FROM hut_cards WHERE card_id = @cardId AND user_id = @userId AND state_id <> 4";

        await using var cmd = new NpgsqlCommand(deleteCard, conn, tx);
        cmd.Parameters.AddWithValue("cardId", cardId);
        cmd.Parameters.AddWithValue("userId", userId);
        return await cmd.ExecuteNonQueryAsync() == 1;
    }

    private static async Task<bool> CanDeleteUser(long userId, NpgsqlConnection conn, NpgsqlTransaction tx)
    {
        const string activeTradeQuery = @"
        SELECT COUNT(*) FROM hut_trade_info
        WHERE user_id = @userId
          AND trade_state = 1";

        await using (var cmd = new NpgsqlCommand(activeTradeQuery, conn, tx))
        {
            cmd.Parameters.AddWithValue("userId", userId);
            var count = (long)(await cmd.ExecuteScalarAsync())!;
            if (count > 0) return false;
        }

        const string activeOfferQuery = @"
        SELECT COUNT(*) FROM hut_offer_info
        WHERE user_id = @userId
          AND (offer_state = 1 OR offer_state = 7)";

        await using (var cmd = new NpgsqlCommand(activeOfferQuery, conn, tx))
        {
            cmd.Parameters.AddWithValue("userId", userId);
            var count = (long)(await cmd.ExecuteScalarAsync())!;
            if (count > 0) return false;
        }

        return true;
    }

    private static async Task DeleteUser(long userId, NpgsqlConnection conn, NpgsqlTransaction tx)
    {
        string? teamName = await GetTeamName(userId, conn, tx);

        string[] tables =
        [
            "hut_watching",
            "hut_offer_info",
            "hut_trade_info",
            "hut_cards",
            "hut_squad_info",
            "hut_gamer_info",
            "hut_version_info",
            "hut_general_info",
            "hut_tournaments"
        ];

        foreach (var table in tables)
        {
            var query = $"DELETE FROM {table} WHERE user_id = @userId";
            await using var cmd = new NpgsqlCommand(query, conn, tx);
            cmd.Parameters.AddWithValue("userId", userId);
            await cmd.ExecuteNonQueryAsync();
        }

        if (teamName != null) await MarkTeamNameAsDeleted(teamName);
    }

    private static async Task<string?> GetTeamName(long userId, NpgsqlConnection conn, NpgsqlTransaction tx)
    {
        const string query = "SELECT team_name FROM hut_gamer_info WHERE user_id = @userId";
        await using var cmd = new NpgsqlCommand(query, conn, tx);
        cmd.Parameters.AddWithValue("userId", userId);
        return (string?)await cmd.ExecuteScalarAsync();
    }
}