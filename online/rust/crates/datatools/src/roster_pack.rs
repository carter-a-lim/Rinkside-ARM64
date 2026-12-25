//! tools/content/roster_pack.py: the roster pack (.nhlpack), patches of <game>/_mods against the
//! player's own _compiled files. Format and rules: the Python script's docstring.
use crate::args::{self, join, read};
use crate::pyjson::{dumps, Value};
use sha2::{Digest, Sha256};
use regex::Regex;
use std::collections::HashMap;
use std::path::Path;
use std::sync::LazyLock;

const BLOCK: usize = 64;

pub enum Op<'a> {
    Copy(usize, usize),
    Data(std::borrow::Cow<'a, [u8]>),
}

/// `new` rebuilt from `old`: the Python `delta`, step for step (same ops, same pack bytes).
pub fn delta<'a>(old: &[u8], new: &'a [u8]) -> Vec<Op<'a>> {
    let mut index: HashMap<&[u8], usize> = HashMap::new();
    if old.len() >= BLOCK {
        for off in (0..=old.len() - BLOCK).step_by(BLOCK) {
            index.entry(&old[off..off + BLOCK]).or_insert(off);
        }
    }
    let n = new.len();
    let (mut ops, mut literal, mut i) = (Vec::new(), Vec::<u8>::new(), 0usize);
    while i < n {
        let off = if i + BLOCK <= n { index.get(&new[i..i + BLOCK]).copied() } else { None };
        let Some(off) = off else {
            literal.push(new[i]);
            i += 1;
            continue;
        };
        // Extend the match backwards into the literal run, then forwards.
        let mut back = 0;
        while back < literal.len() && off > back && old[off - back - 1] == literal[literal.len() - back - 1] {
            back += 1;
        }
        literal.truncate(literal.len() - back);
        if !literal.is_empty() {
            ops.push(Op::Data(std::mem::take(&mut literal).into()));
        }
        let (start, mut length) = (off - back, BLOCK + back);
        while i + length - back < n && start + length < old.len() && old[start + length] == new[i - back + length] {
            length += 1;
        }
        ops.push(Op::Copy(start, length));
        i = i - back + length;
    }
    if !literal.is_empty() {
        ops.push(Op::Data(literal.into()));
    }
    ops
}

pub const KIT_CARD_PICTURES: [(&str, &str); 2] = [
    ("fe/ion/artassets/jerseys/0.big", "fe/ion/artassets/jerseys/customhome.big"),
    ("fe/ion/artassets/jerseys/1.big", "fe/ion/artassets/jerseys/customaway.big"),
];
const NEW_FILES: [(&str, &str); 2] = [
    ("db/teams32.txt", "db/nhlng-meta.xml"),
    ("audio/speech/pbp_women.sbs", "audio/speech/pbp_eng_samples.sbr"),
];
pub const MEDIA: [&str; 3] = ["fe/ion/artassets/", "rendering/", "audio/"];
const AUDIO: &str = "audio/";

fn template_for(game: &Path, rel: &str) -> Option<String> {
    if let Some((_, s)) = KIT_CARD_PICTURES.iter().chain(NEW_FILES.iter()).find(|(r, _)| *r == rel) {
        return Some(s.to_string());
    }
    static HEADS: LazyLock<Regex> = LazyLock::new(|| Regex::new(r"^(fe/ion/artassets/playerheads(?:small)?)/[^/]+/p\d+\.big$").unwrap());
    static KIND: LazyLock<Regex> = LazyLock::new(|| Regex::new(r"^(fe/ion/artassets/[^/]+)/([a-z]+)\d+\.big$").unwrap());
    if let Some(m) = HEADS.captures(rel) {
        return Some(format!("{}/p0_4000/p100.big", &m[1]));
    }
    if let Some(m) = KIND.captures(rel) {
        let t = format!("{}/{}0.big", &m[1], &m[2]);
        if join(&game.join("_compiled"), &t).is_file() {
            return Some(t);
        }
    }
    None
}

pub fn is_media(rel: &str) -> bool {
    MEDIA.iter().any(|m| rel.starts_with(m))
}

/// Every file in <game>/_mods (relative, posix, sorted), but what a launcher writes itself.
pub fn mod_files(game: &Path) -> Vec<String> {
    let mods = game.join("_mods");
    let logo = Regex::new(r"^[tr]9000\d\.big$").unwrap();
    let mut out = Vec::new();
    let mut stack = vec![mods.clone()];
    while let Some(dir) = stack.pop() {
        let Ok(rd) = std::fs::read_dir(&dir) else { continue };
        for e in rd.flatten() {
            let p = e.path();
            if p.is_dir() {
                stack.push(p);
            } else if p.is_file() {
                let name = e.file_name().to_string_lossy().into_owned();
                if ["rosterpack.json", "artpacks.json", "art-sources.json"].contains(&name.as_str()) || logo.is_match(&name) {
                    continue;
                }
                let rel = p.strip_prefix(&mods).unwrap().to_string_lossy().replace('\\', "/");
                out.push(rel);
            }
        }
    }
    out.sort();
    out
}

/// The pack that makes `rels` (files in `mods`, default <game>/_mods) from the game's files.
pub fn build(game: &Path, rels: &[String], name: &str, say: bool, mods: Option<&Path>) -> Vec<u8> {
    let mods = mods.map(Path::to_path_buf).unwrap_or_else(|| game.join("_mods"));
    let compiled = game.join("_compiled");
    let mut files = Vec::new();
    let mut body = Vec::new();
    for rel in rels {
        let source = if join(&compiled, rel).is_file() { Some(rel.clone()) } else { template_for(game, rel) };
        let Some(source) = source else {
            args::die(&format!("{rel}: the game has no such file and no template for it"))
        };
        let old = read(&join(&compiled, &source));
        let new = read(&join(&mods, rel));
        let ops = if rel.starts_with(AUDIO) { vec![Op::Data(new.as_slice().into())] } else { delta(&old, &new) };
        let rebuilt: Vec<u8> = ops.iter().flat_map(|op| match op {
            Op::Copy(off, len) => &old[*off..off + len],
            Op::Data(d) => &d[..],
        }).copied().collect();
        assert!(rebuilt == new, "{rel}: the steps do not rebuild the file");
        let mut literal = 0;
        for op in &ops {
            match op {
                Op::Copy(off, len) => {
                    body.push(0);
                    body.extend((*off as u64).to_le_bytes());
                    body.extend((*len as u32).to_le_bytes());
                }
                Op::Data(d) => {
                    body.push(1);
                    body.extend((d.len() as u32).to_le_bytes());
                    body.extend_from_slice(d);
                    literal += d.len();
                }
            }
        }
        body.push(2);
        let mut f = vec![("path".to_string(), Value::from(rel.as_str()))];
        if source != *rel {
            f.push(("source".into(), Value::from(source.as_str())));
        }
        f.push(("source_sha256".into(), hex(&Sha256::digest(&old)).into()));
        f.push(("target_sha256".into(), hex(&Sha256::digest(&new)).into()));
        f.push(("target_size".into(), new.len().into()));
        files.push(Value::Obj(f));
        if say {
            println!("{rel}: {} steps, {literal} new bytes of {}", ops.len(), new.len());
        }
    }
    let header = dumps(&Value::Obj(vec![("name".into(), name.into()), ("files".into(), Value::List(files))]), None, true);
    let mut out = b"NHLRPAK1".to_vec();
    out.extend((header.len() as u32).to_le_bytes());
    out.extend(header.as_bytes());
    out.extend(body);
    out
}

pub fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

pub fn main(argv: &[String]) {
    let a = args::parse("roster_pack", argv, &[]);
    a.only(&["--game", "--name", "--out"]);
    a.positionals(0, "");
    let game = Path::new(a.req("--game"));
    let (name, out) = (a.req("--name"), a.req("--out"));
    let rels: Vec<String> = mod_files(game).into_iter().filter(|r| !is_media(r)).collect();
    let data = build(game, &rels, name, true, None);
    args::write(Path::new(out), &data);
    println!("wrote {out} ({} bytes)", data.len());
}
