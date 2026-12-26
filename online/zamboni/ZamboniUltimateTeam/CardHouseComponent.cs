using System.Collections.Concurrent;
using Blaze3SDK;
using BlazeCommon;
using ZamboniUltimateTeam.Requests;
using ZamboniUltimateTeam.Responses;
using ZamboniUltimateTeam.Structs;
using GetConfigResponse = ZamboniUltimateTeam.Responses.GetConfigResponse;

namespace ZamboniUltimateTeam;

public class CardHouseComponent : CardHouseComponentBase.Server
{
    private static readonly NLog.Logger Logger = NLog.LogManager.GetCurrentClassLogger();

    public override async Task<LoginResponse> LoginRequestAsync(LoginRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);

        var gamerInfo = await HutManager.GetGamerInfo(userId);
        // The game logs in once, on entering HUT: a new player's login comes before the club, and the hub it
        // then opens shows its popup by this answer. So it announces day 1, paid with the club's first
        // getDeckInfo (which the game asks before the hub).
        if (gamerInfo == null) return new LoginResponse { mConsecutiveDays = 1, mDailyRewardDay = 1 };
        // The day's first login pays its daily reward. DLRW (not 0) has the hub show its popup, and COND is
        // the days received so far: the popup lights that day's card and dims the ones before it (without it
        // no day is lit, day 1 included). Extras > View Daily Reward Status reads COND after any login, so
        // it is sent with every one.
        var (streak, paid) = await ClaimDailyReward(userId);
        return new LoginResponse
        {
            mConsecutiveDays = (ushort)streak,
            mDailyRewardDay = (ushort)(paid ? streak : 0),
            mTeamAbbreviation = gamerInfo.Value.mTeamAbbreviation,
            mBonusAwarded = 0,
            mCVER = new List<int>
            {
                1, 2, 3
            },
            // Coins and record as an offline opponent: with coins there the hub says "Your team has earned
            // you N Coins for being an opponent in the EAUHL 24/7", and no such coins are paid.
            mDRRC = 0,
            mDRRL = 0,
            mDRRO = 0,
            mDRRW = 0,
            mTeamName = gamerInfo.Value.mTeamName,
            mRewardType = 0,
            mRewardValue = 0,
            mTRBS = 0,
            mUserId = 0,
        };
    }


    public override async Task<NumericResponse> LogoutRequestAsync(LogoutRequest request, BlazeRpcContext context)
    {
        return new NumericResponse();
    }

    public override async Task<MoveCardResponse> MoveCardAsync(MoveCardRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);

        if (request.mSwapCardId != 0) throw new NotImplementedException();

        var card = await GetOwnedCard(request.mCardId, userId);

        CardData cardData = card.Card;
        DeckType from = card.DeckType;
        switch (request.mDeckType)
        {
            case DeckType.CARDHOUSE_DECK_ESCROW:
                await HutCardFactory.CreateOrUpdateCard(cardData, userId, DeckType.CARDHOUSE_DECK_ESCROW);
                await HutManager.IncrementVersionInfo(userId, HutManager.VersionType.Escrow);
                break;
            case DeckType.CARDHOUSE_DECK_UNASSIGNED:
                await HutCardFactory.CreateOrUpdateCard(cardData, userId, DeckType.CARDHOUSE_DECK_UNASSIGNED);
                await HutManager.IncrementVersionInfo(userId, HutManager.VersionType.Unassigned);
                break;
            case DeckType.CARDHOUSE_DECK_STICKERBOOK: break;
            default: throw new NotImplementedException();
        }

        switch (from)
        {
            case DeckType.CARDHOUSE_DECK_ESCROW:
                await HutManager.IncrementVersionInfo(userId, HutManager.VersionType.Escrow);
                break;
            case DeckType.CARDHOUSE_DECK_UNASSIGNED:
                await HutManager.IncrementVersionInfo(userId, HutManager.VersionType.Unassigned);
                break;
            case DeckType.CARDHOUSE_DECK_STICKERBOOK: break;
            case DeckType.CARDHOUSE_DECK_INBOX: break;
            default: throw new NotImplementedException();
        }

        var versionInfo = await HutManager.GetVersionInfo(userId);

        return new MoveCardResponse
        {
            mDisplacedCardId = request.mCardId,
            mDisplacedDeckType = request.mDeckType,
            mDisplacedCardPosition = 0,
            mVersionInfo = versionInfo.Value
        };
    }

    public override async Task<GamerGetInfoResponse> GetGamerInfoRequestAsync(GamerGetInfoRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);
        var gamerInfo = await HutManager.GetGamerInfo(userId);
        if (gamerInfo == null) throw new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_NO_PLAYER_INFO);
        return new GamerGetInfoResponse
        {
            mGamerInfo = gamerInfo.Value,
            mUserId = 0 //TODO USE 0 FOR NOW FOR EVERYONE BECAUSE CLIENT SEEMS TO NOT "KNOW" ITS UID
        };
    }

    public override async Task<NumericResponse> SetGamerInfoRequestAsync(GamerSetInfoRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);
        var gamerInfo = await HutManager.GetGamerInfo(userId);
        if (gamerInfo == null)
        {
            if (!await HutManager.IsTeamNameAvailable(request.mGamerInfo.mTeamName.Trim(), userId))
            {
                throw new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_NAME_EXISTS);
            }

            await HutManager.InsertNameReservation(userId, UltimateTeam.Server.GetUserNameByUserId(userId), request.mGamerInfo.mTeamName, request.mGamerInfo.mTeamAbbreviation);
        }

        await HutManager.SetGamerInfo(request.mGamerInfo, userId);
        return new NumericResponse();
    }

    // A failed claim leaves the request as it was: nothing paid, and the next login tries again.
    private static async Task<(int Streak, bool Paid)> ClaimDailyReward(long userId)
    {
        try
        {
            return await HutDailyReward.Claim(userId);
        }
        catch (Exception e)
        {
            Logger.Warn(e, $"HUT: {userId} daily reward");
            return (0, false);
        }
    }

    public override async Task<DeckInfoResponse> GetDeckInfoAsync(DeckInfoRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);
        await HutCoach.Refresh(userId);

        if (_kitsChecked.TryAdd(userId, true))
            await HutCardFactory.KeepKitsAndBadgesInCollection(userId);
        // A new club: day 1 of the daily reward with its coins.
        if (await HutManager.GetGeneralInfo(userId) == null) await ClaimDailyReward(userId);
        var generalInfo = await HutManager.GetOrCreateGeneralInfo(userId);

        var squadInfoList = await HutManager.GetSquadList(userId);
        uint teamRating = 0;
        if (squadInfoList.Count >= 1) teamRating = squadInfoList[0].mRating;

        var versionInfo = await HutManager.GetVersionInfo(userId);
        if (versionInfo == null)
        {
            versionInfo = await HutManager.CreateVersionInfo(new VersionInfo
            {
                mVersionEscrow = 1,
                mVersionGeneral = 1,
                mVersionUnassigned = 1
            }, userId);
        }


        var escrowList = await HutManager.GetCardList(userId, DeckType.CARDHOUSE_DECK_ESCROW, CardState.CARDHOUSE_CARDSTATE_FREE);
        var unassignedList = await HutManager.GetCardList(userId, DeckType.CARDHOUSE_DECK_UNASSIGNED, CardState.CARDHOUSE_CARDSTATE_FREE);

        return new DeckInfoResponse
        {
            mAuctionHistory = request.mAuctionHistory ? await Prices(escrowList.Concat(unassignedList)) : new List<AHCardData>(),
            mDuplicateEscrowCardIdPairList = await HutManager.FindDuplicates(userId, escrowList),
            mDuplicateUnassignedCardIdPairList = await HutManager.FindDuplicates(userId, unassignedList),
            mEscrowCardDataList = escrowList,
            mEscrowCount = (byte)escrowList.Count,
            mGeneralInfo = generalInfo,
            mTeamRating = teamRating,
            mUnassignedCardDataList = unassignedList,
            mUserId = 0,
            mVersionInfo = versionInfo.Value
        };
    }

    public override async Task<GetConfigResponse> GetConfigRequestAsync(GetConfigRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);
        return new GetConfigResponse
        {
            mConfigList = UltimateTeam.HutConfig.ClientConfig(await HutOfflineCoins.Left(userId))
        };
    }

    // Tournaments (HutTournamentRuns): one category of 12 cups from tournaments.yml.
    public override Task<TrnmntCategoriesResponse> TrnmntCategoriesAsync(TrnmntCategoriesRequest request, BlazeRpcContext context)
    {
        return Task.FromResult(new TrnmntCategoriesResponse
        {
            mCategories = [new TrnmtCategory { mId = 1, mName = HutTournamentRuns.CategoryName, mDescription = HutTournamentRuns.CategoryDescription }]
        });
    }

    // The cups won (distinct trophies of tournaments.yml) open the next ones (TrophiesRequiredToEnter).
    private static async Task<List<int>> TrophiesWon(long userId)
    {
        var won = new List<int>();
        foreach (var t in UltimateTeam.TournamentConfig.Tournaments)
            if ((await HutManager.GetCard((uint)t.TrophyCardDbId, userId)).Card.mCardId != 0) won.Add(t.TrophyCardDbId);
        return won;
    }

    public override async Task<TrnmntsListResponse> TrnmntsListAsync(TrnmntsListRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);
        var won = await TrophiesWon(userId);
        var all = UltimateTeam.TournamentConfig.Tournaments;
        var size = (int)Math.Clamp(request.mNumTournaments, 1u, 50u);
        var items = all.Skip((int)request.mPage * size).Take(size).Select(t => new TrnmtsInfo
        {
            mTournamentId = (uint)t.TournamentId, mName = HutTournamentRuns.Name(t.TournamentId), mCategory = 1,
            mPrize = (uint)Math.Max(0, t.Prize), mAiGroup = (uint)t.AiGroup, mDifficulty = (uint)t.Difficulty,
            mTGT = 1, mNumGames = 4, mPeriodLength = 4, mDate = (int)UltimateTeam.TimeNowSeconds(),
            mLocked = won.Count < t.TrophiesRequiredToEnter, mWon = won.Contains(t.TrophyCardDbId),
            mImage = "", mParams = new List<TrnmtsParam>(), mBonuses = HutTournamentRuns.Bonuses((uint)t.TournamentId),
        }).ToList();
        return new TrnmntsListResponse { mTournaments = items, mTotal = (uint)all.Count };
    }

    public override async Task<TrnmntEnterResponse> TrnmntEnterAsync(TrnmntEnterRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);
        if (UltimateTeam.TournamentConfig.Tournaments.All(t => t.TournamentId != request.mTournamentId))
            throw new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_UNKNOWN);
        var run = await HutTournamentRuns.Enter(userId, (int)request.mTournamentId);
        return new TrnmntEnterResponse { mGames = HutTournamentRuns.Games(run), mStage = HutTournamentRuns.Progress(run) };
    }

    // The last eligibility check per club (tournament, time): Play Next Match checks before it
    // matchmakes, so the next game started is that tournament's (the game sends its TID with a win only).
    private static readonly ConcurrentDictionary<long, (int Tid, uint At)> _trnChecked = new();
    private static readonly ConcurrentDictionary<long, int> _trnGame = new();

    public override async Task<TrnmntEligibilityResponse> TrnmntEligibilityAsync(TrnmntEligibilityRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);
        var t = UltimateTeam.TournamentConfig.Tournaments.FirstOrDefault(x => x.TournamentId == request.mTournamentId)
                ?? throw new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_UNKNOWN);
        var eligible = (await TrophiesWon(userId)).Count >= t.TrophiesRequiredToEnter;
        if (eligible) _trnChecked[userId] = (t.TournamentId, UltimateTeam.TimeNowSeconds());
        return new TrnmntEligibilityResponse { mEligible = eligible, mTournamentId = request.mTournamentId };
    }

    // No live tournaments run: none to come (the hub waits on this list).
    public override Task<TrnmntsUpcomingResponse> TrnmntsUpcomingAsync(TrnmntsUpcomingRequest request, BlazeRpcContext context)
    {
        return Task.FromResult(new TrnmntsUpcomingResponse { mTournaments = new List<UpcomingTournament>() });
    }

    public override async Task<StoreGetPackTypesResponse> StoreGetPackTypesAsync(StoreGetPackTypesRequest request, BlazeRpcContext context)
    {
        return new StoreGetPackTypesResponse
        {
            mFolders = UltimateTeam.PackConfig.Folders.Select((folder, i) => new StoreFolder
            {
                mId = (byte)folder.Id, mName = folder.Name, mDescription = folder.Description, mOrder = (byte)i,
            }).ToList(),
            mFreePack = 0,
            // Packs off the shelf (hidden: the starter pack) stay out.
            mPackTypeList = UltimateTeam.PackConfig.Packs.Where(pack => pack.State != 0)
                .Select(pack => pack.StorePackTypeData).ToList(),
            mServerTime = UltimateTeam.TimeNowSeconds(),
        };
    }

    public override async Task<StorePackQuantitiesResponse> StorePackQuantitiesAsync(StorePackQuantitiesRequest request, BlazeRpcContext context)
    {
        return new StorePackQuantitiesResponse
        {
            mPackQuantitiesList = new List<int>
            {
                10, 20
            }
        };
    }

    public override async Task<DiscardCardResponse> DiscardCardAsync(DiscardCardRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);
        var cardData = await GetOwnedCard(request.mCardId, userId);

        switch (cardData.DeckType)
        {
            case DeckType.CARDHOUSE_DECK_ESCROW: await HutManager.IncrementVersionInfo(userId, HutManager.VersionType.Escrow); break;
            case DeckType.CARDHOUSE_DECK_UNASSIGNED: await HutManager.IncrementVersionInfo(userId, HutManager.VersionType.Unassigned); break;
            case DeckType.CARDHOUSE_DECK_STICKERBOOK: break;
            default: throw new NotImplementedException();
        }

        // The card's own quick sell price, not the one the client sends.
        var credits = HutHelper.IsFreeCard(cardData.Card) ? 0 : Math.Max(0, (int)cardData.Card.mDiscardPrice);
        // Paid only for a card this call deleted: not one up for trade, nor one a second call
        // already sold.
        if (!await HutManager.HardDelete(userId, cardData.Card.mCardId))
            throw new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_UNKNOWN);
        await HutHelper.Deposit(userId, credits);

        var versionInfo = await HutManager.GetVersionInfo(userId);

        return new DiscardCardResponse
        {
            mCredits = credits,
            mVersionInfo = versionInfo.Value
        };
    }

    public override async Task<StaffBonusResponse> GetStaffBonusAsync(NumericRequest request, BlazeRpcContext context)
    {
        return new StaffBonusResponse
        {
            mStaffBonusInfo = new StaffBonusInfo
            {
                mPhysioArmBonus = 0,
                mPhysioBackBonus = 0,
                mContractBonus = 0,
                mFitnessBonus = 0,
                mPhysioFootBonus = 0,
                mGKDivingBonus = 0,
                mGKHandlingBonus = 0,
                mGKKickingBonus = 0,
                mGKOneOnOneBonus = 0,
                mGKPositioningBonus = 0,
                mGKReflexesBonus = 0,
                mPhysioHeadBonus = 0,
                mPhysioHipBonus = 0,
                mPhysioLegBonus = 0,
                mDefendingBonus = 0,
                mDribblingBonus = 0,
                mHeadingBonus = 0,
                mPaceBonus = 0,
                mPassingBonus = 0,
                mShootingBonus = 0,
                mPhysioShoulderBonus = 0,
                mManagerTalkBonus = 0
            }
        };
    }

    public override async Task<AssignCardsResponse> AssignCardsAsync(AssignCardsRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);
        // Every card must be the caller's and not up for trade before any of them moves, and none is
        // put up for trade here (only a listing or an offer does that). One at a time: the list is
        // the client's, as long as it likes.
        var cards = new List<(AssignCardCard Assign, CardData Card)>();
        foreach (var assignCardCard in request.mList)
        {
            var card = (await GetOwnedCard(assignCardCard.mCardId, userId)).Card;
            if (card.mCardStateId == CardState.CARDHOUSE_CARDSTATE_ONLINESWAP ||
                assignCardCard.mCardStateId == CardState.CARDHOUSE_CARDSTATE_ONLINESWAP)
                throw new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_UNKNOWN);
            cards.Add((assignCardCard, card));
        }
        foreach (var pair in cards)
        {
            var cardData = pair.Card;
            cardData.mCardStateId = pair.Assign.mCardStateId;
            await HutCardFactory.CreateOrUpdateCard(cardData, userId, pair.Assign.mDeckType);
        }

        await HutManager.IncrementVersionInfo(userId, HutManager.VersionType.Unassigned);
        var versionInfo = await HutManager.GetVersionInfo(userId);
        return new AssignCardsResponse
        {
            mVersionInfo = versionInfo.Value
        };
    }


    public override async Task<UserReliabilityInfoResponse> GetUserReliabilityInfoAsync(NumericRequest request, BlazeRpcContext context)
    {
        return new UserReliabilityInfoResponse
        {
            mPreviousMatchUnfinished = 0,
            mMatchesFinished = 10,
            mMatchesStarted = 10,
            mReliability = 100,
            mUserId = 0
        };
    }

    public override async Task<NumericResponse> ResetUserRequestAsync(NumericRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);

        if (!await HutManager.HardDelete(userId)) throw new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_DELETE_LAST_SQUAD);
        return new NumericResponse
        {
            mNumber = 0,
        };
    }

    public override async Task<SquadListResponse> GetSquadListAsync(NumericRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);
        var squadSmalls = await HutManager.GetSquadList(userId);
        if (squadSmalls.Count <= 0) return new SquadListResponse();
        return new SquadListResponse
        {
            mActiveSquad = squadSmalls[0].mSquadId,
            mSquads = squadSmalls
        };
    }

    public override async Task<ViewCardsResponse> ViewCardsAsync(ViewCardsRequest request, BlazeRpcContext context)
    {
        // Signed-in players only; any club's cards (to show them, with the asker's own coach), in one query.
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);
        var cardIds = request.mCardIdList ?? new List<long>();
        var cardDataList = await HutManager.GetCards(cardIds, null, viewer: userId);
        for (var i = 0; i < cardDataList.Count; i++)
            if (cardDataList[i].mCardId == 0)
                Logger.Warn($"HUT: viewCards asked for card {cardIds[i]}, which does not exist");

        return new ViewCardsResponse
        {
            mCardDataList = cardDataList,
            mAuctionHistory = request.mAuctionHistory ? await Prices(cardDataList) : new List<AHCardData>()
        };
    }

    // The Auction Assistant's prices (AHST) of cards a reply shows.
    private static Task<List<AHCardData>> Prices(IEnumerable<CardData> cards) =>
        HutTradeManager.AuctionHistory(cards.Where(c => c.mCardDbId != 0).Select(c => (int)c.mCardDbId).Distinct().ToList());

    public override async Task<SquadSaveResponse> SquadSaveAsync(SquadSaveRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);
        var squadId = await HutManager.SaveSquadInfo(request, userId);
        await HutCoach.Refresh(userId);  // its manager may be a new head coach
        return new SquadSaveResponse
        {
            mSquadId = squadId
        };
    }

    public override async Task<SquadSaveResponse> SquadRenameAsync(SquadRenameRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);
        var squad = await HutManager.GetSquad(userId, request.mSquadId, false);
        if (squad == null) throw new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_UNKNOWN);

        return new SquadSaveResponse
        {
            mSquadId = await HutManager.RenameSquad(request.mNewName, userId, request.mSquadId)
        };
    }

    public override async Task<NullStruct> SquadDeleteAsync(SquadDeleteRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);
        await HutManager.HardDeleteSquad(userId, request.mSquadId);
        return new NullStruct();
    }


    public static readonly CardSubType[] PlayerTypes =
    {
        CardSubType.CARDHOUSE_CARD_TYPE_PLAYER_C,
        CardSubType.CARDHOUSE_CARD_TYPE_PLAYER_LW,
        CardSubType.CARDHOUSE_CARD_TYPE_PLAYER_RW,
        CardSubType.CARDHOUSE_CARD_TYPE_PLAYER_LD,
        CardSubType.CARDHOUSE_CARD_TYPE_PLAYER_RD,
        CardSubType.CARDHOUSE_CARD_TYPE_PLAYER_GK
    };

    public static readonly CardSubType[] FieldPlayerTypes =
    {
        CardSubType.CARDHOUSE_CARD_TYPE_PLAYER_C,
        CardSubType.CARDHOUSE_CARD_TYPE_PLAYER_LW,
        CardSubType.CARDHOUSE_CARD_TYPE_PLAYER_RW,
        CardSubType.CARDHOUSE_CARD_TYPE_PLAYER_LD,
        CardSubType.CARDHOUSE_CARD_TYPE_PLAYER_RD,
    };

    public static readonly CardSubType[] TrophyTypes =
    {
        CardSubType.CARDHOUSE_CARD_TYPE_UNLOCKS_TROPHY_OFFLINE,
        CardSubType.CARDHOUSE_CARD_TYPE_UNLOCKS_TROPHY_ONLINE,
        CardSubType.CARDHOUSE_CARD_TYPE_UNLOCKS_TROPHY_LIVE,
        CardSubType.CARDHOUSE_CARD_TYPE_UNLOCKS_TROPHY_PLAYOFF,
    };

    public static readonly CardSubType[] TrainingPlayerTypes =
    {
        CardSubType.CARDHOUSE_CARD_TYPE_TRAINING_PLAYER_ATTRIBUTE_SKATING,
        CardSubType.CARDHOUSE_CARD_TYPE_TRAINING_PLAYER_ATTRIBUTE_SHOOTING,
        CardSubType.CARDHOUSE_CARD_TYPE_TRAINING_PLAYER_ATTRIBUTE_HANDS,
        CardSubType.CARDHOUSE_CARD_TYPE_TRAINING_PLAYER_ATTRIBUTE_CHECKING,
        CardSubType.CARDHOUSE_CARD_TYPE_TRAINING_PLAYER_ATTRIBUTE_DEFENSE,
        CardSubType.CARDHOUSE_CARD_TYPE_TRAINING_PLAYER_ALL,
    };

    public static readonly CardSubType[] TrainingGoalieTypes =
    {
        CardSubType.CARDHOUSE_CARD_TYPE_TRAINING_GK_ATTRIBUTE_HIGH,
        CardSubType.CARDHOUSE_CARD_TYPE_TRAINING_GK_ATTRIBUTE_LOW,
        CardSubType.CARDHOUSE_CARD_TYPE_TRAINING_GK_ATTRIBUTE_QUICKNESS,
        CardSubType.CARDHOUSE_CARD_TYPE_TRAINING_GK_ATTRIBUTE_POSITIONING,
        CardSubType.CARDHOUSE_CARD_TYPE_TRAINING_GK_ATTRIBUTE_REBOUNDCONTROL,
        CardSubType.CARDHOUSE_CARD_TYPE_TRAINING_GK_ALL,
    };

    public static readonly CardSubType[] TrainingPositionTypes =
    {
        CardSubType.CARDHOUSE_CARD_TYPE_TRAINING_PLAYER_POS_RW_C,
        CardSubType.CARDHOUSE_CARD_TYPE_TRAINING_PLAYER_POS_C_RW,
        CardSubType.CARDHOUSE_CARD_TYPE_TRAINING_PLAYER_POS_LW_C,
        CardSubType.CARDHOUSE_CARD_TYPE_TRAINING_PLAYER_POS_C_LW,
        CardSubType.CARDHOUSE_CARD_TYPE_TRAINING_PLAYER_POS_RW_LW,
        CardSubType.CARDHOUSE_CARD_TYPE_TRAINING_PLAYER_POS_LW_RW,
        CardSubType.CARDHOUSE_CARD_TYPE_TRAINING_PLAYER_POS_RD_LD,
        CardSubType.CARDHOUSE_CARD_TYPE_TRAINING_PLAYER_POS_LD_RD,
    };

    // A Change Team training card (the game's CARDHOUSE_CARD_SUBTYPE_TRAINING_CHANGE_TEAM): its amount
    // is the NHL team (0-31) its player card then plays for.
    public const CardSubType ChangeTeam = CardSubType.CARDHOUSE_CARD_TYPE_TRAINING_CHANGE_TEAM;

    public static readonly CardSubType[] HealingTypes =
    {
        CardSubType.CARDHOUSE_CARD_TYPE_HEALING_HEALTH_TORSO,
        CardSubType.CARDHOUSE_CARD_TYPE_HEALING_HEALTH_ARMS,
        CardSubType.CARDHOUSE_CARD_TYPE_HEALING_HEALTH_LEGS,
        CardSubType.CARDHOUSE_CARD_TYPE_HEALING_HEALTH_ALL,
    };

    public static readonly CardSubType[] TeamInformationTypes =
    {
        CardSubType.CARDHOUSE_CARD_TYPE_CUSTOM_KIT,
        CardSubType.CARDHOUSE_CARD_TYPE_CUSTOM_BADGE,
    };

    public static readonly CardState[] ActiveStates =
    {
        CardState.CARDHOUSE_CARDSTATE_ACTIVE_AWAY_KIT,
        CardState.CARDHOUSE_CARDSTATE_ACTIVE_HOME_KIT,
        CardState.CARDHOUSE_CARDSTATE_ACTIVE_BADGE,
        CardState.CARDHOUSE_CARDSTATE_ACTIVE_STADIUM,
    };

    public static readonly CardSubType[] TrainingTypes = TrainingPlayerTypes
        .Concat(TrainingGoalieTypes)
        .Concat(TrainingPositionTypes)
        .Append(ChangeTeam)
        .ToArray();

    public static readonly CardSubType[] ConsumablesTypes = TrainingTypes
        .Concat(HealingTypes)
        .Append(CardSubType.CARDHOUSE_CARD_TYPE_CONTRACT_PLAYER)
        .ToArray();


    private static int debugCounter = 0;

    public override async Task<StickerBookStats2Response> StickerBookStats2Async(StickerBookStats2Request request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);
        // if (request.mBASE >= 1) throw new NotImplementedException();
        List<StickerBookStatResult> stats = new();

        if (request.mContextId == RequestContext.CARDHOUSE_STICKERBOOK_STATS_REQUEST_CONTEXT_TOP)
        {
            stats.Add(new StickerBookStatResult
            {
                mContextId = ResultContext.CARDHOUSE_STICKERBOOK_STAT_RESULT_CONTEXT_YEAR,
                mContextValue = 2,
                mTypeId = ResultType.CARDHOUSE_STICKERBOOK_STAT_RESULT_TYPE_PLAYERS,
                mValue = await HutManager.GetCardCountAsync(userId, DeckType.CARDHOUSE_DECK_STICKERBOOK, null, false, PlayerTypes)
            });
            stats.Add(new StickerBookStatResult
            {
                mContextId = ResultContext.CARDHOUSE_STICKERBOOK_STAT_RESULT_CONTEXT_YEAR,
                mContextValue = 2,
                mTypeId = ResultType.CARDHOUSE_STICKERBOOK_STAT_RESULT_TYPE_STAFF_HEADCOACH,
                mValue = await HutManager.GetCardCountAsync(userId, DeckType.CARDHOUSE_DECK_STICKERBOOK, null, false, CardSubType.CARDHOUSE_CARD_TYPE_STAFF_HEADCOACH)
            });
            stats.Add(new StickerBookStatResult
            {
                mContextId = ResultContext.CARDHOUSE_STICKERBOOK_STAT_RESULT_CONTEXT_YEAR,
                mContextValue = 2,
                mTypeId = ResultType.CARDHOUSE_STICKERBOOK_STAT_RESULT_TYPE_STADIA,
                mValue = await HutManager.GetCardCountAsync(userId, DeckType.CARDHOUSE_DECK_STICKERBOOK, null, false, CardSubType.CARDHOUSE_CARD_TYPE_CUSTOM_STADIUM)
            });
            stats.Add(new StickerBookStatResult
            {
                mContextId = ResultContext.CARDHOUSE_STICKERBOOK_STAT_RESULT_CONTEXT_YEAR,
                mContextValue = 2,
                mTypeId = ResultType.CARDHOUSE_STICKERBOOK_STAT_RESULT_TYPE_KITS,
                mValue = await HutManager.GetCardCountAsync(userId, DeckType.CARDHOUSE_DECK_STICKERBOOK, null, false, CardSubType.CARDHOUSE_CARD_TYPE_CUSTOM_KIT)
            });
            stats.Add(new StickerBookStatResult
            {
                mContextId = ResultContext.CARDHOUSE_STICKERBOOK_STAT_RESULT_CONTEXT_YEAR,
                mContextValue = 2,
                mTypeId = ResultType.CARDHOUSE_STICKERBOOK_STAT_RESULT_TYPE_BADGES,
                mValue = await HutManager.GetCardCountAsync(userId, DeckType.CARDHOUSE_DECK_STICKERBOOK, null, false, CardSubType.CARDHOUSE_CARD_TYPE_CUSTOM_BADGE)
            });
            stats.Add(new StickerBookStatResult
            {
                mContextId = ResultContext.CARDHOUSE_STICKERBOOK_STAT_RESULT_CONTEXT_YEAR,
                mContextValue = 2,
                mTypeId = ResultType.CARDHOUSE_STICKERBOOK_STAT_RESULT_TYPE_TROPHIES,
                mValue = await HutManager.GetCardCountAsync(userId, DeckType.CARDHOUSE_DECK_STICKERBOOK, null, false, TrophyTypes)
            });
        }

        if (request.mContextId == RequestContext.CARDHOUSE_STICKERBOOK_STATS_REQUEST_CONTEXT_YEAR)
        {
            var leagueCounts = await HutManager.GetLeagueCardCountsAsync(userId, DeckType.CARDHOUSE_DECK_STICKERBOOK, PlayerTypes);
            foreach (var leagueId in await HutHelper.GetAllLeagueIds())
            {
                var correction = 0;
                if (leagueId is 0 or 1 or 2) correction = 2; //why? that's what I am wondering too
                leagueCounts.TryGetValue(leagueId, out var counts);

                stats.Add(new StickerBookStatResult
                {
                    mContextId = ResultContext.CARDHOUSE_STICKERBOOK_STAT_RESULT_CONTEXT_YEAR,
                    mContextValue = leagueId,
                    mTypeId = ResultType.CARDHOUSE_STICKERBOOK_STAT_RESULT_TYPE_PLAYERS_BRONZE,
                    mValue = counts.Players + correction
                });

                stats.Add(new StickerBookStatResult
                {
                    mContextId = ResultContext.CARDHOUSE_STICKERBOOK_STAT_RESULT_CONTEXT_YEAR,
                    mContextValue = leagueId,
                    mTypeId = ResultType.CARDHOUSE_STICKERBOOK_STAT_RESULT_TYPE_KITS,
                    mValue = counts.Kits
                });

                stats.Add(new StickerBookStatResult
                {
                    mContextId = ResultContext.CARDHOUSE_STICKERBOOK_STAT_RESULT_CONTEXT_YEAR,
                    mContextValue = leagueId,
                    mTypeId = ResultType.CARDHOUSE_STICKERBOOK_STAT_RESULT_TYPE_BADGES,
                    mValue = counts.Badges
                });
            }

            stats.Add(new StickerBookStatResult
            {
                mContextId = ResultContext.CARDHOUSE_STICKERBOOK_STAT_RESULT_CONTEXT_YEAR,
                mContextValue = 12,
                mTypeId = ResultType.CARDHOUSE_STICKERBOOK_STAT_RESULT_TYPE_STADIA,
                mValue = await HutManager.GetCardCountAsync(userId, DeckType.CARDHOUSE_DECK_STICKERBOOK, null, false, CardSubType.CARDHOUSE_CARD_TYPE_CUSTOM_STADIUM)
            });

            stats.Add(new StickerBookStatResult
            {
                mContextId = ResultContext.CARDHOUSE_STICKERBOOK_STAT_RESULT_CONTEXT_YEAR,
                mContextValue = 13,
                mTypeId = ResultType.CARDHOUSE_STICKERBOOK_STAT_RESULT_TYPE_BALLS,
                mValue = await HutManager.GetCardCountAsync(userId, DeckType.CARDHOUSE_DECK_STICKERBOOK, null, false, CardSubType.CARDHOUSE_CARD_TYPE_STAFF_HEADCOACH)
            });

            stats.Add(new StickerBookStatResult
            {
                mContextId = ResultContext.CARDHOUSE_STICKERBOOK_STAT_RESULT_CONTEXT_YEAR,
                mContextValue = 14,
                mTypeId = ResultType.CARDHOUSE_STICKERBOOK_STAT_RESULT_TYPE_TROPHIES_OFFLINE,
                mValue = await HutManager.GetCardCountAsync(userId, DeckType.CARDHOUSE_DECK_STICKERBOOK, null, false, CardSubType.CARDHOUSE_CARD_TYPE_UNLOCKS_TROPHY_OFFLINE)
            });
            stats.Add(new StickerBookStatResult
            {
                mContextId = ResultContext.CARDHOUSE_STICKERBOOK_STAT_RESULT_CONTEXT_YEAR,
                mContextValue = 14,
                mTypeId = ResultType.CARDHOUSE_STICKERBOOK_STAT_RESULT_TYPE_TROPHIES_ONLINE,
                mValue = await HutManager.GetCardCountAsync(userId, DeckType.CARDHOUSE_DECK_STICKERBOOK, null, false, CardSubType.CARDHOUSE_CARD_TYPE_UNLOCKS_TROPHY_ONLINE)
            });
            stats.Add(new StickerBookStatResult
            {
                mContextId = ResultContext.CARDHOUSE_STICKERBOOK_STAT_RESULT_CONTEXT_YEAR,
                mContextValue = 14,
                mTypeId = ResultType.CARDHOUSE_STICKERBOOK_STAT_RESULT_TYPE_TROPHIES_LIVE,
                mValue = await HutManager.GetCardCountAsync(userId, DeckType.CARDHOUSE_DECK_STICKERBOOK, null, false, CardSubType.CARDHOUSE_CARD_TYPE_UNLOCKS_TROPHY_LIVE)
            });
            stats.Add(new StickerBookStatResult
            {
                mContextId = ResultContext.CARDHOUSE_STICKERBOOK_STAT_RESULT_CONTEXT_YEAR,
                mContextValue = 14,
                mTypeId = ResultType.CARDHOUSE_STICKERBOOK_STAT_RESULT_TYPE_TROPHIES_PLAYOFF,
                mValue = await HutManager.GetCardCountAsync(userId, DeckType.CARDHOUSE_DECK_STICKERBOOK, null, false, CardSubType.CARDHOUSE_CARD_TYPE_UNLOCKS_TROPHY_PLAYOFF)
            });
            stats.Add(new StickerBookStatResult
            {
                mContextId = ResultContext.CARDHOUSE_STICKERBOOK_STAT_RESULT_CONTEXT_YEAR,
                mContextValue = 14,
                mTypeId = ResultType.CARDHOUSE_STICKERBOOK_STAT_RESULT_TYPE_CONSUMABLES,
                mValue = await HutManager.GetCardCountAsync(userId, DeckType.CARDHOUSE_DECK_STICKERBOOK, null, false, ConsumablesTypes)
            });
            stats.Add(new StickerBookStatResult
            {
                mContextId = ResultContext.CARDHOUSE_STICKERBOOK_STAT_RESULT_CONTEXT_YEAR,
                mContextValue = 14,
                mTypeId = ResultType.CARDHOUSE_STICKERBOOK_STAT_RESULT_TYPE_LEGENDS,
                mValue = await HutManager.GetCardCountAsync(userId, DeckType.CARDHOUSE_DECK_STICKERBOOK, null, true, PlayerTypes)
            });
        }

        if (request.mContextId == RequestContext.CARDHOUSE_STICKERBOOK_STATS_REQUEST_CONTEXT_LEAGUE)
        {
            int leagueId = request.mValue;
            var teamPlayerCounts = await HutManager.GetTeamCardCountsAsync(userId, leagueId, DeckType.CARDHOUSE_DECK_STICKERBOOK, PlayerTypes);
            foreach (var teamId in teamPlayerCounts.Keys)
            {
                stats.Add(new StickerBookStatResult
                {
                    mContextId = ResultContext.CARDHOUSE_STICKERBOOK_STAT_RESULT_CONTEXT_TEAM,
                    mContextValue = teamId,
                    mTypeId = ResultType.CARDHOUSE_STICKERBOOK_STAT_RESULT_TYPE_PLAYERS,
                    mValue = teamPlayerCounts[teamId]
                });
            }

            var teamJerseyCounts = await HutManager.GetTeamCardCountsAsync(userId, leagueId, DeckType.CARDHOUSE_DECK_STICKERBOOK, CardSubType.CARDHOUSE_CARD_TYPE_CUSTOM_KIT);
            foreach (var teamId in teamJerseyCounts.Keys)
            {
                stats.Add(new StickerBookStatResult
                {
                    mContextId = ResultContext.CARDHOUSE_STICKERBOOK_STAT_RESULT_CONTEXT_TEAM,
                    mContextValue = teamId,
                    mTypeId = ResultType.CARDHOUSE_STICKERBOOK_STAT_RESULT_TYPE_KITS,
                    mValue = teamJerseyCounts[teamId]
                });
            }

            var teamLogoCounts = await HutManager.GetTeamCardCountsAsync(userId, leagueId, DeckType.CARDHOUSE_DECK_STICKERBOOK, CardSubType.CARDHOUSE_CARD_TYPE_CUSTOM_BADGE);
            foreach (var teamId in teamLogoCounts.Keys)
            {
                stats.Add(new StickerBookStatResult
                {
                    mContextId = ResultContext.CARDHOUSE_STICKERBOOK_STAT_RESULT_CONTEXT_TEAM,
                    mContextValue = teamId,
                    mTypeId = ResultType.CARDHOUSE_STICKERBOOK_STAT_RESULT_TYPE_BADGES,
                    mValue = teamLogoCounts[teamId]
                });
            }
        }

        if (request.mContextId == RequestContext.CARDHOUSE_STICKERBOOK_STATS_REQUEST_CONTEXT_NEW_CARDS_SCREEN)
        {
            stats.Add(new StickerBookStatResult
            {
                mContextId = ResultContext.CARDHOUSE_STICKERBOOK_STAT_RESULT_CONTEXT_YEAR,
                mContextValue = 2,
                mTypeId = ResultType.CARDHOUSE_STICKERBOOK_STAT_RESULT_TYPE_PLAYERS,
                mValue = await HutManager.GetCardCountAsync(userId, DeckType.CARDHOUSE_DECK_STICKERBOOK, null, false, PlayerTypes)
            });
            stats.Add(new StickerBookStatResult
            {
                mContextId = ResultContext.CARDHOUSE_STICKERBOOK_STAT_RESULT_CONTEXT_YEAR,
                mContextValue = 2,
                mTypeId = ResultType.CARDHOUSE_STICKERBOOK_STAT_RESULT_TYPE_KITS,
                mValue = await HutManager.GetCardCountAsync(userId, DeckType.CARDHOUSE_DECK_STICKERBOOK, null, false, CardSubType.CARDHOUSE_CARD_TYPE_CUSTOM_KIT)
            });
            stats.Add(new StickerBookStatResult
            {
                mContextId = ResultContext.CARDHOUSE_STICKERBOOK_STAT_RESULT_CONTEXT_YEAR,
                mContextValue = 2,
                mTypeId = ResultType.CARDHOUSE_STICKERBOOK_STAT_RESULT_TYPE_KITS_HOME,
                mValue = await HutManager.GetCardCountAsync(userId, DeckType.CARDHOUSE_DECK_STICKERBOOK, 0, false, CardSubType.CARDHOUSE_CARD_TYPE_CUSTOM_KIT)
            });
            stats.Add(new StickerBookStatResult
            {
                mContextId = ResultContext.CARDHOUSE_STICKERBOOK_STAT_RESULT_CONTEXT_YEAR,
                mContextValue = 2,
                mTypeId = ResultType.CARDHOUSE_STICKERBOOK_STAT_RESULT_TYPE_KITS_AWAY,
                mValue = await HutManager.GetCardCountAsync(userId, DeckType.CARDHOUSE_DECK_STICKERBOOK, 1, false, CardSubType.CARDHOUSE_CARD_TYPE_CUSTOM_KIT)
            });
            stats.Add(new StickerBookStatResult
            {
                mContextId = ResultContext.CARDHOUSE_STICKERBOOK_STAT_RESULT_CONTEXT_YEAR,
                mContextValue = 2,
                mTypeId = ResultType.CARDHOUSE_STICKERBOOK_STAT_RESULT_TYPE_BADGES,
                mValue = await HutManager.GetCardCountAsync(userId, DeckType.CARDHOUSE_DECK_STICKERBOOK, null, false, CardSubType.CARDHOUSE_CARD_TYPE_CUSTOM_BADGE)
            });
            stats.Add(new StickerBookStatResult
            {
                mContextId = ResultContext.CARDHOUSE_STICKERBOOK_STAT_RESULT_CONTEXT_YEAR,
                mContextValue = 2,
                mTypeId = ResultType.CARDHOUSE_STICKERBOOK_STAT_RESULT_TYPE_STADIA,
                mValue = await HutManager.GetCardCountAsync(userId, DeckType.CARDHOUSE_DECK_STICKERBOOK, null, false, CardSubType.CARDHOUSE_CARD_TYPE_CUSTOM_STADIUM)
            });
            stats.Add(new StickerBookStatResult
            {
                mContextId = ResultContext.CARDHOUSE_STICKERBOOK_STAT_RESULT_CONTEXT_YEAR,
                mContextValue = 2,
                mTypeId = ResultType.CARDHOUSE_STICKERBOOK_STAT_RESULT_TYPE_STAFF_HEADCOACH,
                mValue = await HutManager.GetCardCountAsync(userId, DeckType.CARDHOUSE_DECK_STICKERBOOK, null, false, CardSubType.CARDHOUSE_CARD_TYPE_STAFF_HEADCOACH)
            });
            stats.Add(new StickerBookStatResult
            {
                mContextId = ResultContext.CARDHOUSE_STICKERBOOK_STAT_RESULT_CONTEXT_YEAR,
                mContextValue = 2,
                mTypeId = ResultType.CARDHOUSE_STICKERBOOK_STAT_RESULT_TYPE_CONSUMABLES,
                mValue = await HutManager.GetCardCountAsync(userId, DeckType.CARDHOUSE_DECK_STICKERBOOK, null, false, ConsumablesTypes)
            });
            stats.Add(new StickerBookStatResult
            {
                mContextId = ResultContext.CARDHOUSE_STICKERBOOK_STAT_RESULT_CONTEXT_YEAR,
                mContextValue = 2,
                mTypeId = ResultType.CARDHOUSE_STICKERBOOK_STAT_RESULT_TYPE_CONSUMABLES_CONTRACT,
                mValue = await HutManager.GetCardCountAsync(userId, DeckType.CARDHOUSE_DECK_STICKERBOOK, null, false, CardSubType.CARDHOUSE_CARD_TYPE_CONTRACT_PLAYER)
            });
            stats.Add(new StickerBookStatResult
            {
                mContextId = ResultContext.CARDHOUSE_STICKERBOOK_STAT_RESULT_CONTEXT_YEAR,
                mContextValue = 2,
                mTypeId = ResultType.CARDHOUSE_STICKERBOOK_STAT_RESULT_TYPE_CONSUMABLES_TRAINING,
                mValue = await HutManager.GetCardCountAsync(userId, DeckType.CARDHOUSE_DECK_STICKERBOOK, null, false, TrainingTypes)
            });
            stats.Add(new StickerBookStatResult
            {
                mContextId = ResultContext.CARDHOUSE_STICKERBOOK_STAT_RESULT_CONTEXT_YEAR,
                mContextValue = 2,
                mTypeId = ResultType.CARDHOUSE_STICKERBOOK_STAT_RESULT_TYPE_CONSUMABLES_HEALING,
                mValue = await HutManager.GetCardCountAsync(userId, DeckType.CARDHOUSE_DECK_STICKERBOOK, null, false, HealingTypes)
            });
        }

        // AHSD asks for the Auction Assistant's prices of the card VALU names (its DBID).
        var history = request.mAuctionHistory
            ? await HutTradeManager.AuctionHistory(new[] { request.mValue })
            : new List<AHCardData>();
        return new StickerBookStats2Response { mStats = stats, mTotals = new List<StickerBookStatTotals>(), mAuctionHistory = history };
    }


    public override async Task<StickerBookSearchResponse> StickerBookSearchAsync(StickerBookSearchRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);
        // if (request.mBASE >= 1) throw new NotImplementedException();
        List<CardData> cardDatas = await HutManager.GetCardList(userId, request);

        return new StickerBookSearchResponse
        {
            mSearchResults = cardDatas,
            mAuctionHistory = request.mAuctionHistory
                ? await HutTradeManager.AuctionHistory(cardDatas.Select(c => (int)c.mCardDbId).Distinct().ToList())
                : new List<AHCardData>(),
        };
    }

    public override async Task<StickerBookCardResponse> StickerBookCardAsync(StickerBookCardRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);
        var card = await GetOwnedCard(request.mCardId, userId);
        await HutCardFactory.CreateOrUpdateCard(card.Card, userId, DeckType.CARDHOUSE_DECK_STICKERBOOK);
        var generalInfo = await HutManager.GetGeneralInfo(userId);
        switch (card.DeckType)
        {
            case DeckType.CARDHOUSE_DECK_ESCROW:
            {
                await HutManager.IncrementVersionInfo(userId, HutManager.VersionType.Escrow);
                if (request.mSwapCardId != 0)
                {
                    var swapCard = await GetOwnedCard(request.mSwapCardId, userId);
                    await HutCardFactory.CreateOrUpdateCard(swapCard.Card, userId, DeckType.CARDHOUSE_DECK_ESCROW);
                }

                break;
            }
            case DeckType.CARDHOUSE_DECK_UNASSIGNED:
            {
                await HutManager.IncrementVersionInfo(userId, HutManager.VersionType.Unassigned);
                if (request.mSwapCardId != 0)
                {
                    var swapCard = await GetOwnedCard(request.mSwapCardId, userId);
                    await HutCardFactory.CreateOrUpdateCard(swapCard.Card, userId, DeckType.CARDHOUSE_DECK_UNASSIGNED);
                }

                break;
            }
            default: throw new NotImplementedException();
        }

        var versionInfo = await HutManager.GetVersionInfo(userId);

        return new StickerBookCardResponse
        {
            mTotalCredits = generalInfo.Value.mCredits,
            mVersionInfo = versionInfo.Value
        };
    }


    public override async Task<ISSearchResponse> ISSearchAsync(ISSearchRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);
        return await HutTradeManager.SearchTradesAsync(request, userId);
    }

    public override async Task<ISStartResponse> ISStartAsync(ISStartRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);
        var tradeId = await HutTradeManager.InsertTrade(request, userId, UltimateTeam.Server.GetUserNameByUserId(userId));

        return new ISStartResponse
        {
            mTradeId = tradeId
        };
    }

    public override async Task<ISOfferTradeResponse> ISOfferTradeAsync(ISOfferTradeRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);
        var result = await HutTradeManager.InsertOffer(request, userId);

        if (result.Exception != null)
        {
            throw new BlazeRpcException(result.Exception.ErrorCode);
        }

        return new ISOfferTradeResponse
        {
            mOfferId = result.OfferId
        };
    }

    public override async Task<ISWatchListResponse> ISWatchListAsync(ISWatchListRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);
        var tradeInfos = await HutTradeManager.GetWatchedTrades(userId);
        return new ISWatchListResponse
        {
            mTradeResults = tradeInfos,
            mTotalCount = tradeInfos.Count
        };
    }

    public override async Task<ISWatchTradeResponse> ISWatchTradeAsync(ISWatchTradeRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);
        await HutTradeManager.InsertWatching(request.mTradeId, userId);
        return new ISWatchTradeResponse();
    }

    public override async Task<ISRemoveWatchResponse> ISRemoveWatchAsync(ISRemoveWatchRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);
        await HutTradeManager.RemoveWatching(request, userId);
        return new ISRemoveWatchResponse();
    }

    public override async Task<ISViewTradeResponse> ISViewTradeAsync(ISViewTradeRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);
        var result = await HutTradeManager.ViewTradeAsync(request, userId);

        if (result.Exception != null)
        {
            throw new BlazeRpcException(result.Exception.ErrorCode);
        }

        return result.Response;
    }

    public override async Task<ISAdminOfferResponse> ISAdminOfferAsync(ISAdminOfferRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);
        var tradeId = await HutTradeManager.GetTradeId(request.mOfferId);
        // Only the seller decides on the offers made for their card.
        if (tradeId == 0 || await HutTradeManager.GetTradeSeller(tradeId) != userId)
            throw new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_NO_SUCH_TRADE);
        BlazeRpcException? exception;
        switch (request.mOfferState)
        {
            case OfferState.CARDHOUSE_OFFERSTATE_ACCEPTED:
                exception = await HutTradeManager.AdminAcceptOffer(tradeId, request.mOfferId);
                break;
            case OfferState.CARDHOUSE_OFFERSTATE_REJECTED:
                exception = await HutTradeManager.AdminRejectOffer(request.mOfferId);
                break;
            default: throw new NotImplementedException();
        }

        if (exception != null) throw exception;
        return new ISAdminOfferResponse();
    }

    public override async Task<ISGetOffersResponse> ISGetOffersAsync(ISGetOffersRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID); // signed-in players only
        var offers = await HutTradeManager.SearchOffersAsync(request, userId);
        return new ISGetOffersResponse
        {
            mOfferList = offers,
            mTotalCount = offers.Count,
        };
    }

    public override async Task<ActivateCardResponse> ActivateCardAsync(ActivateCardRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);

        var target = await GetOwnedCard(request.mCardId, userId);
        // A jersey card's state is the client's guess (60 for every kit): a kit is the club's
        // home or away jersey as the card is (its formation byte: 1 away), a logo its logo.
        var state = target.Card.mCardSubTypeId switch
        {
            CardSubType.CARDHOUSE_CARD_TYPE_CUSTOM_KIT => target.Card.mFormationId == 1
                ? CardState.CARDHOUSE_CARDSTATE_ACTIVE_AWAY_KIT
                : CardState.CARDHOUSE_CARDSTATE_ACTIVE_HOME_KIT,
            CardSubType.CARDHOUSE_CARD_TYPE_CUSTOM_BADGE => CardState.CARDHOUSE_CARDSTATE_ACTIVE_BADGE,
            _ => request.mActiveState,
        };
        // Only a listing or an offer puts a card up for trade.
        if (state == CardState.CARDHOUSE_CARDSTATE_ONLINESWAP) throw new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_UNKNOWN);

        var cardList = await HutManager.GetCardList(userId, DeckType.CARDHOUSE_DECK_STICKERBOOK, state);
        var previousActive = cardList.FirstOrDefault();
        if (previousActive.mCardId != 0 && previousActive.mCardId != target.Card.mCardId)
        {
            previousActive.mCardStateId = CardState.CARDHOUSE_CARDSTATE_FREE;
            await HutCardFactory.CreateOrUpdateCard(previousActive, userId);
        }

        target.Card.mCardStateId = state;
        await HutCardFactory.CreateOrUpdateCard(target.Card, userId);

        return new ActivateCardResponse
        {
            mCardId = request.mCardId
        };
    }

    private static int debugCounter2 = 0;

    public override async Task<TournamentListResponse> TournamentListRequestAsync(NullStruct request, BlazeRpcContext context)
    {
        //For now, we just do singleplayer tournaments
        //Multiplayer tournaments require some more effort to implement...
        return new TournamentListResponse
        {
            mServerTime = UltimateTeam.TimeNowSeconds(),
            mTournaments = UltimateTeam.TournamentConfig.Tournaments.Select(tourney => tourney.TournamentInfo).ToList(),
        };
    }


    public override async Task<TournamentSaveDataResponse> TournamentSaveDataRequestAsync(TournamentSaveDataRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);
        // Offline and online: one row each per club (any other type would be one more for good).
        if (request.mTournamentType is not (SaveTournamentType.CARDHOUSE_STT_OFFLINE or SaveTournamentType.CARDHOUSE_STT_ONLINE))
            throw new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_UNKNOWN);

        await HutTournamentManager.SaveTournament(request, userId);
        return new TournamentSaveDataResponse();
    }

    public override async Task<TournamentLoadDataResponse> TournamentLoadDataRequestAsync(TournamentLoadDataRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);
        byte[] tournamentData = await HutTournamentManager.LoadTournamentData(request, userId);
        if (tournamentData.Length <= 0) throw new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_NO_TOURNAMENT_DATA);

        return new TournamentLoadDataResponse
        {
            mData = tournamentData
        };
    }

    public override async Task<ApplyCardResponse> ApplyCardAsync(ApplyCardRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);

        if (request.mTargetCards.Count > 1) throw new NotImplementedException();

        var target = await HutManager.GetCard(request.mTargetCards[0], userId);
        var consumable = await HutManager.GetCard(request.mCardId, userId);
        // A card up for trade is neither improved nor used up (HardDelete below refuses the
        // consumable then; the target is checked here, before the consumable is gone).
        if (target.Card.mCardId == 0 || consumable.Card.mCardId == 0 ||
            target.Card.mCardStateId == CardState.CARDHOUSE_CARDSTATE_ONLINESWAP)
            throw new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_UNKNOWN);

        var updated = target.Card;
        List<int>? training = null;

        switch (consumable.Card.mCardSubTypeId)
        {
            case var subtype when TrainingPlayerTypes.Contains(subtype) || TrainingGoalieTypes.Contains(subtype):
            {
                // The card's own training (as read it holds its coach's too: HutCoach), saved by
                // itself below: CreateOrUpdateCard leaves list_training_cards alone.
                var trainingCard = await UltimateDatabase.GetTrainingCardByDbIdAsync(consumable.Card.mCardDbId);
                training = HutHelper.Train(await HutManager.GetTraining(updated.mCardId), trainingCard.AttributeSlot,
                    trainingCard.Amount);
                updated.mListTrainingCards = training;
                HutCoach.AddTo(ref updated, userId);
                break;
            }
            case CardSubType.CARDHOUSE_CARD_TYPE_CONTRACT_PLAYER:
                var contractCard = await UltimateDatabase.GetContractCardByDbIdAsync(consumable.Card.mCardDbId);
                updated.mUsesRemaining = (byte)Math.Clamp(updated.mUsesRemaining + contractCard.Value, 0, byte.MaxValue);
                break;
            case var subtype when HealingTypes.Contains(subtype):
                var healingCard = await UltimateDatabase.GetHealingCardByDbIdAsync(consumable.Card.mCardDbId);
                updated.mInjuryGames = healingCard.Amount >= updated.mInjuryGames ? (byte)0 : (byte)(updated.mInjuryGames - healingCard.Amount);
                break;
            case var subtype when TrainingPositionTypes.Contains(subtype):
                var trainingCardMovePosition = await UltimateDatabase.GetTrainingCardByDbIdAsync(consumable.Card.mCardDbId);
                var destinationPositionId = trainingCardMovePosition.IndexedConsumableId;
                updated.mPreferredPositionId = (byte)destinationPositionId;
                updated.mFormationId = (byte)destinationPositionId;
                updated.mCardSubTypeId = (CardSubType)destinationPositionId;
                break;
            case ChangeTeam:
                // The game itself allows it on any card: one it does nothing for is kept.
                var team = (await UltimateDatabase.GetTrainingCardByDbIdAsync(consumable.Card.mCardDbId)).Amount;
                if (!await HutManager.ChangeTeam(userId, updated.mCardId, consumable.Card.mCardId, team))
                    throw new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_UNKNOWN);
                updated.mTeamId = (uint)team;
                return new ApplyCardResponse
                {
                    mCardId = request.mCardId, mCardDataList = new List<CardData> { updated }, mUserId = 0
                };
            default: throw new NotImplementedException();
        }

        // Applied only with a consumable this call used up (not one a second call already used).
        if (!await HutManager.HardDelete(userId, consumable.Card.mCardId))
            throw new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_UNKNOWN);
        // Saved only now: two calls with one training card would otherwise both add its boost.
        if (training != null) await HutManager.SetTraining(updated.mCardId, training);
        await HutCardFactory.CreateOrUpdateCard(updated, userId);

        return new ApplyCardResponse
        {
            mCardId = request.mCardId,
            mCardDataList = new List<CardData>
            {
                updated
            },
            mUserId = 0
        };
    }

    public override async Task<ApplySalaryCapResponse> ApplySalaryCapAsync(ApplySalaryCapRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);
        var target = await GetOwnedCard(request.mPlayerCardId, userId);

        var updated = target.Card;
        updated.mSalaryCap = request.mSalaryCap;
        await HutCardFactory.CreateOrUpdateCard(updated, userId);

        return new ApplySalaryCapResponse
        {
            mPlayerCardId = request.mPlayerCardId,
            mSalaryCap = request.mSalaryCap,
            mUserId = 0
        };
    }

    private ConcurrentDictionary<long, bool> _onlineGames = new();
    // A club's season game being played (its Blaze game id, 0 for none), and the last one counted:
    // one game counts once.
    private ConcurrentDictionary<long, long> _seasonGames = new();
    private ConcurrentDictionary<long, long> _lastSeasonGame = new();

    public override async Task<MatchRegisterStartResponse> MatchRegisterStartAsync(MatchRegisterStartRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);
        if (request.mOnlineGame == 1)
        {
            _onlineGames[userId] = true;
        }
        else
        {
            _onlineGames[userId] = false;
        }
        _seasonGames[userId] = request.mOnlineGame == 1 &&
                               (UltimateTeam.IsSeasonGame?.Invoke(userId, request.mGameId) ?? false)
            ? request.mGameId : 0;

        return new MatchRegisterStartResponse();
    }

    public override async Task<NumericResponse> MatchRegisterFinishAsync(MatchRegisterFinishRequest request, BlazeRpcContext context)
    {
        return new NumericResponse();
    }

    // The Online Seasons post-game screen asks this once the club's season has loaded; a failure
    // shows "Season data cannot be retrieved" and left the player stuck behind a spinner. A
    // game's coins and season reward are paid at playGame ENDING (SportsSeasonsComponent.RecordResult),
    // so there is no extra consumable or pack: 0 = none.
    public override Task<GetGameRewardsResponse> GetGameRewardsAsync(GetGameRewardsRequest request, BlazeRpcContext context)
    {
        return Task.FromResult(new GetGameRewardsResponse { mGameId = request.mGameId });
    }

    // playedGameReward (306): sent after a single player game's playGame ENDING (seen after a Team
    // of the Week challenge). The game's coins are paid at ENDING, so no extra reward: an empty
    // answer. Unanswered it was an ERR_COMMAND_NOT_FOUND on the way out of the game.
    public override Task<PlayedGameRewardResponse> PlayedGameRewardAsync(PlayedGameRewardRequest request, BlazeRpcContext context)
    {
        return Task.FromResult(new PlayedGameRewardResponse());
    }

    // The HUT REWARDS popup's 7 days, each its coins (HutDailyReward; login pays them).
    public override Task<GetDailyRewardsInfoResponse> GetDailyRewardsInfoAsync(GetDailyRewardsInfoRequest request, BlazeRpcContext context)
    {
        return Task.FromResult(new GetDailyRewardsInfoResponse
        {
            mRewards = HutDailyReward.Coins.Select(n => (ushort)n).ToList()
        });
    }

    // Extras > Redeem Coin Reward sends it twice: MISC_COINS (NHL Moments Live's rewards: that service is
    // gone, so none), then PLAY_OUTSIDE_HUT with the coins the game's other modes earned (PARM). The game
    // takes COIN off that balance and shows what is left, so an empty answer paid nothing. Extras >
    // Returning User Reward sends PERSISTENCE (no earlier HUT here: none).
    public override async Task<SetSpecialRewardResponse> SetSpecialRewardAsync(SetSpecialRewardRequest request, BlazeRpcContext context)
    {
        if (request.mRewardFlag != RewardFlag.CARDHOUSE_REWARD_FLAG_PLAY_OUTSIDE_HUT) return new SetSpecialRewardResponse();
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);
        return new SetSpecialRewardResponse { mCoins = await HutOutsideCoins.Pay(userId, request.mPARM) };
    }

    public override async Task<ChangePlayersResponse> ChangePlayersAsync(ChangePlayersRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);

        // One card at a time: the list is the client's, as long as it likes.
        foreach (var loopVar in request.mCardDataList)
        {
            // Only the caller's own cards, and not one up for trade (it stays as it was listed).
            var cardResult = await HutManager.GetCard(loopVar.mCardId, userId);
            if (cardResult.Card.mCardId == 0 || cardResult.Card.mCardStateId == CardState.CARDHOUSE_CARDSTATE_ONLINESWAP) continue;
            CardData cardData = cardResult.Card;

            // No contracts: a player never uses one up (UltimateTeam.PlayerContracts).
            if (cardData.mCardSubTypeId <= CardSubType.CARDHOUSE_CARD_TYPE_PLAYER_GK)
                cardData.mUsesRemaining = UltimateTeam.PlayerContracts;
            if (UltimateTeam.Sandbox)
            {
                // Injuries do not carry over.
                cardData.mInjuryGames = 0;
                cardData.mInjuryType = 0;
            }
            else
            {
                cardData.mInjuryGames = loopVar.mInjuryGames;
                cardData.mInjuryType = loopVar.mInjuryType;
            }
            // A player's game stats; a consumable's STAT holds its face amount
            // (HutCardFactory.TrainingFaceStat) and stays.
            if (cardData.mCardSubTypeId <= CardSubType.CARDHOUSE_CARD_TYPE_PLAYER_GK)
                cardData.mListStats = loopVar.mListStats;

            await HutCardFactory.CreateOrUpdateCard(cardData, userId);
        }

        return new ChangePlayersResponse();
    }

    // One of the caller's cards, or the request fails (an id of a card that is gone, or another
    // club's).
    private static async Task<(CardData Card, DeckType DeckType)> GetOwnedCard(long cardId, long userId)
    {
        var card = await HutManager.GetCard(cardId, userId);
        if (card.Card.mCardId == 0) throw new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_UNKNOWN);
        return card;
    }

    public static CardSubType ToCardSubType(TournamentType type)
    {
        return type switch
        {
            TournamentType.CARDHOUSE_TOURNAMENTTYPE_OFFLINE => CardSubType.CARDHOUSE_CARD_TYPE_UNLOCKS_TROPHY_OFFLINE,
            TournamentType.CARDHOUSE_TOURNAMENTTYPE_ONLINE => CardSubType.CARDHOUSE_CARD_TYPE_UNLOCKS_TROPHY_ONLINE,
            TournamentType.CARDHOUSE_TOURNAMENTTYPE_LIVE_OFFLINE => CardSubType.CARDHOUSE_CARD_TYPE_UNLOCKS_TROPHY_LIVE,
            TournamentType.CARDHOUSE_TOURNAMENTTYPE_LIVE_ONLINE => CardSubType.CARDHOUSE_CARD_TYPE_UNLOCKS_TROPHY_LIVE,
            TournamentType.CARDHOUSE_TOURNAMENTTYPE_PLAYOFF => CardSubType.CARDHOUSE_CARD_TYPE_UNLOCKS_TROPHY_PLAYOFF,
            _ => throw new ArgumentOutOfRangeException(nameof(type), type, null)
        };
    }

    private static readonly ConcurrentDictionary<long, bool> _kitsChecked = new();
    private ConcurrentDictionary<long, uint> _userIdStartedTimeStampMap = new();
    // The cards a club started its game with (playGame STARTING): their training ends with it.
    private readonly ConcurrentDictionary<long, List<long>> _gameCards = new();

    public override async Task<PlayGameResponse> PlayGameAsync(PlayGameRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);

        if (request.mMatchResult > MatchResult.CARDHOUSE_MATCHRESULT_LOST_CUP) throw new NotImplementedException();

        var created = false;
        if (request.mState == PlayGameState.CARDHOUSE_PGSTATE_ENDING)
        {
            // Training lasts one game (the game's own rule: "These training boosts only last one
            // game by default"; there are no Training Duration items): the players of this game
            // lose theirs. The head coach's boosts are not training and stay. At every end, its
            // start seen or not: clearing only ever takes boosts away.
            var played = new HashSet<long>(request.mGameCards ?? new List<long>());
            if (_gameCards.TryRemove(userId, out var started)) played.UnionWith(started);
            await HutManager.ClearTraining(userId, played);
        }
        // A result counts once per game: at its end, for a game whose start (STARTING) was seen.
        if (request.mState == PlayGameState.CARDHOUSE_PGSTATE_ENDING &&
            _userIdStartedTimeStampMap.TryRemove(userId, out var startedTimeStamp))
        {
            switch (request.mMatchResult)
            {
                case MatchResult.CARDHOUSE_MATCHRESULT_WON: await HutHelper.IncrementGeneralInfo(userId, HutHelper.Outcome.WIN); break;
                case MatchResult.CARDHOUSE_MATCHRESULT_LOST: await HutHelper.IncrementGeneralInfo(userId, HutHelper.Outcome.LOSS); break;
                case MatchResult.CARDHOUSE_MATCHRESULT_DRAW: await HutHelper.IncrementGeneralInfo(userId, HutHelper.Outcome.OTL); break;
                case MatchResult.CARDHOUSE_MATCHRESULT_WON_CUP: await HutHelper.IncrementGeneralInfo(userId, HutHelper.Outcome.WIN); break;
                case MatchResult.CARDHOUSE_MATCHRESULT_LOST_CUP: await HutHelper.IncrementGeneralInfo(userId, HutHelper.Outcome.LOSS); break;
            }

            // A tournament game (HutTournamentRuns) moves the club's bracket on and is not a season
            // game. The game sends its TID with a win only (a loss comes with 0), so the tournament
            // is the one its start or its eligibility check named.
            _trnGame.TryRemove(userId, out var startedTid);
            var trnTid = request.mTournamentId > 0 ? (int)request.mTournamentId : startedTid;
            var won = request.mMatchResult is MatchResult.CARDHOUSE_MATCHRESULT_WON or MatchResult.CARDHOUSE_MATCHRESULT_WON_CUP;
            Logger.Info($"HUT: {userId} game ended: result {request.mMatchResult}, tournament {trnTid} (sent {request.mTournamentId})");
            var trn = trnTid > 0 ? await HutTournamentRuns.Record(userId, trnTid, won, UltimateTeam.TakeGameGoals?.Invoke(userId)) : null;

            // A season game counts once, however often its end is reported.
            if (_seasonGames.TryRemove(userId, out var seasonGame) && seasonGame != 0 && trn == null &&
                !(_lastSeasonGame.TryGetValue(userId, out var last) && last == seasonGame) &&
                UltimateTeam.SeasonGameFinished != null)
            {
                _lastSeasonGame[userId] = seasonGame;
                await UltimateTeam.SeasonGameFinished(userId, request.mMatchResult);
            }

            // A game of 4 minutes at least (short periods count; quitting at once does not).
            if (!UltimateTeam.Sandbox && UltimateTeam.TimeNowSeconds() >= startedTimeStamp + 240)
            {
                // The Game Awards screen's Total Coins: the client adds up its awards (Completion,
                // Skill Bonus, Fan Appreciation; HutConfig.Awards) and sends the total, so the club
                // gets what the screen shows. More than every award at its cap is not the client's.
                // An online game pays Values[1] % (ZamboniUltimateTeam's online multiplier): the
                // client scales its award rates by it (getConfig CFGL slot 1, online/client/hut/
                // hut_coins.cpp), so its CRED is already the online amount, capped at the most times it.
                var online = _onlineGames.TryRemove(userId, out var isOnline) && isOnline;
                var max = (long)UltimateTeam.HutConfig.MaxGameCredits();
                if (online) max = max * UltimateTeam.HutConfig.OnlinePercent() / 100;
                // A tournament game's awards are its round's multiplier more (TBNS: the client's
                // "Tournament Bonus" line).
                if (trn is { } r) max = max * HutTournamentRuns.RoundBonus[Math.Min(r.Stage, 3)] / 100;
                var credits = (int)Math.Clamp((long)request.mCredits, 0, max);
                // An offline game counts against the day's limit (HutOfflineCoins); an online one never.
                var paid = credits;
                if (online) await HutHelper.Deposit(userId, credits);
                else paid = await HutOfflineCoins.Deposit(userId, credits);
                Logger.Info($"HUT: {userId} game awards {request.mCredits} coins, {paid} paid{(online ? " (online)" : paid < credits ? " (the day's offline limit)" : "")}");
            }

            // Only a tournament of tournaments.yml gives a trophy (an id the client makes up does not).
            // The cup: the client's WON_CUP, or the final of the club's run won. It pays the
            // tournament's Coin Bonus (Prize) besides its trophy, for a game long enough to pay.
            var tournament = UltimateTeam.TournamentConfig.Tournaments.FirstOrDefault(t => t.TournamentId == trnTid);
            var cup = request.mMatchResult == MatchResult.CARDHOUSE_MATCHRESULT_WON_CUP || trn is { Cup: true };
            if (tournament != null && cup && !UltimateTeam.Sandbox && UltimateTeam.TimeNowSeconds() >= startedTimeStamp + 240)
            {
                Logger.Info($"HUT: {userId} won tournament {trnTid}: {tournament.Prize} coins");
                await HutHelper.Deposit(userId, tournament.Prize);
            }
            if (tournament != null && cup)
            {
                // The hub's "Tournament Wins" is club stat 11.
                await HutManager.IncrementStat(userId, HutHelper.TournamentWinsStat);
                await HutManager.IncrementVersionInfo(userId, HutManager.VersionType.General);
                // Looked up by the id it is made with, so a second cup adds to the first.
                var trophyDbId = (uint)tournament.TrophyCardDbId;
                var card = await HutManager.GetCard(trophyDbId, userId);
                if (card.Card.mCardId == 0)
                {
                    created = true;
                    await HutCardFactory.CreateNonPlayerCard(userId, trophyDbId, ToCardSubType(request.mTournamentType));
                }
                else
                {
                    var updated = card.Card;
                    updated.mUsesRemaining = (byte)(card.Card.mUsesRemaining + 1);
                    await HutCardFactory.CreateOrUpdateCard(updated, userId, card.DeckType);
                }
            }
        }

        if (request.mState == PlayGameState.CARDHOUSE_PGSTATE_STARTING)
        {
            _userIdStartedTimeStampMap[userId] = UltimateTeam.TimeNowSeconds();
            _gameCards[userId] = request.mGameCards ?? new List<long>();
            // A tournament game: named by the start, or else by an eligibility check (trnmnt 908) in
            // the last 15 minutes before an online game. Taken either way.
            var isChecked = _trnChecked.TryRemove(userId, out var check) && UltimateTeam.TimeNowSeconds() < check.At + 900;
            var tid = request.mTournamentId > 0 ? (int)request.mTournamentId
                : isChecked && _onlineGames.TryGetValue(userId, out var onl) && onl ? check.Tid : 0;
            if (tid > 0) _trnGame[userId] = tid; else _trnGame.TryRemove(userId, out _);
            Logger.Info($"HUT: {userId} game started: tournament {tid} (sent {request.mTournamentId})");
        }

        var generalInfo = await HutManager.GetGeneralInfo(userId);
        var versionInfo = await HutManager.GetVersionInfo(userId);

        return new PlayGameResponse
        {
            mBonusAwarded = 1,
            mCredits = generalInfo.Value.mCredits,
            mGoldenTickets = request.mGoldenTickets,
            mPrestige = request.mPrestige,
            mTrophyCardCreated = created ? (byte)1 : (byte)0,
            mVersionInfo = versionInfo.Value
        };
    }


    public override async Task<SquadLoadActiveResponse> SquadLoadActiveAsync(SquadLoadActiveRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);
        await HutCoach.Refresh(userId);
        var squadList = await HutManager.GetSquadList(userId);
        if (squadList.Count <= 0) throw new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_UNKNOWN);
        var activeSquad = await HutManager.GetSquad(userId, squadList[0].mSquadId, false)
                          ?? throw new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_UNKNOWN);
        List<CardData> activeCards = new();
        activeCards.AddRange(await HutManager.GetCardList(userId, DeckType.CARDHOUSE_DECK_STICKERBOOK, CardState.CARDHOUSE_CARDSTATE_ACTIVE_BADGE));
        activeCards.AddRange(await HutManager.GetCardList(userId, DeckType.CARDHOUSE_DECK_STICKERBOOK, CardState.CARDHOUSE_CARDSTATE_ACTIVE_AWAY_KIT));
        activeCards.AddRange(await HutManager.GetCardList(userId, DeckType.CARDHOUSE_DECK_STICKERBOOK, CardState.CARDHOUSE_CARDSTATE_ACTIVE_HOME_KIT));
        activeCards.AddRange(await HutManager.GetCardList(userId, DeckType.CARDHOUSE_DECK_STICKERBOOK, CardState.CARDHOUSE_CARDSTATE_ACTIVE_STADIUM));

        return new SquadLoadActiveResponse
        {
            mActiveCards = activeCards,
            mAuctionHistory = await Prices(activeCards.Concat(activeSquad.mPlayers ?? new List<CardData>())),
            mSquadInfo = activeSquad,
            mTargetUserId = request.mTargetUserId,
        };
    }

    public override async Task<SquadSearchResponse> SquadSearchAsync(SquadSearchRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);
        return new SquadSearchResponse
        {
            mResultList = await HutManager.GetAllSquadsAsOfflineOpponents(userId)
        };
    }

    public override async Task<SquadLoadResponse> SquadLoadAsync(SquadLoadRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);
        var makeActive = true;
        if (request.mUserId != null && request.mUserId >= 1)
        {
            userId = request.mUserId;
            makeActive = false;
        }

        // Another club with no squad id (Stats > Leaderboards' "play this team", which knows the
        // row's club alone): its active squad (listed first). Unanswered the game said "This team
        // does not have a valid roster".
        var squadId = request.mSquadId;
        if (!makeActive && squadId < 1)
        {
            var list = await HutManager.GetSquadList(userId);
            // Without its goalie (sold since) it would play with six skaters: no valid roster either.
            if (list.Count == 0 || !await HutManager.HasFullLineup(userId, list[0].mSquadId))
                throw new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_UNKNOWN);
            squadId = list[0].mSquadId;
        }

        await HutCoach.Refresh(userId, makeActive ? squadId : 0);
        var squadPromise = await HutManager.GetSquad(userId, squadId, makeActive);
        if (squadPromise == null) throw new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_UNKNOWN);
        // The game shows this as the club's name (single player's opponent, the online lobby):
        // the club's own name, not its squad's ("Squad 1").
        var gamerInfo = await HutManager.GetGamerInfo(userId);

        return new SquadLoadResponse
        {
            mChemistry = (int)squadPromise.Value.mChemistry,
            mCHNG = (int)squadPromise.Value.mCHNG,
            mFormation = (int)squadPromise.Value.mFormationId,
            mJerseyAwayDbId = squadPromise.Value.mJerseyAwayDbId,
            mJerseyHomeDbId = squadPromise.Value.mJerseyHomeDbId,
            mJerseyAwayAsset = squadPromise.Value.mJerseyAwayAsset,
            mJerseyHomeAsset = squadPromise.Value.mJerseyHomeAsset,
            mLines = squadPromise.Value.mLines,
            mLogoCardDbId = UltimateTeam.LogoOf(squadPromise.Value.mLogoCardDbId),
            mManager = squadPromise.Value.mManager,
            mTeamName = gamerInfo?.mTeamName ?? squadPromise.Value.mSquadName,
            mPlayers = squadPromise.Value.mPlayers,
            mStarRating = (int)squadPromise.Value.mStarRating,
            mSquadId = squadPromise.Value.mSquadId,
            mStadiumDbId = squadPromise.Value.mStadiumDbId,
            mTeamAbbreviation = squadPromise.Value.mTeamAbbreviation,
            mUserId = request.mUserId,
        };
    }

    public override async Task<CreatePackResponse> CreatePackAsync(CreatePackRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);

        // A pack of the store by its store id; one off the shelf (the starter pack) by its type.
        var packs = UltimateTeam.PackConfig.Packs;
        var pack = packs.FirstOrDefault(pack => pack.State != 0 && pack.PackStoreId == (int)request.mPackType)
                   ?? packs.FirstOrDefault(pack => pack.PackId == (int)request.mPackType);
        if (pack == null) throw new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_NOT_IMPLEMENTED);
        // One off the shelf (free) is a new club's only: a club that has players has had it.
        if (pack.State == 0 && await HutManager.HasPlayerCards(userId))
            throw new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_NOT_IMPLEMENTED);

        var cards = await HutPackFactory.OpenPackAsync(pack, userId);
        if (cards == null) throw new BlazeRpcException(Blaze3RpcError.CARDHOUSE_ERR_NOT_ENOUGH_CREDITS);
        // A club without a logo (a new one: the Starter Pack) gets its owner's favourite team's
        // logo and home/away jerseys, active, in its collection (online/client/hut/hut_favorite.cpp
        // tags DCID with the team); not in the pack, as the game never finishes showing them.
        await HutFavoriteTeam.GiveIfNone(userId, request.mCardDbId);
        var duplicates = await HutManager.FindDuplicates(userId, cards);

        var versionInfo = await HutManager.GetVersionInfo(userId);

        return new CreatePackResponse
        {
            mCardDataList = cards,
            mDuplicateCardIdPairList = duplicates,
            mNumCards = cards.Count,
            mNumPackPurchased = 0,
            mRandPackType = 0,
            mVersionInfo = versionInfo.Value
        };
    }

    public override async Task<GetFriendHistoryResponse> GetFriendHistoryAsync(NumericRequest request, BlazeRpcContext context)
    {
        UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID); // signed-in players only
        return new GetFriendHistoryResponse
        {
            mHistoryList = await HutManager.QueryTeamStats(UltimateTeam.HutConfig.Values[0])
        };
    }

    public override async Task<GetFriendGameListResponse> GetFriendGameListAsync(GetFriendGameListRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);

        return new GetFriendGameListResponse
        {
            mGameList = await HutManager.QueryFriendGameList(userId, request)
        };
    }

    public override async Task<GetPersistenceInfoResponse> GetPersistenceInfoAsync(NumericRequest request, BlazeRpcContext context)
    {
        var userId = UltimateTeam.Server.GetUserIdByConnectionId(context.Connection.ID);

        return new GetPersistenceInfoResponse
        {
            mEST = 0,
            mVLUE = 10,
        };
    }

    public override async Task<NullStruct> StorePlayAFriendGameAsync(StorePlayAFriendGameRequest request, BlazeRpcContext context)
    {
        return new NullStruct();
    }
}