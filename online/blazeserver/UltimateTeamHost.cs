using System.Text;
using Blaze3SDK;
using BlazeCommon;
using NLog;
using Npgsql;
using ZamboniUltimateTeam;

namespace Zamboni3;

// Hockey Ultimate Team (online/zamboni/ZamboniUltimateTeam): the CardHouse component,
// on when DatabaseConnectionString names a PostgreSQL database. Its static card
// tables (fcc_*) come from the pg_dump files in its Static folder, loaded on first
// start; its packs, tournaments and settings from the yml files beside the server.
public class UltimateTeamHost : IServerProvider
{
    private static readonly Logger Logger = LogManager.GetCurrentClassLogger();

    // A connection with no signed-in player (never logged in, or its session was taken over by
    // a second login) is refused: HUT has no user 0, and every handler acts on this id.
    public long GetUserIdByConnectionId(long connectionId) =>
        ServerManager.GetServerPlayerByConnectionId(connectionId)?.UserIdentification.mBlazeId
        ?? throw new BlazeRpcException(Blaze3RpcError.ERR_AUTHENTICATION_REQUIRED);

    public string GetUserNameByUserId(long userId) =>
        ServerManager.GetServerPlayers().Values.FirstOrDefault(p => p.UserIdentification.mBlazeId == userId)
            ?.UserIdentification.mName ?? "";

    public static bool Start(string connectionString)
    {
        try
        {
            var hutDir = Path.Combine(AppContext.BaseDirectory, "hut");
            SyncConfigFiles(hutDir);
            var staticDir = Path.Combine(hutDir, "Static");
            // The tables first: on a new database ResetClubs would fail on hut_gamer_info and leave HUT off.
            UltimateDatabase.ConnectionString = connectionString;
            UltimateDatabase.CreateTables();
            ResetClubs(connectionString);
            LoadStaticTables(connectionString, staticDir);
            RemoveContracts(connectionString);
            MigrateTraining(connectionString);
            FillConsumableAttributes(connectionString);
            RenumberLogoCards(connectionString);
            ReplaceUndrawableJerseys(connectionString);
            UltimateTeam.JerseyNumbers = LoadJerseyNumbers(connectionString);
            UltimateTeam.KitUniforms = LoadKitUniforms(connectionString);
            UltimateTeam.BadgeTeams = LoadBadgeTeams(connectionString);
            HutCoach.Cards = LoadCoachCards(connectionString);
            UltimateTeam.Initialize(connectionString, new UltimateTeamHost());
            var config = Program.ZamboniConfig;
            UltimateTeam.MinimumCredits = Math.Max(0, config.HutMinimumCredits);
            UltimateTeam.StartingCredits = Math.Max(0, config.HutStartingCredits);
            UltimateTeam.SandboxCredits = Math.Max(0, config.HutSandboxCredits);
            // HUT Online Seasons: a matchmade HUT game the club plays in is a season game (in the
            // sandbox too, where its coin rewards are moot but the divisions still count). Players
            // are keyed by account id, which is the Blaze id.
            UltimateTeam.IsSeasonGame = (userId, gameId) =>
                ServerManager.GetServerGame((ulong)gameId) is { Matchmade: true } game && ResultForwarder.IsUltimateTeam(game) &&
                game.ServerPlayers.ContainsKey(userId);
            UltimateTeam.SeasonGameFinished = (userId, result) =>
                Components.Blaze.SportsSeasonsComponent.RecordResult(userId, (int)result);
            UltimateTeam.TakeGameGoals = Components.Blaze.SportsSeasonsComponent.TakeGoals;
            Logger.Info("Hockey Ultimate Team on");
            return true;
        }
        catch (Exception e)
        {
            Logger.Error($"Hockey Ultimate Team off: {e.Message}");
            return false;
        }
    }

    // The HUT yml files (packs.yml, tournaments.yml, hut-config.yml) the server reads from its
    // working directory: a new build's copy replaces the one there unless an operator changed
    // it. <file>.shipped beside it keeps the copy the last build put there: a file still equal
    // to it (line endings aside) takes the new build's; one that differs was edited and stays
    // (with a warning). A file from before .shipped existed is kept as <file>.bak-<time> and
    // replaced once (the old server only copied a missing file, so slots kept their first one).
    private static void SyncConfigFiles(string hutDir)
    {
        static string Norm(string path) => File.ReadAllText(path).Replace("\r\n", "\n");
        foreach (var source in Directory.GetFiles(hutDir, "*.yml"))
        {
            var target = Path.GetFileName(source);
            var shipped = target + ".shipped";
            if (!File.Exists(target))
            {
                File.Copy(source, target);
                File.Copy(source, shipped, true);
                continue;
            }
            if (Norm(target) == Norm(source))
            {
                File.Copy(source, shipped, true);
                continue;
            }
            if (File.Exists(shipped) && Norm(target) != Norm(shipped))
            {
                Logger.Warn($"HUT: {target} was edited on this server: kept (this build ships a different one in {hutDir})");
                continue;
            }
            if (!File.Exists(shipped))
                File.Copy(target, $"{target}.bak-{DateTime.UtcNow:yyyyMMddHHmmss}", true);
            File.Copy(source, target, true);
            File.Copy(source, shipped, true);
            Logger.Info($"HUT: {target} updated to this build's");
        }
    }

    // A player card's training list (TRNG) used to hold the applied training cards' ids
    // (fcc_trainingcards.indexedconsumableid), which NHL Legacy reads as category boosts (an
    // id 22 card gave +22 skating): it now holds the five boosts (HutHelper.Train). Once per
    // database (hut_migrations 'training-boosts'): each old list's ids become their slot and
    // amount.
    private static void MigrateTraining(string connectionString)
    {
        using var conn = new NpgsqlConnection(connectionString);
        conn.Open();
        using var tx = conn.BeginTransaction();
        void Run(string sql)
        {
            using var c = new NpgsqlCommand(sql, conn, tx);
            c.ExecuteNonQuery();
        }
        Run("SELECT pg_advisory_xact_lock(2149)");
        Run("CREATE TABLE IF NOT EXISTS hut_migrations (name VARCHAR PRIMARY KEY)");
        using (var done = new NpgsqlCommand("SELECT 1 FROM hut_migrations WHERE name = 'training-boosts'", conn, tx))
            if (done.ExecuteScalar() != null)
            {
                tx.Commit();
                return;
            }
        var slots = new Dictionary<int, (int Slot, int Amount)>();
        using (var t = new NpgsqlCommand("SELECT DISTINCT indexedconsumableid, attributeslot, amount FROM fcc_trainingcards " +
                                         "WHERE cardsubtype BETWEEN 51 AND 62", conn, tx))
        using (var r = t.ExecuteReader())
            while (r.Read()) slots[r.GetInt32(0)] = (r.GetInt32(1), r.GetInt32(2));
        var cards = new List<(long Id, int[] Old)>();
        using (var q = new NpgsqlCommand("SELECT card_id, list_training_cards FROM hut_cards WHERE sub_type <= 5 " +
                                         "AND cardinality(list_training_cards) > 0", conn, tx))
        using (var r = q.ExecuteReader())
            while (r.Read()) cards.Add((r.GetInt64(0), r.GetFieldValue<int[]>(1)));
        foreach (var (id, old) in cards)
        {
            List<int>? boosts = null;
            foreach (var index in old)
                if (slots.TryGetValue(index, out var s)) boosts = HutHelper.Train(boosts, s.Slot, s.Amount);
            using var u = new NpgsqlCommand("UPDATE hut_cards SET list_training_cards = @l WHERE card_id = @id", conn, tx);
            u.Parameters.AddWithValue("l", (boosts ?? new List<int>()).ToArray());
            u.Parameters.AddWithValue("id", id);
            u.ExecuteNonQuery();
        }
        Run("INSERT INTO hut_migrations (name) VALUES ('training-boosts')");
        tx.Commit();
        Logger.Info($"HUT: {cards.Count} trained cards moved to category boosts");
    }

    // RinkSide has no contracts (UltimateTeam.PlayerContracts): every player card holds that
    // many games, and contract cards are gone (with their auction listings).
    private static void RemoveContracts(string connectionString)
    {
        using var conn = new NpgsqlConnection(connectionString);
        conn.Open();
        using var cmd = new NpgsqlCommand(
            "DO $$ BEGIN IF to_regclass('public.hut_cards') IS NOT NULL THEN " +
            $"UPDATE hut_cards SET uses_remaining = {UltimateTeam.PlayerContracts} " +
            $"WHERE sub_type <= 5 AND uses_remaining IS DISTINCT FROM {UltimateTeam.PlayerContracts}; " +
            "IF to_regclass('public.hut_trade_info') IS NOT NULL THEN " +
            "DELETE FROM hut_trade_info WHERE card_id IN (SELECT card_id FROM hut_cards WHERE sub_type IN (201, 86)); END IF; " +
            "DELETE FROM hut_cards WHERE sub_type IN (201, 86); END IF; END $$", conn);
        cmd.ExecuteNonQuery();
    }

    // Every club starts over once per ClubsGeneration: raise it to make every player build a new
    // team. The first start of a server with a higher generation than the database's deletes
    // every club's cards, squads, coins, trades, tournaments, season record and team-name
    // reservations (a club is a player's first, with HutStartingCredits, only while he has at
    // most one reservation: HutManager.IsFirstTeam); the game then finds
    // no club (CARDHOUSE_ERR_NO_PLAYER_INFO) and opens Name Your Team and the Starter Pack.
    // The generation is stored in hut_reset, so the other blue/green slot and later starts
    // leave the new clubs alone. Generation 1 (2026-11-27): the end of the unlimited-coins
    // sandbox, every club starts on HutStartingCredits. Generation 2 (2026-12-24): everyone starts
    // over on the new packs, odds and prices; hut_credit_grants goes too, or nobody who had the
    // starting coins before would get them. hut_version_info stays and is raised: a game left running
    // holds its decks by these numbers, and a new club counting from 1 again could match them.
    public const int ClubsGeneration = 2;

    private static readonly string[] ClubTables =
    {
        "hut_watching", "hut_offer_info", "hut_trade_info", "hut_sales", "hut_cards", "hut_squad_info",
        "hut_gamer_info", "hut_general_info", "hut_tournaments", "hut_name_reservations", "hut_credit_grants"
    };

    private static void ResetClubs(string connectionString)
    {
        using var conn = new NpgsqlConnection(connectionString);
        conn.Open();
        using var tx = conn.BeginTransaction();
        void Run(string sql)
        {
            using var cmd = new NpgsqlCommand(sql, conn, tx);
            cmd.ExecuteNonQuery();
        }
        object? Scalar(string sql)
        {
            using var cmd = new NpgsqlCommand(sql, conn, tx);
            return cmd.ExecuteScalar();
        }
        // Both slots may start at once: one resets, the other waits and then finds it done.
        Run("SELECT pg_advisory_xact_lock(2148)");
        Run("CREATE TABLE IF NOT EXISTS hut_reset (generation INTEGER NOT NULL)");
        var stored = Scalar("SELECT MAX(generation) FROM hut_reset") is int g ? g : 0;
        if (stored >= ClubsGeneration)
        {
            tx.Commit();
            return;
        }
        var clubs = Scalar("SELECT CASE WHEN to_regclass('public.hut_gamer_info') IS NULL THEN 0 " +
                           "ELSE (SELECT COUNT(*) FROM hut_gamer_info) END") is long n ? n : 0;
        foreach (var table in ClubTables)
            Run($"DO $$ BEGIN IF to_regclass('public.{table}') IS NOT NULL THEN DELETE FROM {table}; END IF; END $$");
        Run("DO $$ BEGIN IF to_regclass('public.hut_version_info') IS NOT NULL THEN UPDATE hut_version_info SET " +
            "escrow_version = COALESCE(escrow_version, 0) + 1, general_version = COALESCE(general_version, 0) + 1, " +
            "unassigned_version = COALESCE(unassigned_version, 0) + 1; END IF; END $$");
        Run("DO $$ BEGIN IF to_regclass('public.user_settings') IS NOT NULL THEN " +
            $"DELETE FROM user_settings WHERE config_key = '{Components.Blaze.SportsSeasonsComponent.SettingKey}'; END IF; END $$");
        Run("DELETE FROM hut_reset");
        Run($"INSERT INTO hut_reset (generation) VALUES ({ClubsGeneration})");
        tx.Commit();
        Logger.Warn($"Hockey Ultimate Team: clubs reset to generation {ClubsGeneration} ({clubs} clubs deleted): every player makes a new team");
    }

    // Contracts, training and healing cards made before they carried their amount (as
    // HutCardFactory gives it: every attribute slot) showed "+0": they get it now.
    private static void FillConsumableAttributes(string connectionString)
    {
        using var conn = new NpgsqlConnection(connectionString);
        conn.Open();
        using var cmd = new NpgsqlCommand(
            "DO $$ BEGIN IF to_regclass('public.hut_cards') IS NOT NULL THEN " +
            "UPDATE hut_cards h SET attributes = array_fill(LEAST(c.value, 255), ARRAY[8])::smallint[] " +
            "  FROM fcc_contractcards c WHERE c.carddbid = h.db_id AND h.sub_type IN (86, 201) AND cardinality(h.attributes) = 0; " +
            "UPDATE hut_cards h SET attributes = array_fill(LEAST(t.amount, 255), ARRAY[8])::smallint[] " +
            "  FROM fcc_trainingcards t WHERE t.carddbid = h.db_id AND h.sub_type BETWEEN 51 AND 78 AND cardinality(h.attributes) = 0; " +
            // An attribute training or health card's face reads its amount from STAT[3]
            // (HutCardFactory.TrainingFaceStat); cards made before showed "+0".
            "UPDATE hut_cards h SET list_stats = ARRAY[0, 0, 0, LEAST(t.amount, 127), 0, 0] " +
            "  FROM fcc_trainingcards t WHERE t.carddbid = h.db_id AND h.sub_type BETWEEN 51 AND 62 " +
            "  AND h.list_stats IS DISTINCT FROM ARRAY[0, 0, 0, LEAST(t.amount, 127), 0, 0]; " +
            "UPDATE hut_cards h SET list_stats = ARRAY[0, 0, 0, LEAST(x.amount, 127), 0, 0] " +
            "  FROM fcc_healingcards x WHERE x.carddbid = h.db_id AND h.sub_type BETWEEN 211 AND 214 " +
            "  AND h.list_stats IS DISTINCT FROM ARRAY[0, 0, 0, LEAST(x.amount, 127), 0, 0]; " +
            "UPDATE hut_cards h SET attributes = array_fill(LEAST(x.amount, 255), ARRAY[8])::smallint[] " +
            "  FROM fcc_healingcards x WHERE x.carddbid = h.db_id AND h.sub_type IN (95, 96, 97, 98, 211, 212, 213, 214) AND cardinality(h.attributes) = 0; " +
            "END IF; END $$", conn);
        cmd.ExecuteNonQuery();
    }

    // Each player card's jersey number (fcc_playercards.jerseynum, tools/content/hut_cards.py); a card
    // set made before it had the column gives none (the game shows 0).
    private static Dictionary<uint, byte> LoadJerseyNumbers(string connectionString)
    {
        var numbers = new Dictionary<uint, byte>();
        using var conn = new NpgsqlConnection(connectionString);
        conn.Open();
        using (var has = new NpgsqlCommand("SELECT 1 FROM information_schema.columns " +
                                           "WHERE table_name = 'fcc_playercards' AND column_name = 'jerseynum'", conn))
            if (has.ExecuteScalar() == null) return numbers;
        using var cmd = new NpgsqlCommand("SELECT carddbid, jerseynum FROM fcc_playercards WHERE jerseynum > 0", conn);
        using var reader = cmd.ExecuteReader();
        while (reader.Read()) numbers[(uint)reader.GetInt32(0)] = (byte)Math.Min(reader.GetInt32(1), 99);
        Logger.Info($"HUT: jersey numbers for {numbers.Count} player cards");
        return numbers;
    }

    // A logo card was 6000000 + its team; it is 6000000 + its team's art id now (fcc_badges,
    // tools/content/hut_cards.py), as My Collection draws its picture from it. Owned logo cards of the old
    // numbering get the new one (an NHL team's is unchanged), before the sandbox grant would
    // give the club the new card a second time.
    private static void RenumberLogoCards(string connectionString)
    {
        using var conn = new NpgsqlConnection(connectionString);
        conn.Open();
        using var cmd = new NpgsqlCommand(
            "DO $$ BEGIN IF to_regclass('public.hut_cards') IS NOT NULL THEN " +
            "UPDATE hut_cards h SET db_id = b.carddbid FROM fcc_badges b " +
            "  WHERE h.sub_type = 13 AND h.team_id = b.teamid AND h.db_id = 6000000 + h.team_id AND h.db_id <> b.carddbid; " +
            "END IF; END $$", conn);
        cmd.ExecuteNonQuery();
    }

    // A jersey card the card set no longer has (tools/content/hut_cards.py leaves out one whose picture the game
    // lacks) keeps the list it is in blank and without input for good; in New Items, the first screen, that is all
    // of Hockey Ultimate Team (issue 541). It becomes another jersey of its side, one the club lacks, if there is one
    // of its team, else of its league; the card stays the same one (id, pile, active or listed). The clubs' versions rise, so the
    // game reads its lists again. Same SQL as Rust hut/schema.rs UNDRAWABLE_JERSEYS.
    private static void ReplaceUndrawableJerseys(string connectionString)
    {
        using var conn = new NpgsqlConnection(connectionString);
        conn.Open();
        using var cmd = new NpgsqlCommand(
            "WITH bad AS (SELECT card_id, user_id, db_id, team_id, formation_id FROM hut_cards h WHERE sub_type = 11 " +
            "  AND NOT EXISTS (SELECT 1 FROM fcc_kitcards k WHERE k.carddbid = h.db_id)), " +
            "pick AS (SELECT b.card_id, b.db_id AS old_id, k.carddbid, k.teamid FROM bad b CROSS JOIN LATERAL ( " +
            "  SELECT f.carddbid, f.teamid FROM fcc_kitcards f WHERE f.isaway = (b.formation_id = 1) AND (NOT f.alternative OR f.teamid = b.team_id) " +
            "  ORDER BY EXISTS (SELECT 1 FROM hut_cards o WHERE o.user_id = b.user_id AND o.db_id = f.carddbid), f.teamid <> b.team_id, " +
            "    (SELECT l.leagueid FROM fcc_leagues l WHERE l.teamid = f.teamid LIMIT 1) IS DISTINCT FROM " +
            "    (SELECT l.leagueid FROM fcc_leagues l WHERE l.teamid = b.team_id LIMIT 1), random() LIMIT 1) k), " +
            "moved AS (UPDATE hut_cards h SET db_id = p.carddbid, team_id = p.teamid FROM pick p " +
            "  WHERE h.card_id = p.card_id AND h.db_id = p.old_id RETURNING h.user_id), " +
            "raised AS (UPDATE hut_version_info SET escrow_version = escrow_version + 1, general_version = general_version + 1, " +
            "  unassigned_version = unassigned_version + 1 WHERE user_id IN (SELECT user_id FROM moved)) " +
            "SELECT COUNT(*) FROM moved", conn);
        if (cmd.ExecuteScalar() is long and > 0 and var n)
            Logger.Info($"HUT: {n} jersey cards with no picture became another jersey");
    }

    private static Dictionary<uint, uint> LoadBadgeTeams(string connectionString)
    {
        var teams = new Dictionary<uint, uint>();
        using var conn = new NpgsqlConnection(connectionString);
        conn.Open();
        using var cmd = new NpgsqlCommand("SELECT carddbid, teamid FROM fcc_badges", conn);
        using var reader = cmd.ExecuteReader();
        while (reader.Read()) teams[(uint)reader.GetInt64(0)] = (uint)reader.GetInt32(1);
        return teams;
    }

    private static Dictionary<uint, HutCoach.Coach> LoadCoachCards(string connectionString)
    {
        var coaches = new Dictionary<uint, HutCoach.Coach>();
        using var conn = new NpgsqlConnection(connectionString);
        conn.Open();
        using var cmd = new NpgsqlCommand("SELECT carddbid, attribute, amount, assetid, firstname, lastname, rare FROM fcc_headcoachcards", conn);
        using var reader = cmd.ExecuteReader();
        while (reader.Read())
            coaches[(uint)reader.GetInt32(0)] = new HutCoach.Coach(reader.GetInt32(1), reader.GetInt32(2), (uint)reader.GetInt32(3),
                reader.GetString(4), reader.GetString(5), (byte)reader.GetInt32(6));
        return coaches;
    }

    // Each team's home and away jersey numbers (fcc_kituniforms, tools/content/hut_cards.py).
    private static Dictionary<uint, (uint, uint)> LoadKitUniforms(string connectionString)
    {
        var uniforms = new Dictionary<uint, (uint, uint)>();
        using var conn = new NpgsqlConnection(connectionString);
        conn.Open();
        using (var has = new NpgsqlCommand("SELECT to_regclass('public.fcc_kituniforms')::text", conn))
            if (has.ExecuteScalar() is null or DBNull) return uniforms;
        using var cmd = new NpgsqlCommand("SELECT teamid, home, away FROM fcc_kituniforms", conn);
        using var reader = cmd.ExecuteReader();
        while (reader.Read()) uniforms[(uint)reader.GetInt32(0)] = ((uint)reader.GetInt32(1), (uint)reader.GetInt32(2));
        Logger.Info($"HUT: uniforms for {uniforms.Count} teams' jerseys");
        return uniforms;
    }

    // Each dump: its CREATE TABLE, then the rows between "COPY ... FROM stdin;" and "\.".
    // A table is (re)loaded when its file changed since it was loaded (hut_static_files
    // keeps each file's hash): a new card set (tools/content/hut_cards.py) replaces the old one.
    private static void LoadStaticTables(string connectionString, string dir)
    {
        using var conn = new NpgsqlConnection(connectionString);
        conn.Open();
        using (var cmd = new NpgsqlCommand(
                   "CREATE TABLE IF NOT EXISTS hut_static_files (file VARCHAR PRIMARY KEY, sha VARCHAR)", conn))
            cmd.ExecuteNonQuery();
        foreach (var file in Directory.GetFiles(dir, "*.sql").OrderBy(f => f))
        {
            var name = Path.GetFileName(file);
            var sha = Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(File.ReadAllBytes(file)));
            using (var known = new NpgsqlCommand("SELECT sha FROM hut_static_files WHERE file = @f", conn))
            {
                known.Parameters.AddWithValue("f", name);
                if (known.ExecuteScalar() as string == sha) continue;
            }
            // The dumps of the NHL card set name some tables fcc12_*; the code reads fcc_*.
            var lines = File.ReadAllLines(file, Encoding.UTF8).Select(l => l.Replace("public.fcc12_", "public.fcc_")).ToArray();
            var create = new StringBuilder();
            string? table = null;
            for (var i = 0; i < lines.Length; ++i)
            {
                var line = lines[i];
                if (line.StartsWith("CREATE TABLE "))
                {
                    table = line["CREATE TABLE ".Length..].Split(' ')[0];
                    for (; i < lines.Length; ++i)
                    {
                        create.AppendLine(lines[i]);
                        if (lines[i].TrimEnd().EndsWith(");")) break;
                    }
                    continue;
                }
                if (!line.StartsWith("COPY ") || table == null) continue;

                // One transaction: the other slot (blue/green) may be serving HUT from this
                // table; it sees the old one until the new one is complete.
                using var tx = conn.BeginTransaction();
                using (var drop = new NpgsqlCommand($"DROP TABLE IF EXISTS {table}", conn)) drop.ExecuteNonQuery();
                using (var cmd = new NpgsqlCommand(create.ToString(), conn)) cmd.ExecuteNonQuery();
                var rows = 0;
                using (var writer = conn.BeginTextImport(line.TrimEnd(';').Replace(" FROM stdin", " FROM STDIN")))
                {
                    for (++i; i < lines.Length && lines[i] != "\\."; ++i, ++rows) writer.WriteLine(lines[i]);
                }
                using (var done = new NpgsqlCommand(
                           "INSERT INTO hut_static_files (file, sha) VALUES (@f, @s) ON CONFLICT (file) DO UPDATE SET sha = @s", conn))
                {
                    done.Parameters.AddWithValue("f", name);
                    done.Parameters.AddWithValue("s", sha);
                    done.ExecuteNonQuery();
                }
                Logger.Info($"HUT: loaded {table} ({rows} rows) from {name}");
                // A club's player card (sub types 0-5: the positions) whose player the new set
                // lacks would stop HUT loading for that club. The others become as the new set
                // has them (position, team, but a team a Change Team card gave it stays, rating, rare flag, attributes, salary). Legacy cards
                // were numbered 40 << 24 | player, the game's legends design; they are 24 << 24.
                if (table == "public.fcc_playercards")
                {
                    // Rather than leave a hole in its lines, it becomes another player of its
                    // position, the closest in rating the club lacks.
                    using var orphans = new NpgsqlCommand(
                        "DO $$ BEGIN IF to_regclass('public.hut_cards') IS NOT NULL THEN " +
                        "UPDATE hut_cards SET db_id = db_id - 268435456 WHERE db_id >> 24 = 40 " +
                        "  AND db_id - 268435456 IN (SELECT carddbid FROM fcc_playercards); " +
                        "UPDATE hut_sales SET db_id = db_id - 268435456 WHERE db_id >> 24 = 40 " +
                        "  AND db_id - 268435456 IN (SELECT carddbid FROM fcc_playercards); " +
                        "WITH o AS (SELECT card_id, user_id, sub_type, rating FROM hut_cards " +
                        "  WHERE sub_type <= 5 AND db_id NOT IN (SELECT carddbid FROM fcc_playercards)), " +
                        "p AS (SELECT o.card_id, (SELECT f.carddbid FROM fcc_playercards f " +
                        "  WHERE f.fieldpos = o.sub_type AND f.legacy = 0 " +
                        "  AND f.carddbid NOT IN (SELECT db_id FROM hut_cards x WHERE x.user_id = o.user_id) " +
                        "  ORDER BY abs(f.rating - o.rating), random() LIMIT 1) AS db_id FROM o) " +
                        "UPDATE hut_cards h SET db_id = f.carddbid, rating = f.rating, rare_flag = f.rare, " +
                        "  preferred_position_id = f.preferredposition, attributes = ARRAY[f.attribute1, f.attribute2, " +
                        "  f.attribute3, f.attribute4, f.attribute5, f.attribute6, f.attribute7, f.attribute8]::smallint[] " +
                        "FROM p JOIN fcc_playercards f ON f.carddbid = p.db_id WHERE h.card_id = p.card_id; " +
                        "DELETE FROM hut_cards WHERE sub_type <= 5 AND db_id NOT IN (SELECT carddbid FROM fcc_playercards); " +
                        "UPDATE hut_cards h SET team_id = COALESCE(h.changed_team, f.teamid), sub_type = f.fieldpos, " +
                        "  preferred_position_id = f.preferredposition, rating = f.rating, rare_flag = f.rare, " +
                        "  attributes = ARRAY[f.attribute1, f.attribute2, f.attribute3, f.attribute4, " +
                        "  f.attribute5, f.attribute6, f.attribute7, f.attribute8]::smallint[], " +
                        "  salary_cap = round((f.attribute1 + f.attribute2 + f.attribute3 + f.attribute4 " +
                        "  + f.attribute5)::float8 ^ 3 / 500000)::int - 5, " +
                        "  discard_price = CASE WHEN h.discard_price = 1 THEN 1 ELSE 0 END " +
                        "FROM fcc_playercards f WHERE h.sub_type <= 5 AND h.db_id = f.carddbid; " +
                        "END IF; END $$", conn);
                    orphans.ExecuteNonQuery();
                }
                tx.Commit();
                break;
            }
        }
    }
}
