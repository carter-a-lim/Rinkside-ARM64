# RinkSide in Rust

The RinkSide launcher, its setup program and the game installer, written in
Rust, for **Windows and Linux**, with an **Apple Silicon** launcher and installer. The launcher and setup are
[Tauri 2](https://tauri.app) apps whose windows are HTML/CSS/JS, drawn like the
website's poster wall. The installer has no window. They replaced the C++
versions, which were removed on 2026-12-06.

| Program | What it does |
|---|---|
| `rinkside-setup` (`RinkSide-Setup.exe`) | The one file players download: downloads RinkSide into a folder they choose, adds shortcuts, opens it |
| `rinkside` (`RinkSide.exe`) | The launcher: install the game from your own disc, play online, profile, friends, settings, self-updates |
| `nhl-legacy-builder` | The installer the launcher runs behind its Install page: checks the disc image, copies the game off it, lays down the port, unpacks the archives. Same commands and output as the old C++ one |

On Apple Silicon, see the [Mac guide](macos/README.md) for the native build,
ISO installation through **Install**, online sessions and release checks.

## Layout

```
core           shared: settings (launcher.json), server API, roster and picture
                      packs, updates, the game's settings file, starting the game
builder        nhl-legacy-builder, with its own XDVDFS (.iso) reader
app            the launcher; ui/ is its window, src/app.rs what it does
setup          the setup; ui/ is its window (the launcher's look), src/install.rs
                      the download and shortcuts
build-linux.sh        the Linux programs (run on Ubuntu 22.04)
wsl-setup.sh          one time: makes an Ubuntu 22.04 WSL distro ready for build-linux.sh
```

## Building

Run these commands from the repository root. Servers build separately in [online/rust](../online/rust/).

```powershell
powershell -ExecutionPolicy Bypass -File launcher\build.ps1          # Windows
powershell -ExecutionPolicy Bypass -File launcher\build.ps1 -Linux   # also Linux
```

Rust 1.92 or newer. Windows programs land in `target\release`; the launcher and
setup draw with the system's WebView2 (part of Windows 10 and 11).

`-Linux` runs `build-linux.sh` in the Ubuntu 22.04 WSL distro `rinkside-jammy`
(`-Distro` picks another; set it up once with `wsl-setup.sh`) and copies the
programs to `target\linux`:

- `rinkside` and `rinkside-setup` are AppImages. WebKitGTK, GTK and libsoup are
  inside them, so they run on SteamOS and Bazzite, which don't have them. From
  the system they take glibc 2.35+, the graphics drivers, fontconfig, freetype
  and harfbuzz, which every desktop has. The launcher is named `rinkside`, the
  name setup, shortcuts and self-update use.
- `nhl-legacy-builder` is a plain program (glibc 2.35+).

CI builds the same three files on Ubuntu 22.04 (the `rinkside-linux`
artifact). A plain `cargo build` on Linux needs the `-dev` packages of
`webkit2gtk-4.1` and `libsoup-3.0`, and the result needs them installed to run.
macOS builds on a Mac only.

## Packaging and publishing

```powershell
# Windows release with the Rust programs
powershell -ExecutionPolicy Bypass -File tools\release\package_online.ps1 -Version 0.9.0 -BasePayload <old payload> -Rust
# Linux release from it (refuses a launcher or setup that isn't an AppImage)
powershell -ExecutionPolicy Bypass -File tools\release\package_linux.ps1 -Version 0.9.0
# Publish each
powershell -ExecutionPolicy Bypass -File tools\deploy\publish_update.ps1 -Version 0.9.0 -Zip out\release\RinkSide-0.9.0.zip -Setup out\release\RinkSide-Setup.exe
powershell -ExecutionPolicy Bypass -File tools\deploy\publish_update.ps1 -Version 0.9.0 -Platform linux -Zip out\release\RinkSide-0.9.0-linux.tar.gz -Setup out\release\rinkside-setup-linux
# Windows ARM64 release (package_online.ps1 -Arm64)
powershell -ExecutionPolicy Bypass -File tools\deploy\publish_update.ps1 -Version 0.9.0 -Platform arm64 -Zip out\release\RinkSide-0.9.0-arm64.zip -Setup out\release\rinkside-setup-arm64.exe
```

Windows x64 launchers update from `/updates/manifest.json`, Windows ARM64 ones
from `/updates/arm64/manifest.json` and Linux ones from
`/updates/linux/manifest.json`. The setup downloads
`/updates/download/RinkSide.zip`, `/updates/download/RinkSide-arm64.zip` or
`/updates/download/RinkSide-linux.tar.gz`.

## Linux

The game stays a Windows program. The launcher runs it through the newest
Steam Proton it finds (numbered releases ahead of Experimental, including
GE-Proton in `compatibilitytools.d` and other Steam libraries), or the system
`wine`. Settings > Linux picks another one. The prefix lives in
`~/.local/share/RinkSide/prefix`; settings and saves in
`~/.config/NHLLegacyOnline` (owner-only, it holds the session).

The installer runs natively. Only its last step, unpacking the game's `.big`
archives, uses the Windows unpacker through the same Proton or wine, unless the
payload carries native `extract_big_cli` and `quickbms` builds.

Run from an AppImage, the launcher's own file is the AppImage (its install
folder and self-update live beside it), and the programs it starts (the game,
the installer, the browser) get the system's GTK, not the AppImage's
(`launch::outside_appimage`).

## Design review

- Launcher: `NHLLAUNCHER_DEMO=1` fills every page with sample data (no server
  or install needed); `NHLLAUNCHER_TAB=<page>` opens a page.
- Setup: `RINKSIDE_SETUP_SCREEN=form|working|installed|error` shows that screen
  with sample text.
- The launcher's `ui/` folder also renders in any Chromium browser given a
  stand-in for `window.__TAURI__` (`window.RS_PREVIEW`, see the top of `app.js`).
