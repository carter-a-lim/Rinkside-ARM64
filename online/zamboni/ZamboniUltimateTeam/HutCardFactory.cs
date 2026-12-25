using Blaze3SDK;
using BlazeCommon;
using NLog;
using Npgsql;
using ZamboniUltimateTeam.Structs;

namespace ZamboniUltimateTeam;

public static class HutCardFactory
{
    
    public static async Task<CardData> CreateNonPlayerCard(long owner, uint dbId, CardSubType cardSubType, byte formationId = 0)
    {
        DeckType deckType = CardHouseComponent.TrophyTypes.Contains(cardSubType)
            ? DeckType.CARDHOUSE_DECK_STICKERBOOK
            : DeckType.CARDHOUSE_DECK_UNASSIGNED;
        return await CreateOrUpdateCard(await BuildNonPlayerCard(dbId, cardSubType, formationId), owner, deckType);
    }

    // A new card that is not a player, not saved yet.
    public static async Task<CardData> BuildNonPlayerCard(uint dbId, CardSubType cardSubType, byte formationId = 0)
    {
        CardState cardState = CardState.CARDHOUSE_CARDSTATE_FREE;
        var attributes = await ConsumableAttributes(dbId, cardSubType);
        var rare = (byte)(cardSubType == CardHouseComponent.ChangeTeam ? 1 : 0);
        var card = new CardData()
        {
            mAttributes = attributes,
            mCardStateId = cardState,
            mCardId = 0,
            mCardDbId = dbId,
            mFormationId = formationId,
            mFREE = 0,
            mCareerRemaining = 0,
            mInjuryGames = 0,
            mInjuryType = 0,
            mMaxTrainingCardsCanApply = 0,
            mNumberOfOwners = 0,
            mPreferredPositionId = (byte)cardSubType,
            mDiscardPrice = 0,
            mRareFlag = rare,
            mRating = 0,
            mGrade = HutHelper.Grade(0, rare),
            mSalaryCap = 0,
            mListStats = TrainingFaceStats(cardSubType, attributes),
            mCardSubTypeId = cardSubType,
            mDateIssued = UltimateTeam.TimeNowSeconds(),
            mTeamId = (uint)await UltimateDatabase.TeamIdFromDbId(dbId),
            mListTrainingCards = new List<int>(),
            mUsesRemaining = (byte)(CardHouseComponent.TrophyTypes.Contains(cardSubType) ? 1 : 0)
        };
        HutHelper.Complete(ref card);
        return card;
    }

    // A club's jerseys and logos stay in its collection: one sent to the trade pile comes back,
    // and one made active before the server fixed its state (the client asks for 60 for a
    // jersey) is freed, so it can be made active again. Run on each sign-in.
    public static async Task KeepKitsAndBadgesInCollection(long owner)
    {
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();
        // One up for trade (state 4) is left to its trade.
        await using var fix = new NpgsqlCommand(
            "UPDATE hut_cards SET deck_type = 7, state_id = CASE WHEN state_id IN (1, 100, 101, 102, 104) " +
            "THEN state_id ELSE 1 END WHERE user_id = @u AND sub_type IN (11, 13) AND state_id <> 4 " +
            "AND (deck_type <> 7 OR state_id NOT IN (1, 100, 101, 102, 104))", conn);
        fix.Parameters.AddWithValue("u", owner);
        await fix.ExecuteNonQueryAsync();
    }

    // A jersey or logo card in the owner's collection, in the given state.
    public static async Task<CardData> GiveKitOrBadge(long owner, uint dbId, CardSubType type, byte away, CardState state)
    {
        var card = new CardData
        {
            mAttributes = new List<byte>(), mCardStateId = state, mCardDbId = dbId,
            mFormationId = away, mPreferredPositionId = (byte)type, mGrade = 1, mListStats = new List<int>(),
            mCardSubTypeId = type, mDateIssued = UltimateTeam.TimeNowSeconds(),
            mTeamId = (uint)await UltimateDatabase.TeamIdFromDbId(dbId), mListTrainingCards = new List<int>()
        };
        return await CreateOrUpdateCard(card, owner, DeckType.CARDHOUSE_DECK_STICKERBOOK);
    }

    // A consumable shows its amount from its attributes (a contract's games for gold, silver
    // and bronze players, a training or healing card's points): every slot holds it.
    private static async Task<List<byte>> ConsumableAttributes(uint dbId, CardSubType subType)
    {
        int amount;
        if (subType is CardSubType.CARDHOUSE_CARD_TYPE_CONTRACT_PLAYER or CardSubType.CARDHOUSE_CARD_TYPE_CONTRACT_STAFF)
            amount = (await UltimateDatabase.GetContractCardByDbIdAsync(dbId)).Value;
        else if (CardHouseComponent.TrainingTypes.Contains(subType))
            amount = (await UltimateDatabase.GetTrainingCardByDbIdAsync(dbId)).Amount;
        else if (CardHouseComponent.HealingTypes.Contains(subType))
            amount = (await UltimateDatabase.GetHealingCardByDbIdAsync(dbId)).Amount;
        else
            return new List<byte>();
        return Enumerable.Repeat((byte)Math.Clamp(amount, 0, 255), 8).ToList();
    }

    // An attribute training card (sub types 51-62) and a health card (211-214) show "+N"
    // from STAT[3], not from their attributes: the game copies STAT[3] into the card's amount
    // (sub_82F98F10) and formats "+%d %s" from it (sub_82FE5670). Empty, every one read "+0".
    // UltimateTeamHost.FillConsumableAttributes fills the cards made before. A Change Team card
    // shows the team of that number.
    public const int TrainingFaceStat = 3;

    private static List<int> TrainingFaceStats(CardSubType subType, List<byte> attributes)
    {
        if (!((int)subType is >= 51 and <= 62 || subType == CardHouseComponent.ChangeTeam || CardHouseComponent.HealingTypes.Contains(subType)) ||
            attributes.Count == 0)
            return new List<int>();
        var stats = new List<int>(new int[HutHelper.StatSlots]);
        stats[TrainingFaceStat] = attributes[0];
        return stats;
    }

    public static async Task<CardData> CreatePlayerCard(long owner, uint dbId)
    {
        return await CreateOrUpdateCard(await BuildPlayerCard(dbId), owner, DeckType.CARDHOUSE_DECK_UNASSIGNED);
    }

    // A new player card, not saved yet.
    public static async Task<CardData> BuildPlayerCard(uint dbId)
    {
        var staticCardData = await UltimateDatabase.GetPlayerCardDataByDbId(dbId);
        if (!staticCardData.HasValue) throw new Exception($"No player card {dbId}");
        var card = staticCardData.Value;
        HutHelper.Complete(ref card);
        return card;
    }

    // Saves a card (a new one when its id is 0), on its own connection or in the caller's
    // transaction. A card that exists is only ever changed for its owner and only while it is not
    // up for trade (state 4, ONLINESWAP: HutTradeManager alone changes those); anything else, or a
    // card that is gone, fails the request rather than give the card to the caller or bring it back.
    public static async Task<CardData> CreateOrUpdateCard(CardData cardData, long ownerUserId, DeckType? deckType = null,
        NpgsqlConnection? conn = null, NpgsqlTransaction? tx = null)
    {
        await using var own = conn == null ? new NpgsqlConnection(UltimateDatabase.ConnectionString) : null;
        if (own != null)
        {
            await own.OpenAsync();
            conn = own;
        }

        bool updateDeck = deckType.HasValue;

        string sql = cardData.mCardId == 0
            ? $@"
        INSERT INTO hut_cards (
            user_id, attributes, state_id, db_id, formation_id,
            free, career_remaining, injury_games, injury_type,
            morale, owners, preferred_position_id, discard_price,
            rare_flag, rating, salary_cap,
            list_stats, sub_type, date_issued,
            team_id, list_training_cards, uses_remaining
            {(updateDeck ? ", deck_type" : "")}
        )
        VALUES (
            @user_id, @attributes, @state_id, @db_id, @formation_id,
            @free, @career_remaining, @injury_games, @injury_type,
            @morale, @owners, @preferred_position_id, @discard_price,
            @rare_flag, @rating, @salary_cap,
            @list_stats, @sub_type, @date_issued, @team_id, @list_training_cards,
            @uses_remaining
            {(updateDeck ? ", @deck_type" : "")}
        )
        RETURNING card_id;"
            : $@"
        UPDATE hut_cards SET
            attributes = @attributes,
            state_id = @state_id,
            db_id = @db_id,
            formation_id = @formation_id,
            free = @free,
            career_remaining = @career_remaining,
            injury_games = @injury_games,
            injury_type = @injury_type,
            morale = @morale,
            owners = @owners,
            preferred_position_id = @preferred_position_id,
            discard_price = @discard_price,
            rare_flag = @rare_flag,
            rating = @rating,
            salary_cap = @salary_cap,
            list_stats = @list_stats,
            sub_type = @sub_type,
            team_id = @team_id,
            uses_remaining = @uses_remaining
            {(updateDeck ? ", deck_type = @deck_type" : "")}
        WHERE card_id = @card_id AND user_id = @user_id AND state_id <> 4
        RETURNING card_id;";

        await using var cmd = new NpgsqlCommand(sql, conn, tx);

        if (cardData.mCardId != 0) cmd.Parameters.AddWithValue("card_id", cardData.mCardId);

        cmd.Parameters.AddWithValue("user_id", ownerUserId);
        cmd.Parameters.AddWithValue("attributes", cardData.mAttributes.Select(b => (short)b).ToArray());
        cmd.Parameters.AddWithValue("state_id", (int)cardData.mCardStateId);
        cmd.Parameters.AddWithValue("db_id", (long)cardData.mCardDbId);
        cmd.Parameters.AddWithValue("formation_id", (int)cardData.mFormationId);
        cmd.Parameters.AddWithValue("free", (int)cardData.mFREE);
        cmd.Parameters.AddWithValue("career_remaining", (int)cardData.mCareerRemaining);
        cmd.Parameters.AddWithValue("injury_games", (short)cardData.mInjuryGames);
        cmd.Parameters.AddWithValue("injury_type", (short)cardData.mInjuryType);
        cmd.Parameters.AddWithValue("morale", (short)cardData.mMaxTrainingCardsCanApply);
        cmd.Parameters.AddWithValue("owners", (short)cardData.mNumberOfOwners);
        cmd.Parameters.AddWithValue("preferred_position_id", (int)cardData.mPreferredPositionId);
        cmd.Parameters.AddWithValue("discard_price", (int)cardData.mDiscardPrice);
        cmd.Parameters.AddWithValue("rare_flag", (int)cardData.mRareFlag);
        cmd.Parameters.AddWithValue("rating", (int)cardData.mRating);
        cmd.Parameters.AddWithValue("salary_cap", (int)cardData.mSalaryCap);
        cmd.Parameters.AddWithValue("list_stats", cardData.mListStats.ToArray());
        // A card's training is saved by itself (HutManager.SetTraining): only a new card gets its list here.
        if (cardData.mCardId == 0) cmd.Parameters.AddWithValue("list_training_cards", cardData.mListTrainingCards.ToArray());
        cmd.Parameters.AddWithValue("sub_type", (int)cardData.mCardSubTypeId);
        if (cardData.mCardId == 0) cmd.Parameters.AddWithValue("date_issued", (long)UltimateTeam.TimeNowSeconds());
        cmd.Parameters.AddWithValue("team_id", (int)cardData.mTeamId);
        cmd.Parameters.AddWithValue("uses_remaining", (int)cardData.mUsesRemaining);
        if (updateDeck)
        {
            cmd.Parameters.AddWithValue("deck_type", (int)deckType.Value);
        }

        cardData.mCardId = await cmd.ExecuteScalarAsync() as long?
                           ?? throw new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_UNKNOWN);

        return cardData;
    }
}