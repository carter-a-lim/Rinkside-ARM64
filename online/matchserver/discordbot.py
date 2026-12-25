"""RinkSide's Discord bot: /leaderboard, /stats, /lobbies and /status, answered as embeds; and
the bugs and suggestions channels filed as GitHub issues (IssueBot, --issue-channels).

Discord sends each slash command to https://<site>/api/discord/interactions, signed with the
application's key; the reply goes back as the answer, so there's no connection to keep open.

It runs as a service of its own (nhl-bot, tools/deploy/setup.sh), separate from the match
server, so the bot can be updated and restarted without touching the match server (or the
game tunnel it carries). It reads the match server's public API (the leaderboard, player
profiles, /api/lobbies) and, read-only, its database (which account a Discord id is linked
to). The match server can also answer the commands itself (matchserver.py, LocalBotData).

    python3 discordbot.py --match-server http://127.0.0.1:8470 --db matchserver.db --port 8475 \\
        --public-url https://<server> --discord-client-id <id> --discord-bot-token-file <file>
"""

import argparse
import hashlib
import json
import logging
import pathlib
import re
import sqlite3
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

log = logging.getLogger("discordbot")


class _Redirects(urllib.request.HTTPRedirectHandler):
    """urllib sends every header on to wherever a redirect points: the token stays with the
    address (scheme, host, port) it was meant for, and https never becomes http."""

    @staticmethod
    def _origin(url: str) -> tuple:
        u = urllib.parse.urlsplit(url)
        return u.scheme, u.hostname, u.port or {"http": 80, "https": 443}.get(u.scheme)

    def redirect_request(self, req, fp, code, msg, headers, newurl):
        new = super().redirect_request(req, fp, code, msg, headers, newurl)
        was, to = self._origin(req.full_url), self._origin(newurl)
        if was[0] == "https" and to[0] != "https":
            return None  # not followed: the 3xx is the answer, an error
        if new is not None and was != to:
            new.remove_header("Authorization")
        return new


_open = urllib.request.build_opener(_Redirects).open  # for every request that carries a token

PLACEMENT_GAMES = 5  # the match server's; it sends its own with the leaderboard and profiles
UNRANKED = "Unranked"


# --------------------------------------------------------------------------
# Ed25519 signature checks (RFC 8032), for Discord's slash-command requests.
# Python's standard library has no Ed25519; only verifying is needed here.
# --------------------------------------------------------------------------

_ED_P = 2 ** 255 - 19
_ED_L = 2 ** 252 + 27742317777372353535851937790883648493
_ED_D = -121665 * pow(121666, _ED_P - 2, _ED_P) % _ED_P
_ED_SQRT_M1 = pow(2, (_ED_P - 1) // 4, _ED_P)


def _ed_add(a: tuple, b: tuple) -> tuple:
    """Adds two points in extended coordinates (X, Y, Z, T)."""
    p = _ED_P
    x = (a[1] - a[0]) * (b[1] - b[0]) % p
    y = (a[1] + a[0]) * (b[1] + b[0]) % p
    c = 2 * a[3] * b[3] * _ED_D % p
    d = 2 * a[2] * b[2] % p
    e, f, g, h = y - x, d - c, d + c, y + x
    return (e * f % p, g * h % p, f * g % p, e * h % p)


def _ed_mul(k: int, point: tuple) -> tuple:
    out = (0, 1, 1, 0)
    while k:
        if k & 1:
            out = _ed_add(out, point)
        point = _ed_add(point, point)
        k >>= 1
    return out


def _ed_same(a: tuple, b: tuple) -> bool:
    p = _ED_P
    return (a[0] * b[2] - b[0] * a[2]) % p == 0 and (a[1] * b[2] - b[1] * a[2]) % p == 0


def _ed_x(y: int, sign: int) -> int | None:
    p = _ED_P
    if y >= p:
        return None
    x2 = (y * y - 1) * pow(_ED_D * y * y + 1, p - 2, p) % p
    if x2 == 0:
        return None if sign else 0
    x = pow(x2, (p + 3) // 8, p)
    if (x * x - x2) % p:
        x = x * _ED_SQRT_M1 % p
    if (x * x - x2) % p:
        return None
    return p - x if (x & 1) != sign else x


def _ed_point(raw: bytes) -> tuple | None:
    """A compressed point (32 bytes), or None when it isn't one."""
    if len(raw) != 32:
        return None
    y = int.from_bytes(raw, "little")
    sign, y = y >> 255, y & ((1 << 255) - 1)
    x = _ed_x(y, sign)
    return None if x is None else (x, y, 1, x * y % _ED_P)


def _ed_bytes(point: tuple) -> bytes:
    zi = pow(point[2], _ED_P - 2, _ED_P)
    x, y = point[0] * zi % _ED_P, point[1] * zi % _ED_P
    return (y | ((x & 1) << 255)).to_bytes(32, "little")


_ED_GY = 4 * pow(5, _ED_P - 2, _ED_P) % _ED_P
_ED_G = (_ed_x(_ED_GY, 0), _ED_GY, 1, _ed_x(_ED_GY, 0) * _ED_GY % _ED_P)


def ed25519_verify(public_key: bytes, message: bytes, signature: bytes) -> bool:
    """Whether `signature` is `public_key`'s signature of `message`."""
    if len(public_key) != 32 or len(signature) != 64:
        return False
    a, r = _ed_point(public_key), _ed_point(signature[:32])
    s = int.from_bytes(signature[32:], "little")
    if a is None or r is None or s >= _ED_L:
        return False
    h = int.from_bytes(hashlib.sha512(signature[:32] + public_key + message).digest(), "little") % _ED_L
    return _ed_same(_ed_mul(s, _ED_G), _ed_add(r, _ed_mul(h, a)))


# --------------------------------------------------------------------------
# The Discord bot: /leaderboard and /stats, answered with embeds
# --------------------------------------------------------------------------

RANK_COLORS = {"Rookie": 0x5B6B7C, "Prospect": 0x127A55, "Starter": 0x0B5FC4, "All-Star": 0x7A3FC0,
               "Hall of Fame": 0xA07000}
BOT_RED, BOT_BLURPLE, BOT_GREY = 0xC8102E, 0x5865F2, 0x77776F
BOT_COMMANDS = [
    {"name": "leaderboard", "type": 1, "description": "The top 5 RinkSide players by rating"},
    {"name": "lobbies", "type": 1, "description": "The games on now, with their live scores, and who's searching"},
    {"name": "stats", "type": 1, "description": "A RinkSide player's rating and record (yours, without a name)",
     "options": [{"type": 3, "name": "player", "description": "Their RinkSide username", "required": False,
                  "max_length": 40}]},
    {"name": "status", "type": 1, "description": "Whether RinkSide's servers are up, and how they're doing"},
]
BOT_GREEN, BOT_AMBER = 0x127A55, 0xA07000
STATUS_TTL = 20  # seconds /status's answer is reused, so a crowd asking doesn't load the match server
SLOW_MS = 1500   # the match server answering slower than this is "degraded"
POOR_RTT_MS, POOR_LOSS_PCT = 150, 3  # telemetry.grade's "fair" limits: past them players' games suffer


class DiscordBot:
    """RinkSide's Discord bot, with no connection of its own to keep open: Discord sends each
    slash command to /api/discord/interactions, signed with the application's key, and the
    answer goes back as the reply. Every reply is an embed. Needs the application's bot
    token (to register the commands and learn the key)."""

    API = "https://discord.com/api/v10"
    MAX_AGE = 5 * 60  # a signed request older than this is refused (a replay)
    SETUP_RETRY_SECONDS = 30

    MAX_GAMES = 10  # games listed in /lobbies (Discord allows 25 fields an embed)

    def __init__(self, data, app_id: str | None, token: str | None,
                 public_url: str | None, public_key: str | None = None):
        """`data` gives the answers: leaderboard(limit) -> {"players", "placement_games"},
        player(name) -> a profile (/api/players/<name>) or None, name_for_discord(id) ->
        a username or None, lobbies() -> /api/lobbies. The match server's own (LocalBotData)
        or, as a service of its own, its public API (RemoteBotData)."""
        self.data = data
        self.app_id, self.token = app_id, token
        self.site = (public_url or "").rstrip("/")
        self.public_key = bytes.fromhex(public_key) if public_key else None
        self._status: tuple[float, dict] | None = None  # (monotonic time, embed)
        self._status_lock = threading.Lock()

    @property
    def enabled(self) -> bool:
        return bool(self.app_id and self.token)

    def _discord(self, method: str, path: str, body=None):
        req = urllib.request.Request(self.API + path, method=method,
                                     data=json.dumps(body).encode() if body is not None else None, headers={
            "Authorization": f"Bot {self.token}", "Content-Type": "application/json",
            "User-Agent": "DiscordBot (https://zamboni.gg/rinkside, 1)"})
        with _open(req, timeout=10) as r:
            return json.loads(r.read() or b"null")

    def setup(self) -> None:
        """Learns the application's public key and registers the slash commands. Tries again until it
        has: without the key every interaction is refused, and the process would never restart."""
        while True:
            try:
                if not self.public_key:
                    self.public_key = bytes.fromhex(self._discord("GET", "/applications/@me")["verify_key"])
                self._discord("PUT", f"/applications/{self.app_id}/commands", BOT_COMMANDS)
                log.info("discord bot: %s registered", ", ".join("/" + c["name"] for c in BOT_COMMANDS))
                return
            except Exception as e:
                log.error("discord bot: setup failed (again in %d s): %s", self.SETUP_RETRY_SECONDS, e)
            time.sleep(self.SETUP_RETRY_SECONDS)

    # --- requests ------------------------------------------------------------------------

    def handle(self, signature: str, timestamp: str, raw: bytes) -> tuple[int, dict]:
        """A request from Discord: (HTTP status, the answer)."""
        try:
            sig = bytes.fromhex(signature)
            age = abs(time.time() - int(timestamp))
        except ValueError:
            return 401, {"error": "invalid request signature"}
        if not self.public_key or age > self.MAX_AGE or not ed25519_verify(self.public_key, timestamp.encode() + raw, sig):
            return 401, {"error": "invalid request signature"}
        try:
            body = json.loads(raw)
        except json.JSONDecodeError:
            return 400, {"error": "invalid JSON"}
        if body.get("type") == 1:  # Discord checking the address
            return 200, {"type": 1}
        if body.get("type") != 2:
            return 400, {"error": "unsupported interaction"}
        data = body.get("data") or {}
        options = {o.get("name"): o.get("value") for o in data.get("options") or []}
        user = (body.get("member") or {}).get("user") or body.get("user") or {}
        try:
            if data.get("name") == "leaderboard":
                embed, private = self.leaderboard(), False
            elif data.get("name") == "lobbies":
                embed, private = self.lobbies(), False
            elif data.get("name") == "status":
                embed, private = self.status(), False
            elif data.get("name") == "stats":
                embed, private = self.stats(str(options.get("player") or "").strip(), str(user.get("id", "")))
            else:
                embed, private = self.note("Unknown command", "Try /leaderboard, /stats, /lobbies or /status.", BOT_GREY), True
        except Exception as e:  # an answer even when something broke
            log.exception("discord bot: %s", e)
            embed, private = self.note("Something went wrong", "RinkSide couldn't answer that. Try again soon.", BOT_RED), True
        return 200, {"type": 4, "data": {"embeds": [embed], "flags": 64 if private else 0,
                                         "allowed_mentions": {"parse": []}}}

    # --- embeds --------------------------------------------------------------------------

    def _profile_url(self, name: str) -> str:
        return f"{self.site}/player/{urllib.parse.quote(name, safe='')}" if self.site else ""

    def _rank_image(self, rank: str) -> str:
        return f"{self.site}/ranks/{rank.lower().replace(' ', '-')}.png" if self.site and rank in RANK_COLORS else ""

    @staticmethod
    def _record(p: dict) -> str:
        return f"{p['wins']}-{p['losses']}" + (f"-{p['draws']}" if p.get("draws") else "")

    @staticmethod
    def _md(text: str) -> str:
        """Usernames shown as written, not as Discord formatting."""
        return re.sub(r"([\\*_`~|>\[\]()])", r"\\\1", text)

    def note(self, title: str, text: str, color: int, url: str = "") -> dict:
        embed = {"title": title, "description": text, "color": color}
        if url:
            embed["url"] = url
        return embed

    def leaderboard(self) -> dict:
        board = self.data.leaderboard(5)
        top, placement = board["players"], board.get("placement_games") or PLACEMENT_GAMES
        embed = {"title": "RinkSide leaderboard", "color": BOT_RED,
                 "footer": {"text": f"Ranked games only. Players place after {placement} ranked games."}}
        if self.site:
            embed["url"] = f"{self.site}/#standings"
        if not top:
            embed["description"] = f"No one has placed yet. Play {placement} ranked games to get on the board."
            return embed
        lines = []
        for i, p in enumerate(top, 1):
            name = self._md(p["username"])
            shown = f"[{name}]({self._profile_url(p['username'])})" if self.site else name
            lines.append(f"**{i}.** {shown}  **{p['rating']}**  {p['rank']}  ({self._record(p)})")
        embed["description"] = "\n".join(lines)
        leader = top[0]
        thumb = leader.get("avatar") or self._rank_image(leader["rank"])
        if thumb:
            embed["thumbnail"] = {"url": thumb}
        return embed

    def stats(self, name: str, discord_id: str) -> tuple[dict, bool]:
        """(the embed, whether only the asker sees it)."""
        if not name:
            found = self.data.name_for_discord(discord_id) if discord_id else None
            if not found:
                where = (f"\n**On the website:** [sign in]({self.site}/#signin), open your profile, then **Link Discord**."
                         if self.site else "")
                return self.note(
                    "Your Discord isn't linked to RinkSide",
                    "Link it once and `/stats` shows your rating and record.\n\n"
                    "**In the RinkSide launcher:** Settings, then **Link Discord**." + where +
                    "\n\nOr look anyone up with `/stats player:<name>`.",
                    BOT_BLURPLE, f"{self.site}/#signin" if self.site else ""), True
            name = found
        p = self.data.player(name)
        if p is None:
            return self.note("No player by that name", f"There's no RinkSide player named **{self._md(name)}**.",
                             BOT_GREY), True
        placed = p["rank"] != UNRANKED
        played = p["placement"]["played"] if p.get("placement") else 0
        placement = (p.get("placement") or {}).get("required") or PLACEMENT_GAMES
        rate = round(100 * p["wins"] / p["games"]) if p["games"] else 0
        me = p["username"].lower()
        form = []
        for m in p["recent"][:5]:
            home = m["host"].lower() == me
            a, b = (m["host_score"], m["guest_score"]) if home else (m["guest_score"], m["host_score"])
            if a is not None and b is not None:
                form.append("W" if a > b else "L" if a < b else "D")
        since = time.strftime("%B %Y", time.gmtime(p["joined"])) if p.get("joined") else ""
        embed = {
            "title": p["username"], "color": RANK_COLORS.get(p["rank"], BOT_GREY),
            "fields": [
                {"name": "Rating" if placed else "Placement", "inline": True,
                 "value": str(p["rating"]) if placed else f"{played}/{placement} games"},
                {"name": "Rank", "value": p["rank"] if placed else "Not placed yet", "inline": True},
                {"name": "Record", "value": self._record(p), "inline": True},
                {"name": "Games", "value": str(p["games"]), "inline": True},
                {"name": "Win rate", "value": f"{rate}%", "inline": True},
                {"name": "Goals", "value": f"{p['goals_for']} for, {p['goals_against']} against", "inline": True},
            ],
        }
        if form:
            embed["fields"].append({"name": "Last ranked games", "value": " ".join(form), "inline": False})
        if since:
            embed["footer"] = {"text": f"On RinkSide since {since}"}
        if self.site:
            embed["url"] = self._profile_url(p["username"])
        thumb = p.get("avatar") or self._rank_image(p["rank"])
        if thumb:
            embed["thumbnail"] = {"url": thumb}
        return embed, False

    @staticmethod
    def _name(p) -> str:
        return p if isinstance(p, str) else str((p or {}).get("username") or "")

    def _who(self, g: dict) -> str:
        """Who's playing: club against club, one player against another, else the names."""
        clubs = g.get("clubs") or []
        if len(clubs) == 2:
            return " vs ".join(self._md(c.get("name") or "No club") for c in clubs)
        names = [self._md(self._name(p)) for p in g.get("players") or [] if self._name(p)]
        if len(names) == 2 and g.get("mode") in ("Versus", "Ranked"):
            return f"{names[0]} vs {names[1]}"
        shown = ", ".join(names[:6])
        return shown + (f" and {len(names) - 6} more" if len(names) > 6 else "")

    def lobbies(self) -> dict:
        """The games on now (the website's Lobbies): each with its live score once a
        player's game sent it, who's searching and the drop-ins with open spots."""
        d = self.data.lobbies() or {}
        games = d.get("games") or []
        embed = {"title": "Games on now", "color": BOT_RED}
        if self.site:
            embed["url"] = f"{self.site}/#lobbies"
        head = [f"**{int(q.get('players') or 0)}** searching for {self._md(str(q.get('mode') or ''))}"
                for q in d.get("queues") or []]
        for g in games:
            players = len(g.get("players") or [])
            spots = int(g.get("capacity") or 0) - players
            if not g.get("playing") and str(g.get("mode") or "").startswith("EASHL Drop") and spots > 0:
                head.append(f"{self._md(g['mode'])}: **{spots}** {'spot' if spots == 1 else 'spots'} open")
        playing = [g for g in games if g.get("playing")]
        fields = []
        for g in playing[:self.MAX_GAMES]:
            s = g.get("score")
            when = " ".join(x for x in (str(s.get("period") or ""), str(s.get("clock") or "")) if x) if s else \
                (f"started {int(g['minutes'])} min ago" if int(g.get("minutes") or 0) else "started just now")
            lines = []
            if s:
                lines.append(f"**{self._md(str(s['away']))} {int(s['away_score'])} - "
                             f"{int(s['home_score'])} {self._md(str(s['home']))}**")
            lines.append(self._who(g) or "-")
            fields.append({"name": f"{self._md(str(g.get('mode') or 'Game'))} \u00b7 {when}", "value": "\n".join(lines),
                           "inline": False})
        if fields:
            embed["fields"] = fields
        setting_up = sum(1 for g in games if not g.get("playing"))
        if not playing:
            head.append("No games being played right now.")
        if setting_up:
            head.append(f"{setting_up} {'game' if setting_up == 1 else 'games'} being set up.")
        if not games and d.get("players"):
            head.append(f"{int(d['players'])} in the game's lobby rooms.")
        embed["description"] = "\n".join(head)
        more = len(playing) - self.MAX_GAMES
        footer = f"And {more} more on the website." if more > 0 else "Live on the website's Lobbies."
        embed["footer"] = {"text": footer}
        return embed

    def status(self) -> dict:
        """Whether the servers are healthy, from the match server's /api/status; reused for
        STATUS_TTL seconds. Answers even when the match server can't be reached."""
        with self._status_lock:  # askers wait for one fetch instead of each making their own
            if self._status and time.monotonic() - self._status[0] < STATUS_TTL:
                return self._status[1]
            if not hasattr(self.data, "status"):
                return self.note("Status unavailable", "This bot can't check the servers.", BOT_GREY)
            embed = self._status_embed(*self.data.status())
            self._status = (time.monotonic(), embed)
            return embed

    def _status_embed(self, s: dict | None, ms: int) -> dict:
        """`s`: /api/status, None when the match server didn't answer; `ms`: how long it took."""
        down, degraded = [], []
        fields = []
        if s is None:
            down.append("Match server")
            fields.append({"name": "Match server", "value": "Not reachable", "inline": True})
            for name in ("Blaze (login and lobbies)", "Game tunnel"):
                fields.append({"name": name, "value": "Unknown while the match server is down", "inline": True})
        else:
            if ms > SLOW_MS:
                degraded.append("Match server is slow")
            fields.append({"name": "Match server", "inline": True,
                           "value": f"Up {_span(s['uptime_s'])}\nAnswered in {ms} ms"})
            blaze = s["blaze"]
            if blaze["up"]:
                text = (f"Up, reporting for {_span(blaze['reporting_s'])}\n"
                        f"{blaze['players']} players online, {s['matches']} "
                        f"{'match' if s['matches'] == 1 else 'matches'} in progress")
            else:
                down.append("Blaze (login and lobbies)")
                text = "Not responding: no report from it lately"
            fields.append({"name": "Blaze (login and lobbies)", "value": text, "inline": True})
            fields.append({"name": "Game tunnel", "value": f"{s['tunnel_games']} {'game' if s['tunnel_games'] == 1 else 'games'} connected", "inline": True})
        lat = (s or {}).get("latency")
        if lat:
            if lat["rtt_ms"] >= POOR_RTT_MS or lat["loss_pct"] >= POOR_LOSS_PCT:
                degraded.append("Players' connections are poor")
            ping = (f"**{lat['rtt_ms']} ms** average ping, {lat['jitter_ms']} ms jitter, {lat['loss_pct']}% loss\n"
                    f"{lat['players']} players in games, last {lat['window_s'] // 60} min"
                    + (f", {lat['poor']} poor" if lat["poor"] else ""))
        else:
            ping = "No ping data (no games in the last 5 min)" if s else "Unknown"
        fields.append({"name": "Latency", "value": ping, "inline": True})
        release = (s or {}).get("release")
        notes = [f"Release {self._md(release)}" if release else "Release unknown"]
        if s and s.get("restart_at"):
            notes.append(f"Restart announced for <t:{int(s['restart_at'])}:R>")
        fields.append({"name": "Release", "value": "\n".join(notes), "inline": True})
        if down:
            head, color = "Down: " + ", ".join(down), BOT_RED
        elif degraded:
            head, color = "Degraded: " + ", ".join(degraded), BOT_AMBER
        else:
            head, color = "All systems normal", BOT_GREEN
        return {"title": "RinkSide servers", "description": f"**{head}**", "color": color, "fields": fields,
                "timestamp": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
                "footer": {"text": "Data taken at the time shown. If this command doesn't answer at all, the whole server is down."}}


def _span(seconds: int) -> str:
    d, rest = divmod(max(0, int(seconds)), 86400)
    h, m = rest // 3600, rest % 3600 // 60
    return " ".join(p for p in (f"{d}d" if d else "", f"{h}h" if h or d else "", f"{m}m") if p)


class RemoteBotData:
    """The bot's answers from the match server's public API, and the database (read-only)
    for which account a Discord id is linked to."""

    def __init__(self, base: str, db: str | None):
        self.base = base.rstrip("/")
        self.db = db

    def _get(self, path: str):
        req = urllib.request.Request(self.base + path, headers={"User-Agent": "RinkSide bot (1)"})
        try:
            with urllib.request.urlopen(req, timeout=2.5) as r:  # Discord waits 3 s for the answer
                return json.loads(r.read())
        except urllib.error.HTTPError as e:
            e.close()
            if e.code == 404:
                return None
            raise

    def leaderboard(self, limit: int) -> dict:
        d = self._get(f"/api/leaderboard?mode=ranked_versus&limit={int(limit)}") or {}
        return {"players": d.get("players") or [], "placement_games": d.get("placement_games") or PLACEMENT_GAMES}

    def player(self, name: str):
        return self._get("/api/players/" + urllib.parse.quote(name, safe=""))

    def name_for_discord(self, discord_id: str):
        if not self.db or not discord_id:
            return None
        uri = pathlib.Path(self.db).resolve().as_uri() + "?mode=ro"
        db = sqlite3.connect(uri, uri=True, timeout=2)
        try:
            row = db.execute("SELECT username FROM users WHERE discord_id = ?", (discord_id,)).fetchone()
        finally:
            db.close()  # (a with block would only commit)
        return row[0] if row else None

    def lobbies(self) -> dict:
        return self._get("/api/lobbies") or {}

    def reporter(self, discord_id: str) -> dict | None:
        """What helps fix a Discord user's report: their RinkSide account (linked Discord), the
        release and platform of their last game ticket, and their newest "Report a problem"
        logs (reports/ next to the database). None when the Discord id is linked to no one."""
        if not self.db or not discord_id:
            return None
        uri = pathlib.Path(self.db).resolve().as_uri() + "?mode=ro"
        db = sqlite3.connect(uri, uri=True, timeout=2)
        try:
            row = db.execute("SELECT id, username, created FROM users WHERE discord_id = ?", (discord_id,)).fetchone()
            if not row:
                return None
            out = {"username": row[1], "joined": row[2]}
            try:
                t = db.execute("SELECT version, platform, expires FROM game_tickets WHERE user_id = ? "
                               "ORDER BY expires DESC LIMIT 1", (row[0],)).fetchone()
                if t:
                    out.update(version=t[0], platform=t[1], ticket_expires=t[2])
            except sqlite3.Error:  # an older database without the columns
                pass
        finally:
            db.close()
        folder = pathlib.Path(self.db).resolve().parent / "reports"
        name = out["username"].lower()
        try:
            logs = [f.name for f in folder.glob("*.log") if f.stem.split("-", 2)[-1].lower() == name]
        except OSError:
            logs = []
        out["logs"] = sorted(logs)[-3:]
        return out

    def status(self) -> tuple[dict | None, int]:
        """(/api/status or None if the match server didn't answer, milliseconds it took)."""
        t = time.monotonic()
        try:
            out = self._get("/api/status")
        except Exception as e:
            log.warning("discord bot: match server status: %s", e)
            out = None
        return out, round((time.monotonic() - t) * 1000)


# --------------------------------------------------------------------------
# Discord reports to GitHub issues: reads the bugs and suggestions channels and files
# each report as an issue; a later report of the same thing becomes a comment on it.
# --------------------------------------------------------------------------

ISSUE_LABELS = {"bug": "bug", "suggestion": "enhancement"}  # channel kind -> GitHub label
# A channel for both ("mixed"): each message is sorted by OpenAIJudge, else by guess_kind.
_BUG_RE = re.compile(r"\b(crash\w*|bug\w*|broke\w*|error\w*|freez\w*|froze\w*|stuck|glitch\w*|desync\w*|lag\w*|"
                     r"doesn'?t|does not|not working|isn'?t|won'?t|can'?t|cannot|fail\w*|black screen|disconnect\w*|"
                     r"resets?)\b", re.I)
_IDEA_RE = re.compile(r"\b(add|adding|suggest\w*|feature|idea|wish|option to|allow|let us|request\w*|"
                      r"would be (nice|great|cool|awesome)|could (you|we)|should (add|have|be able)|please make|"
                      r"is there (a|any) way|any way to|can we (get|have)|would love)\b", re.I)


def guess_kind(text: str) -> str:
    """bug or suggestion, by its words: a problem word makes it a bug."""
    return "suggestion" if _IDEA_RE.search(text) and not _BUG_RE.search(text) else "bug"


ISSUE_TAG = "discord"          # the label every issue this bot files carries
MATCH_SCORE = 0.25             # word similarity (cosine, 0-1) from which a report joins an issue
MATCH_SHARED = 3               # ...and words it must share with it
FOLLOW_UP_S = 5 * 60           # the same person's next message within this joins their last report
REPORT_WORDS, REPLY_WORDS = 5, 3  # meaningful words for a report of its own / for a reply to one
AI_CANDIDATES, AI_SNIPPET = 8, 240  # what OpenAIJudge is shown: the best word matches, this much of each
TRY_LIMIT = 3                  # a message GitHub refuses this many times is skipped
DISCORD_EPOCH_MS = 1420070400000
_STOP = set("""a an the and or but if then so to of in on at for from with without by as is are was
were be been being it its it's this that these those i i'm im me my we our you your he she they them
their there here when where what which who whom how why not no yes do does did doing done dont don't
have has had can cant can't could would should will wont won't just also very really too more most
some any all each every than into out up down over again only own other such about after before
while because until even still get gets got make makes made want wants like thing things something
anyone someone everyone know think thanks thank please pls plz lol lmao same yeah yea yep ok okay
guys hey hello sometimes always never one now then much many way game bug issue problem rinkside nhl
legacy""".split())


def _stem(w: str) -> str:
    """Rough: crashes, crashed, crashing -> crash; closes, closed, close -> clos."""
    for end in ("ing", "ed", "es" if re.search(r"(sh|ch|ss|x|z)es$", w) else "s"):
        if w.endswith(end) and len(w) - len(end) >= 3 and not w.endswith("ss"):
            w = w[:-len(end)]
            break
    return w[:-1] if w.endswith("e") and len(w) > 4 else w


def report_words(text: str) -> list[str]:
    """The words that say what a report is about: lower case, roughly stemmed, without
    links, Discord mentions/emoji and common words."""
    text = re.sub(r"https?://\S+|<a?:\w+:\d+>|<[@#&!]+\d+>", " ", text.lower())
    return [w for w in (_stem(w) for w in re.findall(r"[^\W\d_][^\W_]+|\d{2,}", text)) if w not in _STOP]


def _features(words: list[str]) -> dict[str, int]:
    """The words, counted."""
    out: dict[str, int] = {}
    for f in words:
        out[f] = out.get(f, 0) + 1
    return out


def similarity(a: dict, b: dict, df: dict, n: int) -> float:
    """Cosine of two feature counts weighted by how rare each feature is among the n
    documents (df: in how many each appears)."""
    import math

    def w(f, c):
        return c * (math.log((n + 1) / (df.get(f, 0) + 1)) + 1)
    dot = sum(w(f, c) * w(f, b[f]) for f, c in a.items() if f in b)
    na = math.sqrt(sum(w(f, c) ** 2 for f, c in a.items()))
    nb = math.sqrt(sum(w(f, c) ** 2 for f, c in b.items()))
    return dot / (na * nb) if na and nb else 0.0


def _gh_safe(text: str) -> str:
    """Discord text as GitHub markdown that pings no one and links no issue: a zero-width space
    breaks HTML entities (&#64; is an @), GH-123, github.com addresses (an issue's, pull request's
    or commit's would show up there), @name and #123. A backslash before - or . doesn't help."""
    text = re.sub(r"&(?=#|[A-Za-z][A-Za-z0-9]*;)", "&\u200b", text)
    text = re.sub(r"([Gg][Hh]\\*-)(?=[0-9])", "\\1\u200b", text)
    text = re.sub(r"([Gg][Ii][Tt][Hh][Uu][Bb])(?=\\*\.[Cc][Oo][Mm])", "\\1\u200b", text)
    text = re.sub(r"@(?=\w)", "@​", text)
    return re.sub(r"#(?=\d)", "#​", text)


def _quote(text: str) -> str:
    return "\n".join("> " + line for line in text.splitlines()) or "> (no text)"


PLATFORMS = ("windows", "linux", "macos")  # what the launcher sends (rinkside_core::PLATFORM)


def _release(version, platform) -> str:
    """A game ticket's release and platform. The match server keeps whatever a client sent, so
    anything that isn't a version or a known platform is a ?."""
    version = version if isinstance(version, str) and re.fullmatch(r"[0-9A-Za-z.+-]{1,32}", version) else "?"
    return f"release {version} on {platform if platform in PLATFORMS else '?'}"


class RateLimited(Exception):
    def __init__(self, wait: float):
        super().__init__(f"rate limited for {wait:.1f} s")
        self.wait = wait


class OpenAIJudge:
    """Asks a small OpenAI model whether a message is a report and which open issue, if any, is
    the same problem. Kept cheap: only report-sized messages that no reply/follow-up rule took,
    at most AI_CANDIDATES issues of AI_SNIPPET chars each, a short JSON answer, and at most
    `daily` calls a UTC day (then word similarity alone). Any failure -> None (word similarity)."""

    API = "https://api.openai.com/v1"
    PROMPT = ("You sort player messages from the {channel} channel of a hockey video game's Discord into "
              "GitHub issues. Answer with JSON only: {{\"report\": true|false, \"match\": <issue number>|null, "
              "\"title\": \"<issue title, at most 70 characters, English>\"}}. report: false when the message "
              "describes no {what} (chatter, thanks, a question about how to do something that exists); a "
              "question asking for something the game lacks is a suggestion. match: the number of the listed issue about the "
              "SAME {what} (same symptom, not merely the same game mode or screen); null when none is. A message "
              "that adds details or a picture of a listed issue is a report matching it.{mixed}")
    MIXED = (" The channel takes both bugs and suggestions: also answer \"kind\": \"bug\" (something broken or "
             "wrong) or \"suggestion\" (a wish for something new or different).")

    # Every field, always (a plain JSON answer sometimes left "kind" out).
    SCHEMA = {"type": "json_schema", "json_schema": {"name": "triage", "strict": True, "schema": {
        "type": "object", "additionalProperties": False, "required": ["report", "kind", "match", "title"],
        "properties": {"report": {"type": "boolean"}, "kind": {"type": "string", "enum": ["bug", "suggestion"]},
                       "match": {"type": ["integer", "null"]}, "title": {"type": "string"}}}}}

    def __init__(self, key: str, model: str, daily: int, state: dict, api: str | None = None):
        self.key, self.model, self.daily, self.state = key, model, daily, state
        self.api = (api or self.API).rstrip("/")

    def judge(self, kind: str, channel: str, text: str, cands: list[tuple[int, str]], files: int = 0) -> dict | None:
        """cands: (issue number, title and start of its text). -> {"report", "match", "title"} or None."""
        day = time.strftime("%Y-%m-%d", time.gmtime())
        use = self.state.setdefault("ai", {})
        if use.get("day") != day:
            use.clear()
            use.update({"day": day, "calls": 0, "tokens": 0})
        if use["calls"] >= self.daily:
            return None
        use["calls"] += 1
        what = {"bug": "bug", "suggestion": "suggestion"}.get(kind, "bug or suggestion")
        listed = "\n".join(f"#{n}: {t}" for n, t in cands) or "(none)"
        body = {"model": self.model, "reasoning_effort": "none", "max_completion_tokens": 80,
                "response_format": self.SCHEMA,
                "messages": [{"role": "system", "content": self.PROMPT.format(
                    channel="#" + channel, what=what, mixed=self.MIXED if kind == "mixed" else "")},
                             {"role": "user", "content": f"Open issues:\n{listed}\n\nNew message" + (f" (with {files} attached file(s))" if files else "")
                                                         + f":\n{text[:1500]}"}]}
        req = urllib.request.Request(self.api + "/chat/completions", data=json.dumps(body).encode(), method="POST",
                                     headers={"Authorization": f"Bearer {self.key}", "Content-Type": "application/json"})
        try:
            with _open(req, timeout=20) as r:
                out = json.loads(r.read())
            use["tokens"] += int((out.get("usage") or {}).get("total_tokens") or 0)
            ans = json.loads(out["choices"][0]["message"]["content"])
            match = ans.get("match")
            match = int(str(match).lstrip("#")) if match not in (None, "", "null") else None
            if match is not None and match not in {n for n, _ in cands}:
                match = None  # a number it made up
            title = re.sub(r"\s+", " ", str(ans.get("title") or "")).strip()[:80]
            got = str(ans.get("kind") or "").lower()
            return {"report": bool(ans.get("report", True)), "match": match, "title": title,
                    "kind": got if got in ISSUE_LABELS else None}
        except Exception as e:
            log.warning("issue bot: OpenAI: %s (word similarity instead)", e)
            return None


class IssueBot:
    """Polls the report channels (Discord's REST API with the bot token: no connection to
    keep open) and files each new report on GitHub. A reply to a filed report, the same
    person's next message within FOLLOW_UP_S, or a report whose words match an open issue
    of the same kind (MATCH_SCORE, MATCH_SHARED) is added to that issue as a comment.
    Chatter (fewer than REPORT_WORDS meaningful words, no picture) is left alone.

    State (the channels' last message read, which message went to which issue) is a JSON
    file, saved after every GitHub change so a restart neither repeats nor loses one. On
    first start it begins at each channel's newest message (or `backfill` messages back)."""

    DISCORD_API = "https://discord.com/api/v10"
    GITHUB_API = "https://api.github.com"

    def __init__(self, discord_token: str, channels: dict[str, str], repo: str, github_token: str | None,
                 state_path: str, interval: float = 60, backfill: int = 0, dry_run: bool = False,
                 discord_api: str | None = None, github_api: str | None = None,
                 openai_key: str | None = None, openai_model: str = "gpt-5.4-nano", openai_daily: int = 200,
                 openai_api: str | None = None, whois=None, site: str | None = None):
        """channels: Discord channel id -> "bug" or "suggestion". With openai_key, an OpenAI model
        decides report-or-chatter and which issue a report matches (OpenAIJudge). whois(discord id)
        -> RemoteBotData.reporter's dict or None: the reporter's RinkSide details in each post."""
        self.token, self.channels, self.repo, self.gh_token = discord_token, channels, repo, github_token
        self.state_path = pathlib.Path(state_path)
        self.interval, self.backfill, self.dry_run = interval, backfill, dry_run
        self.discord_api = (discord_api or self.DISCORD_API).rstrip("/")
        self.github_api = (github_api or self.GITHUB_API).rstrip("/")
        self.state = self._load()
        self.whois, self.site = whois, (site or "").rstrip("/")
        self.ai = OpenAIJudge(openai_key, openai_model, openai_daily, self.state, openai_api) if openai_key else None
        self.info: dict[str, dict] = {}  # channel id -> {"guild_id", "name"}
        self.issues: dict[int, dict] = {}  # open issues this bot filed: number -> {"kind", "text"}
        self._fake = 0
        self._empty_warned = False

    # --- state ---------------------------------------------------------------------------

    def _load(self) -> dict:
        try:
            s = json.loads(self.state_path.read_text(encoding="utf-8"))
        except FileNotFoundError:
            s = {}
        except (OSError, ValueError) as e:  # a broken file must not refile every report
            raise SystemExit(f"issue bot: can't read {self.state_path}: {e}")
        for k in ("channels", "messages", "extra", "last_by", "tries"):
            s.setdefault(k, {})
        return s

    def _save(self) -> None:
        if self.dry_run:
            return
        if len(self.state["messages"]) > 5000:  # the oldest message links go first
            keep = sorted(self.state["messages"], key=int)[-4000:]
            self.state["messages"] = {m: self.state["messages"][m] for m in keep}
        tmp = self.state_path.with_suffix(".tmp")
        tmp.write_text(json.dumps(self.state, indent=1), encoding="utf-8")
        for attempt in range(20):  # Windows refuses the rename while a reader has the file open
            try:
                tmp.replace(self.state_path)
                return
            except PermissionError:
                if attempt == 19:
                    raise
                time.sleep(0.05)

    # --- HTTP ----------------------------------------------------------------------------

    def _call(self, base: str, headers: dict, method: str, path: str, body=None):
        req = urllib.request.Request(base + path, method=method, headers={
            **headers, "Content-Type": "application/json", "User-Agent": "DiscordBot (https://zamboni.gg/rinkside, 1)"},
            data=json.dumps(body).encode() if body is not None else None)
        try:
            with _open(req, timeout=15) as r:
                return json.loads(r.read() or b"null")
        except urllib.error.HTTPError as e:
            raw = e.read()
            e.close()
            if e.code == 429 or (e.code == 403 and e.headers.get("X-RateLimit-Remaining") == "0"):
                try:
                    wait = float(json.loads(raw).get("retry_after"))
                except (ValueError, TypeError, AttributeError):
                    wait = float(e.headers.get("Retry-After") or 60)
                raise RateLimited(wait)
            raise RuntimeError(f"{method} {path}: HTTP {e.code} {raw[:300]!r}")

    def _discord(self, method: str, path: str, body=None):
        return self._call(self.discord_api, {"Authorization": f"Bot {self.token}"}, method, path, body)

    def _github(self, method: str, path: str, body=None):
        return self._call(self.github_api, {"Authorization": f"Bearer {self.gh_token}",
                                            "Accept": "application/vnd.github+json",
                                            "X-GitHub-Api-Version": "2022-11-28"}, method, path, body)

    # --- GitHub --------------------------------------------------------------------------

    def refresh_issues(self) -> None:
        """The open issues this bot filed, with their words (title, body and what was added)."""
        issues: dict[int, dict] = {}
        for page in range(1, 11):
            batch = self._github("GET", f"/repos/{self.repo}/issues?labels={ISSUE_TAG}&state=open"
                                        f"&per_page=100&page={page}") or []
            for it in batch:
                if "pull_request" in it:
                    continue
                labels = {(lb.get("name") if isinstance(lb, dict) else lb) for lb in it.get("labels") or []}
                kind = next((k for k, lb in ISSUE_LABELS.items() if lb in labels), None)
                if not kind:
                    continue
                # Only the report: not the reporter details or the bot's footer.
                body = (it.get("body") or "").split("\n---\n")[0].split("\n\n**Reporter**\n")[0]
                title = it.get("title") or ""
                text = f"{'' if title.rstrip('.') in body else title}\n{body}"
                issues[it["number"]] = {"kind": kind, "text": text, "title": title,
                                        "extra": self.state["extra"].get(str(it["number"]), "")}
            if len(batch) < 100:
                break
        self.issues = issues

    def scores(self, kind: str, words: list[str]) -> dict[int, tuple[float, list[str]]]:
        """How well the words match each open issue of this kind: number -> (score, shared words)."""
        # Each issue twice: its first report alone, and with what comments added (more words,
        # but they dilute it); the better score counts.
        base = {n: report_words(i["text"]) for n, i in self.issues.items() if i["kind"] == kind}
        full = {n: _features(w + report_words(self.issues[n].get("extra", ""))) for n, w in base.items()}
        base = {n: _features(w) for n, w in base.items()}
        mine = _features(words)
        df: dict[str, int] = {}
        for feats in list(full.values()) + [mine]:
            for f in feats:
                df[f] = df.get(f, 0) + 1
        n_docs = len(full) + 1
        return {num: (max(similarity(mine, base[num], df, n_docs), similarity(mine, f, df, n_docs)),
                      sorted({w for w in words if w in f})) for num, f in full.items()}

    def best_match(self, kind: str, words: list[str]) -> tuple[int | None, float, list[str]]:
        """(the open issue of this kind that the words match best, its score, the words shared)."""
        s = self.scores(kind, words)
        if not s:
            return None, 0.0, []
        best = max(s, key=lambda n: s[n][0])
        return best, s[best][0], s[best][1]

    def _ensure_label(self) -> None:
        if self.dry_run:
            return
        try:
            self._github("POST", f"/repos/{self.repo}/labels",
                         {"name": ISSUE_TAG, "color": "5865f2", "description": "Filed from the Discord report channels"})
        except RuntimeError as e:
            if "HTTP 422" not in str(e):  # 422: it's there already
                log.warning("issue bot: label: %s", e)

    def _file(self, kind: str, title: str, body: str, text: str) -> int:
        if self.dry_run:
            self._fake -= 1
            log.info("issue bot (dry run): new %s issue %r", kind, title)
            num = self._fake
        else:
            num = self._github("POST", f"/repos/{self.repo}/issues",
                               {"title": title, "body": body, "labels": [ISSUE_LABELS[kind], ISSUE_TAG]})["number"]
            log.info("issue bot: filed #%d (%s): %s", num, kind, title)
        # As refresh_issues reads it back: the title only when the text doesn't start with it.
        self.issues[num] = {"kind": kind, "text": ("" if title.rstrip(".") in text else title) + "\n" + text,
                            "title": title, "extra": ""}
        return num

    def _comment(self, num: int, body: str, words: list[str]) -> None:
        if self.dry_run:
            log.info("issue bot (dry run): comment on %d", num)
        else:
            self._github("POST", f"/repos/{self.repo}/issues/{num}/comments", {"body": body})
            log.info("issue bot: added to #%d", num)
        extra = (self.state["extra"].get(str(num), "") + " " + " ".join(words)).strip()
        self.state["extra"][str(num)] = extra[-4000:]
        if num in self.issues:
            self.issues[num]["extra"] = extra

    # --- Discord -------------------------------------------------------------------------

    def _channel(self, cid: str) -> dict:
        if cid not in self.info:
            c = self._discord("GET", f"/channels/{cid}") or {}
            self.info[cid] = {"guild_id": str(c.get("guild_id") or "@me"), "name": c.get("name") or cid}
        return self.info[cid]

    def _new_messages(self, cid: str) -> list[dict]:
        """The channel's messages since the last one read, oldest first."""
        last = self.state["channels"].get(cid, {}).get("last")
        if last is None:  # first start: from now (or `backfill` back), not the whole history
            newest = self._discord("GET", f"/channels/{cid}/messages?limit={max(1, min(self.backfill, 100))}") or []
            newest.sort(key=lambda m: int(m["id"]))
            if not newest:
                self.state["channels"][cid] = {"last": "0"}
                self._save()
                return []
            if not self.backfill:
                self.state["channels"][cid] = {"last": newest[-1]["id"]}
                self._save()
                return []
            return newest
        out: list[dict] = []
        while True:
            batch = self._discord("GET", f"/channels/{cid}/messages?after={last}&limit=100") or []
            batch.sort(key=lambda m: int(m["id"]))
            out += batch
            if len(batch) < 100 or len(out) >= 500:  # the rest next round
                return out
            last = batch[-1]["id"]

    def _details(self, author: dict, ts: float) -> str:
        """The reporter's RinkSide details, for finding their logs."""
        when = time.strftime("%Y-%m-%d %H:%M UTC", time.gmtime(ts))
        try:
            r = self.whois(str(author.get("id") or "")) if self.whois else None
        except Exception as e:
            log.warning("issue bot: reporter lookup: %s", e)
            r = None
        lines = [f"- Discord: {_gh_safe(author.get('username') or '?')} (id {author.get('id')}), posted {when}"]
        if not r:
            lines.append("- RinkSide user: unknown (Discord not linked to a RinkSide account; ask them for their username)")
            return "\n".join(lines)
        name = r["username"]
        shown = f"[{_gh_safe(name)}]({self.site}/player/{urllib.parse.quote(name, safe='')})" if self.site else _gh_safe(name)
        lines.append(f"- RinkSide user: **{shown}**")
        if r.get("version") or r.get("platform"):
            seen = (f", ticket until {time.strftime('%Y-%m-%d %H:%M UTC', time.gmtime(r['ticket_expires']))}"
                    if r.get("ticket_expires") else "")
            lines.append(f"- Last game: {_release(r.get('version'), r.get('platform'))}{seen}")
        if r.get("logs"):
            lines.append("- Their uploaded logs (match server `reports/`): " + ", ".join(f"`{x}`" for x in r["logs"]))
        else:
            lines.append("- No uploaded log: ask them for Report a problem in the launcher")
        lines.append(f"- Server logs: `journalctl -u nhl-match --since \"{time.strftime('%Y-%m-%d %H:%M', time.gmtime(ts - 3600))}\" "
                     f"| grep -i '{name}'` (UTC)")
        return "\n".join(lines)

    @staticmethod
    def _plain(m: dict) -> str:
        """The message's text with user mentions as @names."""
        names = {str(u.get("id")): (u.get("global_name") or u.get("username") or "someone") for u in m.get("mentions") or []}
        return re.sub(r"<@!?(\d+)>", lambda x: "@" + names.get(x.group(1), "someone"), m.get("content") or "").strip()

    @staticmethod
    def _title(text: str, kind: str) -> str:
        line = next((ln for ln in text.splitlines() if len(report_words(ln)) >= 2), text)
        line = re.sub(r"[*_`~>|#]+", "", re.sub(r"https?://\S+", "", line))
        line = re.sub(r"\s+", " ", line).strip(" -:.") or ("Bug report" if kind == "bug" else "Suggestion")
        if len(line) > 80:
            line = line[:80].rsplit(" ", 1)[0] + "..."
        return line[0].upper() + line[1:]

    def handle(self, cid: str, m: dict) -> None:
        """One message: a new issue, a comment on one, or nothing. Raises when GitHub fails."""
        chan_kind = self.channels[cid]
        kind = guess_kind(self._plain(m)) if chan_kind == "mixed" else chan_kind
        mid, author = str(m["id"]), m.get("author") or {}
        if author.get("bot") or m.get("webhook_id") or m.get("type", 0) not in (0, 19):
            return
        text = self._plain(m)
        files = [a.get("url") for a in m.get("attachments") or [] if a.get("url")]
        if not text and not files:
            if not self._empty_warned:
                log.warning("issue bot: a message came without text: turn on the Message Content intent "
                            "(Discord developer portal, Bot) or the bot reads nothing")
                self._empty_warned = True
            return
        words = report_words(text)
        info = self._channel(cid)
        who = author.get("global_name") or author.get("username") or "someone"
        link = f"https://discord.com/channels/{info['guild_id']}/{cid}/{mid}"
        ts = ((int(mid) >> 22) + DISCORD_EPOCH_MS) / 1000
        pics = "".join(f"\n- {u}" for u in files)
        pics = f"\n\n**Attachments** (Discord's links expire after a day or so):{pics}" if pics else ""

        target, why, ai_title = None, "", ""
        ref = str((m.get("message_reference") or {}).get("message_id") or "")
        if ref and ref in self.state["messages"]:
            if len(words) < REPLY_WORDS and not files:
                return  # "same", "+1"
            target, why = self.state["messages"][ref], "a reply to the report"
        last = self.state["last_by"].get(f"{cid}:{author.get('id')}")
        if (target is None and last and 0 <= ts - last["ts"] <= FOLLOW_UP_S and last["issue"] in self.issues
                and (words or files)):
            # A long message unlike their last report is a report of its own.
            last_kind = self.issues[last["issue"]]["kind"]
            new_topic = len(words) >= 12 and self.scores(last_kind, words).get(last["issue"], (0.0,))[0] < 0.1
            if not new_topic:
                target, why = last["issue"], "the reporter's follow-up"
        if target is None:
            if len(words) < REPORT_WORDS and not (files and len(words) >= 2):
                return  # chatter
            ranked = sorted(self.scores(kind, words).items(), key=lambda x: -x[1][0])
            verdict = None
            if self.ai:
                pool = ranked
                if chan_kind == "mixed":  # both kinds' issues, the best word matches first
                    pool = sorted(ranked + list(self.scores("suggestion" if kind == "bug" else "bug", words).items()),
                                  key=lambda x: -x[1][0])
                cands = [(n, (f"[{self.issues[n]['kind']}] " if chan_kind == "mixed" else "") +
                          re.sub(r"\s+", " ", self.issues[n]["text"]).strip()[:AI_SNIPPET])
                         for n, _ in pool[:AI_CANDIDATES]]
                verdict = self.ai.judge(chan_kind, info["name"], text, cands, len(files))
            if verdict is not None:
                if not verdict["report"]:
                    return  # chatter, by the model's judgement
                if chan_kind == "mixed" and verdict["kind"]:
                    kind = verdict["kind"]
                if verdict["match"] is not None:
                    target = verdict["match"]
                    why = f"the same {self.issues.get(target, {}).get('kind', kind)} ({self.ai.model})"
                ai_title = verdict["title"]
            elif ranked:
                num, (score, shared) = ranked[0]
                log.info("issue bot: message %s: best word match #%s, score %.2f, shared %s", mid, num, score, shared)
                if score >= MATCH_SCORE and len(shared) >= MATCH_SHARED:
                    target, why = num, f"a similar report (score {score:.2f}; shared words: {', '.join(shared[:8])})"

        if target is not None:
            self._comment(target, f"**{_gh_safe(who)}** on Discord in #{info['name']} ([message]({link})), "
                                  f"{why}:\n\n{_quote(_gh_safe(text))}{pics}\n\n{self._details(author, ts)}", words)
        else:
            body = (f"{_quote(_gh_safe(text))}{pics}\n\n**Reporter**\n{self._details(author, ts)}\n\n---\nReported by **{_gh_safe(who)}** in "
                    f"#{info['name']} on Discord ([message]({link})). Filed by the RinkSide bot; later "
                    f"reports of the same thing are added as comments.\n<!-- discord-message: {mid} -->")
            target = self._file(kind, ai_title or self._title(text, kind), body, text)
        self.state["messages"][mid] = target
        self.state["last_by"][f"{cid}:{author.get('id')}"] = {"ts": ts, "issue": target}

    def poll_once(self) -> None:
        refreshed = False
        for cid in self.channels:
            msgs = self._new_messages(cid)
            for m in msgs:
                mid = str(m["id"])
                if not refreshed:
                    self.refresh_issues()
                    refreshed = True
                try:
                    self.handle(cid, m)
                    self.state["tries"].pop(mid, None)
                except RateLimited:
                    raise
                except Exception as e:
                    tries = self.state["tries"][mid] = self.state["tries"].get(mid, 0) + 1
                    log.error("issue bot: message %s (try %d): %s", mid, tries, e)
                    if tries < TRY_LIMIT:
                        self._save()
                        break  # this channel waits for the next round, in order
                    self.state["tries"].pop(mid, None)
                self.state["channels"][cid] = {"last": mid}
                self._save()

    def run(self) -> None:
        log.info("issue bot: reading %s into %s%s", ", ".join(f"{k} {c}" for c, k in self.channels.items()),
                 self.repo, (" (dry run)" if self.dry_run else "") +
                 (f", judged by {self.ai.model} (at most {self.ai.daily} calls a day)" if self.ai else ", word similarity"))
        self._ensure_label()
        while True:
            wait = self.interval
            try:
                self.poll_once()
            except RateLimited as e:
                wait = max(wait, e.wait)
                log.warning("issue bot: %s", e)
            except Exception as e:
                log.error("issue bot: %s", e)
            time.sleep(wait)


def parse_issue_channels(spec: str) -> dict[str, str]:
    """"bug=<id>,suggestion=<id>" (or mixed=<id>: one channel for both) -> {id: kind}."""
    out = {}
    for part in filter(None, (p.strip() for p in spec.split(","))):
        kind, _, cid = part.partition("=")
        kind = kind.strip().lower().rstrip("s")
        kind = "mixed" if kind in ("mixed", "both") else kind
        if (kind not in ISSUE_LABELS and kind != "mixed") or not cid.strip().isdigit():
            raise SystemExit(f"--issue-channels: {part!r} isn't bug=, suggestion= or mixed=<channel id>")
        out[cid.strip()] = kind
    return out


def make_handler(bot: DiscordBot):
    class Handler(BaseHTTPRequestHandler):
        server_version = "rinkside-bot/1"
        timeout = 15  # a body announced and never sent must not hold a thread for good

        def log_message(self, fmt, *args):
            log.debug("%s " + fmt, self.address_string(), *args)

        def _send(self, status: int, body: dict) -> None:
            raw = json.dumps(body).encode()
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)

        def do_POST(self):
            if self.path.split("?", 1)[0].rstrip("/") != "/api/discord/interactions":
                return self._send(404, {"error": "not found"})
            try:
                n = int(self.headers.get("Content-Length") or 0)
            except ValueError:
                n = -1
            if n < 0:
                return self._send(400, {"error": "bad length"})
            if n > 64 * 1024:
                return self._send(413, {"error": "too large"})
            raw = self.rfile.read(n)
            self._send(*bot.handle(self.headers.get("X-Signature-Ed25519", ""),
                                   self.headers.get("X-Signature-Timestamp", ""), raw))

        def do_GET(self):
            self._send(404, {"error": "not found"})

    return Handler


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--match-server", default="http://127.0.0.1:8470", help="the match server's address")
    ap.add_argument("--db", help="the match server's database (read-only: Discord links for /stats)")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=8475)
    ap.add_argument("--public-url", help="the website's address, for links in the embeds")
    ap.add_argument("--discord-client-id", help="the Discord application's id")
    ap.add_argument("--discord-bot-token-file", help="the application's bot token (registers the commands)")
    ap.add_argument("--discord-public-key", help="the application's public key (else learned with the token)")
    ap.add_argument("--issue-channels", help="report channels to file as GitHub issues: bug=<id>,suggestion=<id>; "
                                             "mixed=<id> for one channel with both")
    ap.add_argument("--github-repo", default="rinkside15/Rinkside", help="where the issues go (owner/name)")
    ap.add_argument("--github-token-file", help="a GitHub token with Issues: read and write on --github-repo")
    ap.add_argument("--issue-state", default="issuebot.json", help="the issue bot's state file (written)")
    ap.add_argument("--issue-interval", type=float, default=60, help="seconds between reads of the channels")
    ap.add_argument("--issue-backfill", type=int, default=0,
                    help="on first start, also file this many (max 100) of each channel's latest messages")
    ap.add_argument("--issue-dry-run", action="store_true", help="log what would be filed; change nothing")
    ap.add_argument("--issues-only", action="store_true",
                    help="only the issue bot: no slash commands, no HTTP port (service nhl-issues, beside rinkside-bot)")
    ap.add_argument("--openai-key-file", help="an OpenAI API key: a model judges reports and matches (else word similarity)")
    ap.add_argument("--openai-model", default="gpt-5.4-nano")
    ap.add_argument("--openai-daily", type=int, default=200, help="most OpenAI calls a day (then word similarity)")
    ap.add_argument("--openai-api", help=argparse.SUPPRESS)
    ap.add_argument("--discord-api", help=argparse.SUPPRESS)  # stand-ins for the rig
    ap.add_argument("--github-api", help=argparse.SUPPRESS)
    args = ap.parse_args()
    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(message)s")
    token = None
    if args.discord_bot_token_file:
        try:
            token = pathlib.Path(args.discord_bot_token_file).read_text().strip() or None
        except OSError as e:
            log.error("discord bot: can't read the bot token: %s", e)
    bot = DiscordBot(RemoteBotData(args.match_server, args.db), args.discord_client_id, token, args.public_url,
                     args.discord_public_key)
    if args.issues_only:
        pass
    elif bot.enabled:
        threading.Thread(target=bot.setup, daemon=True, name="discord-bot-setup").start()
    else:
        log.warning("discord bot: off (needs --discord-client-id and --discord-bot-token-file)")
    if args.issue_channels:
        gh_token = None
        if args.github_token_file:
            try:
                gh_token = pathlib.Path(args.github_token_file).read_text().strip() or None
            except OSError as e:
                log.error("issue bot: can't read the GitHub token: %s", e)
        if not token or not (gh_token or args.issue_dry_run):
            log.error("issue bot: off (needs --discord-bot-token-file and --github-token-file)")
            if args.issues_only:
                raise SystemExit(1)
        else:
            ai_key = None
            if args.openai_key_file:
                try:
                    ai_key = pathlib.Path(args.openai_key_file).read_text().strip() or None
                except OSError as e:
                    log.error("issue bot: can't read the OpenAI key (word similarity instead): %s", e)
            issues = IssueBot(token, parse_issue_channels(args.issue_channels), args.github_repo, gh_token,
                              args.issue_state, args.issue_interval, args.issue_backfill, args.issue_dry_run,
                              args.discord_api, args.github_api, ai_key, args.openai_model, args.openai_daily,
                              args.openai_api, bot.data.reporter, args.public_url)
            if args.issues_only:
                issues.run()  # never returns
            threading.Thread(target=issues.run, daemon=True, name="issue-bot").start()
    elif args.issues_only:
        raise SystemExit("--issues-only needs --issue-channels")
    http =ThreadingHTTPServer((args.host, args.port), make_handler(bot))
    log.info("discord bot: answering on %s:%d (match server %s)", args.host, args.port, args.match_server)
    http.serve_forever()


if __name__ == "__main__":
    main()
