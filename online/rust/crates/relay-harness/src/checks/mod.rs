//! Every conformance check, in run order. `slow` ones take a minute or more.

pub mod cli;
pub mod ctrlc;
pub mod lagsim;
pub mod loss;
pub mod matchflow;
pub mod node;
pub mod observers;
pub mod protocol;
pub mod telemetry;
pub mod ticklog;

use crate::harness::{R, T};
use crate::relay::Exe;

pub struct Check {
    pub name: &'static str,
    pub run: fn(&mut T, &Exe) -> R,
    pub slow: bool,
}

pub const ALL: &[Check] = &[
    Check { name: "managed-cli", run: cli::managed, slow: false },
    Check { name: "standalone-cli", run: cli::standalone, slow: false },
    Check { name: "framing", run: protocol::framing, slow: false },
    Check { name: "lobby-messages", run: protocol::lobby_messages, slow: false },
    Check { name: "reliable", run: protocol::reliable, slow: false },
    Check { name: "rounds", run: protocol::rounds, slow: false },
    Check { name: "catch-up", run: protocol::catch_up, slow: false },
    Check { name: "head-to-head", run: protocol::head_to_head, slow: false },
    Check { name: "malformed", run: protocol::malformed, slow: false },
    Check { name: "bad-inputs", run: protocol::bad_inputs, slow: false },
    Check { name: "sync-vote", run: matchflow::sync_vote, slow: false },
    Check { name: "departures", run: matchflow::departures, slow: false },
    Check { name: "vote-kick", run: matchflow::vote_kick, slow: false },
    Check { name: "token-vector", run: observers::token_vector, slow: false },
    Check { name: "observer-stream", run: observers::stream, slow: false },
    Check { name: "observer-late-join", run: observers::late_join, slow: false },
    Check { name: "observer-limits", run: observers::limits, slow: false },
    Check { name: "observer-full-lobby", run: observers::full_lobby, slow: false },
    Check { name: "observer-in-match", run: observers::in_match, slow: false },
    Check { name: "observer-teams", run: observers::teams, slow: false },
    Check { name: "checkpoints", run: observers::checkpoints, slow: false },
    Check { name: "ticklog", run: ticklog::ticklog, slow: false },
    Check { name: "telemetry", run: telemetry::telemetry, slow: false },
    Check { name: "node", run: node::node, slow: false },
    Check { name: "lagsim", run: lagsim::lagsim, slow: false },
    Check { name: "loss", run: loss::loss, slow: false },
    Check { name: "ctrlc", run: ctrlc::ctrlc, slow: false },
    Check { name: "deadlines", run: matchflow::deadlines, slow: true },
];
