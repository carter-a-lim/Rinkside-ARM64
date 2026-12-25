//! The components the game asks once or twice in its menus, answered as C# answers them, nothing
//! kept: CensusData (10), AssociationLists (25), League (13), OSDK seasonal play (2257), OSDK
//! tournaments (2271), the news panel (2250), surveys (2251), OSDK settings (2249), online pass
//! (2268) and the ticker (2262). C#: `Components/Blaze/{CensusData,AssociationList,League,
//! SeasonalPlay,OsdkTournaments,News,Survey,Ticker}Component.cs` and ZamboniCommonComponents'
//! `OSDKSettingsComponent`, `OsdkOnlinePassComponent`, `OSDKSeasonalPlayComponent`.

use blaze_proto::types::*;
use blaze_proto::{Message, Struct};

use crate::net::dispatch::{Answer, Fail, ERR_COMMAND_NOT_FOUND};
use crate::net::Conn;
use crate::state::games::now_s;
use crate::state::Server;

/// Shown first in the ticker while this server drains or the player's game is outdated (C#
/// `Slots.UpdateMessage`): new games are refused with an error that carries no text.
const UPDATE_MESSAGE: &str = "Update ready: finish your match, then restart RinkSide";

pub fn dispatch(srv: &Server, conn: &Conn, component: u16, command: u16, req: &Struct) -> Answer {
    let empty = || Ok(Struct::new());
    match (component, command) {
        (10, 1 | 2) | (13, 23) | (2257, 6 | 9) => empty(),
        (25, 6) => Ok(Lists::default().to_struct()),
        (13, 4) => Ok(FindLeaguesResponse::default().to_struct()),
        (2257, 1) => Ok(season_configuration().to_struct()),
        (2257, 3) => Ok(season_details(SeasonDetailsRequest::from_struct(req)?).to_struct()),
        // No online tournament runs, so a club is in none (a HUT game asks when it ends).
        (2271, 9) => Ok(MyTournamentDetails { attribute: Some(String::new()), tree: Some(vec![]), ..Default::default() }.to_struct()),
        (2250, 1) => Ok(news(srv, &MessageRequest::from_struct(req)?).to_struct()),
        (2250, 2) => Ok(DynamicConfigResponse {
            data_request_delay_seconds: 300, error_retry_delay_seconds: 300, message_delay_interval_seconds: 10, maximum_message_count: 1,
        }.to_struct()),
        // No surveys: ZamboniCommonComponents' placeholder opened as an empty panel.
        (2251, 112) => Ok(GetSurveyListResponse { survey_list: Some(vec![]) }.to_struct()),
        (2249, 1) => Ok(FetchSettingsResponse {
            string_setting_list: Some(vec![SettingString { id: Some("O_TKfilter".into()), ..Default::default() }]),
            ..Default::default()
        }.to_struct()),
        (2249, 2) => Ok(FetchSettingsGroupsResponse {
            setting_group_list: Some(vec![SettingGroup { id: Some("O_SG_TCKR".into()), setting_list: Some(vec!["O_TKfilter".into()]), ..Default::default() }]),
        }.to_struct()),
        (2268, 3) => Ok(FetchGatesResponse { feature_gates_list: Some(vec![]) }.to_struct()),
        (2262, 2) => Ok(RegisterResponse { num_messages: ticker(srv, conn).len() as u32 }.to_struct()),
        (2262, 3) => Ok(GetMessagesResponse { data: Some(ticker(srv, conn).into_iter().map(|text| TickerMessage {
            data: Some(vec![text]), endt: 10, filter_index: 10, blaze_id: 10, prio: 10, prov: Some("RinkSide".into()), strt: 10,
            r#type: TickerMessageType::TYPE_NEWS,
        }).collect()) }.to_struct()),
        (2262, 4) => {
            let f = UpdateFiltersRequest::from_struct(req)?.ticker_filter;
            Ok(TickerFilter { bottom: f.bottom, top: f.top }.to_struct())
        }
        _ => Err(Fail::Code(ERR_COMMAND_NOT_FOUND)),
    }
}

/// getMySeasonDetails (request MID the member, MTYP its type; the shared types lack both): a club's
/// division and ranks, for the club summary card.
pub async fn my_season_details(srv: &Server, req: &Struct) -> Answer {
    let r = MySeasonDetailsRequest::from_struct(req)?;
    // A club's id: a player's (HUT) is no club's, so the type is not asked.
    let (division, season, overall) = crate::hut::seasons::club_ranks(srv, r.member_id).await.ok_or(Fail::Code(ERR_COMMAND_NOT_FOUND))?;
    Ok(MySeasonDetails { division: division as i8, division_rank: season as i32, overall_rank: overall as i32, season_id: r.season_id, ..Default::default() }.to_struct())
}

fn season_configuration() -> GetSeasonConfigurationResponse {
    GetSeasonConfigurationResponse { instance_config_list: Some(vec![SeasonConfiguration {
        league_name: Some(String::new()), member_type: MemberType::SEASONALPLAY_MEMBERTYPE_USER, stat_period_enum: StatPeriod::STAT_PERIOD_ALLTIME,
        ..Default::default()
    }]) }
}

/// A regular season always under way (ZamboniCommonComponents' times, from now).
fn season_details(r: SeasonDetailsRequest) -> SeasonDetails {
    let now = now_s() as u32 as i64;
    SeasonDetails {
        next_regular_season_start: now + 10000, play_off_end: now + 8000, play_off_start: now + 5000, regular_season_end: now + 4500,
        regular_season_start: now - 1000, season_id: r.season_id, season_number: r.season_id,
        season_state: SeasonState::SEASONALPLAY_SEASON_STATE_REGULARSEASON,
    }
}

/// The server's own news (NewsTitle / NewsText and the patch notes), nothing when NewsText is empty; Ultimate Team's
/// screens (mode HUT_*) get HutNewsText with a link to the card store (its hint reads "undefined"
/// without one).
fn news(srv: &Server, r: &MessageRequest) -> MessageResponse {
    let c = &srv.cfg;
    let item = |id: i32, text: &str, link: DynamicMessageType, data: &str, hint: &str| MessageItem {
        format: DynamicMessageFormat::DYNAMICMESSAGE_FORMAT_PLAINTEXT, link_type: link, link_data: Some(data.into()), link_hint: Some(hint.into()),
        message_id: id, title: Some(c.news_title.clone()), text: Some(vec![MessagePart { data: Some(text.into()), duration: 100 }]),
        ..Default::default()
    };
    let mut messages = Vec::new();
    if r.mode.as_deref().is_some_and(|m| m.starts_with("HUT_")) {
        messages.push(item(2, &c.hut_news_text, DynamicMessageType::DYNAMICMESSAGE_TYPE_MARKETPLACE, "STORE", "Open the Store"));
    } else if !c.news_text.trim().is_empty() {
        // The game's DynamicMessageType values start at MARKETPLACE = 1 (its TDF enum table at
        // 0x820EB178: ... FEATURE = 4, NONE = 5); the shared enum starts at 0, so its NONE (4)
        // reached the game as FEATURE and the popup drew an empty, invisible link button.
        messages.push(item(1, &srv.news_text.lock().unwrap(), DynamicMessageType(5), "", ""));
    }
    MessageResponse { dynamic_message_enum: DynamicMessageEnum::DYNAMICMESSAGE_ENUM_SUCCESS, messages_list: Some(messages) }
}

/// TickerMessages, after the update notice when this server drains or the caller's game is outdated.
fn ticker(srv: &Server, conn: &Conn) -> Vec<String> {
    let mut m: Vec<String> = srv.cfg.ticker_messages.iter().filter(|m| !m.trim().is_empty()).cloned().collect();
    let outdated = srv.player_of(conn).is_some_and(|p| srv.is_outdated(&p.name));
    if srv.draining.load(std::sync::atomic::Ordering::SeqCst) || outdated {
        m.insert(0, UPDATE_MESSAGE.into());
    }
    m
}
