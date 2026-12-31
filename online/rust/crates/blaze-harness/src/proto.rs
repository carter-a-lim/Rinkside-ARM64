//! What the harness knows about the protocol, from blaze-proto's fixtures (golden-gen read them
//! from the C# server): command and notification ids and the TDF types of their bodies.

use std::collections::HashMap;
use std::sync::OnceLock;

use blaze_proto::Schema;
use serde_json::Value as Json;

pub struct Tables {
    pub schema: Schema,
    /// (component, command) -> response type
    pub responses: HashMap<(u16, u16), String>,
    /// (component, notification) -> type
    pub notifications: HashMap<(u16, u16), String>,
    /// "Component.command" or "Component.Notification" -> (component, id)
    pub ids: HashMap<String, (u16, u16)>,
}

pub fn tables() -> &'static Tables {
    static T: OnceLock<Tables> = OnceLock::new();
    T.get_or_init(|| {
        let schema = Schema::from_json(include_str!("../../blaze-proto/fixtures/schema.json")).expect("schema.json");
        let inventory: Json = serde_json::from_str(include_str!("../../blaze-proto/fixtures/inventory.json")).expect("inventory.json");
        let (mut responses, mut notifications, mut ids) = (HashMap::new(), HashMap::new(), HashMap::new());
        for c in inventory["components"].as_array().unwrap() {
            let comp = c["id"].as_u64().unwrap() as u16;
            let name = c["name"].as_str().unwrap();
            for cmd in c["commands"].as_array().unwrap() {
                let id = cmd["id"].as_u64().unwrap() as u16;
                responses.insert((comp, id), cmd["response"].as_str().unwrap().to_string());
                if let Some(n) = cmd["name"].as_str() {
                    ids.insert(format!("{name}.{n}"), (comp, id));
                }
            }
            for n in c["notifications"].as_array().unwrap() {
                let id = n["id"].as_u64().unwrap() as u16;
                notifications.insert((comp, id), n["type"].as_str().unwrap().to_string());
                ids.insert(format!("{name}.{}", n["name"].as_str().unwrap()), (comp, id));
            }
        }
        Tables { schema, responses, notifications, ids }
    })
}

/// (component, id) of "Component.name" from the inventory; panics on a typo.
pub fn id(name: &str) -> (u16, u16) {
    *tables().ids.get(name).unwrap_or_else(|| panic!("no {name} in the inventory"))
}

// Blaze3RpcError values (BlazeSDK Blaze3RpcError.cs) the checks look for.
pub const ERR_SYSTEM: u32 = 1073807360;
pub const ERR_COMPONENT_NOT_FOUND: u32 = 1073872896;
pub const ERR_COMMAND_NOT_FOUND: u32 = 1073938432;
pub const ERR_AUTHENTICATION_REQUIRED: u32 = 1074003968;
pub const AUTH_ERR_INVALID_TOKEN: u32 = 851969;
pub const AUTH_ERR_INVALID_PERSONA: u32 = 2162689;
pub const USER_ERR_USER_NOT_FOUND: u32 = 96258;
pub const GM_ERR_PROTOCOL_MISMATCH: u32 = 655364;
pub const GM_ERR_NO_JOINABLE_GAMES: u32 = 13303812;
pub const GM_ERR_INVALID_GAME_ID: u32 = 131076;
pub const GM_ERR_PERMISSION_DENIED: u32 = 1966084;
pub const GM_ERR_GAME_FULL: u32 = 262148;
pub const GM_ERR_GAME_ENTRY_CRITERIA_FAILED: u32 = 7274500;
pub const GM_ERR_UNKNOWN_MATCHMAKING_SESSION_ID: u32 = 13172740;
pub const ROOMS_ERR_NO_PERMISSION: u32 = 655381;
pub const ROOMS_ERR_JOIN_WRONG_PASSWORD: u32 = 1245205;
pub const ROOMS_ERR_JOIN_BANNED: u32 = 1835029;

pub fn error_name(code: u32) -> String {
    match code {
        0 => "OK".into(),
        ERR_SYSTEM => "ERR_SYSTEM".into(),
        ERR_COMPONENT_NOT_FOUND => "ERR_COMPONENT_NOT_FOUND".into(),
        ERR_COMMAND_NOT_FOUND => "ERR_COMMAND_NOT_FOUND".into(),
        ERR_AUTHENTICATION_REQUIRED => "ERR_AUTHENTICATION_REQUIRED".into(),
        AUTH_ERR_INVALID_TOKEN => "AUTH_ERR_INVALID_TOKEN".into(),
        AUTH_ERR_INVALID_PERSONA => "AUTH_ERR_INVALID_PERSONA".into(),
        USER_ERR_USER_NOT_FOUND => "USER_ERR_USER_NOT_FOUND".into(),
        GM_ERR_PROTOCOL_MISMATCH => "GAMEMANAGER_ERR_GAME_PROTOCOL_VERSION_MISMATCH".into(),
        GM_ERR_NO_JOINABLE_GAMES => "GAMEMANAGER_ERR_MATCHMAKING_NO_JOINABLE_GAMES".into(),
        GM_ERR_INVALID_GAME_ID => "GAMEMANAGER_ERR_INVALID_GAME_ID".into(),
        GM_ERR_PERMISSION_DENIED => "GAMEMANAGER_ERR_PERMISSION_DENIED".into(),
        GM_ERR_GAME_FULL => "GAMEMANAGER_ERR_GAME_FULL".into(),
        GM_ERR_GAME_ENTRY_CRITERIA_FAILED => "GAMEMANAGER_ERR_GAME_ENTRY_CRITERIA_FAILED".into(),
        GM_ERR_UNKNOWN_MATCHMAKING_SESSION_ID => "GAMEMANAGER_ERR_UNKNOWN_MATCHMAKING_SESSION_ID".into(),
        ROOMS_ERR_NO_PERMISSION => "ROOMS_ERR_NO_PERMISSION".into(),
        ROOMS_ERR_JOIN_WRONG_PASSWORD => "ROOMS_ERR_JOIN_WRONG_PASSWORD".into(),
        ROOMS_ERR_JOIN_BANNED => "ROOMS_ERR_JOIN_BANNED".into(),
        c => format!("0x{c:08X}"),
    }
}

// Game manager values (BlazeSDK enums).
pub const GAME_STATE_IN_GAME: i128 = 131;
pub const REMOVED_PLAYER_LEFT: i128 = 6;
pub const CONN_DISCONNECTED: i128 = 0;
pub const PROTOCOL: &str = "NHL16_1.00";
