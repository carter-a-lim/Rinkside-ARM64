//! `hold --redirector <ip:port> --name <tag> --until <file>`: two players sign in to a server already running, get a
//! Versus match from a search and stay in it until the file exists, then leave. Prints one line when they are in:
//! `hold: core <ip:port> game <id> relay <ip:port or none>`. Exit 0: both kept their connection and game until then.

use std::net::SocketAddr;
use std::path::Path;
use std::time::Duration;

use blaze_proto::Struct;

use crate::{client, conformance, gameservers, lobby};

pub fn run(redirector: SocketAddr, tag: &str, xuid: u64, until: &Path) -> Result<(), String> {
    let (_, core) = client::redirect(redirector).map_err(|e| format!("redirector: {e}"))?;
    let core = core.ok_or("the redirector named no server")?;
    let (mut a, mut b, setup) = conformance::matched_setup(core, tag, xuid)?;
    let gid = gameservers::game_id(&setup);
    let relay = gameservers::attrs(&setup).into_iter().find(|(k, _)| k == "RSREL").map_or("none".into(), |(_, v)| v);
    println!("hold: core {core} game {gid} relay {relay}");
    let mut told = false;
    while !until.exists() {
        std::thread::sleep(Duration::from_millis(500));
        for c in [&mut a, &mut b] {
            let name = c.name.clone();
            c.call("UtilComponent.ping", &Struct::new()).map_err(|e| format!("{name} lost the server: {e}"))?;
            if c.wait_note("GameManager.NotifyGameRemoved", Duration::from_millis(1), |_| true).is_some() {
                return Err(format!("{name}'s game ended"));
            }
        }
        if !told && lobby::first_ticker_line(&mut a).is_some_and(|l| l.starts_with("Update ready")) {
            println!("hold: told of the update");
            told = true;
        }
    }
    for c in [&mut a, &mut b] {
        let _ = gameservers::leave(c, gid);
    }
    println!("hold: left");
    Ok(())
}
