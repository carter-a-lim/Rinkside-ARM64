//! What can go wrong, worded for players (same texts as the old C++ tools/packager).

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Code {
    InputMissing,
    NotXdvdfs,
    Truncated,
    NoDefaultXex,
    HashMismatch,
    BadPayload,
    DiskFull,
    OutDirUnwritable,
    ExtractFailed,
    Cancelled,
}

#[derive(Clone, Debug)]
pub struct Error {
    pub code: Code,
    pub detail: String,
}

impl Error {
    pub fn new(code: Code, detail: impl Into<String>) -> Self {
        Self { code, detail: detail.into() }
    }

    pub fn describe(&self) -> String {
        let mut msg = match self.code {
            Code::InputMissing => "The input path does not exist or cannot be read.",
            Code::NotXdvdfs => {
                "This file is not a recognized Xbox 360 disc image (no XDVDFS volume found at any known \
                 partition offset). Make sure you selected a raw .iso dump of the NHL Legacy disc."
            }
            Code::Truncated => "The disc image appears incomplete or damaged. Re-dump the disc and try again.",
            Code::NoDefaultXex => {
                "No default.xex was found at the root of this image - it does not look like an Xbox 360 \
                 game disc for NHL Legacy."
            }
            Code::HashMismatch => {
                "The game executable (default.xex) does not match the supported vanilla NHL Legacy build. \
                 Common causes: a different region/version of the game, a modified dump, or a disc with a \
                 title update applied. This port only supports the vanilla image it was recompiled from."
            }
            Code::BadPayload => {
                "The builder's payload directory is missing or damaged (payload/manifest.toml not \
                 readable). Re-extract the release and run the builder from inside that folder."
            }
            Code::DiskFull => "Not enough free disk space at the install destination.",
            Code::OutDirUnwritable => {
                "Cannot write to the install destination (permission denied or the folder is in use)."
            }
            Code::ExtractFailed => {
                "Copying game files failed partway through. The install is incomplete - re-run the \
                 builder to retry."
            }
            Code::Cancelled => "Installation cancelled.",
        }
        .to_string();
        if !self.detail.is_empty() {
            msg.push_str("\n  (");
            msg.push_str(&self.detail);
            msg.push(')');
        }
        msg
    }
}

pub type Result<T> = std::result::Result<T, Error>;
