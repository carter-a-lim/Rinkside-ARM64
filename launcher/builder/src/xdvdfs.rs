//! Xbox 360 disc images (XDVDFS / GDFX), read over a memory mapping so the
//! image is streamed, never loaded into RAM. Same layout rules as the SDK's
//! DiscImageDevice (src/filesystem/devices/disc_image_device.cpp): the volume
//! descriptor ("MICROSOFT*XBOX*MEDIA") sits in sector 32 of the game
//! partition, which starts at one of a few known offsets; directories are
//! binary trees of little-endian entries.

use memmap2::Mmap;
use std::collections::HashSet;
use std::fs::File;
use std::io::{Read, Seek, SeekFrom};
use std::path::Path;

const SECTOR: u64 = 2048;
const MAGIC: &[u8] = b"MICROSOFT*XBOX*MEDIA";
/// Game partition starts: plain image, XGD2/XGD3 partitions, XGD1.
const PARTITION_OFFSETS: [u64; 6] = [0x0000_0000, 0x0000_FB20, 0x0002_0600, 0x0208_0000, 0x0FD9_0000, 0x1830_0000];
const ATTR_DIRECTORY: u8 = 0x10;
/// Deeper than any real disc; stops a damaged image from recursing forever.
const MAX_DEPTH: u32 = 256;

#[derive(Debug)]
pub struct DiscFile {
    /// Forward-slash path from the disc root.
    pub path: String,
    pub offset: u64,
    pub size: u64,
}

pub struct DiscImage {
    map: Mmap,
    file: File,
    pub game_offset: u64,
    pub files: Vec<DiscFile>,
}

#[derive(Debug, PartialEq, Eq)]
pub enum OpenError {
    /// Keep the OS error: on iOS an unreadable Files-provider item and a
    /// failed large-file mapping need different remedies.  Collapsing both
    /// into "input missing" made the installer impossible to diagnose.
    Io(String),
    NotXdvdfs,
    Damaged,
}

impl DiscImage {
    pub fn open(path: &Path) -> Result<Self, OpenError> {
        let file = File::open(path).map_err(|error| OpenError::Io(error.to_string()))?;
        // SAFETY: the image is opened read-only and not expected to change
        // while the install copies from it.
        let map = unsafe { Mmap::map(&file) }.map_err(|error| OpenError::Io(error.to_string()))?;
        Self::from_map(map, file)
    }

    fn from_map(map: Mmap, file: File) -> Result<Self, OpenError> {
        let data: &[u8] = &map;
        let size = data.len() as u64;
        let game_offset = PARTITION_OFFSETS
            .iter()
            .copied()
            .find(|&off| {
                let at = off + 32 * SECTOR;
                at + MAGIC.len() as u64 <= size && &data[at as usize..at as usize + MAGIC.len()] == MAGIC
            })
            .ok_or(OpenError::NotXdvdfs)?;
        let fs = (game_offset + 32 * SECTOR) as usize;
        if fs + 28 > data.len() {
            return Err(OpenError::Damaged);
        }
        let root_sector = u32::from_le_bytes(data[fs + 20..fs + 24].try_into().unwrap()) as u64;
        let root_size = u32::from_le_bytes(data[fs + 24..fs + 28].try_into().unwrap()) as u64;
        if !(13..=32 << 20).contains(&root_size) {
            return Err(OpenError::Damaged);
        }
        let root = game_offset + root_sector * SECTOR;
        let mut files = Vec::new();
        read_dir(data, game_offset, root, root_size, "", 0, &mut HashSet::new(), &mut files)?;
        Ok(Self { map, file, game_offset, files })
    }

    pub fn data(&self, f: &DiscFile) -> &[u8] {
        &self.map[f.offset as usize..(f.offset + f.size) as usize]
    }

    /// `f`'s bytes read from the file, not the mapping: a read error on the
    /// source drive is then an error, not a crash.
    pub fn reader(&self, f: &DiscFile) -> std::io::Result<impl Read + '_> {
        let mut file = &self.file;
        file.seek(SeekFrom::Start(f.offset))?;
        Ok(file.take(f.size))
    }

    pub fn find(&self, path: &str) -> Option<&DiscFile> {
        self.files.iter().find(|f| f.path.eq_ignore_ascii_case(path))
    }

    pub fn total_size(&self) -> u64 {
        self.files.iter().map(|f| f.size).sum()
    }
}

/// Reads the directory table at `table` (`table_size` bytes) into `out`.
fn read_dir(
    data: &[u8],
    game_offset: u64,
    table: u64,
    table_size: u64,
    prefix: &str,
    depth: u32,
    tables: &mut HashSet<u64>,
    out: &mut Vec<DiscFile>,
) -> Result<(), OpenError> {
    // A table listed twice (no real disc does) could fan out exponentially.
    if depth > MAX_DEPTH || table + table_size > data.len() as u64 || !tables.insert(table) {
        return Err(OpenError::Damaged);
    }
    let table = &data[table as usize..(table + table_size) as usize];
    // The tree is walked with an explicit stack (left subtree, entry, right
    // subtree) so a large directory can't overflow the call stack.
    let mut stack: Vec<(u16, bool)> = vec![(0, false)];
    let mut visited = 0usize;
    while let Some((ordinal, expanded)) = stack.pop() {
        visited += 1;
        if visited > table.len() {
            return Err(OpenError::Damaged); // a cycle
        }
        let p = ordinal as usize * 4;
        if p + 14 > table.len() {
            return Err(OpenError::Damaged);
        }
        let node_l = u16::from_le_bytes([table[p], table[p + 1]]);
        let node_r = u16::from_le_bytes([table[p + 2], table[p + 3]]);
        if !expanded {
            // Right first on the stack, so left comes out first.
            if node_r != 0 {
                stack.push((node_r, false));
            }
            stack.push((ordinal, true));
            if node_l != 0 {
                stack.push((node_l, false));
            }
            continue;
        }
        let sector = u32::from_le_bytes(table[p + 4..p + 8].try_into().unwrap()) as u64;
        let length = u32::from_le_bytes(table[p + 8..p + 12].try_into().unwrap()) as u64;
        let attributes = table[p + 12];
        let name_len = table[p + 13] as usize;
        if p + 14 + name_len > table.len() {
            return Err(OpenError::Damaged);
        }
        let name = String::from_utf8_lossy(&table[p + 14..p + 14 + name_len]).into_owned();
        // Every entry becomes a file under the install folder: a name that could
        // leave it ("..", "C:x", a device) means a damaged or crafted image.
        if name.contains(['/', '\\']) || rinkside_core::join_rel(Path::new(""), &name).is_none() {
            return Err(OpenError::Damaged);
        }
        let path = if prefix.is_empty() { name } else { format!("{prefix}/{name}") };
        let offset = game_offset + sector * SECTOR;
        if attributes & ATTR_DIRECTORY != 0 {
            if length != 0 {
                read_dir(data, game_offset, offset, length, &path, depth + 1, tables, out)?;
            }
        } else {
            if offset + length > data.len() as u64 {
                return Err(OpenError::Damaged);
            }
            out.push(DiscFile { path, offset, size: length });
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    /// One table entry: left, right, sector, length, attributes, name.
    fn entry(l: u16, r: u16, sector: u32, len: u32, attr: u8, name: &str) -> Vec<u8> {
        let mut e = Vec::new();
        e.extend_from_slice(&l.to_le_bytes());
        e.extend_from_slice(&r.to_le_bytes());
        e.extend_from_slice(&sector.to_le_bytes());
        e.extend_from_slice(&len.to_le_bytes());
        e.push(attr);
        e.push(name.len() as u8);
        e.extend_from_slice(name.as_bytes());
        while e.len() % 4 != 0 {
            e.push(0xFF);
        }
        e
    }

    /// A tiny image: root {default.xex, media/ {a.bin}}.
    fn image() -> Vec<u8> {
        let mut img = vec![0u8; 40 * SECTOR as usize];
        let fs = 32 * SECTOR as usize;
        img[fs..fs + 20].copy_from_slice(MAGIC);
        // media/ (sector 34) holds a.bin (sector 37).
        let media = entry(0, 0, 37, 3, 0, "a.bin");
        // The root (sector 33): "default.xex" (sector 36), its right child "media".
        let first = entry(0, 0, 36, 5, 0, "default.xex");
        let mut root = entry(0, (first.len() / 4) as u16, 36, 5, 0, "default.xex");
        root.extend(entry(0, 0, 34, media.len() as u32, ATTR_DIRECTORY, "media"));
        img[fs + 20..fs + 24].copy_from_slice(&33u32.to_le_bytes());
        img[fs + 24..fs + 28].copy_from_slice(&(root.len() as u32).to_le_bytes());
        let put = |img: &mut Vec<u8>, sector: usize, bytes: &[u8]| {
            let at = sector * SECTOR as usize;
            img[at..at + bytes.len()].copy_from_slice(bytes);
        };
        put(&mut img, 33, &root);
        put(&mut img, 34, &media);
        put(&mut img, 36, b"XEX2!");
        put(&mut img, 37, b"abc");
        img
    }

    #[test]
    fn reads_a_disc_tree() {
        let path = std::env::temp_dir().join(format!("rinkside-xdvdfs-{}.iso", std::process::id()));
        std::fs::write(&path, image()).unwrap();
        let disc = DiscImage::open(&path).unwrap();
        let names: Vec<&str> = disc.files.iter().map(|f| f.path.as_str()).collect();
        assert_eq!(names, vec!["default.xex", "media/a.bin"]);
        assert_eq!(disc.data(disc.find("DEFAULT.XEX").unwrap()), b"XEX2!");
        assert_eq!(disc.data(disc.find("media/a.bin").unwrap()), b"abc");
        assert_eq!(disc.total_size(), 8);
        drop(disc);
        let _ = std::fs::remove_file(&path);
    }

    #[test]
    fn rejects_a_non_disc() {
        let path = std::env::temp_dir().join(format!("rinkside-notdisc-{}.iso", std::process::id()));
        std::fs::write(&path, vec![0u8; 100 * 1024]).unwrap();
        assert_eq!(DiscImage::open(&path).err(), Some(OpenError::NotXdvdfs));
        let _ = std::fs::remove_file(&path);
    }
}
