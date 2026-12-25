//! Native extraction of the supported disc's EB archives. The original BIG4
//! index stays on disc for the game. No Windows programs run during setup.
use crate::progress::{stage, ProgressLine};
use lzxd::{Lzxd, WindowSize};
use std::{
    fs,
    io::{self, Read, Write},
    path::Path,
};
fn bad() -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, "Invalid NHL archive")
}
fn part(b: &[u8], at: usize, n: usize) -> io::Result<&[u8]> {
    b.get(at..at + n).ok_or_else(bad)
}
fn word(b: &[u8], at: usize) -> io::Result<usize> {
    Ok(u32::from_be_bytes(part(b, at, 4)?.try_into().unwrap()) as usize)
}
fn short(b: &[u8], at: usize) -> io::Result<usize> {
    Ok(u16::from_be_bytes(part(b, at, 2)?.try_into().unwrap()) as usize)
}
fn name(b: &[u8]) -> io::Result<&str> {
    std::str::from_utf8(b.split(|c| *c == 0).next().unwrap()).map_err(|_| bad())
}

// XMem frames within an EA chunk share a dictionary. Each chunk starts fresh.
fn xmem(mut src: &[u8], out: &mut Vec<u8>, size: usize) -> io::Result<()> {
    let mut decoder = Lzxd::new(WindowSize::KB128);
    while out.len() < size {
        let (header, count, z) = if src.first() == Some(&255) {
            (5, short(src, 1)?, short(src, 3)?)
        } else {
            (2, 32768, short(src, 0)?)
        };
        if count == 0 || count > 32768 || count > size - out.len() {
            return Err(bad());
        }
        let frame = decoder
            .decompress_next(part(src, header, z)?, count)
            .map_err(|e| io::Error::new(io::ErrorKind::InvalidData, e.to_string()))?;
        if frame.len() != count {
            return Err(bad());
        }
        out.extend_from_slice(frame);
        src = &src[header + z..];
    }
    Ok(())
}
fn unpack(b: &[u8], out: &mut impl Write, budget: &mut usize) -> io::Result<()> {
    let zip = b.starts_with(b"chunkzip");
    let chunks = zip || b.starts_with(b"chunklzx");
    let size = if chunks { word(b, 12)? } else { b.len() };
    *budget = budget.checked_sub(size).ok_or_else(bad)?;
    if !chunks {
        return out.write_all(b);
    }
    let block = word(b, 16)?;
    if word(b, 8)? != 2 || block == 0 || block > 1024 * 1024 {
        return Err(bad());
    }
    let mut at = 40;
    let mut buf = Vec::with_capacity(block);
    for start in (0..size).step_by(block) {
        let n = word(b, at)?;
        let kind = word(b, at + 4)?;
        let data = part(b, at + 8, n)?;
        let count = block.min(size - start);
        buf.clear();
        match kind {
            4 if n == count => buf.extend_from_slice(data),
            1 if zip => {
                flate2::read::DeflateDecoder::new(data)
                    .take(count as u64 + 1)
                    .read_to_end(&mut buf)?;
            }
            3 if !zip => xmem(data, &mut buf, count)?,
            _ => return Err(bad()),
        }
        if buf.len() != count {
            return Err(bad());
        }
        out.write_all(&buf)?;
        at = ((at + n + 15) & !15) + 8;
    }
    Ok(())
}
pub fn extract(game: &Path, cancel: Option<&dyn Fn() -> bool>) -> io::Result<()> {
    let cancelled = || cancel.is_some_and(|check| check());
    let interrupted = || io::Error::new(io::ErrorKind::Interrupted, "cancelled");
    stage(
        3,
        if cfg!(target_os = "ios") {
            "Unpacking the game's archives"
        } else {
            "Unpacking NHL archives on Apple Silicon"
        },
    );
    let root = game.join("_compiled");
    fs::create_dir(&root)?;
    let mut archives = Vec::new();
    for folder in ["", "gamedata", "gamedata/anim"] {
        for entry in fs::read_dir(game.join(folder))? {
            let path = entry?.path();
            if path
                .extension()
                .is_some_and(|ext| ext.eq_ignore_ascii_case("big"))
            {
                archives.push(path)
            }
        }
    }
    archives.sort();
    let mut progress = ProgressLine::default();
    let mut budget = 20usize << 30;
    let total = archives.iter().try_fold(0u64, |sum, path| {
        fs::metadata(path).map(|entry| sum + entry.len())
    })?;
    let mut done = 0u64;
    for path in &archives {
        if cancelled() {
            return Err(interrupted());
        }
        let input = fs::File::open(path)?;
        // The installer just created this file in an empty destination.
        let b = unsafe { memmap2::Mmap::map(&input)? };
        let base = done;
        done += b.len() as u64;
        if b.starts_with(b"BIG4") {
            continue;
        }
        if !b.starts_with(b"EB\0\x03") {
            return Err(bad());
        }
        let files = word(&b, 4)?;
        let flags = word(&b, 8)?;
        let names = word(&b, 12)?;
        let width = part(&b, 20, 1)?[0] as usize;
        let fw = part(&b, 21, 1)?[0] as usize;
        let folders = (names + files * width + 15) & !15;
        if width < 3 || files > 100000 || flags & 0x10200 != 0 {
            return Err(bad());
        }
        let mut high = 0;
        for i in 0..files {
            if cancelled() {
                return Err(interrupted());
            }
            let record = part(&b, names + i * width, width)?;
            let folder = name(part(&b, folders + short(record, 0)? * fw, fw)?)?;
            let file = name(&record[2..])?;
            let rel = if folder == "." || folder.is_empty() {
                file.to_string()
            } else {
                format!("{folder}/{file}")
            };
            let dest = rinkside_core::join_rel(&root, &rel).ok_or_else(bad)?;
            fs::create_dir_all(dest.parent().ok_or_else(bad)?)?;
            let pos = 48 + i * 16;
            // Some EA tables store the compressed span in the size field,
            // others (notably FacePoser) use a separate packed size.
            let packed = word(&b, pos + 4)?;
            let span = if packed == 0 {
                word(&b, pos + 8)?
            } else {
                packed
            };
            let offset = word(&b, pos)? * 16;
            let data = part(&b, offset, span)?;
            if packed > 0 && !data.starts_with(b"chunkzip") && !data.starts_with(b"chunklzx") {
                return Err(bad());
            }
            let mut output = fs::File::create(&dest)?;
            unpack(data, &mut output, &mut budget)
                .map_err(|e| io::Error::new(e.kind(), format!("{rel}: {e}")))?;
            high = high.max(offset + span);
            progress.update(base + high as u64, total, &rel);
        }
    }
    progress.update(total, total, "Finished unpacking archives");
    progress.finish();
    if !root.join("db/nhlng.db").is_file() {
        return Err(bad());
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn sample() -> Vec<u8> {
        let mut header = vec![0; 40];
        header[..8].copy_from_slice(b"chunkzip");
        header[11] = 2;
        header[15] = 7;
        header[19] = 4;
        header
    }

    #[test]
    fn handles_padded_chunks_and_short_final_block() {
        let mut data = sample();
        for bytes in [b"abcd".as_slice(), b"efg".as_slice()] {
            data.extend_from_slice(&(bytes.len() as u32).to_be_bytes());
            data.extend_from_slice(&4u32.to_be_bytes());
            data.extend_from_slice(bytes);
            if bytes.len() == 4 {
                data.resize(56, 0);
            }
        }
        let mut output = Vec::new();
        let mut budget = 7;
        unpack(&data, &mut output, &mut budget).unwrap();
        assert_eq!(output, b"abcdefg");
        assert_eq!(budget, 0);
    }

    #[test]
    fn handles_deflated_data() {
        let mut data = sample();
        data[19] = 7;
        let mut encoder =
            flate2::write::DeflateEncoder::new(Vec::new(), flate2::Compression::fast());
        encoder.write_all(b"rink123").unwrap();
        let bytes = encoder.finish().unwrap();
        data.extend_from_slice(&(bytes.len() as u32).to_be_bytes());
        data.extend_from_slice(&1u32.to_be_bytes());
        data.extend_from_slice(&bytes);
        let mut out = Vec::new();
        unpack(&data, &mut out, &mut 7).unwrap();
        assert_eq!(out, b"rink123");
    }

    #[test]
    fn rejects_truncated_frames_and_oversize_output() {
        let mut out = Vec::new();
        assert!(unpack(&sample(), &mut out, &mut 7).is_err());
        assert!(unpack(b"chunklzx", &mut out, &mut 7).is_err());
        assert!(xmem(&[255, 0, 1], &mut out, 1).is_err());
        assert!(unpack(b"raw", &mut out, &mut 2).is_err());
        assert!(out.is_empty());
    }
}
