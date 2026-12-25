"""E2E rig for the Discord-to-GitHub issue bot: discordbot.py's IssueBot or its Rust port
(rinkside-bot --issues-only), as a real process against stand-ins for Discord's, GitHub's and
OpenAI's APIs (local HTTP servers).

    py online/matchserver/issuebot_rig.py [--bot <rinkside-bot exe>] [--then python|<exe>]
        [--compare <an earlier run's --out>] [--only reports,odd,judge,start] [--out out/issuebot-rig]
        [--openai-key-file <file>]

--bot runs that executable instead of discordbot.py; --then is the bot started after the restart,
on the state file the first one wrote (an upgrade or a rollback). --compare takes the clock of an
earlier run and then needs everything the bot did to be identical: every POST byte for byte (issues,
comments, the label, OpenAI requests), the state file with its key order and number types, the
request headers, the log lines and the exit codes. Usual use: a Python run, then a Rust run with
--compare. The scenarios run side by side, each with its own stand-ins:

  reports  the everyday rules: first start skips old messages, follow-up, reply, similar report,
           chatter, mixed channel, a GitHub 500, a Discord 429, no pings, restart
  odd      a full state file, 130 open issues, odd text and seeded random messages, failing APIs
  judge    a scripted OpenAI: every kind of answer, then the daily limit
  start    flags, exit codes, backfill, dry run, the bot beside the slash commands

What a port can get wrong, and where it would show (--compare unless a check is named):

  equal scores: which issue wins, sum() rounding (Python 3.12+ compensates,  odd: twin issues, random
    3.11 doesn't, and picks another twin; production runs 3.12: compare with that)
  words: Python's \\w has no combining marks, \\s has \\x1c-\\x1f, \\b beside an emoji  odd: texts, random
  re.I beyond ASCII (Turkish i, long s, Kelvin sign), lower() and upper()    odd: texts
  splitlines() at \\x0b, \\x85, U+2028...; quotes, titles                     odd: texts, random
  title, snippet and word cuts count code points, not bytes                  odd: texts; judge
  post times: float seconds, UTC minutes, the follow-up window's edge        odd: edge messages
  state: key order, 1.0 against 1, ids by number, unknown keys kept, trim    odd: the full state file
  429/403 waits from the body, the header or neither; a header that is a date  odd: faults
  retries: three tries, then skipped; other channels go on; nothing doubled  odd: faults
  redirects (a renamed repo), empty and broken answers, dropped connections  odd: faults
  paging: over 100 issues, over 500 messages                                 odd
  OpenAI answers: wrong types, made-up issue, no usage, day change, limit    judge
  reporter: no ticket, an older or missing database, more than 3 logs        reports, odd, judge, start
  dying at start only where Python does                                      start
  a redirect to another address must not carry the token                     odd: check
  Discord text or a ticket's fields must not ping, link or mark up           odd: checks

Without a key the bot's OpenAI calls go to a stand-in; with one, only `reports` runs and the real
model (OpenAIJudge) judges, ~15 small calls.

Writes <out>/report.md (every issue the bot touched with its comments, then each check) and
<out>/result.json; exit 0 when every check passed (and --compare found no difference).
"""

import argparse
import concurrent.futures
import ctypes
import difflib
import json
import os
import pathlib
import random
import re
import socket
import sqlite3
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
import zlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

HERE = pathlib.Path(__file__).resolve().parent
EPOCH_MS = 1420070400000
BUGS, IDEAS, MIXED, GUILD = "111", "222", "333", "999"
REPO = "rinkside15/Rinkside"


def discord_id(name: str) -> str:
    return str(zlib.crc32(name.encode()) % 10 ** 9)


def make_db(out: pathlib.Path) -> pathlib.Path:
    """A match server database: Alice linked with a game ticket and an uploaded log, Dave linked
    with neither, everyone else not linked."""
    path = out / "matchserver.db"
    path.unlink(missing_ok=True)
    db = sqlite3.connect(path)
    db.executescript("CREATE TABLE users (id INTEGER PRIMARY KEY, username TEXT, created REAL, discord_id TEXT);"
                     "CREATE TABLE game_tickets (ticket_hash BLOB, user_id INTEGER, expires REAL, version TEXT, platform TEXT);")
    db.execute("INSERT INTO users VALUES (1, 'AliceRS', 1.7e9, ?)", (discord_id("Alice"),))
    db.execute("INSERT INTO users VALUES (2, 'DaveRS', 1.7e9, ?)", (discord_id("Dave"),))
    db.execute("INSERT INTO game_tickets VALUES (x'01', 1, 1.75e9, '0.33.2', 'windows')")
    db.commit()
    db.close()
    reports = out / "reports"
    reports.mkdir(exist_ok=True)
    for f in reports.glob("*.log"):
        f.unlink()
    (reports / "20261215-120000-AliceRS.log").write_text("log")
    (reports / "20261215-120500-Someone.log").write_text("log")
    return path


class Fake:
    """Discord's, GitHub's and OpenAI's sides, with failures that can be armed."""

    def __init__(self):
        self.lock = threading.Lock()
        self.msgs = {BUGS: [], IDEAS: [], MIXED: []}
        self.staged: list[tuple[str, dict]] = []  # posted, shown together when a round starts
        self.released = False
        self.issues: list[dict] = []
        self.labels: set[str] = {"bug", "enhancement"}
        self.seq = 0
        self.faults: list[dict] = []
        self.posts: list[tuple[str, str]] = []  # every POST as it came: (path, body)
        self.headers: set[str] = set()
        self.openai_calls = 0
        self.answers = None  # judge: user message -> a chat completion; None: OpenAI is down

    def post(self, ch, who, content, t_ms, reply_to=None, attachments=(), bot=False, mentions=(), **more):
        with self.lock:
            self.seq += 1
            mid = str(((t_ms - EPOCH_MS) << 22) + self.seq)
            m = {"id": mid, "type": 19 if reply_to else 0, "content": content, "channel_id": ch,
                 "author": {"id": discord_id(who), "username": who.lower(), "global_name": who,
                            **({"bot": True} if bot else {})},
                 "attachments": [{"url": u} for u in attachments], "mentions": list(mentions), **more}
            if reply_to:
                m["message_reference"] = {"message_id": reply_to, "channel_id": ch}
            self.staged.append((ch, m))
            return mid

    def fault(self, match, times=1, status=500, body=b'{"message": "Server Error"}', headers=None, drop=False):
        """The next `times` requests with `match` in "METHOD path body" fail so."""
        self.faults.append({"match": match, "times": times, "status": status, "body": body,
                            "headers": headers or {}, "drop": drop})

    def pending(self) -> list[str]:
        return [f["match"] for f in self.faults if f["times"]]

    def round_starts(self):
        """The bugs channel is read first: what was posted shows up here, all of it, so every
        run sees the same messages in the same round."""
        if self.released:
            for ch, m in self.staged:
                self.msgs[ch].append(m)
            self.staged.clear()
            self.released = False


def handler(fake: Fake):
    class H(BaseHTTPRequestHandler):
        def log_message(self, *a):
            pass

        def _raw(self, code, raw, headers=None):
            self.send_response(code)
            for k, v in (headers or {}).items():
                self.send_header(k, v)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)

        def _send(self, code, body):
            self._raw(code, json.dumps(body).encode())

        def _begin(self, raw=""):
            """Notes the request; True when an armed fault answered it."""
            shape = re.sub(r"\d+", "N", self.path)
            kept = ("Authorization", "Accept", "Content-Type", "User-Agent", "X-GitHub-Api-Version")
            sent = {k: self.headers[k] for k in kept if self.headers[k]}
            if "/openai/" in self.path:
                sent.pop("User-Agent", None)  # urllib's own
            if sent.get("Accept") == "*/*":  # some clients spell out the default
                del sent["Accept"]
            fake.headers.add(f"{self.command} {shape} {json.dumps(sent, sort_keys=True)}")
            for f in fake.faults:
                if f["times"] and f["match"] in f"{self.command} {self.path} {raw}":
                    f["times"] -= 1
                    if f["drop"]:
                        self.close_connection = True
                        self.connection.shutdown(socket.SHUT_RDWR)
                    else:
                        self._raw(f["status"], f["body"], f["headers"])
                    return True
            return False

        def do_GET(self):
            u = urllib.parse.urlsplit(self.path)
            q = dict(urllib.parse.parse_qsl(u.query))
            with fake.lock:
                if u.path == f"/discord/channels/{BUGS}/messages":
                    fake.round_starts()
                if self._begin():
                    return
                m = re.fullmatch(r"/discord/channels/(\d+)", u.path)
                if m:
                    return self._send(200, {"id": m[1], "guild_id": GUILD, "name": {BUGS: "bugs", IDEAS: "suggestions"}.get(m[1], "bugs-and-suggestions")})
                m = re.fullmatch(r"/discord/channels/(\d+)/messages", u.path)
                if m:
                    if self.headers.get("Authorization") != "Bot discord-token":
                        return self._send(401, {"message": "401: Unauthorized"})
                    msgs = sorted(fake.msgs[m[1]], key=lambda x: int(x["id"]))
                    limit = int(q.get("limit", 50))
                    if "after" in q:  # Discord: the oldest `limit` after it, newest first
                        out = [x for x in msgs if int(x["id"]) > int(q["after"])][:limit]
                    else:
                        out = msgs[-limit:]
                    return self._send(200, list(reversed(out)))
                if u.path in (f"/github/repos/{REPO}/issues", "/github/repositories/1/issues", "/github/away/issues", "/github/back/issues"):
                    want = q.get("labels")
                    page, per = int(q.get("page", 1)), int(q.get("per_page", 30))
                    out = [i for i in fake.issues if i["state"] == q.get("state", "open")
                           and (not want or want in [lb["name"] if isinstance(lb, dict) else lb for lb in i["labels"]])]
                    return self._send(200, out[(page - 1) * per:page * per])
                self._send(404, {"message": "Not Found"})

        def do_POST(self):
            u = urllib.parse.urlsplit(self.path)
            raw = self.rfile.read(int(self.headers.get("Content-Length") or 0)).decode()
            body = json.loads(raw or "null")
            with fake.lock:
                fake.posts.append((self.path, raw))
                if u.path == "/openai/chat/completions":
                    fake.openai_calls += 1
                if self._begin(raw):
                    return
                if u.path == "/openai/chat/completions":
                    if fake.answers is None:
                        return self._send(500, {"error": {"message": "stand-in: down"}})
                    return self._send(200, fake.answers(body["messages"][1]["content"].split("\n\nNew message", 1)[1]))
                if not u.path.startswith("/github/"):
                    return self._send(404, {})
                if self.headers.get("Authorization") != "Bearer github-token":
                    return self._send(401, {"message": "Bad credentials"})
                if u.path == f"/github/repos/{REPO}/labels":
                    if body["name"] in fake.labels:
                        return self._send(422, {"message": "Validation Failed"})
                    fake.labels.add(body["name"])
                    return self._send(201, {"name": body["name"]})
                if u.path == f"/github/repos/{REPO}/issues":
                    n = len(fake.issues) + 1
                    issue = {"number": n, "title": body["title"], "body": body["body"], "state": "open",
                             "labels": [{"name": x} for x in body.get("labels", [])], "comments": []}
                    fake.issues.append(issue)
                    return self._send(201, {k: v for k, v in issue.items() if k != "comments"})
                m = re.fullmatch(rf"/github/repos/{REPO}/issues/(\d+)/comments", u.path)
                if m:
                    fake.issues[int(m[1]) - 1]["comments"].append(body["body"])
                    return self._send(201, {"id": 1})
                self._send(404, {})

    return H


def free_port() -> int:
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def memory(pid: int) -> dict | None:
    """The process's memory in MB: {"resident", "private"}."""
    if os.name != "nt":
        kb = dict(re.findall(r"^(VmRSS|RssAnon):\s+(\d+)", pathlib.Path(f"/proc/{pid}/status").read_text(), re.M))
        return {"resident": round(int(kb["VmRSS"]) / 1024, 1), "private": round(int(kb["RssAnon"]) / 1024, 1)}
    k = ctypes.WinDLL("kernel32")
    k.OpenProcess.restype = ctypes.c_void_p
    h = ctypes.c_void_p(k.OpenProcess(0x1010, False, pid))
    buf = (ctypes.c_size_t * 10)()  # PROCESS_MEMORY_COUNTERS_EX on x64: two DWORDs, then sizes
    ctypes.cast(buf, ctypes.POINTER(ctypes.c_uint32))[0] = ctypes.sizeof(buf)
    ok = k.K32GetProcessMemoryInfo(h, buf, ctypes.sizeof(buf))
    k.CloseHandle(h)
    return {"resident": round(buf[2] / 2 ** 20, 1), "private": round(buf[9] / 2 ** 20, 1)} if ok else None


class Scenario:
    """One scenario's folder, stand-ins, bot process and checks."""

    def __init__(self, name: str, args, now: int):
        self.name, self.args, self.now = name, args, now
        self.out = pathlib.Path(args.out) / name
        self.out.mkdir(parents=True, exist_ok=True)
        self.state = self.out / "issuebot.json"
        for f in (self.state, self.out / "bot.log"):
            f.unlink(missing_ok=True)
        (self.out / "discord.token").write_text("discord-token")
        (self.out / "github.token").write_text("github-token")
        (self.out / "openai.key").write_text("openai-key")
        self.fake = Fake()
        self.api = ThreadingHTTPServer(("127.0.0.1", 0), handler(self.fake))
        self.api.handle_error = lambda *a: None  # the bot killed mid-request between phases
        threading.Thread(target=self.api.serve_forever, daemon=True).start()
        self.base = f"http://127.0.0.1:{self.api.server_address[1]}"
        self.elsewhere = ThreadingHTTPServer(("127.0.0.1", 0), handler(self.fake))  # the same, at another address
        threading.Thread(target=self.elsewhere.serve_forever, daemon=True).start()
        self.checks: list[tuple[str, bool, str]] = []
        self.exits: dict[str, object] = {}
        self.memory = None
        self.proc = None

    def check(self, name, ok, detail=""):
        self.checks.append((name, bool(ok), detail))
        print(("PASS " if ok else "FAIL ") + f"{self.name}: {name}" + (f": {detail}" if detail and not ok else ""), flush=True)

    def flags(self, **changes) -> list[str]:
        """The usual flags; changes: name=value replaces, None leaves out, True is a bare flag."""
        f = {"issues_only": True, "public_url": "https://rinkside.example",
             "discord_bot_token_file": self.out / "discord.token", "github_token_file": self.out / "github.token",
             "github_repo": REPO, "issue_channels": f"bug={BUGS},suggestions={IDEAS},mixed={MIXED}",
             "issue_state": self.state, "issue_interval": "0.3", "discord_api": self.base + "/discord",
             "github_api": self.base + "/github", **changes}
        out = []
        for k, v in f.items():
            if v is not None:
                out += ["--" + k.replace("_", "-")] + ([] if v is True else [str(v)])
        return out

    def start(self, flags: list[str], bot: str | None = None):
        bot = bot or self.args.bot
        cmd = [sys.executable, "-u", str(HERE / "discordbot.py")] if bot == "python" else [str(pathlib.Path(bot).resolve())]
        with open(self.out / "bot.log", "a", encoding="utf-8") as logf:
            self.proc = subprocess.Popen(cmd + flags, stdout=logf, stderr=subprocess.STDOUT,
                                         env={**os.environ, "PYTHONIOENCODING": "utf-8"})
        return self.proc

    def stop(self):
        self.proc.terminate()
        self.proc.wait(10)

    def settle(self, timeout=30) -> bool:
        """Shows the staged posts, then waits until the bot has read every channel to its newest."""
        with self.fake.lock:
            self.fake.released = True
        end = time.time() + timeout
        while time.time() < end and self.proc.poll() is None:
            try:
                s = json.loads(self.state.read_text(encoding="utf-8"))
                with self.fake.lock:
                    done = not self.fake.released and all(
                        s["channels"][c]["last"] == max((m["id"] for m in ms), key=int) if ms else c in s["channels"]
                        for c, ms in self.fake.msgs.items())
                if done:
                    time.sleep(0.5)  # a round more: nothing else may happen
                    return True
            except (OSError, ValueError, KeyError):
                pass
            time.sleep(0.1)
        return False

    def log_lines(self) -> list[str]:
        """The log without its times, the stand-ins' port, and the libraries' own error texts."""
        lines = []
        for ln in (self.out / "bot.log").read_text(encoding="utf-8", errors="replace").split("\n"):
            m = re.match(r"\d{4}-\d\d-\d\d \d\d:\d\d:\d\d,\d{3} (.*)", ln)
            # Not a traceback, usage text or the rest of a line; "answering on <port>" races the bot's thread.
            if m and "discord bot: answering on" not in ln:
                text = m[1].rstrip("\r").replace(self.base, "<api>").replace(str(self.out), "<out>")
                text = re.sub(r"((?:message \d+ \(try \d\)|OpenAI|reporter lookup|issue bot|label|key[^:]*|token): )"
                              r"(?!(?:reading|filed|added|off|a message|message|OpenAI|reporter|label|GET|POST|rate limited|HTTP Error|can't)\b)"
                              r".*?( \(word similarity instead\))?$", r"\1<library error>\2", text)
                lines.append(text)
        return lines

    def result(self) -> dict:
        self.api.shutdown()
        self.elsewhere.shutdown()
        try:
            state = json.loads(self.state.read_text(encoding="utf-8"))
            (state.get("ai") or {}).pop("day", None)
        except (OSError, ValueError):
            state = None
        return {"checks": [{"name": n, "ok": ok, "detail": d} for n, ok, d in self.checks], "memory": self.memory,
                "issues": [i for i in self.fake.issues if i["comments"] or "<!-- discord-message" in (i["body"] or "")],
                "same": {"posts": self.fake.posts, "headers": sorted(self.fake.headers), "exits": self.exits,
                         "state": json.dumps(state, indent=1), "log": self.log_lines()}}


def reports(sc: Scenario) -> None:
    fake, now, check, settle = sc.fake, sc.now, sc.check, sc.settle
    live = bool(sc.args.openai_key_file)
    if live:
        ai = {"openai_key_file": pathlib.Path(sc.args.openai_key_file).resolve()}
    else:
        ai = {"openai_key_file": sc.out / "openai.key", "openai_api": sc.base + "/openai"}
    flags = sc.flags(db=make_db(sc.out), **ai)

    # Before the first start: history the bot must not file.
    fake.post(BUGS, "OldTimer", "The old menu music is way too loud compared to the game sounds in every mode", now - 86400000)
    sc.start(flags)
    check("first start begins at the newest message", settle())
    check("first start files no history", not fake.issues, f"{len(fake.issues)} issues")
    check("the discord label is made", "discord" in fake.labels)

    t = now
    b1 = fake.post(BUGS, "Alice", "The game crashes when I open the EASHL lobby after a match, every time since the last update.\n"
                                  "Thanks @octocat, see #12", t)
    fake.post(BUGS, "Alice", "Using an RTX 3060 and Windows 11", t + 30_000)  # follow-up
    fake.post(BUGS, "Bob", "same", t + 40_000)                                # chatter
    fake.post(BUGS, "Bob", "happens to me too, also when I join the lobby from the main menu", t + 50_000, reply_to=b1)
    fake.post(BUGS, "Carol", "EASHL lobby crash after finishing a match, the game closes to the desktop", t + 3_600_000)
    b6 = fake.post(BUGS, "Dave", "Goalie gets stuck behind the net during shootouts in Versus mode", t + 3_700_000)
    fake.post(BUGS, "Erin", "Audio sounds robotic in the menus when using bluetooth headphones", t + 3_800_000)
    fake.post(BUGS, "Frank", "screenshot of the goalie stuck behind the net in a shootout", t + 3_900_000,
              attachments=["https://cdn.discordapp.com/attachments/1/2/goalie.png"])
    fake.post(BUGS, "RinkSideBot", "Thanks for the report, it's filed on GitHub as a new issue now", t + 3_910_000, bot=True)
    fake.post(BUGS, "Gina", "", t + 3_920_000)                                # no text (intent off)
    fake.post(BUGS, "Jack", "Crashes every time I load my Be a GM save in the second season", t + 3_925_000)
    fake.post(IDEAS, "Hank", "Please add a replay button to the pause menu in online matches", t + 3_930_000)
    fake.fault("crash report button")  # this report: GitHub fails once
    fake.post(IDEAS, "Ivy", "It would be great to have a crash report button in the EASHL lobby screen", t + 3_940_000)
    fake.fault(f"GET /discord/channels/{BUGS}/messages", status=429,
               body=b'{"message": "You are being rate limited.", "retry_after": 0.5}')
    check("phase 1 settles", settle(30))
    # One channel for both: each message sorted into bug or suggestion.
    fake.post(MIXED, "Kim", "Would be nice to have custom goal horns for every team in online play", t + 3_950_000)
    fake.post(MIXED, "Leo", "The EASHL lobby crash after a match happens to me too, the game closes to desktop", t + 3_960_000)
    fake.post(MIXED, "Mia", "Menu music volume slider does not save, it resets after a restart every time", t + 3_970_000)
    check("mixed channel settles", settle(30))

    by_title = {i["title"]: i for i in fake.issues}
    bugs = [i for i in fake.issues if {"name": "bug"} in i["labels"]]
    ideas = [i for i in fake.issues if {"name": "enhancement"} in i["labels"]]
    check("8 issues: 5 bugs, 3 suggestions (a different crash stays apart)", len(bugs) == 5 and len(ideas) == 3,
          f"{len(bugs)} bugs, {len(ideas)} suggestions: {list(by_title)}")
    check("every issue has the discord label", all({"name": "discord"} in i["labels"] for i in fake.issues))
    crash = next((i for i in bugs if "eashl" in i["title"].lower()), None)
    check("crash issue gets follow-up, reply, similar report and the mixed channel's report (4 comments)",
          crash and len(crash["comments"]) == 4, crash and f"{len(crash['comments'])} comments")
    check("mixed channel: suggestion and bug sorted",
          any("goal horns" in i["body"] for i in ideas) and any("volume slider" in i["body"] for i in bugs)
          and crash and "bugs-and-suggestions" in crash["comments"][-1])
    if crash and len(crash["comments"]) >= 3:
        check("comments say why they joined", "follow-up" in crash["comments"][0] and "a reply" in crash["comments"][1]
              and ("similar report" in crash["comments"][2] or "the same bug" in crash["comments"][2]))
    goalie = next((i for i in bugs if "goalie" in i["title"].lower()), None)
    check("screenshot report joins the goalie issue", goalie and len(goalie["comments"]) == 1
          and "goalie.png" in goalie["comments"][0])
    check("'same', bot and empty messages are ignored",
          not any("same" == c.split("\n\n> ")[-1].strip() for i in fake.issues for c in i["comments"])
          and not any("RinkSideBot" in i["body"] + "".join(i["comments"]) for i in fake.issues))
    check("a suggestion never joins a bug", all(not i["comments"] for i in ideas))
    check("GitHub error retried: the report filed once",
          sum("crash report button" in i["body"] for i in fake.issues) == 1)
    check("no @mention or #ref reaches GitHub",
          crash and "@​octocat" in crash["body"] and "#​12" in crash["body"]
          and not re.search(r"@octocat|#12", crash["body"]))
    check("reporter details: RinkSide user, release, their log, server-log hint",
          crash and "**[AliceRS](https://rinkside.example/player/AliceRS)**" in crash["body"]
          and "release 0.33.2 on windows" in crash["body"] and "20261215-120000-AliceRS.log" in crash["body"]
          and "Someone.log" not in crash["body"] and "grep -i 'AliceRS'" in crash["body"])
    check("reporter details on comments; unlinked reporter flagged",
          crash and "unknown (Discord not linked" in crash["comments"][1] and "AliceRS" in crash["comments"][0])
    check("linked reporter without ticket or log is asked for one",
          goalie and "DaveRS" in goalie["body"] and "No uploaded log" in goalie["body"])
    check("issue links the Discord message", crash and f"discord.com/channels/{GUILD}/{BUGS}/{b1}" in crash["body"])
    check("Discord 429 waited out, GitHub 500 met", not fake.pending(), str(fake.pending()))

    # Restart: nothing refiled; a reply to a report from before the restart still finds its issue.
    sc.memory = memory(sc.proc.pid)
    sc.stop()
    before = (len(fake.issues), sum(len(i["comments"]) for i in fake.issues))
    fake.post(BUGS, "Carol", "Still happening for me today, the goalie freezes behind the net again", t + 4_000_000, reply_to=b6)
    sc.start(flags, sc.args.then)
    check("after restart: settles", settle())
    after = (len(fake.issues), sum(len(i["comments"]) for i in fake.issues))
    check("after restart: no issue refiled, one comment added", after == (before[0], before[1] + 1), f"{before} -> {after}")
    check("after restart: the reply joined the goalie issue", goalie and len(goalie["comments"]) == 2)
    use = json.loads(sc.state.read_text(encoding="utf-8")).get("ai") or {}
    if live:
        check("OpenAI judged, within budget (<= 15 calls)", 0 < use.get("calls", 0) <= 15, str(use))
    else:
        check("OpenAI down: fell back to word similarity", fake.openai_calls > 0, f"{fake.openai_calls} calls")
    sc.stop()


# Pieces of messages for the random part: report words, letters of other scripts, separators
# Python's regexes and splitlines() treat in their own way, and things that are nearly links.
WORDS = ("goalie puck stick skate boards shootout faceoff penalty lobby menu roster crash crashes crashed crashing "
         "freeze frozen stuck audio sound commentary replay camera zoom arena crowd jersey helmet glove rating "
         "trade draft season playoffs overtime desync laggy disconnected button controller keyboard launcher update "
         "add suggestion feature wish idea allow would-be-nice should have please doesn't won't isnt resets boxes "
         "closes misses passes classes glasses wishes fixes goes bed bing sing Édouard naïve STRASSE straße ŻÓŁĆ İSTANBUL "
         "ıslak ſtuck Kelvin ΣΊΣΥΦΟΣ игра вылетает ошибка ゴーリー が 固まる 골리 गोलकीपर फंस जाता है ผู้รักษาประตู "
         "e\u0301clair ½ ² Ⅷ ٣٤ 42 1080p 60fps v0.33.2 #12 #٣ @here @everyone @é @\u0301x user@host <@7> <@!8> <@&9> <#10> "
         "<:puck:123> <a:goal:456> https://example.com/a?b=c http://x.y/<z> *bold* _it_ `code` ~~no~~ ||spoiler|| > # - : ... "
         "❤️ ❤️crash 🏒 🏒🥅 👨‍👩‍👧 \\back\\slash \"quoted\" 'single' <b> & $1 {0} %s \x00nul").split(" ")
GAPS = [" "] * 40 + ["\n"] * 5 + ["\n\n", "\r\n", "\t", "  ", "\u00a0", "\u3000", "\u2028", "\x0b", "\x0c", "\x1c", "\x1f",
                                  "\x85", "\u200b", "\ufeff", "\u180e", ", ", "-", "/", "...", "'", "_"]


def odd_db(sc: Scenario) -> pathlib.Path:
    """Alice with a ticket without a version and five logs, Dave without either."""
    path = make_db(sc.out)
    db = sqlite3.connect(path)
    db.execute("INSERT INTO game_tickets VALUES (x'02', 1, 1760000059.75, NULL, 'linux')")
    db.execute("INSERT INTO users VALUES (3, 'Zoë Q', 1.7e9, ?)", (discord_id("Zoe"),))
    # The launcher sends a ticket's version and platform, so a player can send anything.
    for uid, (who, version, platform) in enumerate((("Eve", "1.0](https://evil.example) @octocat #12", "<img src=x>"),
                                                    ("Mac", "0.34.0-rc.1+7", "macos"), ("Long", "1" * 33, "Windows"),
                                                    ("Line", "0.34.0\n", "linux\n"), ("Max", "9" * 32, "windows")), 10):
        db.execute("INSERT INTO users VALUES (?, ?, 1.7e9, ?)", (uid, who + "RS", discord_id(who)))
        db.execute("INSERT INTO game_tickets VALUES (x'03', ?, 1760000000, ?, ?)", (uid, version, platform))
    db.commit()
    db.close()
    for n in ("20261216-120000-ALICERS", "20261217-120000-AliceRS", "20261218-1-alicers", "20261219-1-x-AliceRS",
              "AliceRS", "20260101-1-AliceRS", "20261214-1-Zoë Q"):
        (sc.out / "reports" / f"{n}.log").write_text("log")
    return path


def odd(sc: Scenario) -> None:
    fake, check = sc.fake, sc.check
    t = sc.now - 40 * 86400_000
    rng = random.Random(7)
    footer = "\n\n**Reporter**\n- xylophone zeppelin quartz walrus\n\n---\nReported by zeppelin xylophone quartz walrus"
    twin = "Puck clips through the boards near the penalty box corner"

    def issue(title, body, labels=("bug", "discord"), state="open", **more):
        fake.issues.append({"number": len(fake.issues) + 1, "title": title, "body": body, "state": state, "comments": [],
                            "labels": [{"name": x} for x in labels], **more})
        return len(fake.issues)

    issue("Twin", "> " + twin + footer)
    issue("Twin", "> " + twin + footer)
    issue("Twin", "> corner box penalty the near boards the through clips puck" + footer)
    issue("Twin", "> " + twin + footer, ("enhancement", "discord"))
    issue("Twin", "> " + twin + footer, pull_request={"url": "x"})
    issue("Twin", "> " + twin + footer, state="closed")
    strings = issue("Labels as plain strings: scoreboard clock runs backwards", None)
    fake.issues[-1]["labels"] = ["discord", "bug"]
    words_only = issue("Trade deadline screen", "> Trade deadline screen.\r\n> Second line\r\n", ("bug", "enhancement", "discord"))
    issue("No kind", "> " + twin, ("discord",))
    issue("", "")
    while len(fake.issues) < 129:
        issue(" ".join(rng.sample(WORDS[:40], 3)) + ".", "> " + " ".join(rng.sample(WORDS[:60], 9)) + footer,
              (rng.choice(["bug", "enhancement"]), "discord"))
    page2 = issue("Zamboni", "> Zamboni leaves tyre marks across the blue line after intermission", ("bug", "discord"))

    # A state file as Python wrote it over months: more links than are kept, out of order, a key
    # this version doesn't know, floats and ints, `tries` missing.
    def old_id(n):
        return str(((t - EPOCH_MS - 9_000_000_000 + n * 1000) << 22) + n)
    ids = [old_id(n) for n in range(5003)]
    rng.shuffle(ids)
    edge = (t + 900_000) // 1000 * 1000
    sc.state.write_text(json.dumps({
        "ai": {"day": "2026-01-01", "calls": 3, "tokens": 700},
        "note": {"é\u2028": "ünï 🏒", "small": 1.5e-7, "ts": 1766000000.123, "whole": 3.0, "big": 12345678901234567890, "none": None, "list": [1, [], {}]},
        "messages": {i: (strings if i == old_id(5002) else 11 + n % 50) for n, i in enumerate(ids)},
        "channels": {MIXED: {"last": "0"}, BUGS: {"last": old_id(5002)}},
        "extra": {str(words_only): "salary cap lunar eclipse", "99999": "gone"},
        "last_by": {f"{BUGS}:{discord_id('Edge')}": {"ts": edge // 1000, "issue": strings},
                    f"{BUGS}:{discord_id('Edge2')}": {"ts": (edge + 123) / 1000, "issue": strings},
                    f"{BUGS}:{discord_id('Gone')}": {"ts": edge / 1000, "issue": 99999}},
    }, indent=1), encoding="utf-8")

    flags = sc.flags(db=odd_db(sc), public_url="https://rinkside.example/")
    fake.post(IDEAS, "OldTimer", "history that is not filed because this channel starts now", t - 1000)
    sc.start(flags)
    check("reads the old state", sc.settle())

    # --- texts ---
    fake.post(BUGS, "Edge", "the follow-up window's last moment", edge + 300_000)
    fake.post(BUGS, "Edge2", "a tenth of a second past the follow-up window", edge + 300_224)
    fake.post(BUGS, "Gone", "their last issue is closed now, so nobody follows that", edge + 1000)
    fake.post(BUGS, "Ann", "clock scoreboard again", edge + 2000, reply_to=old_id(5002))
    tie = fake.post(BUGS, "Ann", twin, t + 3_000_000)
    fake.post(BUGS, "Cap", "The lunar eclipse salary cap thing shows again", t + 3_100_000)
    fake.post(BUGS, "Zam", "zamboni tyre marks across the blue line, after intermission", t + 3_200_000)
    fake.post(BUGS, "Walrus", "xylophone zeppelin quartz walrus reported discord", t + 3_300_000)
    long_id = fake.post(BUGS, "Alice", "Skates\tsink   into the rink " + "abcdefg " * 11 + "end.", t + 4_000_000)
    fake.post(BUGS, "Alice", "Entirely different: commentary names wrong player whenever visiting captain scores "
                             "during delayed offside review with instant replay disabled", t + 4_100_000)
    texts = [
        (BUGS, "冰球" * 60 + " goalie wears wrong mask texture"), (BUGS, "🏒" * 79 + " é" * 9 + " stick bends clip rink floor"),
        (BUGS, "one\ntwo words here now extra\nthree"), (BUGS, "alpha\nbravo\ncharlie\ndelta\nechoes\nfoxtrot"),
        (BUGS, "ßtick handling breaks during the shootout warmup"), (BUGS, "ŉ stick ǆ handling breaks shootout warmup"),
        (BUGS, "https://x.example/1 **__~~** \n> quoted ### text about jersey numbers vanishing..."),
        (BUGS, "- : . Sentence ending with dots about helmet decals peeling..."),
        (BUGS, "tabs\x0bvertical\x0cform\x1cfile\x1dgroup\x1erecord\x1funit\x85next\u2028line\u2029para words"),
        (BUGS, "@é @e\u0301 @\u0301 @@name @_ #1 ##2 #٣ #½ #a mail@host pings nobody hopefully"),
        (BUGS, "<@7> <@!8> <@٧> <@9999> <@&5> <#6> <:puck:1> <a:goal:2> mentions render names properly"),
        (MIXED, "❤️crash❤️ feature wish: add zoom slider widget please"), (MIXED, "add feature: e\u0301rror\u0301 bug\u0301 wish list window"),
        (MIXED, "FEATURE wİsh ıdea: ADD ALLOW towel throwing crowd"), (MIXED, "ſuggeſtion: goal ſong volume knob ſtuck"),
        (MIXED, "suggestion about ﬁltering broſken Kiosk ſtucK jerseys"), (MIXED, "Could we have retro overtime music option to toggle"),
        (MIXED, "wishful addition debugging reissue crashpad"), (MIXED, "DOESN'T doesnt would be  nice black  screen"),
        (MIXED, "would be nice black screen toggle for streaming"), (MIXED, "why does_not add_ reset resets resetting towels"),
        (MIXED, "ΣΊΣΥΦΟΣ ΌΣΟΣ ΑΣ. İİ III ǅ add"), (MIXED, "९९ ٣٤ ½½ ²² ⅧⅧ 12 1 x1 1x a1b2 __ab_cd__ numbers"),
        (MIXED, "bedding boxing sing thing passed glasses wishes boxes fizzes caches apes toes seeing"),
        (IDEAS, "\ufeff\u200bAdd goalie interference review button \u200b"), (IDEAS, "\u3000Add penalty shot selection camera wide\u00a0"),
    ]
    named = [{"id": "7", "username": "seven", "global_name": "Se@ven #7"}, {"id": "8", "username": "eight", "global_name": None},
             {"id": 9999}, {"id": "7", "username": "last", "global_name": "The Last 7"}]
    for n, (ch, text) in enumerate(texts):
        fake.post(ch, f"Text{n}", text, t + 5_000_000 + n * 1_000_000, mentions=named)
    fake.post(IDEAS, "Zoe", "Zamboni skin packs unlocked by season wins", t + 40_000_000)
    fake.post(IDEAS, "Hook", "webhooks are not reports however many words", t + 40_000_001, webhook_id="5")
    fake.post(IDEAS, "Pin", "pinned messages have a type of their own", t + 40_000_002, type=6)
    fake.post(IDEAS, "Pics", "", t + 40_000_003, attachments=["https://cdn.example/1.png", ""])
    fake.post(IDEAS, "Pics", "banner textures", t + 41_000_004, attachments=["https://cdn.example/1.png", None, "https://cdn.example/2.png"])
    fake.post(IDEAS, "Nobody", "anonymous wants mascots dancing between periods", t + 41_000_005, author=None)
    fake.post(IDEAS, "Bare", "bare author wants organ music between whistles", t + 41_000_006, author={"id": 12, "username": "ba#1@re"})
    unsafe = ["&#64;octocat &#x40;octocat &commat;octocat &amp;commat; R&D stays readable today",
              "&num;12 &#35;12 &#x23;12 #&#49;2 duplicates several older reports",
              "GH-123 gh-7 Gh\\-8 GH-٣ GH-x rinkside15/Rinkside#5 regression returned yesterday",
              "https://github.com/rinkside15/Rinkside/issues/1 https://GitHub.com/a/b/pull/2 www.github.com/a/b/commit/abc links",
              "[look](https://github\\.com/a/b/issues/3) https://github&#46;com/a/b/issues/4 github.community mygithub.com/x links"]
    for n, text in enumerate(unsafe):
        fake.post(IDEAS, f"&commat;Un{n} GH-{n}", f"Unsafe{n} {text}", t + 42_000_000 + n * 1_000_000)
    for n, who in enumerate(("Eve", "Mac", "Long", "Line", "Max")):
        fake.post(IDEAS, who, f"Ticket{who} wants different arena organ melodies number {n}", t + 50_000_000 + n * 1_000_000)
    check("odd texts are read", sc.settle(60))
    written = [x for i in fake.issues for x in ([i["body"]] if "<!-- discord-message" in (i["body"] or "") else []) + i["comments"]]
    mine = [x for x in written if "Unsafe" in x]
    bad = re.compile(r"&(#|[a-z]+;)|GH\\*-[0-9]|github\\*\.com|@\w|#[0-9]", re.I)
    check("entities, GH-123 and github.com links are defused", len(mine) == len(unsafe) and not any(bad.search(x) for x in mine),
          str([bad.search(x)[0] for x in mine if bad.search(x)]))

    def last_game(who):
        return next((re.search(r"- Last game: (.*?), ticket", x, re.S) or [None, None])[1] for x in written if f"Ticket{who} " in x)
    games = {w: last_game(w) for w in ("Eve", "Mac", "Long", "Line", "Max")}
    check("a ticket's version and platform are shown only when they are ones", games == {
        "Eve": "release ? on ?", "Mac": "release 0.34.0-rc.1+7 on macos", "Long": "release ? on ?", "Line": "release ? on ?",
        "Max": f"release {'9' * 32} on windows"}, str(games))

    # --- failures ---
    t += 60_000_000
    refused = fake.post(BUGS, "Ref", "refusedthrice report whose posting GitHub always rejects somehow", t)
    fake.fault("refusedthrice", 3, 422, b"{\"message\": \"it's \\u00e9 \"} \xff\x00\t\n\\ tail" + b"x" * 400)
    limited = fake.post(BUGS, "Lim", "secondarylimit report arriving during heavy traffic elsewhere", t + 1000)
    fake.fault("secondarylimit", 1, 403, b'{"message": "secondary rate limit"}', {"Retry-After": "0.4", "X-RateLimit-Remaining": "0"})
    fake.fault("secondarylimit", 1, 429, b'{"retry_after": "0.2"}')
    fake.fault("secondarylimit", 1, 429, b"<html>", {"Retry-After": "Wed, 21 Oct 2026 07:28:00 GMT"})
    fake.fault("secondarylimit", 1, 403, b'{"message": "Forbidden"}', {"X-RateLimit-Remaining": "17"})
    dropped = fake.post(IDEAS, "Drop", "connectiondrop request for alternate goal celebrations library", t + 2000)
    fake.fault("connectiondrop", 2, drop=True)
    fake.fault("state=open", 1, 502, b"")
    fake.fault("state=open", 1, 200, b"not json")
    fake.fault("page=2", 1, drop=True)
    fake.fault("page=1", 1, 301, b"", {"Location": "/github/repositories/1/issues?labels=discord&state=open&per_page=100&page=1"})
    fake.fault("page=1", 1, 302, b"", {"Location": sc.base + "/github/repositories/1/issues?labels=discord&state=open&per_page=100&page=1"})
    fake.post(MIXED, "Mov", "movedrepository report whose posting answers with another address", t + 3000)
    away = f"http://127.0.0.1:{sc.elsewhere.server_address[1]}/github/away/issues"
    query = "?labels=discord&state=open&per_page=100&page=1"
    fake.fault("/issues?", 1, 302, b"", {"Location": away + query})
    fake.fault("GET /github/away/", 1, 302, b"", {"Location": sc.base + "/github/back/issues" + query})
    fake.fault("movedrepository", 1, 307, b"moved", {"Location": "/github/repositories/1/issues"})
    fake.fault(f"GET /discord/channels/{IDEAS}/messages", 1, 200, b"")
    fake.fault(f"GET /discord/channels/{MIXED}/messages", 1, 500, b"oops")
    fake.fault(f"GET /discord/channels/{MIXED}/messages", 1, 429, b"[]", {"Retry-After": "0.3"})
    check("failures are ridden out", sc.settle(60))
    check("every failure was met", not fake.pending(), str(fake.pending()))
    seen = {p: [h for h in fake.headers if f"/github/{p}" in h] for p in ("repositories", "away", "back")}
    check("a redirect elsewhere gets no token, one at the same address does", all("Bearer" in h for h in seen["repositories"])
          and all(seen.values()) and not any("Bearer" in h for h in seen["away"] + seen["back"]), str(seen))
    marks = marks_of(fake)
    check("refused three times: skipped, not filed", refused not in marks)
    check("rate limited or dropped: filed once", marks.count(limited) == 1 and marks.count(dropped) == 1)

    # --- many: over 500 messages in one go, then random ones ---
    t += 60_000_000
    for n in range(620):
        fake.post(IDEAS, "Chat", "same", t + n)
    check("620 messages of chatter are read", sc.settle(90))
    said: list[str] = []
    for n in range(320):
        t += rng.choice([1000, 45_000, 299_877, 400_000, 7_200_000])
        parts = []
        for w in rng.choices(WORDS, k=rng.choice([1, 3, 6, 8, 10, 14, 20])):
            parts += [w, rng.choice(GAPS)]
        said.append(fake.post(rng.choice([BUGS, IDEAS, MIXED]), rng.choice(["Alice", "Dave", "Zoe", "Rae", "Sam"]), "".join(parts), t,
                              reply_to=rng.choice(said) if said and rng.random() < 0.15 else None,
                              attachments=["https://cdn.example/r.png"] * rng.choice([0, 0, 0, 0, 1, 2]), mentions=named))
        if n % 80 == 79:
            check(f"random messages {n - 78} to {n + 1} are read", sc.settle(90))
    sc.stop()

    state = json.loads(sc.state.read_text(encoding="utf-8"))
    seeded = fake.issues[:page2]
    check("twin issues: one of the open bugs took it, no other", [bool(tie in c) for i in seeded[:6] for c in i["comments"]].count(True) == 1
          and not any(i["comments"] for i in seeded[3:6]))
    check("matches an issue on the second page", any("Zam" in c for c in seeded[page2 - 1]["comments"]))
    check("matches words a comment added earlier", any("**Cap**" in c for c in seeded[words_only - 1]["comments"]))
    check("the reporter section is not matched", any("walrus" in i["title"].lower() for i in fake.issues[page2:]))
    check("follow-up window: 300 s joins, 300.1 s doesn't", sum("follow-up" in c for c in seeded[strings - 1]["comments"]) == 1)
    check("a long title is cut at a word, within 83", any(long_id in i["body"] and i["title"].endswith("...") and len(i["title"]) <= 83
                                                         for i in fake.issues[page2:]))
    check("no message is filed twice", len(marks_of(fake)) == len(set(marks_of(fake))))
    check("the state keeps unknown keys and at most 5000 links", len(state["messages"]) <= 5000 and state["note"]["whole"] == 3.0
          and list(state)[:2] == ["ai", "note"] and state["ai"]["calls"] == 3)
    check("nothing is left to try again", state["tries"] == {})


def marks_of(fake: Fake) -> list[str]:
    return re.findall(r"<!-- discord-message: (\d+) -->", "\n".join(i["body"] or "" for i in fake.issues))


def judge(sc: Scenario) -> None:
    """OpenAI answers from a script: a message's first word picks the answer."""
    fake, check, t = sc.fake, sc.check, sc.now
    db = make_db(sc.out)
    with sqlite3.connect(db) as c:  # a database from before the ticket columns
        c.executescript("DROP TABLE game_tickets; CREATE TABLE game_tickets (ticket_hash BLOB, user_id INTEGER);")
    c.close()

    def says(content, **more):
        return {"choices": [{"message": {"content": content if isinstance(content, str) or content is None else json.dumps(content)}}],
                "usage": {"total_tokens": 100}, **more}
    ok = {"report": True, "kind": "bug", "match": None, "title": "A title"}
    script = {
        "Plain": says({**ok, "title": "  Goalie \n mask\u2028 texture  wrong. "}),
        "Chatter": says({**ok, "report": False}),
        "Matches": says({**ok, "match": 1}),
        "Hash": says({**ok, "match": "#1"}),
        "Hashes": says({**ok, "match": " 1 "}),
        "Madeup": says({**ok, "match": 999, "title": "é🏒" * 60}),
        "Zero": says({**ok, "match": 0, "title": ""}),
        "Float": says({**ok, "match": 1.0}),
        "Boolean": says({**ok, "match": True}),
        "Emptymatch": says({**ok, "match": "", "title": None}),
        "Nullmatch": says({**ok, "match": "null", "title": 5}),
        "Listtitle": says({**ok, "title": ["a", 1.0, None, {"b": True}]}),
        "Upper": says({**ok, "kind": "SUGGESTION", "title": "Shouted kind"}),
        "Otherkind": says({**ok, "kind": "question", "title": "Kind it made up"}),
        "Nokind": says({"report": True, "match": None, "title": "No kind"}),
        "Noreport": says({"kind": "bug", "match": None, "title": "No report key"}),
        "Zeroreport": says({**ok, "report": 0}),
        "Textreport": says({**ok, "report": "false", "title": "Report as text"}),
        "Notjson": says("Sure! Here is"),
        "Jsonlist": says([1]),
        "Nocontent": says(None),
        "Nochoices": {"choices": [], "usage": {"total_tokens": 7}},
        "Nousage": says({**ok, "title": "No usage"}, usage=None),
        "Textusage": says({**ok, "title": "Usage as text"}, usage={"total_tokens": "12"}),
        "Badusage": says({**ok, "title": "Unused"}, usage={"total_tokens": "many"}),
    }
    fake.answers = lambda msg: script[re.search(r"[A-Z][a-z]+", msg.split(":\n", 1)[1])[0]]
    sc.state.write_text(json.dumps({"ai": {"day": "2026-01-01", "calls": 9999, "tokens": 5}, "channels": {
        c: {"last": "0"} for c in (BUGS, IDEAS, MIXED)}, "messages": {}, "extra": {}, "last_by": {}, "tries": {}}), encoding="utf-8")
    calls = 2 * len(script) + 3
    sc.start(sc.flags(db=db, openai_key_file=sc.out / "openai.key", openai_api=sc.base + "/openai/", openai_model="stand-in-1",
                      openai_daily=calls))
    check("yesterday's calls don't count", sc.settle())
    rng = random.Random(11)
    for round_, ch in enumerate((BUGS, MIXED)):
        for n, key in enumerate(script):
            t += 1_000_000
            fake.post(ch, rng.choice(["Alice", "Dave", "Rae"]), key + " " + " ".join(rng.sample(WORDS[:58], 9 if round_ else 12)), t,
                      attachments=["https://cdn.example/a.png"] * (n % 3))
    check("every kind of answer", sc.settle(60))
    t += 1_000_000
    fake.fault("/openai/", 1, 429, b'{"error": {"message": "slow down"}}', {"Retry-After": "30"})
    fake.fault("/openai/", 1, drop=True)
    fake.post(IDEAS, "Rae", "Plain wish number one: ice resurfacing cutscene toggles", t)
    fake.post(IDEAS, "Sam", "Plain wish number two: referee arm signals overlay", t + 1000)
    fake.post(IDEAS, "Rae", "Plain " + "🏒 long wish é " * 200, t + 900_000)
    fake.post(IDEAS, "Rae", "Plain wish past the limit: penalty box camera angles", t + 1_900_000)
    fake.post(MIXED, "Rae", "Past the limit, the goalie mask texture wrong again", t + 2_900_000)
    check("the daily limit holds", sc.settle(60) and fake.openai_calls == calls, f"{fake.openai_calls} calls, limit {calls}")
    sc.stop()
    use = json.loads(sc.state.read_text(encoding="utf-8"))["ai"]
    check("calls and tokens are counted", use["calls"] == calls and use["tokens"] > 3000, str(use))
    check("chatter by its judgement is left alone", not any("> Chatter " in i["body"] for i in fake.issues))
    titles = [i["title"] for i in fake.issues]
    check("its titles are cleaned and cut", "Goalie mask texture wrong." in titles and "é🏒" * 40 in titles)


def start(sc: Scenario) -> None:
    """Flags, exits and the other ways to run it. Each case: its flags changed, how it ended."""
    fake, check, t = sc.fake, sc.check, sc.now
    dead = f"http://127.0.0.1:{free_port()}"

    def ends(name, code, **changes):
        p = sc.start(sc.flags(**changes))
        try:
            sc.exits[name] = p.wait(10)
        except subprocess.TimeoutExpired:
            sc.stop()
            sc.exits[name] = "running"
        check(f"{name}: exit {code}", sc.exits[name] == code, str(sc.exits[name]))

    bad = sc.out / "bad.json"
    for name, text in (("a broken state file", '{"channels": '), ("a state file that is a list", "[]"), ("a state file with a BOM", "\ufeff{}")):
        bad.write_text(text, encoding="utf-8")
        ends(name, 1, issue_state=bad)
    ends("no report channels", 1, issue_channels=None)
    ends("an unknown kind", 1, issue_channels="bug=1,question=2")
    ends("a channel that is no number", 1, issue_channels="bug=general")
    ends("no GitHub token", 1, github_token_file=None)
    ends("a missing Discord token file", 1, discord_bot_token_file=sc.out / "none.token")
    ends("a bad interval", 2, issue_interval="often")
    ends("a bad backfill", 2, issue_backfill="1.5")
    ends("an unknown flag", 2, issue_colour="red")
    ends("GitHub unreachable at start", 1, github_api=dead)
    fake.fault("/labels", 1, 429, b"{}", {"Retry-After": "1"})
    ends("rate limited at start", 1)
    check("none of them wrote a state file", not sc.state.exists())

    # A label refused, no OpenAI key file, no database, odd spacing in the spec.
    fake.fault("/labels", 1, 500)
    for n in range(4):
        fake.post(BUGS, "Alice", f"Backlog report {n}: crowd noise{' keeps' * n} looping during period {n}", t + n * 1_000_000)
    fake.post(MIXED, "Dave", "Backlog wish: allow custom arena banner uploads", t + 5)
    run = {"issue_channels": f" Bugs = {BUGS} , , ideas={IDEAS}, BOTH={MIXED}".replace("ideas", "suggestionss"), "issue_backfill": 2,
           "openai_key_file": sc.out / "none.key", "db": sc.out / "none.db", "public_url": None}
    sc.start(sc.flags(**run))
    check("backfill settles", sc.settle())
    check("backfill files the newest two and the wish", [i["title"][:14] for i in fake.issues] ==
          ["Backlog report", "Backlog wish: "], str([i["title"] for i in fake.issues]))
    sc.stop()

    # Dry run without a GitHub token: nothing is posted or written.
    before, posts = sc.state.read_bytes(), len(fake.posts)
    fake.fault("state=open", 1, 200, b"[]")
    with fake.lock:
        fake.issues[0]["title"] = "Backlog"
    dry = sc.out / "dry.json"
    fake.post(BUGS, "Rae", "It's a \"dry\" run\\test: trophy case lighting flickers", t + 9_000_000)
    fake.post(BUGS, "Rae", "trophy case lighting flickers in every arena", t + 9_500_000)
    with fake.lock:
        fake.released = True
    sc.start(sc.flags(issue_dry_run=True, issue_backfill=100, github_token_file=None, issue_state=dry, issue_channels=f"bug={BUGS}"))
    end = time.time() + 15
    while time.time() < end and "comment on" not in (sc.out / "bot.log").read_text(encoding="utf-8", errors="replace"):
        time.sleep(0.1)
    time.sleep(0.5)
    sc.stop()
    check("dry run: nothing posted, no state written", len(fake.posts) == posts and not dry.exists() and sc.state.read_bytes() == before)

    # Beside the slash commands (no --issues-only): files reports, answers HTTP.
    port = free_port()
    with fake.lock:
        fake.staged.clear()
    fake.post(MIXED, "Rae", "Threaded report: anthem singer model missing textures", t + 9_900_000)
    sc.start(sc.flags(issues_only=None, port=port))
    check("beside the slash commands: files the report", sc.settle() and any("Threaded" in i["title"] for i in fake.issues))
    try:
        urllib.request.urlopen(f"http://127.0.0.1:{port}/", timeout=5)
        sc.exits["http"] = 200
    except urllib.error.HTTPError as e:
        sc.exits["http"] = e.code
    except OSError as e:
        sc.exits["http"] = str(e)
    check("beside the slash commands: answers HTTP", sc.exits["http"] == 404, str(sc.exits["http"]))
    sc.stop()


SCENARIOS = {f.__name__: f for f in (reports, odd, judge, start)}


def compare(a: dict, b: dict) -> list[str]:
    """What differs between two runs: a unified diff for each thing the bot did."""
    out = []
    for name in a["scenarios"].keys() & b["scenarios"].keys():
        one, two = a["scenarios"][name]["same"], b["scenarios"][name]["same"]
        for what in one:
            x, y = (v if isinstance(v, str) else json.dumps(v, indent=1) for v in (one[what], two[what]))
            if x != y:
                out += [f"### {name}: {what}", *difflib.unified_diff(x.split("\n"), y.split("\n"), "earlier", "this", lineterm="", n=2)]
    return out


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default="out/issuebot-rig")
    ap.add_argument("--bot", default="python", help="the bot to run: python (discordbot.py) or a rinkside-bot executable")
    ap.add_argument("--then", help="the bot after the restart, on the first one's state file (default: --bot)")
    ap.add_argument("--compare", help="an earlier run's --out: what the bot did must be identical")
    ap.add_argument("--only", default=",".join(SCENARIOS), help="scenarios, comma separated")
    ap.add_argument("--openai-key-file", help="judge with the real OpenAI model (else stand-ins); runs `reports` only")
    args = ap.parse_args()
    args.then = args.then or args.bot
    earlier = json.loads((pathlib.Path(args.compare) / "result.json").read_text(encoding="utf-8")) if args.compare else None
    now = earlier["now"] if earlier else int(time.time() * 1000)
    names = ["reports"] if args.openai_key_file else args.only.split(",")

    def run(name):
        sc = Scenario(name, args, now)
        try:
            SCENARIOS[name](sc)
        except Exception as e:
            sc.check("the scenario ran to its end", False, repr(e))
        finally:
            if sc.proc and sc.proc.poll() is None:
                sc.stop()
        return sc.result()

    with concurrent.futures.ThreadPoolExecutor() as pool:
        scenarios = dict(zip(names, pool.map(run, names)))

    out = pathlib.Path(args.out)
    lines = ["# Issue bot rig", "", f"{time.strftime('%Y-%m-%d %H:%M:%S')}, "
             f"{'live OpenAI' if args.openai_key_file else 'OpenAI stand-ins'}", ""]
    for name, r in scenarios.items():
        lines += [f"# {name}", ""]
        for i in r["issues"]:
            labels = ", ".join(lb["name"] if isinstance(lb, dict) else lb for lb in i["labels"])
            lines += [f"## #{i['number']} {i['title']}  ({labels})", "", i["body"] or "", ""]
            for c in i["comments"]:
                lines += ["**Comment:**", "", c, ""]
    checks = [(f"{name}: {c['name']}", c) for name, r in scenarios.items() for c in r["checks"]]
    passed = all(c["ok"] for _, c in checks)
    lines += ["## Checks", ""] + [f"- {'PASS' if c['ok'] else 'FAIL'} {n}" + (f" ({c['detail']})" if c["detail"] and not c["ok"] else "")
                                  for n, c in checks]
    count = f"{sum(c['ok'] for _, c in checks)}/{len(checks)}"
    lines += ["", f"**{'PASS' if passed else 'FAIL'}** ({count})"]
    (out / "report.md").write_text("\n".join(lines), encoding="utf-8")
    result = {"passed": passed, "now": now, "bot": args.bot, "then": args.then, "python": sys.version.split()[0], "scenarios": scenarios}
    (out / "result.json").write_text(json.dumps(result, indent=1), encoding="utf-8")
    print(f"{'PASS' if passed else 'FAIL'} {count}: {out / 'report.md'}")
    if memory_mb := scenarios.get("reports", {}).get("memory"):
        print(f"memory at rest: {memory_mb['resident']} MB resident, {memory_mb['private']} MB private")
    if not earlier:
        return 0 if passed else 1
    diff = compare(earlier, json.loads(json.dumps(result)))
    (out / "compare.txt").write_text("\n".join(diff) or "identical\n", encoding="utf-8")
    print(f"{'DIFFERS from' if diff else 'identical to'} {args.compare}: {out / 'compare.txt'}")
    return 0 if passed and not diff else 1


if __name__ == "__main__":
    sys.exit(main())
