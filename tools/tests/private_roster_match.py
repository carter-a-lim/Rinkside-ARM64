"""Check a two-client private match from fresh NHL_ONLINE_TRACE=1 logs."""
import argparse
import json
from pathlib import Path
import re


def check(host, guest, source):
    logs = [p.read_text(errors="replace") for p in (host, guest)]
    save = r"\[private-roster\] loaded RosterFile \((\d+) bytes\), version (\S+)"
    loaded = [re.findall(save, log) for log in logs]
    if not all(loaded) or loaded[0][-1] != loaded[1][-1]:
        raise ValueError("Both clients must load the same save size and roster version")
    size, version = loaded[1][-1]
    receipt = (f"verified {size} bytes direct from host" if source == "direct"
               else "matching local RosterFile, no download")
    if receipt not in logs[1] or (source == "local" and "bytes direct from host" in logs[1]):
        raise ValueError("Unexpected transfer path")
    steps = [receipt, f"roster check: server '{version}' local '{version}' -> 1",
             "Custom roster loaded.", "[match-load] stage 27 passed"]
    offset = 0
    for step in steps:
        offset = logs[1].index(step, offset) + len(step)
    if "[match-load] stage 27 passed" not in logs[0].split("[private-roster] loaded RosterFile")[-1]:
        raise ValueError("Host did not finish loading")
    # Only Team Play emits per-player identities. Versus logs the moment
    # that both players' inputs are present on each client.
    if all("[versus-load] paired inputs" in log for log in logs):
        return dict(source=source, bytes=int(size), version=version, match_load_stage=27,
                    paired_versus_inputs=True)
    # Raw team data includes local pointers. Compare the actual players in order.
    teams = [re.findall(r"\[match-roster\].*? (team [01]: .+)", log) for log in logs]
    if len(teams[0]) != 2 or teams[0] != teams[1]:
        raise ValueError("Missing or differing in-match lineups")
    return dict(source=source, bytes=int(size), version=version, match_load_stage=27,
                matching_lineups=teams[0])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", choices=["direct", "local"])
    parser.add_argument("host", type=Path)
    parser.add_argument("guest", type=Path)
    print(json.dumps(check(**vars(parser.parse_args())), indent=2))
