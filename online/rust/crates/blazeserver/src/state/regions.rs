//! Which part of the world a player is in, from the address its game signed in from. The table
//! (data/ip-regions.txt, made by tools/content/ip_regions.py) is built in: no address leaves this
//! server. Private, loopback, IPv6 and unlisted addresses are not known.

use std::net::IpAddr;

const BUILT_IN: &str = include_str!("../../data/ip-regions.txt");
pub const UNKNOWN: &str = "?";

pub struct Regions {
    /// Where each run of addresses starts, and its region up to the next one.
    runs: Vec<(u32, &'static str)>,
}

impl Regions {
    /// `file` (IpRegionsFile) in place of the built-in table. A file that can't be read leaves
    /// every region unknown: those games then play on the game server.
    pub fn load(file: &str) -> Regions {
        let own = if file.is_empty() { None } else { Some(std::fs::read_to_string(file).map_err(|e| e.to_string())) };
        let runs = match own {
            None => parse(BUILT_IN),
            Some(text) => text.and_then(|t| parse(&t)),
        };
        let runs = runs.unwrap_or_else(|e| {
            crate::log::log_error!("Regions", "IP region table {file:?}: {e}: no player's region is known");
            Vec::new()
        });
        Regions { runs }
    }

    /// NA (with Central America and the Caribbean), EU, AS, AF, SA, OC or UNKNOWN.
    pub fn of(&self, ip: IpAddr) -> &'static str {
        let IpAddr::V4(ip) = ip.to_canonical() else { return UNKNOWN };
        match self.runs.partition_point(|r| r.0 <= u32::from(ip)) {
            0 => UNKNOWN,
            n => self.runs[n - 1].1,
        }
    }
}

/// Known, and not North America.
pub fn outside_na(region: &str) -> bool {
    region != UNKNOWN && region != "NA"
}

fn parse(text: &str) -> Result<Vec<(u32, &'static str)>, String> {
    let mut runs: Vec<(u32, &'static str)> = Vec::new();
    for (i, line) in text.lines().enumerate().filter(|(_, l)| !l.is_empty() && !l.starts_with('#')) {
        let run = line.split_once(' ').and_then(|(start, region)| {
            let region = match region.trim_end() {
                "-" => UNKNOWN,
                r => ["NA", "EU", "AS", "AF", "SA", "OC"].into_iter().find(|x| *x == r)?,
            };
            Some((u32::from_str_radix(start, 16).ok()?, region))
        });
        match run {
            Some(run) if runs.last().is_none_or(|last| last.0 < run.0) => runs.push(run),
            _ => return Err(format!("line {}: {line:?}", i + 1)),
        }
    }
    if runs.is_empty() { Err("empty".into()) } else { Ok(runs) }
}
