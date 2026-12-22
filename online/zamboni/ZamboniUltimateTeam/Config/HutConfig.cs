namespace ZamboniUltimateTeam.Config
{
    public class HutConfig
    {
        // Server-side settings by index (Values[0] friend list limit, Values[1] online puck
        // multiplier); the client does not get this list (see ClientConfig).
        public List<int> Values { get; set; } = new();

        // The coins of a game's Game Awards screen (fcc_awardedcreditstickets.big). The client
        // works them out itself from its config list and sends the total as playGame CRED.
        public GameAwards Awards { get; set; } = new();

        // The client's config list (getConfig CFGL, 144 entries, guest sub_82FAA0F8). Only the award
        // slots are filled (guest sub_82FEB640: the rate at an odd index, the most counts paid at
        // the next one; the Fan Appreciation base at 138, sub_82FE9808). Every other slot stays 0,
        // as the client had them while the server sent the list under a tag it does not read (GCFL).
        public List<long> ClientConfig()
        {
            var list = new long[144];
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
        public int Completion { get; set; } = 400;
        public Award Goals { get; set; } = new() { Rate = 50, Cap = 10 };
        public Award Shots { get; set; } = new() { Rate = 5, Cap = 40 };
        public Award Hits { get; set; } = new() { Rate = 5, Cap = 30 };
        public Award FaceoffsWon { get; set; } = new() { Rate = 5, Cap = 30 };
        public Award TimeOnAttack { get; set; } = new() { Rate = 5, Cap = 20 };
        public Award PowerPlay { get; set; } = new() { Rate = 0, Cap = 0 };
        public Award Passes { get; set; } = new() { Rate = 1, Cap = 100 };
        public Award GoalsAgainst { get; set; } = new() { Rate = -25, Cap = 10 };
        public Award Penalties { get; set; } = new() { Rate = -5, Cap = 10 };
        public Award Icings { get; set; } = new() { Rate = -5, Cap = 5 };
        public Award Offsides { get; set; } = new() { Rate = -5, Cap = 5 };
        public int FanAppreciation { get; set; } = 100;
    }
}
