//! Where the game comes from: a raw disc image (.iso) or an already-extracted
//! game folder (with default.xex at its root).

use std::fs::File;
use std::io::{Read, Write};
use std::path::{Path, PathBuf};

use crate::errors::{Code, Error, Result};
use crate::xdvdfs::{DiscImage, OpenError};

/// Big enough for disc speed, small enough for ~10 progress updates a second
/// on a slow drive.
const COPY_CHUNK: usize = 4 << 20;

pub struct GameFile {
    /// Forward-slash path in the game tree.
    pub rel_path: String,
    pub size: u64,
}

/// `progress(bytes_done, bytes_total, current_file)`.
pub type Progress<'a> = &'a mut dyn FnMut(u64, u64, &str);

pub enum Source {
    Iso(DiscImage),
    Folder { root: PathBuf, xex: PathBuf },
}

fn write_failed(dest_root: &Path, dst: &Path, remaining: u64) -> Error {
    let free = fs2::available_space(dest_root).unwrap_or(u64::MAX);
    if free < remaining {
        Error::new(Code::DiskFull, dst.display().to_string())
    } else {
        Error::new(Code::ExtractFailed, dst.display().to_string())
    }
}

fn dest_path(dest: &Path, rel: &str) -> Result<PathBuf> {
    rinkside_core::join_rel(dest, rel)
        .ok_or_else(|| Error::new(Code::Truncated, format!("a file named {rel:?}")))
}

/// Every file under `root`, with forward-slash relative paths.
fn walk(root: &Path, dir: &Path, out: &mut Vec<GameFile>) -> std::io::Result<()> {
    let mut entries: Vec<_> = std::fs::read_dir(dir)?.collect::<std::io::Result<_>>()?;
    entries.sort_by_key(|e| e.file_name());
    for e in entries {
        let ty = e.file_type()?;
        let path = e.path();
        if ty.is_dir() {
            walk(root, &path, out)?;
        } else if ty.is_file() {
            let rel = path.strip_prefix(root).unwrap_or(&path);
            let rel = rel
                .components()
                .map(|c| c.as_os_str().to_string_lossy())
                .collect::<Vec<_>>()
                .join("/");
            out.push(GameFile {
                rel_path: rel,
                size: e.metadata()?.len(),
            });
        }
    }
    Ok(())
}

impl Source {
    pub fn open(input: &Path, is_folder: bool) -> Result<Self> {
        if is_folder {
            if !input.is_dir() {
                return Err(Error::new(Code::InputMissing, input.display().to_string()));
            }
            let xex = std::fs::read_dir(input)
                .map_err(|e| Error::new(Code::InputMissing, e.to_string()))?
                .flatten()
                .map(|e| e.path())
                .find(|p| {
                    p.is_file()
                        && p.file_name()
                            .map(|n| n.eq_ignore_ascii_case("default.xex"))
                            .unwrap_or(false)
                })
                .ok_or_else(|| Error::new(Code::NoDefaultXex, input.display().to_string()))?;
            return Ok(Source::Folder {
                root: input.to_path_buf(),
                xex,
            });
        }
        if !input.is_file() {
            return Err(Error::new(Code::InputMissing, input.display().to_string()));
        }
        match DiscImage::open(input) {
            Ok(disc) => Ok(Source::Iso(disc)),
            Err(OpenError::Io(detail)) => Err(Error::new(
                Code::InputMissing,
                format!("{}: {detail}", input.display()),
            )),
            Err(OpenError::NotXdvdfs) => {
                Err(Error::new(Code::NotXdvdfs, input.display().to_string()))
            }
            Err(OpenError::Damaged) => Err(Error::new(
                Code::Truncated,
                "the disc's file table is damaged",
            )),
        }
    }

    pub fn describe(&self) -> String {
        match self {
            Source::Iso(d) => format!(
                "XDVDFS image, game partition at 0x{:X}, {} files, {:.2} GB",
                d.game_offset,
                d.files.len(),
                d.total_size() as f64 / (1u64 << 30) as f64
            ),
            Source::Folder { root, .. } => format!("extracted game folder: {}", root.display()),
        }
    }

    /// SHA-256 (lowercase hex) and size of the root default.xex.
    pub fn hash_default_xex(&self) -> Result<(String, u64)> {
        match self {
            Source::Iso(d) => {
                let f = d
                    .find("default.xex")
                    .ok_or_else(|| Error::new(Code::NoDefaultXex, ""))?;
                let mut input = d
                    .reader(f)
                    .map_err(|error| Error::new(Code::InputMissing, error.to_string()))?;
                let sha = rinkside_core::sha256_reader(&mut input)
                    .map_err(|error| Error::new(Code::InputMissing, error.to_string()))?;
                Ok((sha, f.size))
            }
            Source::Folder { xex, .. } => {
                let size = std::fs::metadata(xex)
                    .map_err(|_| Error::new(Code::InputMissing, xex.display().to_string()))?
                    .len();
                let sha = rinkside_core::sha256_file(xex).map_err(|_| {
                    Error::new(
                        Code::InputMissing,
                        format!("failed to hash {}", xex.display()),
                    )
                })?;
                Ok((sha, size))
            }
        }
    }

    pub fn list(&self) -> Result<Vec<GameFile>> {
        match self {
            Source::Iso(d) => Ok(d
                .files
                .iter()
                .map(|f| GameFile {
                    rel_path: f.path.clone(),
                    size: f.size,
                })
                .collect()),
            Source::Folder { root, .. } => {
                let mut out = Vec::new();
                walk(root, root, &mut out)
                    .map_err(|e| Error::new(Code::InputMissing, e.to_string()))?;
                Ok(out)
            }
        }
    }

    /// Copies every file into `dest`, keeping the folder tree. `cancel` is
    /// polled between chunks and files; true stops with Code::Cancelled.
    pub fn extract_all(
        &self,
        dest: &Path,
        progress: Progress,
        cancel: Option<&dyn Fn() -> bool>,
    ) -> Result<()> {
        let files = self.list()?;
        // Checked before anything is written.
        let dsts = files
            .iter()
            .map(|f| dest_path(dest, &f.rel_path))
            .collect::<Result<Vec<_>>>()?;
        let total: u64 = files.iter().map(|f| f.size).sum();
        let mut done = 0u64;
        let mut buf = Vec::new();
        let cancelled = || cancel.is_some_and(|check| check());
        for (i, (f, dst)) in files.iter().zip(&dsts).enumerate() {
            if cancelled() {
                return Err(Error::new(Code::Cancelled, ""));
            }
            if let Some(parent) = dst.parent() {
                let _ = std::fs::create_dir_all(parent);
            }
            let mut out = File::create(dst)
                .map_err(|_| Error::new(Code::OutDirUnwritable, dst.display().to_string()))?;
            let (mut input, src): (Box<dyn Read + '_>, String) = match self {
                // list() keeps the disc's order.
                Source::Iso(d) => {
                    let input = d
                        .reader(&d.files[i])
                        .map_err(|e| Error::new(Code::InputMissing, e.to_string()))?;
                    (Box::new(input) as Box<dyn Read + '_>, f.rel_path.clone())
                }
                Source::Folder { root, .. } => {
                    let src = dest_path(root, &f.rel_path)?;
                    let input = File::open(&src)
                        .map_err(|_| Error::new(Code::InputMissing, src.display().to_string()))?;
                    (
                        Box::new(input) as Box<dyn Read + '_>,
                        src.display().to_string(),
                    )
                }
            };
            if buf.is_empty() {
                buf.resize(COPY_CHUNK, 0);
            }
            loop {
                if cancelled() {
                    return Err(Error::new(Code::Cancelled, ""));
                }
                let n = input
                    .read(&mut buf)
                    .map_err(|_| Error::new(Code::InputMissing, src.clone()))?;
                if n == 0 {
                    break;
                }
                out.write_all(&buf[..n])
                    .map_err(|_| write_failed(dest, dst, total - done))?;
                done += n as u64;
                progress(done, total, &f.rel_path);
            }
            out.flush()
                .map_err(|_| write_failed(dest, dst, total - done))?;
            progress(done, total, &f.rel_path);
        }
        Ok(())
    }
}
