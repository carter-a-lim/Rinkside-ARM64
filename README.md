<p align="center">
  <img src="shared/assets/branding/rinkside-mark.png" width="92" alt="">
</p>
<h1 align="center">RinkSide</h1>
<p align="center"><strong>NHL Legacy on PC, with online leagues, team play and local mods.</strong></p>
<p align="center">
  <a href="https://play.zamboni.gg/download/windows"><img alt="Download for Windows" src="https://img.shields.io/badge/Download-Windows-0067B8?style=for-the-badge"></a>
  <a href="https://play.zamboni.gg/download/linux"><img alt="Download for Linux and Steam Deck" src="https://img.shields.io/badge/Download-Linux_%26_Steam_Deck-283648?style=for-the-badge"></a>
  <a href="https://github.com/rinkside15/Rinkside/releases/latest"><img alt="Latest release notes" src="https://img.shields.io/badge/Latest_release-Notes-B41032?style=for-the-badge"></a>
</p>
<p align="center">
  <a href="#play">Play</a> · <a href="#make-a-mod">Make a mod</a> · <a href="#find-the-code">Find the code</a> · <a href="#contribute">Contribute</a> · <a href="documentation/README.md">Documentation</a>
</p>

RinkSide brings the Xbox 360 version of NHL Legacy to PC. Play a season offline, join a 3-on-3 drop-in,
or run a 32-team GM Connected league. RinkSide also hosts EASHL clubs, ranked Online Versus,
Hockey Ultimate Team, live spectating, and voice and text chat.

| Original NHL Legacy menu | RinkSide settings · F1 or Guide |
|:---:|:---:|
| [![Original menu with Play selected](documentation/images/main-menu.png)](documentation/images/main-menu.png) | [![Graphics settings with the full-screen menu turned off](documentation/images/settings.png)](documentation/images/settings.png) |

## Play

**Bring your own legally dumped Xbox 360 copy of NHL Legacy.** The installer checks `default.xex`
against the supported, unmodified game image. A different region, modified executable or applied
title update can prevent installation.

For a local Apple Silicon build, see the [experimental macOS client and two-player setup](documentation/macos.md).

For a local Windows on ARM build, see the [experimental Windows ARM64 port](documentation/windows-arm64.md).

For Windows and Linux, you’ll need about **10 GB free**, a Vulkan-capable GPU and an **x86-64-v3 CPU** with AVX2, FMA and BMI1/2.

| Platform | Install |
|---|---|
| Windows 10 or 11 (64-bit) | Run [RinkSide-Setup.exe](https://play.zamboni.gg/download/windows). Install the [Visual C++ x64 runtime](https://aka.ms/vs/17/release/vc_redist.x64.exe) if needed. |
| Linux or Steam Deck | Download [rinkside-setup-linux](https://play.zamboni.gg/download/linux), run `chmod +x rinkside-setup-linux`, then `./rinkside-setup-linux`. The launcher runs natively and starts the game through [Proton or Wine](documentation/linux.md). |

1. Open **Install**, choose your disc `.iso` and pick an installation folder. The launcher verifies the dump, unpacks the game and downloads the roster pack.
2. Choose **Play offline** for local play. For multiplayer, sign in and choose **Play online**.
3. In the game, press **F1** or **Guide** to adjust graphics, manage friends or set up voice chat. **F2** toggles the FPS counter.

<details>
<summary>Verify a dump or install from an extracted folder</summary>

Run the bundled builder from the launcher directory. Verification leaves your game files untouched.

```powershell
.\nhl-legacy-builder.exe verify --iso "C:\Dumps\NHL Legacy.iso"
.\nhl-legacy-builder.exe verify --from "C:\Dumps\NHL Legacy"
.\nhl-legacy-builder.exe install --from "C:\Dumps\NHL Legacy" --out "C:\Games\NHL Legacy"
```

</details>

### Keyboard controls

On Windows, Linux and [Mac](documentation/macos.md#standalone-game), you can play with just a keyboard. If you plug in a controller, both
control player one. Keyboard controls are on by default. On Windows and Linux, turn them and menu mouse input
off under **Settings → Controller → Keyboard controls** in the launcher.

Open **Controller Settings** from **Customize → Settings** or the pause menu, then click
**Keyboard settings** in the title bar. Pick a key from a dropdown to apply and save it immediately. Picking a key in use swaps the bindings.
**Restore keyboard defaults** resets only the keyboard layout.

In menus, WASD or the arrows move, Space selects, Esc goes back, Q / E are the bumpers
and 1 / 3 or Page Up / Page Down are the triggers. Those keys stay fixed.
The default match layout works with the game's control presets, including NHL 94.

| Default match keys | Controller action |
|---|---|
| WASD | Left stick (skate) |
| IJKL | Right stick (Skill Stick) |
| C / M | Left / right stick click |
| 1 / 3 | Left / right trigger |
| Q / E | Left / right bumper |
| Space / F or Esc or Backspace | A / B |
| X / Y or R | X / Y |
| Arrows | D-pad |
| Tab / H | Start (pause) / Back |

With the default keys, Skill Stick and your team attacking up, hold **K** to wind up, then release it and press **I**
for a slap shot. **Open chat (online)** defaults to Enter. Changing it only affects opening
the chat box. Enter still sends, Esc cancels and Tab switches rooms. In menus, T opens chat
when Enter or your chosen key is used for navigation.

## Make a mod

You can replace game files without building the client. Start with one file so you can see exactly
what changed. For example, to replace a boot image, mirror its path under `game/_compiled/` in a new folder.

```text
MyBootScreen/
└── files/
    └── rendering/
        └── boot/
            └── texlib_0.rx2
```

1. Put your edited `texlib_0.rx2` at the path above. Keep the original in `game/_compiled/` intact.
2. Close the game. In the launcher, choose **Mods → Add a mod folder**, select **MyBootScreen** and enable it.
3. Choose **Play offline** and check the boot screen. To undo the change, disable the mod and launch again.

**Load order matters.** If two mods replace the same file, the lower one in the list wins.
For a mod with a `db/` folder, select **Use its rosters** to load its roster data.

**Add a mod folder** copies the folder into `<install>/mods/`. To keep editing, choose **Open mods folder**
and edit the imported copy. The launcher manages `<install>/game/_mods/` when you press Play.

**Active mods disable online play.** Switch them off before joining a lobby.

[Mod formats and patches](documentation/game/mods.md) · [Mod loader](offline/mods/) · [Roster and art tools](tools/content/)

## Find the code

The [ReXGlue SDK](https://github.com/rexglue/rexglue-sdk) translates the game’s PowerPC code into
native x86-64 code. **One game executable** combines the offline features, multiplayer client and shared
systems. The launcher and servers build separately.

| Folder | What belongs here | Common starting points |
|---|---|---|
| [`offline/`](offline/) | Local modes and player mods | [Franchise](offline/franchise/) · [Rosters](offline/rosters/) · [PWHL](offline/pwhl/) |
| [`online/`](online/) | Multiplayer features and backend services | [Lobbies](online/client/lobby/) · [GM Connected](online/client/gm-connected/) · [Servers and relays](online/README.md#services) |
| [`shared/`](shared/) | Systems used across modes | [Input](shared/input/) · [Menus](shared/frontend/) · [Rendering](shared/renderer/) · [Gameplay](shared/gameplay/) |
| [`launcher/`](launcher/) | Desktop app, installer and updates | [Interface](launcher/app/ui/) · [Mod management](launcher/core/src/mods.rs) · [Disc installer](launcher/builder/) |
| [`tools/`](tools/) | Development and release tools | [Build scripts](tools/build/) · [Game test rigs](tools/e2e/) · [Releases](tools/release/) |

**Where should a fix go?** Put it beside the feature it protects. A draft crash in an online league
belongs in [GM Connected](online/client/gm-connected/team_source_guards.cpp). A controller fix that
affects every mode belongs in [shared input](shared/input/). If an old path no longer works, search
by filename with `git ls-files "*name.cpp"`.

## Contribute

1. **Trace the feature.** Start with the [architecture guide](documentation/architecture.md).
   For a guest function such as `sub_XXXXXXXX`, look up the address in the [function index](documentation/re/function-index.md)
   and read the [hooking guide](documentation/re/hooking-guide.md) before writing a hook.
2. **Build the component you changed.** The game needs [SDK setup and code generation](documentation/bootstrap.md)
   from your own dump. Register new C++ files in [CMakeLists.txt](CMakeLists.txt). The launcher and Rust services
   have independent Cargo workspaces.
3. **Verify the change.** Run the [relevant test rig](documentation/workflows/testing-and-rigs.md), record what you
   tested and include a log or screenshot with the pull request. Update the relevant [documentation](documentation/README.md)
   when behavior changes. Keep game files, generated code, private settings and credentials out of commits.

<details>
<summary>Build commands from the repository root</summary>

Run only the commands for your component. These builds leave the game closed.

```powershell
# Windows development client after SDK setup and code generation
.\tools\build\_game_ffx_build.bat

# Optimized Windows client
.\tools\build\_build_vk_opt.bat configure
.\tools\build\_build_vk_opt.bat

# Launcher, setup and installer
cargo build --locked --workspace --manifest-path launcher/Cargo.toml

# Rust servers and test harnesses
cargo build --locked --workspace --manifest-path online/rust/Cargo.toml
```

See the [contributor guide](CONTRIBUTING.md) for C# dependencies and build commands,
the [launcher guide](launcher/README.md) for platform requirements and the
[service map](online/README.md#services) for the Python match server.

</details>

[Contribution checklist](CONTRIBUTING.md#before-submitting) · [Documentation index](documentation/README.md) · [Agent instructions](AGENTS.md)

## Project notice

RinkSide is an independent fan preservation project. It has no affiliation with or endorsement from
EA or Microsoft. No game files are distributed with the project. Do not request or share unauthorized
copies. See [third-party notices](tools/release/THIRD-PARTY-NOTICES.txt) and the notices bundled with each release.
