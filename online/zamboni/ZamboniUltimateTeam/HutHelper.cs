using System.Collections.Concurrent;
using NLog;
using Npgsql;
using ZamboniUltimateTeam.Structs;

namespace ZamboniUltimateTeam;

public static class HutHelper
{
    private static readonly Logger Logger = LogManager.GetCurrentClassLogger();

    // NHL Legacy keeps 6 stats per card: its card record copies STAT without a bound into
    // +56..+79, so the 10 that NHL 14 sent ran over the jersey numbers (JERS +80, JERO +81)
    // and every player in the owner's team wore 0.
    public const int StatSlots = 6;
    // And 4 strings (a coach's names; sub_82FAAC00).
    private const int StringSlots = 4;

    // A player card's training (TRNG) is its five category boosts (skater: skating, shooting,
    // hands, checking, defence; goalie: high, low, quickness, positioning, rebound control):
    // NHL Legacy adds TRNG[c] to the card's category c (its card record +768+c, capped at 99)
    // and RinkSide's team builder hook (online/client/hut/hut_boosts.cpp) adds it to that category's
    // ratings in a game. A training card adds its amount to its slot (-1: every slot).
    public const int TrainingSlots = 5;
    public const int MaxTraining = 40;

    public static List<int> Train(List<int>? training, int slot, int amount)
    {
        var boosts = Enumerable.Range(0, TrainingSlots).Select(i => training != null && i < training.Count ? training[i] : 0).ToList();
        for (var i = 0; i < TrainingSlots; ++i)
            if (slot < 0 || slot == i) boosts[i] = Math.Min(MaxTraining, boosts[i] + amount);
        return boosts;
    }

    // What a card, new or read, is sent with beyond its row: a coach's face, its jersey number, and every
    // stat and string. The game reads a list of cards into one record and writes only what it is sent
    // (sub_82FAAC00), so a card with fewer keeps those of the card before it: a jersey after a coach took his
    // STAT[0] as its jersey, one the team has not, and New Items hung for good (issues 541, 549).
    public static void Complete(ref CardData card)
    {
        HutCoach.Fill(ref card);
        // A jersey card's number is the jersey it is: its team's current home or away jersey
        // (the game's uniform id is team * 100 + it; online/client/hut/uniforms.cpp reads it).
        card.mJerseyNumber = card.mCardSubTypeId == CardSubType.CARDHOUSE_CARD_TYPE_CUSTOM_KIT
            ? (byte)UltimateTeam.UniformOf(card, away: card.mFormationId == 1)
            : UltimateTeam.JerseyOf(card.mCardDbId);
        card.mListStats = (card.mListStats ?? new List<int>()).Concat(new int[StatSlots]).Take(StatSlots).ToList();
        card.mListStrings = (card.mListStrings ?? new List<string>()).Concat(Enumerable.Repeat("", StringSlots)).Take(StringSlots).ToList();
    }

    // viewer: the club whose head coach the card is shown with, its owner's when null. A card another club may
    // get (a listing, an offer) is shown to each club as that club would have it: with its owner's coach its
    // boosts changed as it was sold.
    public static CardData ReadCardData(NpgsqlDataReader reader, long? viewer = null)
    {
        var cardData = new CardData
        {
            mAttributes = reader.GetFieldValue<byte[]>(reader.GetOrdinal("attributes")).ToList(),
            mCardStateId = (CardState)(byte)reader.GetInt16(reader.GetOrdinal("state_id")),
            mCardId = reader.GetInt64(reader.GetOrdinal("card_id")),
            mCardDbId = (uint)reader.GetInt32(reader.GetOrdinal("db_id")),
            mFormationId = (byte)reader.GetInt16(reader.GetOrdinal("formation_id")),
            mFREE = (byte)reader.GetInt16(reader.GetOrdinal("free")),
            mCareerRemaining = (byte)reader.GetInt16(reader.GetOrdinal("career_remaining")),
            mInjuryGames = (byte)reader.GetInt16(reader.GetOrdinal("injury_games")),
            mInjuryType = (byte)reader.GetInt16(reader.GetOrdinal("injury_type")),
            mMaxTrainingCardsCanApply = (byte)reader.GetInt16(reader.GetOrdinal("morale")),
            mNumberOfOwners = (byte)reader.GetInt16(reader.GetOrdinal("owners")),
            mPreferredPositionId = (byte)reader.GetInt16(reader.GetOrdinal("preferred_position_id")),
            mDiscardPrice = (short)reader.GetInt16(reader.GetOrdinal("discard_price")),
            mRareFlag = (byte)reader.GetInt16(reader.GetOrdinal("rare_flag")),
            mRating = (byte)reader.GetInt16(reader.GetOrdinal("rating")),
            mSalaryCap = reader.GetInt16(reader.GetOrdinal("salary_cap")),
            mListStats = reader.GetFieldValue<int[]>(reader.GetOrdinal("list_stats")).Take(StatSlots).ToList(),
            mCardSubTypeId = (CardSubType)reader.GetInt16(reader.GetOrdinal("sub_type")),
            mDateIssued = (uint)reader.GetInt64(reader.GetOrdinal("date_issued")),
            mTeamId = (uint)reader.GetInt32(reader.GetOrdinal("team_id")),
            mListTrainingCards = reader.GetFieldValue<int[]>(reader.GetOrdinal("list_training_cards")).ToList(),
            mUsesRemaining = (byte)reader.GetInt16(reader.GetOrdinal("uses_remaining"))
        };
        cardData.mGrade = Grade(cardData.mRating, cardData.mRareFlag);
        Complete(ref cardData);
        if (cardData.mDiscardPrice <= 0 || IsFreeCard(cardData)) cardData.mDiscardPrice = QuickSellPrice(cardData);
        HutCoach.AddTo(ref cardData, viewer ?? reader.GetInt64(reader.GetOrdinal("user_id")));
        return cardData;
    }

    // What quick selling a card pays (the game shows it, and sends it back with discardCard):
    // players by grade, bronze 30 / silver 60 / gold 120, double when rare; every other card
    // 15 (30 rare); trophies, jerseys and logos nothing (a club without a logo is given its
    // favourite team's again with its next pack: HutFavoriteTeam).
    public static short QuickSellPrice(CardData card)
    {
        if (IsFreeCard(card)) return 0;
        var rare = card.mRareFlag != 0 ? 2 : 1;
        if ((short)card.mCardSubTypeId <= (short)CardSubType.CARDHOUSE_CARD_TYPE_PLAYER_GK)
            return (short)(rare * Grade(card.mRating, card.mRareFlag) switch { 3 => 120, 2 => 60, _ => 30 });
        return (short)(15 * rare);
    }

    public static bool IsFreeCard(CardData card) =>
        CardHouseComponent.TrophyTypes.Contains(card.mCardSubTypeId) ||
        card.mCardSubTypeId is CardSubType.CARDHOUSE_CARD_TYPE_CUSTOM_KIT or CardSubType.CARDHOUSE_CARD_TYPE_CUSTOM_BADGE;

    // Gold from 80 (as the card set's rare cards), silver from 70, else bronze; items (no
    // rating) gold when rare.
    public static byte Grade(byte rating, byte rare) =>
        rating >= 80 || (rating == 0 && rare != 0) ? (byte)3 : rating >= 70 ? (byte)2 : (byte)1;

    // card: the listed card when the row already holds it.
    public static async Task<ISTradeInfo> ReadTrade(NpgsqlDataReader reader, long readerUserId, CardData? card = null)
    {
        YourBid yourBid = await HutTradeManager.DetermineMyBidState(reader.GetInt64(reader.GetOrdinal("trade_id")), readerUserId);
        CardData cardData = card ?? (await HutManager.GetAnyCard(reader.GetInt64(reader.GetOrdinal("card_id")), readerUserId)).Card;
        TradeState tradeState = (TradeState)reader.GetInt32(reader.GetOrdinal("trade_state"));
        int secondsLeft = tradeState == TradeState.CARDHOUSE_TRADESTATE_CLOSED || tradeState == TradeState.CARDHOUSE_TRADESTATE_EXPIRED ? 0 : reader.GetInt32(reader.GetOrdinal("expire_time"));
        return new ISTradeInfo
        {
            mBlazeUserId = reader.GetInt64(reader.GetOrdinal("user_id")),
            mCardData = cardData,
            mTradeId = reader.GetInt64(reader.GetOrdinal("trade_id")),
            mUserId = reader.GetInt64(reader.GetOrdinal("user_id")),
            mYourBidState = yourBid,
            mCardId = reader.GetInt64(reader.GetOrdinal("card_id")),
            mCardDbId = cardData.mCardDbId,
            mStartingPrice = reader.GetInt32(reader.GetOrdinal("starting_price")),
            mHighestBid = reader.GetInt32(reader.GetOrdinal("highest_bid")),
            mBuyOutPrice = reader.GetInt32(reader.GetOrdinal("buy_out_price")),
            mSellerName = reader.GetString(reader.GetOrdinal("seller_name")),
            mSellerId = reader.GetInt64(reader.GetOrdinal("user_id")),
            mTradeState = (TradeState)reader.GetInt32(reader.GetOrdinal("trade_state")),
            mSecondsLeft = secondsLeft,
            // mSellerEstDate = Why?,
            mInbox = (tradeState == TradeState.CARDHOUSE_TRADESTATE_CLOSED || tradeState == TradeState.CARDHOUSE_TRADESTATE_EXPIRED) && yourBid == YourBid.CARDHOUSE_YOURBID_HIGHEST ? (byte)1 : (byte)0,
            mGlow = (tradeState == TradeState.CARDHOUSE_TRADESTATE_CLOSED || tradeState == TradeState.CARDHOUSE_TRADESTATE_EXPIRED) && yourBid == YourBid.CARDHOUSE_YOURBID_HIGHEST ? (byte)1 : (byte)0,
            mIsWatched = await HutTradeManager.IsWatching(readerUserId, reader.GetInt64(reader.GetOrdinal("trade_id"))) ? (byte)1 : (byte)0,
            mOfferPendingCount = (int)await HutTradeManager.ActiveOffersCount(reader.GetInt64(reader.GetOrdinal("trade_id"))),
        };
    }

    private static List<int>? _cachedLeagueIds;
    public static async Task<List<int>> GetAllLeagueIds()
    {
        if (_cachedLeagueIds != null) return _cachedLeagueIds;

        var leagueIds = new List<int>();

        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        // The leagues My Collection counts (stickerBookStats2's year context): the game keeps those counts for
        // leagues 0-15 only, and one of the PWHL's league (16) zeroes every league's count.
        const string sql = "SELECT DISTINCT leagueid FROM fcc_leagues WHERE leagueid < 16 ORDER BY leagueid ASC";

        await using var cmd = new NpgsqlCommand(sql, conn);
        await using var reader = await cmd.ExecuteReaderAsync();

        while (await reader.ReadAsync())
        {
            leagueIds.Add(reader.GetInt32(0));
        }

        _cachedLeagueIds = leagueIds;
        return _cachedLeagueIds;
    }
    
    private static readonly ConcurrentDictionary<string, List<int>> CachedCardDbIds = new();
    public static async Task<List<int>> GetAllDistinctCardDbIds(string tableName)
    {
        if (CachedCardDbIds.TryGetValue(tableName, out var cached))
            return cached;

        var cardDbIds = new List<int>();

        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        var sql = "SELECT DISTINCT carddbid FROM " + tableName + " ORDER BY carddbid";

        await using var cmd = new NpgsqlCommand(sql, conn);
        await using var reader = await cmd.ExecuteReaderAsync();

        while (await reader.ReadAsync())
        {
            cardDbIds.Add(reader.GetInt32(0));
        }

        CachedCardDbIds[tableName] = cardDbIds;
        return cardDbIds;
    }

    public static async Task<ISOfferInfo> ReadOffer(NpgsqlDataReader reader, long readerUserId)
    {
        var cardDataList = await HutManager.GetCards(reader.GetFieldValue<long[]>(reader.GetOrdinal("card_ids")), null, viewer: readerUserId);

        return new ISOfferInfo
        {
            mCardList = reader.GetFieldValue<long[]>(reader.GetOrdinal("card_ids")).ToList(),
            mCardDataList = cardDataList,
            mCredits = reader.GetInt32(reader.GetOrdinal("credits")),
            mOfferId = reader.GetInt64(reader.GetOrdinal("offer_id")),
            mOfferState = (OfferState)reader.GetInt32(reader.GetOrdinal("offer_state")),
            mTradeId = reader.GetInt64(reader.GetOrdinal("trade_id")),
        };
    }

    public static async Task<bool> Deposit(long userId, int amount)
    {
        if (UltimateTeam.Sandbox) return true;
        if (amount <= 0)
        {
            Logger.Debug("Trying to deposit a negative amount! Balancing mistake in game end rewards?");
            return false;
        }

        if (!await HutManager.AddPucks(userId, amount)) return false;
        await HutManager.IncrementVersionInfo(userId, HutManager.VersionType.General);

        return true;
    }

    public enum Outcome
    {
        WIN,
        LOSS,
        OTL
    }

    // Club stats (hut_general_info.stats, GeneralInfo): 7 the date, 8 wins, 9 losses, 10 overtime
    // losses, 11 the hub's "Tournament Wins".
    public const int TournamentWinsStat = 11;

    public static async Task IncrementGeneralInfo(long userId, Outcome outcome)
    {
        var index = outcome switch
        {
            Outcome.WIN => 8,
            Outcome.LOSS => 9,
            Outcome.OTL => 10,
            _ => throw new ArgumentOutOfRangeException(nameof(outcome))
        };

        await HutManager.IncrementStat(userId, index);
        await HutManager.IncrementVersionInfo(userId, HutManager.VersionType.General);
    }

    public static short DetermineSalary(List<byte> attributes)
    {
        long sum = attributes[0] + attributes[1] + attributes[2] + attributes[3] + attributes[4];
        long cubed = sum * sum * sum;
        short result = (short)Math.Round(cubed / 500000.0);
        return (short)(result - 5);
    }
    
}