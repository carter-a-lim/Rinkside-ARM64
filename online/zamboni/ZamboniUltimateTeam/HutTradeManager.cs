using System.Text;
using Blaze3SDK;
using BlazeCommon;
using NLog;
using Npgsql;
using ZamboniUltimateTeam.Requests;
using ZamboniUltimateTeam.Responses;
using ZamboniUltimateTeam.Structs;

namespace ZamboniUltimateTeam;

// Every change to a trade runs in one transaction that first locks the trade's row (FOR UPDATE, or
// the UPDATE of its state): an offer, a decision or a settlement is all done or not at all, and two
// of them on one trade (from either Blaze slot) take turns. Cards up for trade are in state 4
// (ONLINESWAP): only this class changes them (HutCardFactory and HutManager refuse to).
public static class HutTradeManager
{
    private static readonly Logger Logger = LogManager.GetCurrentClassLogger();
    private const int MaxSearchPage = 100;

    // The nationalities the Search screen names (fcc_playercards.nation); the rest are its Rest of the World.
    private const string Nations = "0, 14, 67, 68, 69, 76, 78, 82, 85, 95, 97";
    private const int RestOfTheWorld = 999;

    // A quality (the Search screen's Item Level) is 1 bronze, 2 silver, 3 gold; the categories it offers are from 8.
    // Player and staff searches send them in CAT and LEV; training, healing, contracts and team information the
    // other way round.
    private static (CardSubTypeSearchParameter Category, int Quality) CategoryAndQuality(ISSearchRequest request)
    {
        var (cat, lev) = ((int)request.mCategory, request.mLevel);
        if (cat is >= 1 and <= 3 || lev > 3) (cat, lev) = (lev, cat);
        return ((CardSubTypeSearchParameter)cat, lev);
    }

    public static async Task<ISSearchResponse> SearchTradesAsync(ISSearchRequest request, long searcherUserId)
    {
        List<ISTradeInfo> results = new List<ISTradeInfo>();
        int totalCount = 0;
        
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        await CleanAndExecuteExpired();

        var sql = new StringBuilder(@"
            SELECT t.*, 
                   c.*, 
                   COUNT(*) OVER() as total_matches,
                   GREATEST(0, (t.created_at_seconds + t.duration_seconds) - EXTRACT(EPOCH FROM NOW()))::INT AS expire_time
            FROM hut_trade_info t
            INNER JOIN hut_cards c ON t.card_id = c.card_id
            LEFT JOIN fcc_leagues l ON c.team_id = l.teamid
            WHERE 1=1");

        switch (request.mCardType)
        {
            case CardSearchTypeParameter.SEARCH_PLAYERS: sql.Append(" AND sub_type = ANY(@playerTypes)"); break;
            case CardSearchTypeParameter.SEARCH_HEAD_COACH: sql.Append(" AND sub_type = " + (int)CardSubType.CARDHOUSE_CARD_TYPE_STAFF_HEADCOACH); break;
            case CardSearchTypeParameter.SEARCH_TEAM_INFORMATION: sql.Append(" AND sub_type = ANY(@teamInformationTypes)"); break;
            case CardSearchTypeParameter.SEARCH_TRAINING: sql.Append(" AND sub_type = ANY(@trainingTypes)"); break;
            case CardSearchTypeParameter.SEARCH_CONTRACTS: sql.Append(" AND sub_type = " + (int)CardSubType.CARDHOUSE_CARD_TYPE_CONTRACT_PLAYER); break;
            case CardSearchTypeParameter.SEARCH_ARENAS: sql.Append(" AND sub_type = " + (int)CardSubType.CARDHOUSE_CARD_TYPE_CUSTOM_STADIUM); break;
            case CardSearchTypeParameter.SEARCH_HEALING: sql.Append(" AND sub_type = ANY(@healingTypes)"); break;
            case CardSearchTypeParameter.SEARCH_GOLDEN_TICKETS: sql.Append(" AND false"); break; // there are none here
            case CardSearchTypeParameter.ANY: break;
            default: throw new NotImplementedException();
        }

        // Formation and field zone (NHL 12's search) are not searched on, nor is the player type (STYL): no card
        // data here has it.
        var (category, quality) = CategoryAndQuality(request);

        if (category >= (CardSubTypeSearchParameter)1)
        {
            switch (category)
            {
                case CardSubTypeSearchParameter.SEARCH_HEAD_COACH: sql.Append(" AND sub_type = " + (int)CardSubType.CARDHOUSE_CARD_TYPE_STAFF_HEADCOACH); break;
                case CardSubTypeSearchParameter.SEARCH_TEAM_INFORMATION_LOGOS: sql.Append(" AND sub_type = " + (int)CardSubType.CARDHOUSE_CARD_TYPE_CUSTOM_BADGE); break;
                case CardSubTypeSearchParameter.SEARCH_TEAM_INFORMATION_JERSEYS: sql.Append(" AND sub_type = " + (int)CardSubType.CARDHOUSE_CARD_TYPE_CUSTOM_KIT); break;
                case CardSubTypeSearchParameter.SEARCH_TRAINING_PLAYER: sql.Append(" AND sub_type = ANY(@trainingPlayerTypes)"); break;
                case CardSubTypeSearchParameter.SEARCH_TRAINING_GOALIE: sql.Append(" AND sub_type = ANY(@trainingGoalieTypes)"); break;
                case CardSubTypeSearchParameter.SEARCH_TRAINING_POSITION: sql.Append(" AND sub_type = ANY(@trainingPositionTypes)"); break;
                // The game's search offers captaincy and duration items too; there are none here.
                case CardSubTypeSearchParameter.SEARCH_TRAINING_CAPTAINCY: sql.Append(" AND sub_type IN (79, 80)"); break;
                case CardSubTypeSearchParameter.SEARCH_TRAINING_CHANGE_TEAM: sql.Append(" AND sub_type = " + (int)CardHouseComponent.ChangeTeam); break;
                case CardSubTypeSearchParameter.SEARCH_TRAINING_DURATION: sql.Append(" AND sub_type = 82"); break;
                case CardSubTypeSearchParameter.SEARCH_HEALING_ANY_INJURY: sql.Append(" AND sub_type = " + (int)CardSubType.CARDHOUSE_CARD_TYPE_HEALING_HEALTH_ALL); break;
                case CardSubTypeSearchParameter.SEARCH_HEALING_TORSO: sql.Append(" AND sub_type = " + (int)CardSubType.CARDHOUSE_CARD_TYPE_HEALING_HEALTH_TORSO); break;
                case CardSubTypeSearchParameter.SEARCH_HEALING_ARMS: sql.Append(" AND sub_type = " + (int)CardSubType.CARDHOUSE_CARD_TYPE_HEALING_HEALTH_ARMS); break;
                case CardSubTypeSearchParameter.SEARCH_HEALING_LEGS: sql.Append(" AND sub_type = " + (int)CardSubType.CARDHOUSE_CARD_TYPE_HEALING_HEALTH_LEGS); break;
                default: throw new NotImplementedException();
            }
        }

        // The quality each card is drawn with: HutHelper.Grade.
        if (quality >= 1) sql.Append(" AND (CASE WHEN c.rating >= 80 OR (c.rating = 0 AND c.rare_flag <> 0) THEN 3 WHEN c.rating >= 70 THEN 2 ELSE 1 END) = " + quality);
        if (request.mNation == RestOfTheWorld) sql.Append($" AND c.db_id IN (SELECT carddbid FROM fcc_playercards WHERE nation NOT IN ({Nations}))");
        else if (request.mNation >= 0) sql.Append(" AND c.db_id IN (SELECT carddbid FROM fcc_playercards WHERE nation = " + request.mNation + ")");

        switch (request.mSpecialPlayerTypeParameter)
        {
            case SpecialPlayerTypeParameter.STARS_OF_THE_WEEK_PLAYER: sql.Append(" AND (db_id >> 28) & 7 = 1"); break; // the Legacy cards
            case SpecialPlayerTypeParameter.LEGENDS_PLAYER:  sql.Append(" AND (db_id >> 28) & 7 = 2"); break;
        }
        
        // Retired = a player out of career games; other cards never retire.
        if (request.mIncludeRetired == 0) sql.Append(" AND (c.sub_type > 5 OR (c.career_remaining - c.list_stats[1]) > 0)");
        if (request.mLeagueId >= 0) sql.Append(" AND l.leagueid = @league_id");
        if (request.mPosition >= 0) sql.Append(" AND c.sub_type = " + request.mPosition);
        if (request.mTeamId >= 0) sql.Append(" AND c.team_id = " + request.mTeamId);

        sql.Append(request.mNonActive == 0 ? " AND t.trade_state = 1" : " AND t.trade_state != 3");

        sql.Append(request.mMyTrades == 0 ? " AND t.user_id != @userId" : " AND t.user_id = @userId");

        if (request.mMinCredits > 0) sql.Append(" AND (CASE WHEN t.highest_bid > 0 THEN t.highest_bid ELSE t.starting_price END) >= @minCredits");
        if (request.mMaxCredits > 0) sql.Append(" AND (CASE WHEN t.highest_bid > 0 THEN t.highest_bid ELSE t.starting_price END) <= @maxCredits");
        if (request.mMinBuyPrice > 0) sql.Append(" AND t.buy_out_price >= @minBuy");
        if (request.mMaxBuyPrice > 0) sql.Append(" AND t.buy_out_price <= @maxBuy AND t.buy_out_price > 0");
        
        // The trade's id too: listings that end in the same second keep their order from page to page.
        sql.Append(" ORDER BY expire_time ASC, t.trade_id ASC");
        // A page at most: each listing costs a few lookups (ReadTrade).
        sql.Append(" LIMIT " + (request.mNumRetrieve is > 0 and <= MaxSearchPage ? request.mNumRetrieve : MaxSearchPage));
        if (request.mStart > 0) sql.Append(" OFFSET " + request.mStart);

        await using var cmd = new NpgsqlCommand(sql.ToString(), conn);

        cmd.Parameters.AddWithValue("userId", searcherUserId);
        if (request.mMaxBuyPrice > 0) cmd.Parameters.AddWithValue("maxBuy", request.mMaxBuyPrice);
        if (request.mMinCredits > 0) cmd.Parameters.AddWithValue("minCredits", request.mMinCredits);
        if (request.mMaxCredits > 0) cmd.Parameters.AddWithValue("maxCredits", request.mMaxCredits);
        if (request.mMinBuyPrice > 0) cmd.Parameters.AddWithValue("minBuy", request.mMinBuyPrice);
        if (request.mLeagueId >= 0) cmd.Parameters.AddWithValue("league_id", request.mLeagueId);

        if (request.mCardType == CardSearchTypeParameter.SEARCH_PLAYERS) cmd.Parameters.AddWithValue("playerTypes", CardHouseComponent.PlayerTypes.Select(x => (int)x).ToArray());
        if (request.mCardType == CardSearchTypeParameter.SEARCH_TEAM_INFORMATION) cmd.Parameters.AddWithValue("teamInformationTypes", CardHouseComponent.TeamInformationTypes.Select(x => (int)x).ToArray());
        if (request.mCardType == CardSearchTypeParameter.SEARCH_TRAINING) cmd.Parameters.AddWithValue("trainingTypes", CardHouseComponent.TrainingTypes.Select(x => (int)x).ToArray());
        if (request.mCardType == CardSearchTypeParameter.SEARCH_HEALING) cmd.Parameters.AddWithValue("healingTypes", CardHouseComponent.HealingTypes.Select(x => (int)x).ToArray());

        if (category == CardSubTypeSearchParameter.SEARCH_TRAINING_PLAYER) cmd.Parameters.AddWithValue("trainingPlayerTypes", CardHouseComponent.TrainingPlayerTypes.Select(x => (int)x).ToArray());
        if (category == CardSubTypeSearchParameter.SEARCH_TRAINING_GOALIE) cmd.Parameters.AddWithValue("trainingGoalieTypes", CardHouseComponent.TrainingGoalieTypes.Select(x => (int)x).ToArray());
        if (category == CardSubTypeSearchParameter.SEARCH_TRAINING_POSITION) cmd.Parameters.AddWithValue("trainingPositionTypes", CardHouseComponent.TrainingPositionTypes.Select(x => (int)x).ToArray());


        await using var reader = await cmd.ExecuteReaderAsync();

        while (await reader.ReadAsync())
        {
            if (totalCount == 0) totalCount = Convert.ToInt32(reader["total_matches"]);
            // The card is in the row (c.*); its card_id and user_id columns come after the trade's.
            results.Add(await HutHelper.ReadTrade(reader, searcherUserId, HutHelper.ReadCardData(reader, searcherUserId)));
        }

        return new ISSearchResponse
        {
            mSearchResults = results,
            mTotalCount = totalCount
        };
    }

    public static async Task<(ISViewTradeResponse Response, BlazeRpcException? Exception)> ViewTradeAsync(ISViewTradeRequest request, long userId)
    {
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        await CleanAndExecuteExpired();

        if (request.mRemove is > 1 or < 0) throw new NotImplementedException();
        if (request.mRemove == 1)
        {
            await HardDeleteTrade(request.mTradeId, userId);
            return (new ISViewTradeResponse(), null);
        }
        
        var sql = @"
        SELECT *, 
               GREATEST(0, (created_at_seconds + duration_seconds) - EXTRACT(EPOCH FROM NOW()))::INT AS expire_time
        FROM hut_trade_info
        WHERE trade_id = @tid;";

        await using var cmd = new NpgsqlCommand(sql, conn);
        cmd.Parameters.AddWithValue("tid", request.mTradeId);

        await using var reader = await cmd.ExecuteReaderAsync();

        if (await reader.ReadAsync())
        {
            var result = await HutHelper.ReadTrade(reader, userId);

            var general = await HutManager.GetGeneralInfo(userId);
            return (new ISViewTradeResponse
            {
                mCredits = general.Value.mCredits,
                mISTradeInfo = result
            }, null);
        }

        return (new ISViewTradeResponse(), null);
    }

    // Settles the auctions that have run out, each on its own (no timer: searches and views run it).
    public static async Task CleanAndExecuteExpired()
    {
        var expired = new List<long>();
        await using (var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString))
        {
            await conn.OpenAsync();
            await using var cmd = new NpgsqlCommand(
                "SELECT trade_id FROM hut_trade_info WHERE trade_state = 1 " +
                "AND (created_at_seconds + duration_seconds) < EXTRACT(EPOCH FROM NOW())", conn);
            await using var reader = await cmd.ExecuteReaderAsync();
            while (await reader.ReadAsync()) expired.Add(reader.GetInt64(0));
        }

        foreach (var tradeId in expired)
        {
            try
            {
                await SettleExpired(tradeId);
            }
            catch (Exception e)
            {
                // Its transaction rolled back: the trade is still active and the next sweep retries it.
                Logger.Error(e, $"HUT: settling trade {tradeId} failed");
            }
        }
    }

    // Sold to the highest bid when it reached the starting price; otherwise expired: the card back
    // to the seller. Every other offer is refunded.
    private static async Task SettleExpired(long tradeId)
    {
        var bumps = new List<(long, HutManager.VersionType)>();
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();
        await using var tx = await conn.BeginTransactionAsync();

        long sellerId, cardId;
        int highestBid, startingPrice;
        await using (var cmd = new NpgsqlCommand(
                         "SELECT user_id, card_id, highest_bid, starting_price FROM hut_trade_info " +
                         "WHERE trade_id = @t AND trade_state = 1 " +
                         "AND (created_at_seconds + duration_seconds) < EXTRACT(EPOCH FROM NOW()) FOR UPDATE", conn, tx))
        {
            cmd.Parameters.AddWithValue("t", tradeId);
            await using var reader = await cmd.ExecuteReaderAsync();
            if (!await reader.ReadAsync()) return; // settled meanwhile, or a late bid extended it
            sellerId = reader.GetInt64(0);
            cardId = reader.GetInt64(1);
            highestBid = reader.GetInt32(2);
            startingPrice = reader.GetInt32(3);
        }

        long? winner = null;
        if (highestBid > 0 && highestBid >= startingPrice)
        {
            await using var cmd = new NpgsqlCommand(
                "SELECT offer_id FROM hut_offer_info WHERE trade_id = @t AND credits = @bid AND offer_state = 7 LIMIT 1", conn, tx);
            cmd.Parameters.AddWithValue("t", tradeId);
            cmd.Parameters.AddWithValue("bid", highestBid);
            winner = await cmd.ExecuteScalarAsync() as long?;
        }

        await SetTradeState(tradeId, winner.HasValue ? TradeState.CARDHOUSE_TRADESTATE_CLOSED : TradeState.CARDHOUSE_TRADESTATE_EXPIRED, conn, tx);
        if (winner.HasValue)
        {
            await SetOfferState(winner.Value, OfferState.CARDHOUSE_OFFERSTATE_ACCEPTED, conn, tx);
            await RefundLosers(tradeId, OfferState.CARDHOUSE_OFFERSTATE_REJECTED, true, winner.Value, conn, tx, bumps);
            await ExecuteTrade(tradeId, winner.Value, conn, tx, bumps);
        }
        else
        {
            await FreeCard(cardId, sellerId, conn, tx);
            bumps.Add((sellerId, HutManager.VersionType.Escrow));
            await RefundLosers(tradeId, OfferState.CARDHOUSE_OFFERSTATE_REJECTED, true, 0, conn, tx, bumps);
        }

        await tx.CommitAsync();
        await BumpVersions(bumps);
    }

    private static async Task SetTradeState(long tradeId, TradeState state, NpgsqlConnection conn, NpgsqlTransaction tx)
    {
        await using var cmd = new NpgsqlCommand("UPDATE hut_trade_info SET trade_state = @s WHERE trade_id = @t", conn, tx);
        cmd.Parameters.AddWithValue("s", (int)state);
        cmd.Parameters.AddWithValue("t", tradeId);
        await cmd.ExecuteNonQueryAsync();
    }

    private static async Task SetOfferState(long offerId, OfferState state, NpgsqlConnection conn, NpgsqlTransaction tx)
    {
        await using var cmd = new NpgsqlCommand("UPDATE hut_offer_info SET offer_state = @s WHERE offer_id = @o", conn, tx);
        cmd.Parameters.AddWithValue("s", (int)state);
        cmd.Parameters.AddWithValue("o", offerId);
        await cmd.ExecuteNonQueryAsync();
    }

    // Puts one of the user's cards up for trade (state 4): false when it is not theirs or already up.
    private static async Task<bool> LockCard(long cardId, long userId, NpgsqlConnection conn, NpgsqlTransaction tx)
    {
        await using var cmd = new NpgsqlCommand(
            "UPDATE hut_cards SET state_id = 4 WHERE card_id = @c AND user_id = @u AND state_id <> 4", conn, tx);
        cmd.Parameters.AddWithValue("c", cardId);
        cmd.Parameters.AddWithValue("u", userId);
        return await cmd.ExecuteNonQueryAsync() == 1;
    }

    // A card up for trade back to its owner, free.
    private static async Task FreeCard(long cardId, long userId, NpgsqlConnection conn, NpgsqlTransaction tx)
    {
        await using var cmd = new NpgsqlCommand(
            "UPDATE hut_cards SET state_id = 1 WHERE card_id = @c AND user_id = @u AND state_id = 4", conn, tx);
        cmd.Parameters.AddWithValue("c", cardId);
        cmd.Parameters.AddWithValue("u", userId);
        await cmd.ExecuteNonQueryAsync();
    }

    // A card up for trade to its new owner's unassigned items, free, one more owner. Throws (so the
    // whole settlement rolls back) when the old owner no longer has it up for trade.
    private static async Task MoveCard(long cardId, long fromUserId, long toUserId, NpgsqlConnection conn, NpgsqlTransaction tx)
    {
        await using var cmd = new NpgsqlCommand(
            "UPDATE hut_cards SET user_id = @to, state_id = 1, owners = owners + 1, deck_type = @deck " +
            "WHERE card_id = @c AND user_id = @from AND state_id = 4", conn, tx);
        cmd.Parameters.AddWithValue("c", cardId);
        cmd.Parameters.AddWithValue("from", fromUserId);
        cmd.Parameters.AddWithValue("to", toUserId);
        cmd.Parameters.AddWithValue("deck", (int)DeckType.CARDHOUSE_DECK_UNASSIGNED);
        if (await cmd.ExecuteNonQueryAsync() != 1)
            throw new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_TRADE_MISMATCH);
    }

    // Coins in the trade's transaction (none move in the sandbox): false when a withdrawal is more
    // than the club has, or the club has no record.
    private static async Task<bool> AddCoins(long userId, int delta, NpgsqlConnection conn, NpgsqlTransaction tx,
        List<(long, HutManager.VersionType)> bumps)
    {
        if (UltimateTeam.Sandbox || delta == 0) return true;
        if (!await HutManager.AddPucks(userId, delta, conn, tx)) return false;
        bumps.Add((userId, HutManager.VersionType.General));
        return true;
    }

    // After the commit: the client reloads the decks and credits these name.
    private static async Task BumpVersions(List<(long User, HutManager.VersionType Type)> bumps)
    {
        foreach (var bump in bumps.Distinct())
            await HutManager.IncrementVersionInfo(bump.User, bump.Type);
    }

    // The most coins a card may be listed, bid or offered for: a ceiling by rating (rares half
    // again), so a junk card cannot carry a second account's coins across. It sits above what packs
    // make such a card worth: a real sale is never refused. Selling cheap is the seller's business.
    public static int PriceCeiling(CardData card)
    {
        var player = (short)card.mCardSubTypeId <= (short)CardSubType.CARDHOUSE_CARD_TYPE_PLAYER_GK;
        // A Change Team card is the rarest item, and a club wants one team's.
        var high = card.mCardSubTypeId == CardHouseComponent.ChangeTeam ? 25_000 : !player ? 5_000 : card.mRating switch
        {
            <= 69 => 1_500, <= 74 => 3_000, <= 79 => 7_500, <= 84 => 25_000, <= 89 => 60_000, _ => 150_000
        };
        if (card.mRareFlag != 0) high = high * 3 / 2;
        return Math.Max(high, (int)HutHelper.QuickSellPrice(card));
    }

    public static async Task<long> InsertTrade(ISStartRequest request, long userId, string sellerName)
    {
        var listed = await HutManager.GetCards(new[] { request.mCardId }, userId);
        if (listed.Count == 0) throw new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_UNKNOWN);
        if (request.mReserve < 0 || request.mCredits < 0 || (request.mCredits > 0 && request.mCredits < request.mReserve))
            throw new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_TRADE_MISMATCH);
        // A price over the card's ceiling is listed at the ceiling (the Trade Pile shows it): the
        // game's only word for a refusal is "There was a server error".
        var high = PriceCeiling(listed[0]);
        var start = Math.Min(request.mReserve, high);
        var buyOut = Math.Min(request.mCredits, high);

        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();
        await using var tx = await conn.BeginTransactionAsync();

        // The card goes up for trade with its listing, or neither happens (it must be the
        // seller's and not already listed or offered).
        if (!await LockCard(request.mCardId, userId, conn, tx))
            throw new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_UNKNOWN);

        const string sql = @"
            INSERT INTO hut_trade_info (
                user_id, card_id, starting_price, seller_name,
                buy_out_price, trade_state, duration_seconds, created_at_seconds
            ) VALUES (
                @user_id, @card_id, @starting_price, @seller_name,
                @buy_out_price, @trade_state, @duration_seconds, @created_at_seconds
            ) RETURNING trade_id;";

        await using var cmd = new NpgsqlCommand(sql, conn, tx);

        cmd.Parameters.AddWithValue("user_id", userId);
        cmd.Parameters.AddWithValue("card_id", request.mCardId);
        cmd.Parameters.AddWithValue("starting_price", start);
        cmd.Parameters.AddWithValue("seller_name", sellerName);

        cmd.Parameters.AddWithValue("buy_out_price", buyOut);
        cmd.Parameters.AddWithValue("trade_state", (int)TradeState.CARDHOUSE_TRADESTATE_ACTIVE);
        cmd.Parameters.AddWithValue("duration_seconds", request.mPeriod);
        // cmd.Parameters.AddWithValue("duration_seconds", 20);
        cmd.Parameters.AddWithValue("created_at_seconds", (long)UltimateTeam.TimeNowSeconds());

        var tradeId = (long)(await cmd.ExecuteScalarAsync())!;
        await tx.CommitAsync();
        await HutManager.IncrementVersionInfo(userId, HutManager.VersionType.Escrow);

        return tradeId;
    }

    // A bid or a card offer: the offer, its cards put up for trade, its coins taken and, for a bid,
    // the new high bid (and a buy-out's settlement) in one transaction. Each refusal has its own code: the game shows
    // that code's text (tools/content/roster_default.py HUT_TRADE_ERRORS).
    public static async Task<(long OfferId, BlazeRpcException? Exception)> InsertOffer(ISOfferTradeRequest request, long userId)
    {
        bool containsCards = request.mCardList != null && request.mCardList.Count > 0;
        if (request.mCredits < 0) return (0, new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_TRADE_MISMATCH));

        var bumps = new List<(long, HutManager.VersionType)>();
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();
        await using var tx = await conn.BeginTransactionAsync();

        long seller, listedCard;
        int listedPrice;
        await using (var lockCmd = new NpgsqlCommand(
                         "SELECT user_id, card_id, GREATEST(starting_price, buy_out_price, 0) FROM hut_trade_info WHERE trade_id = @t AND trade_state = 1 " +
                         "AND created_at_seconds + duration_seconds > EXTRACT(EPOCH FROM NOW()) FOR UPDATE", conn, tx))
        {
            lockCmd.Parameters.AddWithValue("t", request.mTradeId);
            await using var r = await lockCmd.ExecuteReaderAsync();
            // Bought, ended, or its time ran out and nobody's search has settled it yet.
            if (!await r.ReadAsync())
                return (0, new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_TRADE_CLOSED));
            (seller, listedCard, listedPrice) = (r.GetInt64(0), r.GetInt64(1), r.GetInt32(2));
        }

        // Not one's own listing; no more coins than the card can be listed for
        // (coins moved between two accounts of one player).
        if (seller == userId) return (0, new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_TRADE_YOUR_CARD));
        // The listing's own prices were held to the ceiling when it went up: a new card set that rates
        // the player lower since must not make its Buy Now an error until it runs out.
        var listedCards = await HutManager.GetCards(new[] { listedCard }, seller);
        var ceiling = Math.Max(listedPrice, listedCards.Count > 0 ? PriceCeiling(listedCards[0]) : 0);
        if (request.mCredits > ceiling)
        {
            Logger.Warn($"HUT: {userId} offer of {request.mCredits} on trade {request.mTradeId} refused (seller {seller}, ceiling {ceiling})");
            return (0, new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_CARD_MISMATCH));
        }
        // A bid must beat the bids standing (state 7); refused and refunded offers do not count.
        const string sql = @"
            INSERT INTO hut_offer_info (
                trade_id, user_id, offer_state, credits,
                card_ids, created_at_seconds
            )
            SELECT @trade_id, @user_id, @offer_state, @credits, @card_ids, @created_at_seconds
            WHERE @has_cards = TRUE
                OR NOT EXISTS (
                    SELECT 1 FROM hut_offer_info
                    WHERE trade_id = @trade_id AND offer_state = 7 AND credits >= @credits
                )
            RETURNING offer_id;";

        await using var cmd = new NpgsqlCommand(sql, conn, tx);
        cmd.Parameters.AddWithValue("trade_id", request.mTradeId);
        cmd.Parameters.AddWithValue("user_id", userId);
        cmd.Parameters.AddWithValue("offer_state", containsCards ? (int)OfferState.CARDHOUSE_OFFERSTATE_ACTIVE : (int)OfferState.CARDHOUSE_OFFERSTATE_WINNINGBID);
        cmd.Parameters.AddWithValue("credits", request.mCredits);
        cmd.Parameters.AddWithValue("has_cards", containsCards);
        var cards = containsCards ? request.mCardList!.ToArray() : Array.Empty<long>();
        cmd.Parameters.AddWithValue("card_ids", cards);
        cmd.Parameters.AddWithValue("created_at_seconds", (long)UltimateTeam.TimeNowSeconds());

        if (await cmd.ExecuteScalarAsync() is not long offerId)
            return (0, new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_TRADE_MISMATCH));

        foreach (var offeredCardId in cards)
        {
            if (!await LockCard(offeredCardId, userId, conn, tx))
                return (0, new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_TRADE_CARD_ALREADY_TRADED));
        }
        if (containsCards) bumps.Add((userId, HutManager.VersionType.Escrow));

        // The buyer's own standing bid comes back first: its coins are part of what he can pay.
        if (!containsCards)
        {
            var own = new List<int>();
            await using (var ownCmd = new NpgsqlCommand(
                             "UPDATE hut_offer_info SET offer_state = 5 WHERE trade_id = @t AND user_id = @u AND offer_id <> @o AND offer_state = 7 RETURNING credits",
                             conn, tx))
            {
                ownCmd.Parameters.AddWithValue("t", request.mTradeId);
                ownCmd.Parameters.AddWithValue("u", userId);
                ownCmd.Parameters.AddWithValue("o", offerId);
                await using var r = await ownCmd.ExecuteReaderAsync();
                while (await r.ReadAsync()) own.Add(r.GetInt32(0));
            }
            foreach (var credits in own) await AddCoins(userId, credits, conn, tx, bumps);
        }

        if (!await AddCoins(userId, -request.mCredits, conn, tx, bumps))
            return (0, new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_NOT_ENOUGH_CREDITS));

        if (!containsCards) await UpdateTradeAfterBid(request.mTradeId, offerId, request.mCredits, conn, tx, bumps);

        await tx.CommitAsync();
        await BumpVersions(bumps);
        await InsertWatching(request.mTradeId, userId);
        return (offerId, null);
    }

    private static async Task UpdateTradeAfterBid(long tradeId, long offerId, int bidCredits, NpgsqlConnection conn,
        NpgsqlTransaction tx, List<(long, HutManager.VersionType)> bumps)
    {
        const string updateSql = @"
            UPDATE hut_trade_info 
            SET highest_bid = @bid_credits,
                trade_state = CASE WHEN buy_out_price > 0 AND @bid_credits >= buy_out_price THEN 4 ELSE 1 END,
                duration_seconds = CASE 
                    WHEN (buy_out_price <= 0 OR @bid_credits < buy_out_price) 
                         AND (created_at_seconds + duration_seconds) - EXTRACT(EPOCH FROM NOW()) < 30 
                    THEN duration_seconds + 30 ELSE duration_seconds 
                END
            WHERE trade_id = @trade_id AND trade_state = 1 AND @bid_credits > highest_bid
            RETURNING trade_state;";

        await using var cmd = new NpgsqlCommand(updateSql, conn, tx);
        cmd.Parameters.AddWithValue("bid_credits", bidCredits);
        cmd.Parameters.AddWithValue("trade_id", tradeId);

        var result = await cmd.ExecuteScalarAsync();

        if (result != null)
        {
            var returningTradeState = (TradeState)(int)result;
            if (returningTradeState == TradeState.CARDHOUSE_TRADESTATE_CLOSED)
            {
                //Buyout
                await SetOfferState(offerId, OfferState.CARDHOUSE_OFFERSTATE_ACCEPTED, conn, tx);
                await RefundLosers(tradeId, OfferState.CARDHOUSE_OFFERSTATE_OUTBID, true, offerId, conn, tx, bumps);
                await ExecuteTrade(tradeId, offerId, conn, tx, bumps);
            }
            else if (returningTradeState == TradeState.CARDHOUSE_TRADESTATE_ACTIVE)
            {
                //High bid
                await RefundLosers(tradeId, OfferState.CARDHOUSE_OFFERSTATE_OUTBID, false, offerId, conn, tx, bumps);
            }
        }
    }

    // The trade's other offers end: coins and cards back to their bidders.
    private static async Task RefundLosers(long tradeId, OfferState updatedOfferState, bool tradeEnded, long excludedOfferId,
        NpgsqlConnection conn, NpgsqlTransaction tx, List<(long, HutManager.VersionType)> bumps)
    {
        int[] targetStates = tradeEnded ? [1, 7] : [7];

        const string outbidSql = @"
                UPDATE hut_offer_info 
                SET offer_state = @offer_state 
                WHERE trade_id = @trade_id 
                  AND offer_id != @offer_id 
                  AND offer_state = ANY(@target_states)
                RETURNING user_id, credits, card_ids;";

        await using var outbidCmd = new NpgsqlCommand(outbidSql, conn, tx);
        outbidCmd.Parameters.AddWithValue("trade_id", tradeId);
        outbidCmd.Parameters.AddWithValue("offer_id", excludedOfferId);
        outbidCmd.Parameters.AddWithValue("offer_state", (int)updatedOfferState);
        outbidCmd.Parameters.AddWithValue("target_states", targetStates);

        // Read them all first: one connection runs one command at a time.
        var losers = new List<(long UserId, int Credits, long[] Cards)>();
        await using (var reader = await outbidCmd.ExecuteReaderAsync())
        {
            while (await reader.ReadAsync())
                losers.Add((reader.GetInt64(0), reader.GetInt32(1), reader.GetFieldValue<long[]>(2)));
        }

        foreach (var loser in losers)
            await ReturnOffer(loser.UserId, loser.Credits, loser.Cards, conn, tx, bumps);
    }

    private static async Task ReturnOffer(long userId, int credits, long[] cards, NpgsqlConnection conn, NpgsqlTransaction tx,
        List<(long, HutManager.VersionType)> bumps)
    {
        await AddCoins(userId, credits, conn, tx, bumps);
        foreach (var cardId in cards) await FreeCard(cardId, userId, conn, tx);
        if (cards.Length > 0) bumps.Add((userId, HutManager.VersionType.Escrow));
    }

    public static async Task<BlazeRpcException?> AdminAcceptOffer(long tradeId, long offerId)
    {
        var bumps = new List<(long, HutManager.VersionType)>();
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();
        await using var transaction = await conn.BeginTransactionAsync();

        const string updateTradeSql = "UPDATE hut_trade_info SET trade_state = 4 WHERE trade_id = @trade_id AND trade_state = 1;";
        await using var tradeCmd = new NpgsqlCommand(updateTradeSql, conn, transaction);
        tradeCmd.Parameters.AddWithValue("trade_id", tradeId);

        int tradeRows = await tradeCmd.ExecuteNonQueryAsync();
        if (tradeRows == 0) return new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_NO_SUCH_TRADE);

        const string updateOfferSql = "UPDATE hut_offer_info SET offer_state = 2 WHERE offer_id = @offer_id AND trade_id = @trade_id AND offer_state = 1;";
        await using var offerCmd = new NpgsqlCommand(updateOfferSql, conn, transaction);
        offerCmd.Parameters.AddWithValue("offer_id", offerId);
        offerCmd.Parameters.AddWithValue("trade_id", tradeId);

        int offerRows = await offerCmd.ExecuteNonQueryAsync();
        if (offerRows == 0)
        {
            await transaction.RollbackAsync();
            return new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_NO_SUCH_TRADE);
        }

        await RefundLosers(tradeId, OfferState.CARDHOUSE_OFFERSTATE_OUTBID, true, offerId, conn, transaction, bumps);
        await ExecuteTrade(tradeId, offerId, conn, transaction, bumps);
        await transaction.CommitAsync();
        await BumpVersions(bumps);

        return null;
    }

    public static async Task<BlazeRpcException?> AdminRejectOffer(long offerId)
    {
        var bumps = new List<(long, HutManager.VersionType)>();
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();
        await using var tx = await conn.BeginTransactionAsync();

        const string sql = @"
            UPDATE hut_offer_info
            SET offer_state = 3
            WHERE offer_id = @offer_id
            AND offer_state = 1
            RETURNING user_id, credits, card_ids;";

        await using var cmd = new NpgsqlCommand(sql, conn, tx);
        cmd.Parameters.AddWithValue("offer_id", offerId);

        long userId;
        int offerAmount;
        long[] returningCards;
        await using (var reader = await cmd.ExecuteReaderAsync())
        {
            if (!await reader.ReadAsync()) return new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_NO_SUCH_TRADE);
            userId = reader.GetInt64(0);
            offerAmount = reader.GetInt32(1);
            returningCards = reader.GetFieldValue<long[]>(2);
        }

        await ReturnOffer(userId, offerAmount, returningCards, conn, tx, bumps);
        await tx.CommitAsync();
        await BumpVersions(bumps);

        return null;
    }

    // The sale, inside the settling transaction: the card to the buyer, any cards offered for it to
    // the seller, then the seller's coins (the buyer's were taken with the bid). A card that is no
    // longer up for trade throws, and nothing of the sale happens.
    private static async Task ExecuteTrade(long tradeId, long offerId, NpgsqlConnection conn, NpgsqlTransaction tx,
        List<(long, HutManager.VersionType)> bumps)
    {
        var tradeSql = "SELECT user_id, card_id FROM hut_trade_info WHERE trade_id = @trade_id";
        var offerSql = "SELECT user_id, credits, card_ids FROM hut_offer_info WHERE offer_id = @offer_id";

        long sellerId, cardId, buyerId;
        int price;
        List<long> offerBackCards;

        await using (var cmd = new NpgsqlCommand(tradeSql, conn, tx))
        {
            cmd.Parameters.AddWithValue("trade_id", tradeId);
            await using var reader = await cmd.ExecuteReaderAsync();
            if (!await reader.ReadAsync()) throw new Exception("Trade not found");
            sellerId = reader.GetInt64(0);
            cardId = reader.GetInt64(1);
        }

        await using (var cmd = new NpgsqlCommand(offerSql, conn, tx))
        {
            cmd.Parameters.AddWithValue("offer_id", offerId);
            await using var reader = await cmd.ExecuteReaderAsync();
            if (!await reader.ReadAsync()) throw new Exception("Offer not found");
            buyerId = reader.GetInt64(0);
            price = reader.GetInt32(1);
            offerBackCards = reader.GetFieldValue<long[]>(reader.GetOrdinal("card_ids")).ToList();
        }

        await MoveCard(cardId, sellerId, buyerId, conn, tx);
        bumps.Add((buyerId, HutManager.VersionType.Unassigned));
        bumps.Add((sellerId, HutManager.VersionType.Escrow));

        foreach (var offerBackCardId in offerBackCards)
            await MoveCard(offerBackCardId, buyerId, sellerId, conn, tx);
        if (offerBackCards.Count >= 1)
        {
            bumps.Add((sellerId, HutManager.VersionType.Unassigned));
            bumps.Add((buyerId, HutManager.VersionType.Escrow));
        }

        // The Auction Assistant's prices read it.
        await using (var cmd = new NpgsqlCommand(
                         "INSERT INTO hut_sales (db_id, credits, cards, seller_id, buyer_id, sold_at_seconds) " +
                         "SELECT db_id, @credits, @cards, @seller, @buyer, @now FROM hut_cards WHERE card_id = @card", conn, tx))
        {
            cmd.Parameters.AddWithValue("card", cardId);
            cmd.Parameters.AddWithValue("credits", price);
            cmd.Parameters.AddWithValue("cards", offerBackCards.Count);
            cmd.Parameters.AddWithValue("seller", sellerId);
            cmd.Parameters.AddWithValue("buyer", buyerId);
            cmd.Parameters.AddWithValue("now", (long)UltimateTeam.TimeNowSeconds());
            await cmd.ExecuteNonQueryAsync();
        }

        await AddCoins(sellerId, price, conn, tx, bumps);
    }

    // Only a trade that exists (a watch row for any id would be stored for good).
    public static async Task InsertWatching(long tradeId, long userId)
    {
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        const string sql = @"
            INSERT INTO hut_watching (user_id, trade_id)
            SELECT @user_id, @trade_id
            WHERE EXISTS (SELECT 1 FROM hut_trade_info WHERE trade_id = @trade_id)
            ON CONFLICT (user_id, trade_id) DO NOTHING;";

        await using var cmd = new NpgsqlCommand(sql, conn);

        cmd.Parameters.AddWithValue("user_id", userId);
        cmd.Parameters.AddWithValue("trade_id", tradeId);

        await cmd.ExecuteNonQueryAsync();
    }

    public static async Task RemoveWatching(long tradeId, long userId)
    {
        await RemoveWatching(new ISRemoveWatchRequest
        {
            mTradeIdList = new List<long>()
            {
                tradeId
            },
        }, userId);
    }

    public static async Task RemoveWatching(ISRemoveWatchRequest request, long userId)
    {
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        const string sql = @"
        DELETE FROM hut_watching 
        WHERE user_id = @user_id 
        AND trade_id = ANY(@ids);";

        await using var cmd = new NpgsqlCommand(sql, conn);
        cmd.Parameters.AddWithValue("user_id", userId);
        cmd.Parameters.AddWithValue("ids", request.mTradeIdList.ToArray());

        await cmd.ExecuteNonQueryAsync();
    }

    // Auctions that ran out are settled first, as for a search: the Watch List alone (a bidder who
    // never searches again) showed a won auction at 0 seconds, still open, and the card never came.
    public static async Task<List<ISTradeInfo>> GetWatchedTrades(long userId)
    {
        await CleanAndExecuteExpired();
        var watchedTrades = new List<ISTradeInfo>();
        var tradesToRemove = new List<long>();

        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        string sql = @"
        SELECT t.*, 
               (c.user_id = @user_id AND c.deck_type != 6) AS claimed,
               GREATEST(0, (t.created_at_seconds + t.duration_seconds) - EXTRACT(EPOCH FROM NOW()))::INT AS expire_time
        FROM hut_trade_info t
        INNER JOIN hut_watching w ON t.trade_id = w.trade_id
        INNER JOIN hut_cards c ON t.card_id = c.card_id
        WHERE w.user_id = @user_id";

        await using var cmd = new NpgsqlCommand(sql, conn);
        cmd.Parameters.AddWithValue("user_id", userId);

        await using var reader = await cmd.ExecuteReaderAsync();
        while (await reader.ReadAsync())
        {
            long tradeId = reader.GetInt64(reader.GetOrdinal("trade_id"));
            bool isOwner = reader.GetBoolean(reader.GetOrdinal("claimed"));

            if (isOwner)
            {
                tradesToRemove.Add(tradeId);
            }
            else
            {
                watchedTrades.Add(await HutHelper.ReadTrade(reader, userId));
            }
        }
    
        if (tradesToRemove.Count > 0)
        {
            foreach (var tradeId in tradesToRemove)
            {
                await RemoveWatching(tradeId, userId);
            }
        }

        return watchedTrades;
    }

    public static async Task<bool> IsWatching(long userId, long tradeId)
    {
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        string sql = "SELECT EXISTS(SELECT 1 FROM hut_watching WHERE user_id = @user_id AND trade_id = @trade_id)";

        await using var cmd = new NpgsqlCommand(sql, conn);
        cmd.Parameters.AddWithValue("user_id", userId);
        cmd.Parameters.AddWithValue("trade_id", tradeId);

        return (bool)await cmd.ExecuteScalarAsync();
    }

    public static async Task<YourBid> DetermineMyBidState(long tradeId, long userId)
    {
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        const string sellerCheckSql = "SELECT user_id FROM hut_trade_info WHERE trade_id = @trade_id;";
        await using (var sellerCmd = new NpgsqlCommand(sellerCheckSql, conn))
        {
            sellerCmd.Parameters.AddWithValue("trade_id", tradeId);
            var sellerId = await sellerCmd.ExecuteScalarAsync();

            if (sellerId != null && (long)sellerId == userId)
            {
                return YourBid.CARDHOUSE_YOURBID_NONE;
            }
        }

        const string offerSql = @"
        SELECT offer_state 
        FROM hut_offer_info 
        WHERE trade_id = @trade_id AND user_id = @user_id;";

        List<int> states = new List<int>();
        await using (var cmd = new NpgsqlCommand(offerSql, conn))
        {
            cmd.Parameters.AddWithValue("trade_id", tradeId);
            cmd.Parameters.AddWithValue("user_id", userId);

            await using var reader = await cmd.ExecuteReaderAsync();
            while (await reader.ReadAsync())
            {
                states.Add(reader.GetInt32(0));
            }
        }

        if (states.Count == 0)
        {
            return YourBid.CARDHOUSE_YOURBID_NONE;
        }

        if (states.Contains(7) || states.Contains(2))
        {
            return YourBid.CARDHOUSE_YOURBID_HIGHEST;
        }

        if (states.TrueForAll(s => s == 5))
        {
            return YourBid.CARDHOUSE_YOURBID_PREVIOUS;
        }

        return YourBid.CARDHOUSE_YOURBID_NONE;
    }


    public static async Task<List<ISOfferInfo>> SearchOffersAsync(ISGetOffersRequest request, long userId)
    {
        List<ISOfferInfo> results = new List<ISOfferInfo>();

        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        var sql = new StringBuilder(@"
            SELECT * FROM hut_offer_info 
            WHERE trade_id = @tid AND offer_state = 1");

        if (request.mNumRetrieve > 0) sql.Append(" LIMIT " + request.mNumRetrieve);
        if (request.mStart > 0) sql.Append(" OFFSET " + (request.mStart));

        await using var cmd = new NpgsqlCommand(sql.ToString(), conn);
        cmd.Parameters.AddWithValue("tid", request.mTradeId);
        await using var reader = await cmd.ExecuteReaderAsync();

        while (await reader.ReadAsync())
        {
            results.Add(await HutHelper.ReadOffer(reader, userId));
        }

        return results;
    }

    public static async Task<long> GetTradeId(long offerId)
    {
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        const string sql = @"
            SELECT trade_id FROM hut_offer_info 
            WHERE offer_id = @oid;";

        await using var cmd = new NpgsqlCommand(sql, conn);
        cmd.Parameters.AddWithValue("oid", offerId);

        var result = await cmd.ExecuteScalarAsync();
        return result != null ? (long)result : 0;
    }

    // Who listed the trade (0 when there is no such trade).
    public static async Task<long> GetTradeSeller(long tradeId)
    {
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        await using var cmd = new NpgsqlCommand("SELECT user_id FROM hut_trade_info WHERE trade_id = @tid;", conn);
        cmd.Parameters.AddWithValue("tid", tradeId);

        var result = await cmd.ExecuteScalarAsync();
        return result is long seller ? seller : 0;
    }
    
    // Clears a finished trade (sold or expired, so already settled) from the trade pile of its
    // seller or a bidder; an active one, or anyone else's, is left alone.
    public static async Task HardDeleteTrade(long tradeId, long userId)
    {
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        await using var trans = await conn.BeginTransactionAsync();

        try
        {
            const string sqlTrade = @"
                DELETE FROM hut_trade_info WHERE trade_id = @tid AND trade_state <> 1
                AND (user_id = @uid OR EXISTS (SELECT 1 FROM hut_offer_info o WHERE o.trade_id = @tid AND o.user_id = @uid))";
            await using (var cmdTrade = new NpgsqlCommand(sqlTrade, conn, trans))
            {
                cmdTrade.Parameters.AddWithValue("tid", tradeId);
                cmdTrade.Parameters.AddWithValue("uid", userId);
                if (await cmdTrade.ExecuteNonQueryAsync() == 0) return;
            }

            const string sqlOffers = "DELETE FROM hut_offer_info WHERE trade_id = @tid";
            await using (var cmdOffers = new NpgsqlCommand(sqlOffers, conn, trans))
            {
                cmdOffers.Parameters.AddWithValue("tid", tradeId);
                await cmdOffers.ExecuteNonQueryAsync();
            }

            await trans.CommitAsync();
        }
        catch (Exception)
        {
            await trans.RollbackAsync();
            throw;
        }
    }

    public static async Task<long> ActiveOffersCount(long tradeId)
    {
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();

        const string sql = @"
            SELECT COUNT(*) FROM hut_offer_info 
            WHERE trade_id = @tid AND offer_state = 1;";

        await using var cmd = new NpgsqlCommand(sql, conn);
        cmd.Parameters.AddWithValue("tid", tradeId);

        var result = await cmd.ExecuteScalarAsync();
        return (long)result;
    }

    // The Auction Assistant's prices (AHST) from the market itself: listings up now (their current price, the high bid
    // or else the start; their buy-outs) and the sales, which are the coin offers accepted (a card offer has no price):
    // the last 24 hours' average, low and high, and the last one of all. Every card asked has a row, zeros for one never
    // traded (the game shows N/A), so a price the client keeps is cleared too.
    public static async Task<List<AHCardData>> AuctionHistory(IReadOnlyCollection<int> dbIds)
    {
        var list = new List<AHCardData>();
        if (dbIds.Count == 0) return list;
        await using var conn = new NpgsqlConnection(UltimateDatabase.ConnectionString);
        await conn.OpenAsync();
        const string sql = @"
            WITH m AS (SELECT c.db_id, t.trade_id, t.buy_out_price,
                    CASE WHEN t.highest_bid > 0 THEN t.highest_bid ELSE t.starting_price END AS cur,
                    t.trade_state = 1 AND t.created_at_seconds + t.duration_seconds > @now AS up
                FROM hut_trade_info t JOIN hut_cards c ON c.card_id = t.card_id WHERE c.db_id = ANY(@ids)),
            u AS (SELECT db_id, COUNT(*) AS up, AVG(cur) AS cap, MIN(cur) AS clp, MAX(cur) AS chp,
                    AVG(NULLIF(GREATEST(buy_out_price, 0), 0)) AS bap, MIN(NULLIF(GREATEST(buy_out_price, 0), 0)) AS blp,
                    MAX(NULLIF(GREATEST(buy_out_price, 0), 0)) AS bhp
                FROM m WHERE up GROUP BY db_id),
            s AS (SELECT db_id, AVG(credits) FILTER (WHERE sold_at_seconds > @since) AS sap,
                    MIN(credits) FILTER (WHERE sold_at_seconds > @since) AS slp,
                    MAX(credits) FILTER (WHERE sold_at_seconds > @since) AS shp,
                    (ARRAY_AGG(credits ORDER BY sold_at_seconds DESC, sale_id DESC))[1] AS last
                    FROM hut_sales WHERE db_id = ANY(@ids) AND credits > 0 AND cards = 0 GROUP BY db_id)
            SELECT i.db_id, up::float8, cap::float8, clp::float8, chp::float8, bap::float8, blp::float8, bhp::float8,
                sap::float8, slp::float8, shp::float8, last::float8
            FROM (SELECT DISTINCT UNNEST(@ids) AS db_id) i LEFT JOIN u USING (db_id) LEFT JOIN s USING (db_id)";
        await using var cmd = new NpgsqlCommand(sql, conn);
        cmd.Parameters.AddWithValue("ids", dbIds.ToArray());
        cmd.Parameters.AddWithValue("now", (long)UltimateTeam.TimeNowSeconds());
        cmd.Parameters.AddWithValue("since", (long)UltimateTeam.TimeNowSeconds() - 86_400);
        await using var r = await cmd.ExecuteReaderAsync();
        uint N(int i) => r.IsDBNull(i) ? 0 : (uint)Math.Max(0, Math.Round(r.GetDouble(i)));
        while (await r.ReadAsync())
        {
            list.Add(new AHCardData
            {
                mDbId = r.GetInt32(0), mAvailable = N(1),
                mCurAvg = N(2), mCurLow = N(3), mCurHigh = N(4), mBuyAvg = N(5), mBuyLow = N(6), mBuyHigh = N(7),
                mSoldAvg = N(8), mSoldLow = N(9), mSoldHigh = N(10), mAveragePrice = N(8), mLastPrice = N(11),
            });
        }
        return list;
    }
}
