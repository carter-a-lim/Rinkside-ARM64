"""Exercise the packaged Mac performance panel with a disposable profile."""

import argparse
import os
from pathlib import Path
import subprocess
import tempfile
import time


def run(app, game, profile, name, commands, initial, expected):
    env = {k: v for k, v in os.environ.items()
           if not k.startswith(("NHL_", "RINKSIDE_", "REX_", "XE_METAL_"))}
    env.update(RINKSIDE_GAME=str(game), RINKSIDE_PROFILE=str(profile), NHL_VPAD_STDIN="1",
               NHL_TEST_SPECTATE_UI="1",
               RINKSIDE_DISPLAY_MODE="0", RINKSIDE_FPS_CAP="-1", XE_METAL_DISPLAY_SYNC="0",
               SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS="1")
    log = profile / (name + ".log")
    settings = profile / "nhl_enhancements.ini"
    enabled = "true" if expected["four_officials"] == "1" else "false"
    transition = "[metal-officials] enabled="
    with log.open("wb") as out, subprocess.Popen(
        [app / "Contents/MacOS/RinkSide"], cwd=profile, env=env, stdin=subprocess.PIPE,
        stdout=out, stderr=subprocess.STDOUT,
    ) as client:
        try:
            deadline = time.monotonic() + 90
            opened = False
            sent = False
            while time.monotonic() < deadline:
                if client.poll() is not None:
                    raise RuntimeError(f"Early exit, see {log}")
                report = log.read_text(errors="replace")
                if "Metal GPU FAULT" in report:
                    raise RuntimeError(f"GPU fault, see {log}")
                if not opened and "IssueSwap #360 " in report:
                    client.stdin.write((commands[0] + "\n").encode())
                    client.stdin.flush()
                    opened = True
                # A slow first draw can queue navigation before the panel
                # has seen the opening button release.
                if opened and not sent and "[social] panel=5" in report:
                    client.stdin.write(("\n".join(commands[1:]) + "\n").encode())
                    client.stdin.flush()
                    sent = True
                if sent and "[social] panel=0" in report:
                    if report.rpartition(transition)[2].startswith(enabled):
                        break
                    deadline = min(deadline, time.monotonic() + 5)
                time.sleep(0.2)
            else:
                raise TimeoutError(f"Panel or Metal crew setting failed to update, see {log}")
            client.stdin.write(b"quit\n")
            client.stdin.flush()
            if client.wait(timeout=20):
                raise RuntimeError(f"Shutdown failed, see {log}")
        finally:
            if client.poll() is None:
                client.kill()
                client.wait()
    report = log.read_text(errors="replace")
    if "[macOS] Spectator state verified" not in report:
        raise RuntimeError(f"Missing live spectator state after {name}, see {log}")
    if initial not in report or "[social] panel=5" not in report or "Metal GPU FAULT" in report:
        raise RuntimeError(f"Unexpected initial settings or panel, see {log}")
    saved = settings.read_text()
    (profile / (name + ".ini")).write_text(saved)
    if dict(line.split("=", 1) for line in saved.splitlines()) != dict(expected, unrelated="keep"):
        raise RuntimeError(f"Unexpected settings after {name}: {saved}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("app", type=Path)
    parser.add_argument("game", type=Path)
    args = parser.parse_args()
    folder = Path(__file__).resolve().parents[2] / "out/evidence/performance"
    folder.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="panel-", dir=folder))
    print(f"Logs and preference snapshots in {work}", flush=True)
    (work / "user").mkdir()
    (work / "user/language.txt").write_text("0\n")
    (work / "nhl_enhancements.ini").write_text("unrelated=keep\n")
    paths = args.app.resolve(), args.game.resolve(), work
    run(*paths, "hide", ["f1", "right", "a"] + ["down", "a"] * 8 + ["b"],
        "[perf-mode] perf_hide=0x80 crowd=0", dict(crowd="2", perf_hide="127", four_officials="1"))
    run(*paths, "restore", ["performance", "up", "a", "f1"],
        "[perf-mode] perf_hide=0x7F crowd=2", dict(crowd="0", perf_hide="0", four_officials="1"))
    run(*paths, "single", ["f1"] + ["up"] * 4 + ["left"] + ["down"] * 3 + ["a", "b"],
        "[perf-mode] perf_hide=0x0 crowd=0", dict(crowd="0", perf_hide="0", four_officials="0"))
    print("PASS: F1, View + RB, all effects, four officials, persistence and full quality reset")
