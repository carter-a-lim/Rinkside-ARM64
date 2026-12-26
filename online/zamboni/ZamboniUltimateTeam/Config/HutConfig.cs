namespace ZamboniUltimateTeam.Config
{
    public class HutConfig
    {
        // Settings by index (Values[0] friend list limit, Values[1] online puck multiplier); the
        // client gets only ClientValueSlots of it (see ClientConfig).
        public List<int> Values { get; set; } = new();

        // The coins of a game's Game Awards screen (fcc_awardedcreditstickets.big). The client
        // works them out itself from its config list and sends the total as playGame CRED.
        public GameAwards Awards { get; set; } = new();

        // The most coins offline games pay a club a UTC day (HutOfflineCoins); 0: no limit.
        public int OfflineCoinsPerDay { get; set; } = 15000;

        // The slots of Values the client reads. The auction house's (52-59 listing prices, 63-74
        // search ranges and steps, 75-76 bids, 77-79 trade offer coins) are named by the client
        // itself: guest sub_82F8C9D8 copies them into its data under keys such as
        // MINIMUMPRICE_INTERVAL, at CFGL offset slot * 8 (hut-config.yml names each). 103 is the
        // Consumables pile's size. Sent as 0 until 2026-12-19, they left every price fixed and
        // room for one consumable. 60-62 (DURATION_*) are left out: the client lists 1 hour to
        // 3 days by itself. Same list as the Rust server's hut::config::CLIENT_VALUE_SLOTS.
        public static readonly int[] ClientValueSlots =
            { 52, 53, 54, 55, 56, 57, 58, 59, 63, 64, 65, 66, 67, 68, 69, 70, 71, 72, 73, 74, 75, 76, 77, 78, 79, 103 };

        // The client's config list (getConfig CFGL, 144 entries, guest sub_82FAA0F8): the award
        // slots (guest sub_82FEB640: the rate at an odd index, the most counts paid at the next
        // one; the Fan Appreciation base at 138, sub_82FE9808) and ClientValueSlots from Values (a
        // slot past its end stays 0). Every other slot stays 0.
        // offlineLeft: what offline games can still pay the club today (HutOfflineCoins), null without a limit.
        public List<long> ClientConfig(long? offlineLeft)
        {
            var list = new long[144];
            foreach (var slot in ClientValueSlots)
                list[slot] = slot < Values.Count ? Values[slot] : 0;
            // Slot 1: the online percent, which the client scales an online game's award rates by
            // (online/client/hut/hut_coins.cpp; an older client does not read it).
            list[1] = OnlinePercent();
            // Slot 2: one more than it, so that 0 says nothing: the client then tells the player his game
            // was over the limit.
            list[2] = offlineLeft + 1 ?? 0;
            void Pair(int index, Award award)
            {
                list[index] = award.Rate;
                list[index + 1] = award.Cap;
            }
            Pair(27, new Award { Rate = Awards.Completion, Cap = 1 });
            Pair(29, Awards.Goals);
            Pair(31, Awards.Shots);
            Pair(33, Awards.Hits);
            Pair(35, Awards.FaceoffsWon);
            Pair(37, Awards.TimeOnAttack);
            Pair(39, Awards.PowerPlay);
            Pair(41, Awards.Passes);
            Pair(43, Awards.GoalsAgainst);
            Pair(45, Awards.Penalties);
            Pair(47, Awards.Icings);
            Pair(49, Awards.Offsides);
            list[138] = Awards.FanAppreciation;
            return list.ToList();
        }

        // The most a game can award: every positive award at its cap, and the Fan Appreciation
        // base (its exact formula is not known) ten times over. A playGame CRED above it is not
        // the client's own reckoning.
        // Online games (matchRegisterStart's online flag) pay their Game Awards total x Values[1] %
        // (ZamboniUltimateTeam's online multiplier is 200; the shipped file's 250); 100 without it.
        public int OnlinePercent() => Values.Count > 1 && Values[1] > 0 ? Values[1] : 100;

        public int MaxGameCredits()
        {
            var awards = new[]
            {
                Awards.Goals, Awards.Shots, Awards.Hits, Awards.FaceoffsWon, Awards.TimeOnAttack,
                Awards.PowerPlay, Awards.Passes
            };
            return Math.Max(0, Awards.Completion) + awards.Sum(a => Math.Max(0, a.Rate) * Math.Max(0, a.Cap)) +
                   Math.Max(0, Awards.FanAppreciation) * 10;
        }
    }

    // Coins per count (a deduction is negative) and the most counts paid.
    public class Award
    {
        public int Rate { get; set; }
        public int Cap { get; set; }
    }

    public class GameAwards
    {
        // ZamboniUltimateTeam's rates (hut-config.yml); the caps are RinkSide's.
        public int Completion { get; set; } = 1000;
        public Award Goals { get; set; } = new() { Rate = 50, Cap = 10 };
        public Award Shots { get; set; } = new() { Rate = 2, Cap = 40 };
        public Award Hits { get; set; } = new() { Rate = 2, Cap = 30 };
        public Award FaceoffsWon { get; set; } = new() { Rate = 2, Cap = 30 };
        public Award TimeOnAttack { get; set; } = new() { Rate = 5, Cap = 20 };
        public Award PowerPlay { get; set; } = new() { Rate = 1, Cap = 100 };
        public Award Passes { get; set; } = new() { Rate = 1, Cap = 100 };
        public Award GoalsAgainst { get; set; } = new() { Rate = -50, Cap = 10 };
        public Award Penalties { get; set; } = new() { Rate = -2, Cap = 10 };
        public Award Icings { get; set; } = new() { Rate = -2, Cap = 5 };
        public Award Offsides { get; set; } = new() { Rate = -2, Cap = 5 };
        public int FanAppreciation { get; set; } = 100;
    }
}
