using NLog;
using ZamboniUltimateTeam.Config;
using ZamboniUltimateTeam.Structs;

namespace ZamboniUltimateTeam;

public static class UltimateTeam
{
    private static readonly Logger Logger = LogManager.GetCurrentClassLogger();

    public static IServerProvider Server;
    public static PackConfig PackConfig { get; private set; }
    public static TournamentConfig TournamentConfig { get; private set; }
    public static HutConfig HutConfig { get; private set; }
    // RinkSide: a club never has fewer credits than this (0: off). Spending still
    // works; the balance is topped back up when it is read.
    public static int MinimumCredits { get; set; }
    // RinkSide: the credits of a new club, and of a game (by its result: won, a draw or lost in
    // overtime, lost) besides the game's own award.
    public static int StartingCredits { get; set; } = 1000;
    // RinkSide: HUT is a mode to mess around in. Every club has this many credits, always:
    // buying never takes them and games pay none. Contracts never run out and injuries do not
    // carry over. 0: the original economy.
    public static int SandboxCredits { get; set; }
    // RinkSide has no contracts: every player card holds this many games and never loses one
    // (the game still shows the count), and no pack holds a contract card.
    public const byte PlayerContracts = 99;
    public static bool Sandbox => SandboxCredits > 0;

    // A player card's jersey number by its card db id (fcc_playercards.jerseynum, the roster's numbers).
    public static IReadOnlyDictionary<uint, byte> JerseyNumbers { get; set; } = new Dictionary<uint, byte>();
    public static byte JerseyOf(uint cardDbId) => JerseyNumbers.TryGetValue(cardDbId, out var n) ? n : (byte)0;

    // Each team's (home, away) jersey numbers (fcc_kituniforms, tools/content/hut_cards.py): the club wears
    // its active home and away jersey cards' teams (Anaheim's without one), in their current jerseys.
    public static IReadOnlyDictionary<uint, (uint Home, uint Away)> KitUniforms { get; set; } =
        new Dictionary<uint, (uint, uint)>();

    // Each logo card's team (fcc_badges): a logo card is 6000000 + its team's art id, which is the
    // team only for the NHL's (tools/content/hut_cards.py).
    public static IReadOnlyDictionary<uint, uint> BadgeTeams { get; set; } = new Dictionary<uint, uint>();

    // A club's logo as the game takes it for an opponent (squadLoad's LOGO, squadSearch's): the
    // logo itself, its team, not the card's DBID, which the game has no logo for (every opponent
    // wore the Ducks').
    public static uint LogoOf(uint logoCardDbId) =>
        BadgeTeams.TryGetValue(logoCardDbId, out var team) ? team
        : logoCardDbId >= 6000000 ? logoCardDbId - 6000000 : logoCardDbId;

    // One of a team's other jerseys (tools/content/hut_cards.py OTHER_JERSEYS: 6500000 + 50000 for an
    // away one + number * 1000 + team): its number. The game names the jersey from the DBID too
    // (online/client/hut/uniforms.cpp).
    public static uint? OtherJersey(CardData kit) =>
        kit.mCardDbId >= 6500000 && kit.mCardDbId < 6600000 ? kit.mCardDbId % 50000 / 1000 : null;

    public static uint UniformOf(CardData kit, bool away)
    {
        if (OtherJersey(kit) is uint number) return number;
        var team = kit.mCardDbId != 0 ? kit.mTeamId : 0;
        if (!KitUniforms.TryGetValue(team, out var uniforms) && !KitUniforms.TryGetValue(0, out uniforms)) return 0;
        return away ? uniforms.Away : uniforms.Home;
    }
    // RinkSide: HUT Online Seasons (the host's SportsSeasons component). Whether a club's
    // game (its Blaze game id) is a season game, and a season game's result.
    public static Func<long, long, bool>? IsSeasonGame { get; set; }
    public static Func<long, MatchResult, Task>? SeasonGameFinished { get; set; }

    // The goals (for, against) the game report gave the club's last game, taken (a tournament game's
    // bracket score; the host's season goals).
    public static Func<long, (int For, int Against)?>? TakeGameGoals { get; set; }
    private static string _packConfigPath;
    private static string _tournamentConfigPath;
    private static string _hutConfigConfigPath;


    public static void Initialize(string connectionString, IServerProvider provider)
    {
        UltimateDatabase.ConnectionString = connectionString;
        UltimateDatabase.CreateTables();
        Server = provider;

        _packConfigPath = "packs.yml";
        _tournamentConfigPath = "tournaments.yml";
        _hutConfigConfigPath = "hut-config.yml";
        ReloadConfigs();
    }

    public static void ReloadConfigs()
    {
        PackConfig = LoadOrCreate(_packConfigPath, ConfigSerializer.DeserializeFile<PackConfig>, ConfigSerializer.SerializeToFile);
        TournamentConfig = LoadOrCreate(_tournamentConfigPath, ConfigSerializer.DeserializeFile<TournamentConfig>, ConfigSerializer.SerializeToFile);
        HutConfig = LoadOrCreate(_hutConfigConfigPath, ConfigSerializer.DeserializeFile<HutConfig>, ConfigSerializer.SerializeToFile);
    }

    private static T LoadOrCreate<T>(string path, Func<string, T> deserialize, Action<T, string> serialize) where T : new()
    {
        if (!File.Exists(path))
        {
            var config = new T();
            serialize(config, path);
            return config;
        }

        try
        {
            return deserialize(path);
        }
        catch (Exception e)
        {
            Logger.Fatal("Configuration error in hut configs");
            Logger.Fatal(e);
            throw;
        }
    }

    public static uint TimeNowSeconds()
    {
        return (uint)DateTime.UtcNow.Subtract(new DateTime(1970, 1, 1)).TotalSeconds;
    }
}