# ECHL expansion

The expansion uses league 17, group 50, team IDs 736–765 and art IDs 700–729. The existing
PWHL-capable runtime handles these IDs. This change uses the upstream overall calculation
and adds no engine hooks. Team and league labels are supplied in English.

## December 30 release

[Release data](../../tools/content/data/expansion) ships in this checkout. The
community roster in `all_leagues.SYS-DATA` contains all 39 roster tables for
401 teams. `players.csv` is a review export of 9,070 evaluated players.
`portraits.csv` maps **all** 3,830 portrait pairs to bio IDs and source pages,
including four outside that review. The save is authoritative. The review CSV
does not drive the build.

Start with the unexpanded December 30 release in the publisher's staging game
(`_mods/db/nhlng.db` SHA-256 starting with `28fce566`) and its own original
`_compiled` files. Run this read-only preflight with Python 3.10 or newer.

```powershell
python -B tools/content/expansion.py --game $game
```

Expect 11 roster and menu files and 10,017 art files. The preflight reconstructs
them in memory. No Workshop, Roster Suite, external art archive, or new game
installation is needed.

* `tools/deploy/publish_rosters.ps1` includes the expanded roster, menus and
  artwork by default. Existing commands with `-Expansion` still work.
  Use `-NoExpansion` only to publish the staging content without the overlay.
  The separate `-NoJerseys2627` option does not disable expansion uniforms.
  Use the Python preflight above for local QA without publishing.
* For manual packaging, pass `--expansion` to **both** `roster_pack.py` and
  `art_pack.py`. The former overlays the roster, English labels, selectors and
  age popup in memory. The latter adds the expansion to the normal art index,
  separate from the optional 2026–27 jersey replacements. Keep the matching
  roster and art together. A client executable build alone will not install them.
* The roster merge copies live records including birthdays, assignments, contracts,
  draft picks, equipment and ratings. It preserves release database capacities
  and non-roster tables. Keep the community save's year values on its 2015
  season clock. The front-end age popup uses December 30, 2026 for 3,618
  expansion players. Rebuild the popup after birthday or assignment changes.
  Existing user saves can override the new built-in roster.

The XZ files hold launcher-format NHLRPAK1 patches against original game
templates. Each team chunk starts at the displayed art ID and covers up to
ten teams. It contains both uniforms, menu previews, lettering, pants, socks,
five logos, center ice and pucks. The officials chunk includes league badges.
Portrait chunks group the full and small images by art ID. The launcher gets
ordinary picture chunks through the existing publisher. The Git files use XZ
to share repeated texture data across teams. `index.json` records the art
chunk hashes and compatible menu inputs.

For later updates use `roster_xbox.py export` on a compatible expanded save.
Keep the same art IDs or update the corresponding patches. To refresh art
use `roster_pack.build(game, rels, name, mods=staging)` for just the changed
group, compress the returned bytes with Python's `lzma.compress`, and update
the compressed file's SHA-256 in `index.json`. The menu patch is built the
same way from the nine modified ION files and English localization. Refresh
the review exports and portrait attribution alongside the content.

## Rebuilding the original designs

The following authoring workflow targets the earlier base and requires the
original art inputs. Use the release path above for the December 30 database.


Run `tools/content/echl_pack.py` with Python 3.10+, NumPy, Pillow with DDS support
(tested with 12.3), Roster Suite and the owner's Roster Workshop tools. The compiler
checks the base database and each modified menu against known hashes before using their layouts.

* `--game` selects the base installation with 999 jersey rows and 6,058 equipment rows.
* `--workshop` points at the Tools directory containing uniforms.py and Reference.
* `--suite` points at the Roster Suite Python sources, including the equipment capacity fix.
* `--roster` supplies the expanded RosterFile from the roster build. It must already contain
  all 30 teams and their players. The compiler does not fetch or rate players.
* Optional `--roster-date YYYY-MM-DD` calculates ages for ECHL Player Info at that
  cutoff using the save birthdays and Roster Suite's `blues.json` birth year shift.
  The stock popup receives season ages without birthdays. Only the front-end
  popup for the matching team and player IDs uses the calculated value. Rebuild
  the overlay with the save when updating dates or assignments. Career modes
  keep the game's own age and development calculations.
* `--assets` contains the extracted echl/ tree, logos/CODE.png files, league.png and the
  menu-preview.png mannequin used for Hometown Remix. The club codes and two exact
  diffuse files per club are in [the manifest](../../tools/content/data/echl.json).
  File suffixes in the archive do not reliably identify the diffuse layer. Trenton has
  no source textures and uses a procedural kit with its own badge.
* `--out` must be a new directory outside the game installation.

```powershell
python tools/content/echl_pack.py --game $game --workshop $workshop --suite $suite `
  --assets $assets --roster $roster --roster-date 2026-12-29 --out out/echl-release
```

## NCAA Division I option

Use the [school manifest](../../tools/content/data/ncaa.json) with the ECHL assets above.
The school crest directory contains transparent PNGs named by art ID, for example
`730.png` for Air Force. The manifest's logo paths refer to College Hockey News.
Use local copies you are authorized to use. The divisional badges use Arial Bold.
The [uniform table](../../tools/content/data/ncaa_uniforms.csv) assigns a design
by school code. Men's and women's programs at the same school share a design.
Use `crest` for the local logo, plain capitals for an arch, `|` for a second
line, `diagonal:` for descending letters or `script:` for Segoe Script Bold.
The compiler uses separate waist, sleeve, shoulder, number and collar settings.
The socks follow the sleeve pattern. `gold` uses the school's secondary color on
dark jerseys and `plain` uses single-color numbers on both jerseys. These are approximate
designs and may differ from the uniforms worn in a particular season.

| Selector | League | Group | Teams | Art | Players on Dec 29, 2026 |
| --- | --- | --- | --- | --- | --- |
| NCAA Men | 18 | 51 | 768–829 | 730–791 | 1,717 |
| NCAA Women | 19 | 52 | 830–874 | 792–836 | 1,140 |

```powershell
python tools/content/echl_pack.py --game $game --workshop $workshop --suite $suite `
  --assets $assets --ncaa-crests $crests --roster $combinedRoster `
  --roster-date 2026-12-29 --out out/college-release
```

Supply the combined 401-team roster and install the matching output save in
a separate profile. Loading an older ECHL save can keep its 294 teams even
after the engine resizes its tables. An empty school list or a generic custom
team in the picker is a reason to check which save loaded. The compiler
validates team IDs, art, jerseys, dressed counts and save capacities against
the expanded overlay. It leaves scoring, online sync and career logic unchanged.

### December roster build

The local Roster Suite build used College Hockey News team rosters, skater and
goalie tables, KRACH, Elite Prospects and three seasons of Hudl InStat reports
for both divisions. It used NCAA tournament 65 and NCAA Division I (W) 3202.
Run each division through its own position cohorts. Combine the college
production and workload rates with minor-league offense, defense and goalie
metrics. Use the tracked puck skills and goalie location models where sample
thresholds allow. Estimate missing skills from the position profile. Include
matched junior history for incoming players. Penalty minutes per ice time
inform discipline, with estimated usage where time is unavailable.

Current ability uses separate centers of 62.35 and 67.5 before the player
and program adjustments. The program term uses KRACH round-robin winning
probability minus 0.5, multiplied by 9 for men and 10 for women, plus
`1.6 * (0.5 - (scheduleRank - 1) / (teamCount - 1))`. Goalies receive 65%
of this term. The women's high end tapers above 77. Potential is separate
from current ability. These are tuning choices for this snapshot.
The women's roster supplies player records for possible future progression.
It does not add a career draft or an NCAA season mode.

### Repeating the game checks

* In Play Now select teams from both divisions, check both jerseys, enter a
  game and check the scoreboard, skaters, goalies and puck.
* From Customize, Roster Management, Edit Lines, choose NCAA Women. Check
  Clarkson and wrap backward to Saint Michael's. Repeat with NCAA Men from
  Air Force to Western Michigan. Check Player Info, 18 dressed skaters and
  two dressed goalies. Colgate uses Taylor Senecal in a forward spot.
  Minnesota Duluth uses Pauliina Salonen at center.
* With `NHL_ROSTER_UPGRADE_DUMP` enabled, compare all 39 tables in `loaded.db`
  with the supplied save. Check for initialized growth speeds separately.
  Count contracts by NHL rights owner across every league and check the
  45-skater and 50-contract limits. Reserve rights do not imply a contract.
* For the combined selector, moving up from NHL visits PWHL, NCAA Women,
  NCAA Men and ECHL in that order. Online peers need matching content.

## Menu and art integration

[echl_menus.py](../../tools/content/echl_menus.py) inserts an ECHL case before
each corresponding PWHL case in the roster menus and the shared online
TeamStrategy. It relocates branches and function sizes, then parses the result.
For a new menu revision, locate the PWHL cases again before updating hashes and
instruction ranges. The main menu also needs the English ECHL localization key.

The uniform compiler samples the torso and sleeve sections separately. The
front, back and side seam mappings follow the style 0 jersey mesh. Kansas City
and the Savannah light jersey have a tapered chest band in the source atlas.
Check those designs from the side and rear as well as the front. The compiler
also builds a puck for each team art ID and applies the league badge to the
stock NHL officials' uniform. This build requests referee assets under both
league 17 and the fallback filename with decimal ID 16843009.

NCAA officials use the same NHL stripes with the men's or women's NCAA
badge on the chest and helmet. The pack stores the four textures for each
uniform under league IDs 18 and 19. The [loose asset loader](../../shared/filesystem/loose_tree_device.cpp)
provides missing ID 16777216 files from 18 for men's games. Women's games
request stock ID 1, so the loader substitutes 19 only for the referee files
opened immediately after a women's home puck (team art IDs 792 through 836).
Keep this range in sync with [the school list](../../tools/content/data/ncaa.json).
When updating the game, check the puck and the following helmet and three
jersey opens with `NHL_LOG_ASSET_OPENS=1` for both NCAA leagues and the AHL.

## Names, numbers and fabric

[Uniform lettering](../../tools/content/uniform_lettering.py) uses the stock
style-0 kit 108 placement map for both variants. It puts names and digits on
the back, smaller digits on each sleeve and a captain letter on the upper
chest. Kit 324 had a center-front number and no sleeve numbers. The compiler
replaces the old chest relief and gloss as well as the visible artwork. The
menu preview uses the same garment colors and removes the mannequin's printed
crest from the lighting sample.

Keep the original DDS files beside each selected ECHL diffuse. The compiler
recognizes the lettering by its alpha coverage and digit rows, including
Rapid City's `hotspots` files. Trenton uses recolored stock lettering. The
school styles use stock glyph shapes with team fills and outlines. A missing
atlas fails the build rather than silently supplying another club's colors.

To review the output, select Play Now, switch the home side to NCAA Men
and select Michigan. Choose Kansas City in the ECHL for the away side.
Leave the controller in the center, confirm and advance to gameplay.
Check the back nameplate, sleeve digits, and an unobstructed chest during
the introductions. Repeat with Wisconsin from NCAA Women to check the
diagonal wordmark. In the compiled `name_0_ART_VARIANT_cm.rx2` files,
the placement channel should contain IDs 0, 1, 2, 3, 5 and background 255.
ID 6 would restore the chest number.

## Packaging and checks

The output contains an additive database overlay under `_mods`, the separate
`RosterFile` and full resolution previews. The compiler checks that every existing
live database record is unchanged. It allocates separate links where the base
roster already uses a player. The save carries transfers, contracts, ratings and
lines. Use the overlay and save together. A stock save alone has insufficient room.

Merge the overlay into a separate copy of the matching game's `_mods`. Register the
save in a dedicated profile with `python tools/content/roster_xbox.py install
out/echl-release/RosterFile $profile --name ECHL`. Launch with that game data root
and user data root. In Play Now open either league list, choose ECHL, check wraparound
from Adirondack to Worcester, then play an ECHL matchup. Check both uniform previews,
the center ice logo, the score bug and live play. Use `NHL_ROSTER_UPGRADE_DUMP` to compare
the loaded roster tables against the supplied save. The engine can initialize unset
skater growth speeds on load.

In Customize, check Team Rosters, both sides of Player Movement, Edit Lines
and Jersey Numbers in Roster Management. Check Edit Player in Creation Zone.
Verify the ECHL label and the first and last clubs. Open Player Info for
a player whose birthday falls between the season start and roster date.
Check age, nationality flag and position. Switch back to PWHL and check a
player there to confirm the regular popup still works.

Use matching overlays on both clients for local online tests. The shared
selector affects team choices and leaves online roster loading unchanged.
Online Versus uses the built-in roster. Local save edits stay offline.
With ECHL alone, press LT twice from NHL through PWHL to reach ECHL. Start a Versus game
and check the puck and officials in the game log. In Team Play, pick a side
and ready a position before pressing Y to select a team and X for uniforms.
In EASHL, open Create Club, Select Team Uniform, then Existing Team. Confirm
the club name and crest appear on the form without submitting it.

Keep the game files, saves, licensed feeds, credentials and generated previews outside Git.
