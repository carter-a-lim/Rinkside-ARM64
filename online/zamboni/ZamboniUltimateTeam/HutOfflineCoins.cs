using Npgsql;

namespace ZamboniUltimateTeam;

// The daily limit on offline games' coins (hut-config.yml OfflineCoinsPerDay): the client works out an offline game's
// coins and nobody else saw the game, so a macro could earn without end. What a club was paid today is its
// hut_tournaments row of tournament_type Row, "<day>:<coins>", days as in HutDailyReward (UTC). The row is locked while
// a game is paid and written in the same transaction as the coins. The Rust server's hut/offline.rs is the same.
public static class HutOfflineCoins
{
    public const int Row = 12;
    private const string Read =
        "SELECT convert_from(tournament_data, 'UTF8') FROM hut_tournaments WHERE user_id = @u AND tournament_type = @t";

    private static long Today() => (long)UltimateTeam.TimeNowSeconds() / 86_400;

    // The coins paid today; another day's row, or one that cannot be read, is 0.
    private static long PaidOn(string? row, long today)
    {
        var parts = row?.Split(':');
        return parts is { Length: 2 } && long.TryParse(parts[0], out var d) && d == today && long.TryParse(parts[1], out var c) ? c : 0;
    }

    private static NpgsqlCommand Command(string sql, long userId, NpgsqlConnection conn, NpgsqlTransaction? tx = null)
    {
        var cmd = new NpgsqlCommand(sql, conn, tx);
        cmd.Parameters.AddWithValue("u", userId);
        cmd.Parameters.AddWithValue("t", Row);
        return cmd;
    }

    // What offline games can still pay the club today; null without a limit.
    public static async Task<long?> Left(long userId)
    {
        var limit = (long)UltimateTeam.HutConfig.OfflineCoinsPerDay;
        if (limit <= 0) return null;
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();
        await using var read = Command(Read, userId, conn);
        return Math.Max(0, limit - PaidOn(await read.ExecuteScalarAsync() as string, Today()));
    }

    // Pays an offline game's coins, at most what the day has left: the coins paid.
    public static async Task<int> Deposit(long userId, int coins)
    {
        var limit = (long)UltimateTeam.HutConfig.OfflineCoinsPerDay;
        if (limit <= 0 || coins <= 0)
        {
            await HutHelper.Deposit(userId, coins);
            return coins;
        }
        var today = Today();
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();
        await using var tx = await conn.BeginTransactionAsync();
        await using (var make = Command("INSERT INTO hut_tournaments (user_id, tournament_type, tournament_data) " +
                         "VALUES (@u, @t, convert_to('0:0', 'UTF8')) ON CONFLICT (user_id, tournament_type) DO NOTHING", userId, conn, tx))
            await make.ExecuteNonQueryAsync();
        long paid;
        await using (var read = Command(Read + " FOR UPDATE", userId, conn, tx))
            paid = PaidOn(await read.ExecuteScalarAsync() as string, today);
        coins = (int)Math.Max(0, Math.Min(coins, limit - paid));
        if (coins == 0 || !await HutManager.AddPucks(userId, coins, conn, tx)) return 0; // rolled back
        await using (var write = Command("UPDATE hut_tournaments SET tournament_data = convert_to(@v, 'UTF8') " +
                         "WHERE user_id = @u AND tournament_type = @t", userId, conn, tx))
        {
            write.Parameters.AddWithValue("v", $"{today}:{paid + coins}");
            await write.ExecuteNonQueryAsync();
        }
        await tx.CommitAsync();
        await HutManager.IncrementVersionInfo(userId, HutManager.VersionType.General);
        return coins;
    }
}
