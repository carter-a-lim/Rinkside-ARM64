//! CardHouse (2148): Hockey Ultimate Team's commands (C# CardHouseComponent.cs), on hut/. Every
//! handler acts on the signed-in player (dispatch refuses a connection without one: no user 0);
//! a card, squad or trade id from the request only ever reaches another club's rows to show them
//! (viewCards, a listing, squadLoad of an opponent), never to change them.

use std::sync::Arc;

use blaze_proto::types::*;
use blaze_proto::{Message, Struct};

use crate::hut::store::{Outcome, Version};
use crate::hut::{self, code, other, Hut, HutError, R};
use crate::log::{log_info, log_warn};
use crate::net::dispatch::{Answer, Fail, ERR_AUTHENTICATION_REQUIRED, ERR_SYSTEM};
use crate::net::Conn;
use crate::state::Server;

const STICKERBOOK: DeckType = DeckType::CARDHOUSE_DECK_STICKERBOOK;

fn fail(command: u16, e: HutError) -> Fail {
    match e {
        HutError::Code(c) => Fail::Code(c),
        HutError::Other(why) => {
            log_warn!("CardHouseComponent", "command {command}: {why}");
            Fail::Code(ERR_SYSTEM)
        }
    }
}

pub async fn dispatch(srv: &Arc<Server>, conn: &Conn, command: u16, req: &Struct) -> Answer {
    let Some(hut) = srv.hut.get() else { return Err(Fail::Code(ERR_SYSTEM)) };
    let me = srv.player_of(conn).ok_or(Fail::Code(ERR_AUTHENTICATION_REQUIRED))?;
    let c = Ctx { srv, hut, user: me.id(), name: &me.name };
    let r = match command {
        101 => c.login().await,
        102 | 1001 => Ok(NumericResponse::default().to_struct()),
        103 => c.set_gamer_info(GamerSetInfoRequest::from_struct(req)?).await,
        104 => c.gamer_info().await,
        // The client's config list: only its Game Awards slots are set (hut-config.yml Awards).
        106 => Ok(GetConfigResponse { config_list: Some(hut.files.awards.client_config()) }.to_struct()),
        108 => c.reset_user().await,
        301 => c.deck_info().await,
        304 => c.move_card(MoveCardRequest::from_struct(req)?).await,
        305 => c.play_game(PlayGameRequest::from_struct(req)?).await,
        307 => c.assign_cards(AssignCardsRequest::from_struct(req)?).await,
        308 => Ok(Struct::new()),
        309 => Ok(GetFriendHistoryResponse { history_list: Some(hut.team_stats(value(hut, 0)).await.map_err(|e| fail(309, e))?) }.to_struct()),
        310 => {
            let q = GetFriendGameListRequest::from_struct(req)?;
            Ok(GetFriendGameListResponse { game_list: Some(hut.friend_games(c.user, &q).await.map_err(|e| fail(310, e))?) }.to_struct())
        }
        312 => Ok(GetPersistenceInfoResponse { est: 0, vlue: 10 }.to_struct()),
        401 => c.create_pack(CreatePackRequest::from_struct(req)?).await,
        402 => {
            // Any club's cards (to show them), in one query.
            let q = ViewCardsRequest::from_struct(req)?;
            let cards = hut.cards(q.card_id_list.as_deref().unwrap_or_default(), None, None).await.map_err(|e| fail(402, e))?;
            Ok(ViewCardsResponse { card_data_list: Some(cards) }.to_struct())
        }
        403 => c.discard_card(DiscardCardRequest::from_struct(req)?).await,
        405 => c.apply_card(ApplyCardRequest::from_struct(req)?).await,
        406 => c.change_players(ChangePlayersRequest::from_struct(req)?).await,
        407 => c.sticker_book_card(StickerBookCardRequest::from_struct(req)?).await,
        408 => Ok(StaffBonusResponse::default().to_struct()),
        409 => c.apply_salary_cap(ApplySalaryCapRequest::from_struct(req)?).await,
        701 => {
            let q = ISStartRequest::from_struct(req)?;
            let id = hut.insert_trade(&q, c.user, c.name).await.map_err(|e| fail(701, e))?;
            Ok(ISStartResponse { trade_id: id }.to_struct())
        }
        702 => Ok(hut.search_trades(&ISSearchRequest::from_struct(req)?, c.user).await.map_err(|e| fail(702, e))?.to_struct()),
        703 => Ok(hut.view_trade(&ISViewTradeRequest::from_struct(req)?, c.user).await.map_err(|e| fail(703, e))?.to_struct()),
        704 => {
            let id = hut.insert_offer(&ISOfferTradeRequest::from_struct(req)?, c.user).await.map_err(|e| fail(704, e))?;
            Ok(ISOfferTradeResponse { offer_id: id }.to_struct())
        }
        705 => {
            let offers = hut.search_offers(&ISGetOffersRequest::from_struct(req)?).await.map_err(|e| fail(705, e))?;
            Ok(ISGetOffersResponse { total_count: offers.len() as i32, offer_list: Some(offers) }.to_struct())
        }
        706 => c.admin_offer(ISAdminOfferRequest::from_struct(req)?).await,
        707 => c.squad_load(SquadLoadRequest::from_struct(req)?).await,
        708 => {
            // Its manager may be a new head coach: save_squad reads the club's coach too.
            let id = hut.save_squad(&SquadSaveRequest::from_struct(req)?, c.user).await.map_err(|e| fail(708, e))?;
            Ok(SquadSaveResponse { squad_id: id }.to_struct())
        }
        709 => c.squad_list().await,
        710 => c.squad_rename(SquadRenameRequest::from_struct(req)?).await,
        711 => c.squad_load_active(SquadLoadActiveRequest::from_struct(req)?).await,
        712 => {
            let q = SquadDeleteRequest::from_struct(req)?;
            hut.delete_squad(c.user, q.squad_id).await.map_err(|e| fail(712, e))?;
            Ok(Struct::new())
        }
        713 => Ok(SquadSearchResponse { result_list: Some(hut.offline_opponents(c.user).await.map_err(|e| fail(713, e))?) }.to_struct()),
        800 => c.sticker_book_stats(StickerBookStats2Request::from_struct(req)?).await,
        802 => {
            let cards = hut.sticker_search(c.user, &StickerBookSearchRequest::from_struct(req)?).await.map_err(|e| fail(802, e))?;
            Ok(StickerBookSearchResponse { search_results: Some(cards) }.to_struct())
        }
        803 => c.activate_card(ActivateCardRequest::from_struct(req)?).await,
        804 => {
            let trades = hut.watched_trades(c.user).await.map_err(|e| fail(804, e))?;
            Ok(ISWatchListResponse { total_count: trades.len() as i32, trade_results: Some(trades) }.to_struct())
        }
        805 => {
            hut.insert_watching(ISWatchTradeRequest::from_struct(req)?.trade_id, c.user).await.map_err(|e| fail(805, e))?;
            Ok(ISWatchTradeResponse::default().to_struct())
        }
        806 => {
            let q = ISRemoveWatchRequest::from_struct(req)?;
            hut.remove_watching(q.trade_id_list.as_deref().unwrap_or_default(), c.user).await.map_err(|e| fail(806, e))?;
            Ok(ISRemoveWatchResponse::default().to_struct())
        }
        808 => Ok(c.pack_types().to_struct()),
        810 => Ok(StorePackQuantitiesResponse { pack_quantities_list: Some(vec![10, 20]) }.to_struct()),
        901 => Ok(TournamentListResponse {
            server_time: hut::now(),
            tournaments: Some(hut.files.tournaments.iter().map(|t| t.info.clone()).collect()),
        }.to_struct()),
        903 => c.tournament_save(TournamentSaveDataRequest::from_struct(req)?).await,
        904 => c.tournament_load(TournamentLoadDataRequest::from_struct(req)?).await,
        // No live tournaments run: none to come (the hub waits on this list).
        916 => Ok(TrnmntsUpcomingResponse { tournaments: Some(vec![]) }.to_struct()),
        1000 => c.match_register_start(MatchRegisterStartRequest::from_struct(req)?).await,
        // The Online Seasons post-game screen: a game's coins and season reward are paid at
        // playGame's end, so no extra consumable or pack (0 = none).
        1101 => Ok(GetGameRewardsResponse { game_id: GetGameRewardsRequest::from_struct(req)?.game_id, ..Default::default() }.to_struct()),
        1002 => Ok(UserReliabilityInfoResponse { previous_match_unfinished: 0, matches_finished: 10, matches_started: 10, reliability: 100, ..Default::default() }.to_struct()),
        _ => return Err(Fail::Code(crate::net::dispatch::ERR_COMMAND_NOT_FOUND)),
    };
    r.map_err(|e| fail(command, e))
}

/// hut-config.yml's Values[i] (C# indexes it: a short list is ERR_SYSTEM there, 0 here).
fn value(hut: &Hut, i: usize) -> i32 {
    hut.files.values.get(i).copied().unwrap_or(0)
}

struct Ctx<'a> {
    srv: &'a Arc<Server>,
    hut: &'a Hut,
    user: i64,
    name: &'a str,
}

type A = R<Struct>;

impl Ctx<'_> {
    async fn login(&self) -> A {
        let Some(g) = self.hut.gamer_info(self.user).await? else { return Ok(LoginResponse::default().to_struct()) };
        Ok(LoginResponse {
            team_abbreviation: g.team_abbreviation,
            cver: Some(vec![1, 2, 3]),
            drrc: 1,
            drrl: 1,
            drro: 1,
            drrw: 1,
            team_name: g.team_name,
            ..Default::default()
        }.to_struct())
    }

    async fn gamer_info(&self) -> A {
        let Some(g) = self.hut.gamer_info(self.user).await? else { return code(hut::ERR_NO_PLAYER_INFO) };
        // User id 0 for everyone: the client seems not to know its own.
        Ok(GamerGetInfoResponse { gamer_info: g, user_id: 0 }.to_struct())
    }

    /// A new club reserves its name first (taken by another player: NAME_EXISTS).
    async fn set_gamer_info(&self, q: GamerSetInfoRequest) -> A {
        if self.hut.gamer_info(self.user).await?.is_none() {
            let Some(name) = q.gamer_info.team_name.clone() else { return other("gamerSetInfo without a team name") };
            if !self.hut.team_name_available(name.trim(), self.user).await? {
                return code(hut::ERR_NAME_EXISTS);
            }
            self.hut.insert_name_reservation(self.user, self.name, &name, q.gamer_info.team_abbreviation.as_deref().unwrap_or_default()).await?;
        }
        self.hut.set_gamer_info(&q.gamer_info, self.user).await?;
        Ok(NumericResponse::default().to_struct())
    }

    async fn reset_user(&self) -> A {
        if !self.hut.delete_club(self.user).await? {
            return code(hut::ERR_DELETE_LAST_SQUAD);
        }
        Ok(NumericResponse::default().to_struct())
    }

    /// The club's decks; its coins and versions made on its first visit (the starting credits
    /// for a player's first club only, once for good).
    async fn deck_info(&self) -> A {
        let h = self.hut;
        let check = {
            let mut clubs = h.clubs.lock().unwrap();
            let c = clubs.entry(self.user).or_default();
            !std::mem::replace(&mut c.kits_checked, true)
        };
        // Three rounds of queries at once (two more on the club's first visit; it was a dozen one after
        // another). The card lists come after the coach (added to the cards as they are read) and the
        // kits' move; the version after the club's first general info, which makes it.
        let kits = async { if check { h.keep_kits_and_badges_in_collection(self.user).await } else { Ok(()) } };
        let (_, _, general, squads) = tokio::try_join!(h.refresh_coach(self.user), kits, h.general_info(self.user), h.squad_list(self.user))?;
        let general = match general {
            Some(g) => g,
            None => {
                let credits = if h.claim_starting_credits(self.user).await? { h.eco.starting } else { 0 };
                let mut stats = vec![0; 13];
                stats[7] = hut::now() as i32; // CARDHOUSE_GIS_EST_DATE
                h.set_general_info(GeneralInfo { credits, stats: Some(stats) }, self.user).await?
            }
        };
        let free = CardState::CARDHOUSE_CARDSTATE_FREE;
        let (version, escrow, unassigned) = tokio::try_join!(h.version_info(self.user),
            h.card_list(self.user, DeckType::CARDHOUSE_DECK_ESCROW, free), h.card_list(self.user, DeckType::CARDHOUSE_DECK_UNASSIGNED, free))?;
        let version = match version {
            Some(v) => v,
            None => h.create_version_info(VersionInfo { version_escrow: 1, version_general: 1, version_unassigned: 1 }, self.user).await?,
        };
        let (dup_escrow, dup_unassigned) = tokio::try_join!(h.find_duplicates(self.user, &escrow), h.find_duplicates(self.user, &unassigned))?;
        Ok(DeckInfoResponse {
            duplicate_escrow_card_id_pair_list: Some(dup_escrow),
            duplicate_unassigned_card_id_pair_list: Some(dup_unassigned),
            escrow_count: escrow.len() as u8,
            escrow_card_data_list: Some(escrow),
            general_info: general,
            team_rating: squads.first().map(|s| s.rating).unwrap_or(0),
            unassigned_card_data_list: Some(unassigned),
            user_id: 0,
            version_info: version,
        }.to_struct())
    }

    async fn move_card(&self, q: MoveCardRequest) -> A {
        let h = self.hut;
        if q.swap_card_id != 0 {
            return other("moveCard with a swap card is not implemented");
        }
        let (card, from) = h.owned_card(q.card_id, self.user).await?;
        match q.deck_type {
            DeckType::CARDHOUSE_DECK_ESCROW => {
                h.update_card(card, self.user, Some(q.deck_type)).await?;
                h.increment_version(self.user, Version::Escrow).await?;
            }
            DeckType::CARDHOUSE_DECK_UNASSIGNED => {
                h.update_card(card, self.user, Some(q.deck_type)).await?;
                h.increment_version(self.user, Version::Unassigned).await?;
            }
            STICKERBOOK => {}
            d => return other(format!("moveCard to deck {}", d.0)),
        }
        match from {
            DeckType::CARDHOUSE_DECK_ESCROW => {h.increment_version(self.user, Version::Escrow).await?;}
            DeckType::CARDHOUSE_DECK_UNASSIGNED => {h.increment_version(self.user, Version::Unassigned).await?;}
            STICKERBOOK | DeckType::CARDHOUSE_DECK_INBOX => {}
            d => return other(format!("moveCard from deck {}", d.0)),
        }
        Ok(MoveCardResponse {
            displaced_card_id: q.card_id,
            displaced_deck_type: q.deck_type,
            displaced_card_position: 0,
            version_info: h.version(self.user).await?,
        }.to_struct())
    }

    /// Quick sell: the card's own price (not the client's; trophies, jerseys and logos 0), paid
    /// only for a card this call deleted.
    async fn discard_card(&self, q: DiscardCardRequest) -> A {
        let h = self.hut;
        let (card, d) = h.owned_card(q.card_id, self.user).await?;
        match d {
            DeckType::CARDHOUSE_DECK_ESCROW => {h.increment_version(self.user, Version::Escrow).await?;}
            DeckType::CARDHOUSE_DECK_UNASSIGNED => {h.increment_version(self.user, Version::Unassigned).await?;}
            STICKERBOOK => {}
            d => return other(format!("discardCard from deck {}", d.0)),
        }
        let credits = if hut::is_free_card(&card) { 0 } else { (card.discard_price as i32).max(0) };
        if !h.delete_card(self.user, card.card_id).await? {
            return code(hut::ERR_UNKNOWN);
        }
        h.deposit(self.user, credits).await?;
        Ok(DiscardCardResponse { credits, version_info: h.version(self.user).await? }.to_struct())
    }

    /// Every card must be the caller's and not up for trade before any moves; none goes up for
    /// trade here (only a listing or an offer does that).
    async fn assign_cards(&self, q: AssignCardsRequest) -> A {
        let h = self.hut;
        let swap = CardState::CARDHOUSE_CARDSTATE_ONLINESWAP;
        let mut cards = Vec::new();
        for a in q.list.unwrap_or_default() {
            let card = h.owned_card(a.card_id, self.user).await?.0;
            if card.card_state_id == swap || a.card_state_id == swap {
                return code(hut::ERR_UNKNOWN);
            }
            cards.push((a, card));
        }
        for (a, mut card) in cards {
            card.card_state_id = a.card_state_id;
            h.update_card(card, self.user, Some(a.deck_type)).await?;
        }
        h.increment_version(self.user, Version::Unassigned).await?;
        Ok(AssignCardsResponse { version_info: h.version(self.user).await? }.to_struct())
    }

    async fn squad_list(&self) -> A {
        let squads = self.hut.squad_list(self.user).await?;
        if squads.is_empty() {
            return Ok(SquadListResponse::default().to_struct());
        }
        Ok(SquadListResponse { active_squad: squads[0].squad_id, squads: Some(squads) }.to_struct())
    }

    async fn squad_rename(&self, q: SquadRenameRequest) -> A {
        if self.hut.squad(self.user, q.squad_id, false).await?.is_none() {
            return code(hut::ERR_UNKNOWN);
        }
        let id = self.hut.rename_squad(q.new_name.as_deref().unwrap_or_default(), self.user, q.squad_id).await?;
        Ok(SquadSaveResponse { squad_id: id }.to_struct())
    }

    async fn sticker_book_stats(&self, q: StickerBookStats2Request) -> A {
        let (h, u) = (self.hut, self.user);
        let year = ResultContext::CARDHOUSE_STICKERBOOK_STAT_RESULT_CONTEXT_YEAR;
        let stat = |context_id, context_value, type_id, value| StickerBookStatResult { context_id, context_value, type_id, value };
        let one = |t: i16| vec![CardSubType(t)];
        let mut stats = Vec::new();
        match q.context_id {
            RequestContext::CARDHOUSE_STICKERBOOK_STATS_REQUEST_CONTEXT_TOP => {
                for (t, types) in [(1, hut::PLAYER_TYPES.to_vec()), (10, one(7)), (20, one(12)), (40, one(11)), (45, one(13)), (50, hut::TROPHY_TYPES.to_vec())] {
                    stats.push(stat(year, 2, ResultType(t), h.card_count(u, STICKERBOOK, None, false, &types).await?));
                }
            }
            RequestContext::CARDHOUSE_STICKERBOOK_STATS_REQUEST_CONTEXT_YEAR => {
                let counts = h.league_card_counts(u, STICKERBOOK).await?;
                for &league in &h.league_ids {
                    // Leagues 0-2 show two players more than they hold (as C#; why is unknown).
                    let correction = if (0..=2).contains(&league) { 2 } else { 0 };
                    let (p, k, b) = counts.get(&league).copied().unwrap_or_default();
                    stats.push(stat(year, league, ResultType::CARDHOUSE_STICKERBOOK_STAT_RESULT_TYPE_PLAYERS_BRONZE, p + correction));
                    stats.push(stat(year, league, ResultType::CARDHOUSE_STICKERBOOK_STAT_RESULT_TYPE_KITS, k));
                    stats.push(stat(year, league, ResultType::CARDHOUSE_STICKERBOOK_STAT_RESULT_TYPE_BADGES, b));
                }
                stats.push(stat(year, 12, ResultType(20), h.card_count(u, STICKERBOOK, None, false, &one(12)).await?));
                stats.push(stat(year, 13, ResultType(12), h.card_count(u, STICKERBOOK, None, false, &one(7)).await?));
                for (t, sub) in [(51, 145), (52, 146), (53, 147), (54, 148)] {
                    stats.push(stat(year, 14, ResultType(t), h.card_count(u, STICKERBOOK, None, false, &one(sub)).await?));
                }
                stats.push(stat(year, 14, ResultType(60), h.card_count(u, STICKERBOOK, None, false, &hut::consumable_types()).await?));
                stats.push(stat(year, 14, ResultType(71), h.card_count(u, STICKERBOOK, None, true, &hut::PLAYER_TYPES).await?));
            }
            RequestContext::CARDHOUSE_STICKERBOOK_STATS_REQUEST_CONTEXT_LEAGUE => {
                let team = ResultContext::CARDHOUSE_STICKERBOOK_STAT_RESULT_CONTEXT_TEAM;
                for (t, types) in [(1, hut::PLAYER_TYPES.to_vec()), (40, one(11)), (45, one(13))] {
                    for (id, n) in h.team_card_counts(u, q.value, STICKERBOOK, &types).await? {
                        stats.push(stat(team, id, ResultType(t), n));
                    }
                }
            }
            RequestContext::CARDHOUSE_STICKERBOOK_STATS_REQUEST_CONTEXT_NEW_CARDS_SCREEN => {
                let kit = one(11);
                let rows: [(u8, Option<u8>, Vec<CardSubType>); 11] = [
                    (1, None, hut::PLAYER_TYPES.to_vec()), (40, None, kit.clone()), (41, Some(0), kit.clone()), (42, Some(1), kit),
                    (45, None, one(13)), (20, None, one(12)), (10, None, one(7)), (60, None, hut::consumable_types()),
                    (61, None, one(201)), (62, None, hut::training_types()), (65, None, hut::HEALING_TYPES.to_vec()),
                ];
                for (t, formation, types) in rows {
                    stats.push(stat(year, 2, ResultType(t), h.card_count(u, STICKERBOOK, formation, false, &types).await?));
                }
            }
            _ => {}
        }
        Ok(StickerBookStats2Response { stats: Some(stats), totals: Some(vec![]) }.to_struct())
    }

    /// A card into the collection, from the trade pile or the unassigned items (a swap card back
    /// where it came from).
    async fn sticker_book_card(&self, q: StickerBookCardRequest) -> A {
        let h = self.hut;
        let (card, from) = h.owned_card(q.card_id, self.user).await?;
        h.update_card(card, self.user, Some(STICKERBOOK)).await?;
        let general = h.general_info(self.user).await?;
        let (version, d) = match from {
            DeckType::CARDHOUSE_DECK_ESCROW => (Version::Escrow, from),
            DeckType::CARDHOUSE_DECK_UNASSIGNED => (Version::Unassigned, from),
            d => return other(format!("stickerBookCard from deck {}", d.0)),
        };
        h.increment_version(self.user, version).await?;
        if q.swap_card_id != 0 {
            let swap = h.owned_card(q.swap_card_id, self.user).await?.0;
            h.update_card(swap, self.user, Some(d)).await?;
        }
        let Some(general) = general else { return other("no hut_general_info row") };
        Ok(StickerBookCardResponse { total_credits: general.credits, version_info: h.version(self.user).await? }.to_struct())
    }

    async fn admin_offer(&self, q: ISAdminOfferRequest) -> A {
        let h = self.hut;
        let trade = h.trade_of_offer(q.offer_id).await?;
        // Only the seller decides on the offers made for their card.
        if trade == 0 || h.trade_seller(trade).await? != self.user {
            return code(hut::ERR_NO_SUCH_TRADE);
        }
        match q.offer_state {
            OfferState::CARDHOUSE_OFFERSTATE_ACCEPTED => h.accept_offer(trade, q.offer_id).await?,
            OfferState::CARDHOUSE_OFFERSTATE_REJECTED => h.reject_offer(q.offer_id).await?,
            s => return other(format!("ISAdminOffer state {}", s.0)),
        }
        Ok(ISAdminOfferResponse::default().to_struct())
    }

    /// A jersey's state is the client's guess (60 for every kit): a kit is the club's home or away
    /// jersey as the card is (formation 1: away), a logo its logo; one previous active card freed.
    async fn activate_card(&self, q: ActivateCardRequest) -> A {
        let h = self.hut;
        let mut target = h.owned_card(q.card_id, self.user).await?.0;
        let state = match target.card_sub_type_id {
            CardSubType::CARDHOUSE_CARD_TYPE_CUSTOM_KIT if target.formation_id == 1 => CardState::CARDHOUSE_CARDSTATE_ACTIVE_AWAY_KIT,
            CardSubType::CARDHOUSE_CARD_TYPE_CUSTOM_KIT => CardState::CARDHOUSE_CARDSTATE_ACTIVE_HOME_KIT,
            CardSubType::CARDHOUSE_CARD_TYPE_CUSTOM_BADGE => CardState::CARDHOUSE_CARDSTATE_ACTIVE_BADGE,
            _ => q.active_state,
        };
        // Only a listing or an offer puts a card up for trade.
        if state == CardState::CARDHOUSE_CARDSTATE_ONLINESWAP {
            return code(hut::ERR_UNKNOWN);
        }
        if let Some(mut prev) = h.card_list(self.user, STICKERBOOK, state).await?.into_iter().next() {
            if prev.card_id != 0 && prev.card_id != target.card_id {
                prev.card_state_id = CardState::CARDHOUSE_CARDSTATE_FREE;
                h.update_card(prev, self.user, None).await?;
            }
        }
        target.card_state_id = state;
        h.update_card(target, self.user, None).await?;
        Ok(ActivateCardResponse { card_id: q.card_id }.to_struct())
    }

    async fn tournament_save(&self, q: TournamentSaveDataRequest) -> A {
        // Offline and online: one row each per club.
        if !matches!(q.tournament_type, SaveTournamentType::CARDHOUSE_STT_OFFLINE | SaveTournamentType::CARDHOUSE_STT_ONLINE) {
            return code(hut::ERR_UNKNOWN);
        }
        self.hut.save_tournament(self.user, q.tournament_type, q.data.as_deref().unwrap_or_default()).await?;
        Ok(TournamentSaveDataResponse::default().to_struct())
    }

    async fn tournament_load(&self, q: TournamentLoadDataRequest) -> A {
        let data = self.hut.load_tournament(self.user, q.tournament_type).await?;
        if data.is_empty() {
            return code(hut::ERR_NO_TOURNAMENT_DATA);
        }
        Ok(TournamentLoadDataResponse { data: Some(data) }.to_struct())
    }

    /// A consumable on one of the caller's cards; neither may be up for trade, and the consumable
    /// is used up by this call (not one a second call already used).
    async fn apply_card(&self, q: ApplyCardRequest) -> A {
        let h = self.hut;
        let targets = q.target_cards.unwrap_or_default();
        if targets.len() > 1 {
            return other("applyCard on more than one card");
        }
        let Some(&target_id) = targets.first() else { return other("applyCard without a target") };
        let mut card = h.card_of(target_id, self.user).await?.0;
        let consumable = h.card_of(q.card_id, self.user).await?.0;
        if card.card_id == 0 || consumable.card_id == 0 || card.card_state_id == CardState::CARDHOUSE_CARDSTATE_ONLINESWAP {
            return code(hut::ERR_UNKNOWN);
        }
        let t = consumable.card_sub_type_id;
        let mut training = None;
        if hut::TRAINING_PLAYER_TYPES.contains(&t) || hut::TRAINING_GOALIE_TYPES.contains(&t) {
            // The card's own training (as read it holds its coach's too) plus this card's boost;
            // the answer shows the coach's on top.
            let (slot, amount) = {
                let s = h.statics().await?;
                let tc = s.training(consumable.card_db_id)?;
                (tc.attribute_slot, tc.amount)
            };
            let own = hut::coach::train(&h.training(card.card_id, self.user).await?, slot, amount);
            card.list_training_cards = Some(own.clone());
            if let Some(coach) = h.coaches.lock().unwrap().get(&self.user) {
                hut::coach::add_to(&mut card, coach);
            }
            training = Some(own);
        } else if t == CardSubType::CARDHOUSE_CARD_TYPE_CONTRACT_PLAYER {
            let v = h.statics().await?.contract_value(consumable.card_db_id)?;
            card.uses_remaining = (card.uses_remaining as i32 + v).clamp(0, 255) as u8;
        } else if hut::HEALING_TYPES.contains(&t) {
            let amount = h.statics().await?.healing(consumable.card_db_id)?.1;
            card.injury_games = if amount >= card.injury_games as i32 { 0 } else { (card.injury_games as i32 - amount) as u8 };
        } else if hut::TRAINING_POSITION_TYPES.contains(&t) {
            let to = h.statics().await?.training(consumable.card_db_id)?.indexed_consumable_id;
            card.preferred_position_id = to as u8;
            card.formation_id = to as u8;
            card.card_sub_type_id = CardSubType(to as i16);
        } else {
            return other(format!("applyCard of sub type {}", t.0));
        }
        if !h.delete_card(self.user, consumable.card_id).await? {
            return code(hut::ERR_UNKNOWN);
        }
        // Saved only now: two calls with one training card would otherwise both add its boost.
        if let Some(own) = training {
            h.set_training(card.card_id, self.user, &own).await?;
        }
        let card = h.update_card(card, self.user, None).await?;
        Ok(ApplyCardResponse { card_id: q.card_id, card_data_list: Some(vec![card]), user_id: 0 }.to_struct())
    }

    async fn apply_salary_cap(&self, q: ApplySalaryCapRequest) -> A {
        let mut card = self.hut.owned_card(q.player_card_id, self.user).await?.0;
        card.salary_cap = q.salary_cap;
        self.hut.update_card(card, self.user, None).await?;
        Ok(ApplySalaryCapResponse { player_card_id: q.player_card_id, salary_cap: q.salary_cap, user_id: 0 }.to_struct())
    }

    async fn match_register_start(&self, q: MatchRegisterStartRequest) -> A {
        let online = q.online_game == 1;
        // A matchmade HUT game the club plays in is a season game (in the sandbox too).
        let season = online && {
            let gm = self.srv.gm.lock().unwrap();
            gm.games.get(&(q.game_id as u64)).is_some_and(|g| g.matchmade && g.is_ultimate_team() && g.member_by_id(self.user).is_some())
        };
        let mut clubs = self.hut.clubs.lock().unwrap();
        let c = clubs.entry(self.user).or_default();
        c.season_game = Some(if season { q.game_id as i64 } else { 0 });
        Ok(MatchRegisterStartResponse::default().to_struct())
    }

    /// After a game: the player cards' injuries and stats (no contracts: a player never uses one
    /// up), the sandbox's injuries not carried over; a consumable's STAT is its face amount and stays.
    async fn change_players(&self, q: ChangePlayersRequest) -> A {
        let h = self.hut;
        for sent in q.card_data_list.unwrap_or_default() {
            // Only the caller's own cards, and not one up for trade.
            let mut card = h.card_of(sent.card_id, self.user).await?.0;
            if card.card_id == 0 || card.card_state_id == CardState::CARDHOUSE_CARDSTATE_ONLINESWAP {
                continue;
            }
            let player = card.card_sub_type_id.0 <= CardSubType::CARDHOUSE_CARD_TYPE_PLAYER_GK.0;
            if player {
                card.uses_remaining = hut::PLAYER_CONTRACTS;
                card.list_stats = sent.list_stats;
            }
            (card.injury_games, card.injury_type) = if h.eco.sandbox() { (0, 0) } else { (sent.injury_games, sent.injury_type) };
            h.update_card(card, self.user, None).await?;
        }
        Ok(ChangePlayersResponse::default().to_struct())
    }

    /// A game's start and end. Its result counts once, at the end of a game whose start was seen;
    /// a season game once however often its end comes; coins only for a game of 4 minutes or
    /// more (the client's award capped), a trophy only for a cup of tournaments.yml.
    async fn play_game(&self, q: PlayGameRequest) -> A {
        let h = self.hut;
        if q.match_result.0 > MatchResult::CARDHOUSE_MATCHRESULT_LOST_CUP.0 {
            return other(format!("playGame result {}", q.match_result.0));
        }
        let mut created = false;
        let ending = q.state == PlayGameState::CARDHOUSE_PGSTATE_ENDING;
        if ending {
            // Training lasts one game: the cards of this game (as sent, and as it started) lose it,
            // at every end, its start seen or not. The coach's boosts are not training and stay.
            let mut played = q.game_cards.clone().unwrap_or_default();
            played.extend(h.clubs.lock().unwrap().get_mut(&self.user).and_then(|c| c.game_cards.take()).unwrap_or_default());
            played.sort_unstable();
            played.dedup();
            h.clear_training(self.user, &played).await?;
        }
        let started = ending.then(|| h.clubs.lock().unwrap().get_mut(&self.user).and_then(|c| c.started.take())).flatten();
        if let Some(started) = started {
            let won = matches!(q.match_result.0, 1 | 3);
            let lost = matches!(q.match_result.0, 2 | 5);
            let outcome = if won { Some(Outcome::Win) } else if lost { Some(Outcome::Loss) } else if q.match_result.0 == 4 { Some(Outcome::Otl) } else { None };
            if let Some(o) = outcome {
                h.count_game(self.user, o).await?;
            }
            let season = {
                let mut clubs = h.clubs.lock().unwrap();
                let c = clubs.entry(self.user).or_default();
                match c.season_game.take() {
                    Some(g) if g != 0 && c.last_season_game != Some(g) => {
                        c.last_season_game = Some(g);
                        true
                    }
                    _ => false,
                }
            };
            if season {
                hut::seasons::record_result(self.srv, h, self.user, q.match_result.0).await;
            }
            if !h.eco.sandbox() && hut::now() >= started + 240 {
                // The Game Awards screen's Total Coins, which the client works out and sends; more
                // than every award at its cap is not the client's own reckoning.
                let credits = q.credits.clamp(0, h.files.awards.max_game_credits());
                log_info!("CardHouseComponent", "HUT: {} game awards {} coins, {credits} paid", self.user, q.credits);
                h.deposit(self.user, credits).await?;
            }
            let tournament = h.files.tournaments.iter().find(|t| t.info.tournament_id == q.tournament_id);
            if let (Some(t), MatchResult::CARDHOUSE_MATCHRESULT_WON_CUP) = (tournament, q.match_result) {
                // Looked up by the id it is made with, so a second cup adds to the first.
                let trophy = t.info.trophy_card_db_id as u32;
                let (mut card, d) = h.card_by_db_id(trophy, self.user).await?;
                if card.card_id == 0 {
                    created = true;
                    let sub = match q.tournament_type.0 {
                        0 => 145,
                        1 => 146,
                        2 | 3 => 147,
                        4 => 148,
                        t => return other(format!("tournament type {t}")),
                    };
                    h.create_non_player_card(self.user, trophy, CardSubType(sub)).await?;
                } else {
                    card.uses_remaining = card.uses_remaining.wrapping_add(1);
                    h.update_card(card, self.user, Some(d)).await?;
                }
            }
        }
        if q.state == PlayGameState::CARDHOUSE_PGSTATE_STARTING {
            let mut clubs = h.clubs.lock().unwrap();
            let c = clubs.entry(self.user).or_default();
            c.game_cards = Some(q.game_cards.clone().unwrap_or_default());
            c.started = Some(hut::now());
        }
        let Some(general) = h.general_info(self.user).await? else { return other("no hut_general_info row") };
        Ok(PlayGameResponse {
            bonus_awarded: 1,
            credits: general.credits,
            golden_tickets: q.golden_tickets,
            prestige: q.prestige,
            trophy_card_created: created as u8,
            version_info: h.version(self.user).await?,
        }.to_struct())
    }

    async fn squad_load_active(&self, q: SquadLoadActiveRequest) -> A {
        let h = self.hut;
        h.refresh_coach(self.user).await?;
        let squads = h.squad_list(self.user).await?;
        let Some(first) = squads.first() else { return code(hut::ERR_UNKNOWN) };
        let Some(squad) = h.squad(self.user, first.squad_id, false).await? else { return code(hut::ERR_UNKNOWN) };
        let mut active = Vec::new();
        for s in [CardState::CARDHOUSE_CARDSTATE_ACTIVE_BADGE, CardState::CARDHOUSE_CARDSTATE_ACTIVE_AWAY_KIT,
            CardState::CARDHOUSE_CARDSTATE_ACTIVE_HOME_KIT, CardState::CARDHOUSE_CARDSTATE_ACTIVE_STADIUM] {
            active.extend(h.card_list(self.user, STICKERBOOK, s).await?);
        }
        Ok(SquadLoadActiveResponse { active_cards: Some(active), squad_info: squad, target_user_id: q.target_user_id }.to_struct())
    }

    /// The caller's squad (made active), or another club's (read only: an opponent's lineup).
    async fn squad_load(&self, q: SquadLoadRequest) -> A {
        let h = self.hut;
        let (user, make_active) = if q.user_id >= 1 { (q.user_id, false) } else { (self.user, true) };
        // The game shows the club's name: the club's own, not its squad's.
        let (s, gamer) = tokio::try_join!(h.squad(user, q.squad_id, make_active), h.gamer_info(user))?;
        let Some(s) = s else { return code(hut::ERR_UNKNOWN) };
        Ok(SquadLoadResponse {
            chemistry: s.chemistry as i32,
            chng: s.chng as i32,
            formation: s.formation_id as i32,
            jersey_away_db_id: s.jersey_away_db_id,
            jersey_home_db_id: s.jersey_home_db_id,
            jersey_away_asset: s.jersey_away_asset,
            jersey_home_asset: s.jersey_home_asset,
            lines: s.lines,
            logo_card_db_id: h.logo_of(s.logo_card_db_id),
            manager: s.manager,
            team_name: gamer.and_then(|g| g.team_name).or(s.squad_name),
            players: s.players,
            star_rating: s.star_rating as i32,
            squad_id: s.squad_id,
            stadium_db_id: s.stadium_db_id,
            team_abbreviation: s.team_abbreviation,
            user_id: q.user_id,
        }.to_struct())
    }

    /// A pack of the store by its store id, one off the shelf (the starter pack) by its type; the
    /// one off the shelf is a new club's only (a club that has players has had it).
    async fn create_pack(&self, q: CreatePackRequest) -> A {
        let h = self.hut;
        let t = q.pack_type.0 as i64;
        let packs = &h.files.packs;
        let Some(pack) = packs.iter().find(|p| p.state != 0 && p.pack_store_id == t).or_else(|| packs.iter().find(|p| p.pack_id == t)) else {
            return code(hut::ERR_NOT_IMPLEMENTED);
        };
        if pack.state == 0 && h.has_player_cards(self.user).await? {
            return code(hut::ERR_NOT_IMPLEMENTED);
        }
        let Some((cards, duplicates, version_info)) = h.open_pack(pack, self.user).await? else { return code(hut::ERR_NOT_ENOUGH_CREDITS) };
        // A club without a logo (a new one: the starter pack) gets its favourite team's, as DCID
        // names it; not in the pack, as the game never finishes showing those cards.
        h.give_favourite_team(self.user, q.card_db_id).await?;
        Ok(CreatePackResponse {
            num_cards: cards.len() as i32,
            card_data_list: Some(cards),
            duplicate_card_id_pair_list: Some(duplicates),
            num_pack_purchased: 0,
            rand_pack_type: 0,
            version_info,
        }.to_struct())
    }

    /// Packs off the shelf (hidden: the starter pack) stay out.
    fn pack_types(&self) -> StoreGetPackTypesResponse {
        let f = &self.hut.files;
        StoreGetPackTypesResponse {
            folders: Some(f.folders.iter().enumerate().map(|(i, d)| StoreFolder {
                id: d.id as u8, name: Some(d.name.clone()), description: Some(d.description.clone()), order: i as u8,
            }).collect()),
            free_pack: 0,
            pack_type_list: Some(f.packs.iter().filter(|p| p.state != 0).map(|p| p.store_data()).collect()),
            server_time: hut::now(),
        }
    }
}
