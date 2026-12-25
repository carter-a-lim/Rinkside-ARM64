"""How long team players' inputs wait at the relay, without the game: 9 players per match against the
real relay, each a process with the game's own schedule code (versus_phase.cpp as a DLL).

Three matches side by side: `slow` one input per 66 ms (stock, more than 8 players), `clock` one per
32 ms (stock, up to 8), `timed` versus_phase.cpp. Players look for a due input every 4 to 9 ms, as a
game's passes do. Pings 20 to 100 ms with jitter; one player loses 2% each way; one freezes 0.4 s every 10 s.

Ways the timed sends could fail, and what shows it:
- sent too late: rounds without an input of theirs (repeats) go up
- a backlog at the relay after a freeze or a late input that never drains: age grows
- too many inputs a round, or a burst after a freeze: sends per second over 31, or catch-up rounds
- a lost round read as a miss for good: the lossy player's age or repeats

usage: python team_phase.py <rinkside-relay.exe> <out dir> [seconds, default 50]
"""
import ctypes, json, os, random, socket, struct, subprocess, sys, time
from pathlib import Path

HERE, PLAYERS = Path(__file__).resolve().parent, 9
PINGS = [20, 30, 40, 50, 60, 70, 80, 100, 40]  # ms round trip; player 7 also loses packets, 8 freezes
LOSSY, FREEZER = 6, 8
MODES = ("slow", "clock", "timed")


def player(mode, port, slot, seconds, dll):
    ctypes.windll.winmm.timeBeginPeriod(1)
    phase = ctypes.CDLL(dll)
    phase.due_in.restype = ctypes.c_double
    rng = random.Random(slot)
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind((f"127.0.0.{slot + 2}", 0))
    s.connect(("127.0.0.1", port))
    s.setblocking(False)
    now = lambda: time.perf_counter() * 1000
    seq, expected, unacked = 256, 256, []
    accepted = started = False
    head = sent = 0            # inputs: next to be consumed, next to be sent
    sent_at, ages, rounds, repeats, sends = {}, [], 0, 0, 0
    next_due = last_try = last_sync = 0.0
    begin = None
    freeze = 5000 + slot * 100

    def reliable(body):
        nonlocal seq
        p = struct.pack(">II", seq, expected - 1 if expected > 256 else 0xFFFFFF) + body
        unacked.append((seq, p))
        seq += 1
        s.send(p)

    while begin is None or now() - begin < seconds * 1000:
        t = now()
        while True:
            try:
                d = s.recv(4096)
            except (BlockingIOError, ConnectionResetError):
                break
            q, ack = struct.unpack(">II", d[:8])
            q &= 0xFFFFFF
            if q == 2:
                if not accepted:
                    accepted = True
                    reliable(bytes([1, 1, 0, 0, 0, 0, 0, 9]))
                continue
            if q == 4:
                for k, p in [u for u in unacked if u[0] >= ack][:24]:
                    s.send(p)
            if q < 256:
                continue
            if ack < 0xFFFFFF:
                unacked = [u for u in unacked if u[0] > ack]
            if q != expected:
                if q > expected:
                    s.send(struct.pack(">II", 4, expected))
                continue
            expected += 1
            kind = d[-1] & ~0x40
            if kind == 9:
                started, begin = True, t
                next_due = t + rng.random() * 33
            elif kind == 4:
                used = d[8]
                if mode == "timed":
                    e = (head + used - 1) % 64 if used else head % 64 if head != sent else -1
                    phase.on_round(used, e)
                head += used
                if t - begin > 8000:  # settled
                    rounds += 1
                    if used:
                        ages.append(t - sent_at[head - 1])
                    else:
                        repeats += 1
        if not accepted and t - last_try > 200:
            last_try = t
            s.send(struct.pack(">II", 1, 1000 + slot))
        if accepted and not started and t - last_sync > 200:
            last_sync = t
            reliable(bytes(11) + bytes([12, 0x40]))
        if started:
            due = phase.due_in() <= 0.5 if mode == "timed" and phase.active() else t >= next_due
            if due and sent - head < 62:
                if mode == "timed":
                    phase.on_send(sent % 64)
                sent_at[sent] = t
                sent += 1
                # versus_pace.cpp: a clock over 3 rates behind starts again from now
                next_due = t + 66 if mode == "slow" else (t if t - next_due > 96 else next_due) + 32
                sends += t - begin > 8000
                reliable(bytes([3]) + struct.pack(">I", sent) + bytes(16) + bytes([3]))
            if slot == FREEZER and t - begin > freeze:
                freeze += 10000
                time.sleep(0.4)
        time.sleep(rng.uniform(0.004, 0.009) if started else 0.005)
    ages.sort()
    play = seconds - 8
    print(json.dumps(dict(slot=slot, age=sum(ages) / len(ages), p95=ages[int(.95 * len(ages))], repeats=repeats / rounds,
                          sends=sends / play, rounds=rounds / play)))


def main():
    exe, out = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
    seconds = int(sys.argv[3]) if len(sys.argv) > 3 else 50
    out.mkdir(parents=True, exist_ok=True)
    dll = out / "phase.dll"
    subprocess.run(["clang++", "-std=c++20", "-O2", "-shared", "-D_CRT_SECURE_NO_WARNINGS", "-I", str(HERE / "stub"), "-I", str(HERE.parents[2]),
                    str(HERE / "phase_dll.cpp"), "-o", str(dll)], check=True)
    lag = ";".join(f"127.0.0.{i + 2},delay={PINGS[i] // 2},jitter=5,seed={i + 1}" + (",loss=0.02" if i == LOSSY else "") for i in range(PLAYERS))
    env = dict(os.environ, NHL_DEDICATED_LAG=lag, NHL_DEDICATED_BIND="127.0.0.1", NHL_DEDICATED_LAGKICK="0")
    relays, games = {}, {}
    for mode in MODES:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as f:
            f.bind(("127.0.0.1", 0))
            port = f.getsockname()[1]
        r = subprocess.Popen([str(exe), "--managed", "--port", str(port), "--max-players", str(PLAYERS)], env=env, text=True,
                             stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=open(out / f"relay-{mode}.log", "w"))
        r.stdout.readline()
        for i in range(PLAYERS):
            r.stdin.write(json.dumps(dict(cmd="join", id=i, slot=i, ip=f"127.0.0.{i + 2}")) + "\n")
        r.stdin.flush()
        relays[mode] = r
        games[mode] = [subprocess.Popen([sys.executable, __file__, "--player", mode, str(port), str(i), str(seconds), str(dll)],
                                        stdout=subprocess.PIPE, text=True) for i in range(PLAYERS)]
    seen = {m: [json.loads(g.communicate(timeout=seconds + 40)[0]) for g in games[m]] for m in MODES}
    for r in relays.values():
        r.kill()
    lines = [f"{'player':<22}" + "".join(f"{m + ': age p95 repeats sends':>34}" for m in MODES)]
    for i in range(PLAYERS):
        name = f"{PINGS[i]} ms" + (", 2% lost" if i == LOSSY else ", freezes" if i == FREEZER else "")
        lines.append(f"{name:<22}" + "".join(f"{p['age']:>15.1f}{p['p95']:>6.0f}{p['repeats']:>7.1%}{p['sends']:>6.1f}" for p in (seen[m][i] for m in MODES)))
    mean = {m: {k: sum(p[k] for p in seen[m]) / PLAYERS for k in ("age", "repeats", "sends", "rounds")} for m in MODES}
    lines += [f"mean {m:<8} age {v['age']:.1f} ms  repeats {v['repeats']:.1%}  sends {v['sends']:.1f}/s  rounds {v['rounds']:.1f}/s" for m, v in mean.items()]
    c, t = mean["clock"], mean["timed"]
    ok = (t["age"] < c["age"] - 5 and t["repeats"] <= c["repeats"] + 0.02 and all(p["sends"] < 31 for p in seen["timed"])
          and all(a["age"] < b["age"] + 3 for a, b in zip(seen["timed"], seen["clock"])))
    lines.append("RESULT " + ("PASS" if ok else "FAIL"))
    (out / "result.txt").write_text("\n".join(lines) + "\n")
    print("\n".join(lines))
    return 0 if ok else 1


if __name__ == "__main__":
    if sys.argv[1] == "--player":
        player(sys.argv[2], int(sys.argv[3]), int(sys.argv[4]), int(sys.argv[5]), sys.argv[6])
    else:
        sys.exit(main())
