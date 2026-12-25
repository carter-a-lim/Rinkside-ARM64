"""End-to-end check of the What's New page's patch notes (blazeserver/src/state/patch_notes.rs).

    python tools/e2e/patch_notes_check.py [--exe <rinkside-blaze>]

Starts one Blaze server per case on free loopback ports, each reading its release from a local
stand-in for GitHub, asks each for the popup as the game does, and writes the answers to
out/patch-notes/popups.txt. Needs `cargo build --release -p rinkside-blaze` in online/rust.
"""
import argparse
import concurrent.futures
import http.server
import json
import pathlib
import socket
import struct
import subprocess
import sys
import textwrap
import threading
import time

REPO = pathlib.Path(__file__).resolve().parents[2]
OUT = REPO / "out" / "patch-notes"
WELCOME = "Welcome! Ranked Quick Match pairs you with players who have the same rosters."
MAX_BYTES = 650  # MessagePart.DATA: 0x28B with its NUL
MAX_LINES = 12  # the page clips the rest
LONG = "".join(f"- **Change {i}**: something players notice (#{i}). A second sentence with the details of it.\n" for i in range(1, 21))

# name: (release body, what the popup must say after WELCOME; None: checked in main)
CASES = {
    "short": ("**Restart your launcher to update.**\n\n- The [goal camera](https://example.com) is slower (#12, #13).\n"
              "  - Only in `EASHL` (club games).\n", "\nNew in 9.9.9:\n- The goal camera is slower.\n- Only in EASHL (club games)."),
    "crlf": ("## New\r\n\r\n* One\r\n* Two [x] (y\r\n", "\nNew in 9.9.9:\n- One\n- Two [x] (y"),
    "long": (LONG, None),
    "accents": ("- " + "é" * 400 + "\n", ""),
    "placeholder": ("Launchers update to 9.9.9 automatically on their next start.", ""),
    "no-body": (None, ""),
    "github-down": ("", ""),
}


class GitHub(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        name = self.path.strip("/")
        data = json.dumps({"tag_name": "v9.9.9", "body": CASES[name][0]}).encode()
        self.send_response(503 if name == "github-down" else 200)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def log_message(self, *_):
        pass


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def popup(port):
    """Signs in and asks for the popup (OsdkDynamicMessaging.getMessages): its text, b"" when none."""
    # xboxLogin {XUID: 1}: the tag's four letters in 24 bits, wire type 0, the varint.
    tag = 0
    for c in "XUID":
        tag = tag << 6 | (ord(c) - 32) & 63
    login = tag.to_bytes(3, "big") + b"\0\1"
    got = b""
    with socket.create_connection(("127.0.0.1", port), 5) as s:
        s.settimeout(1)
        s.sendall(struct.pack(">6H", len(login), 1, 170, 0, 0, 1) + login)
        got += s.recv(65536)
        s.sendall(struct.pack(">6H", 0, 2250, 1, 0, 0, 2))
        try:
            while b"Welcome! " not in got or b"\0" not in got[got.index(b"Welcome! "):]:
                chunk = s.recv(65536)
                if not chunk:
                    return b""
                got += chunk
        except TimeoutError:
            return b""
    text = got[got.index(b"Welcome! "):]
    return text[:text.index(b"\0")]


def run(exe, github, name):
    folder = OUT / name
    folder.mkdir(parents=True, exist_ok=True)
    core = free_port()
    (folder / "zamboni-config.yml").write_text("\n".join([
        "CoreServerIp: 127.0.0.1", "ListenIp: 127.0.0.1", f"CoreServerPort: {core}", f"ApiServerPort: '{free_port()}'",
        f"CoreServerZProtocolPort: {free_port()}", "HostRedirectorInstance: false", "DatabaseConnectionString: ''",
        "LogLevel: Info", "ResultQueuePath: ''", f"NewsText: {WELCOME}",
        f"PatchNotesUrl: http://127.0.0.1:{github}/{name}"]) + "\n")
    with open(folder / "blaze.log", "wb") as log:
        server = subprocess.Popen([str(exe)], cwd=folder, stdin=subprocess.DEVNULL, stdout=log, stderr=log)
        try:
            end, text, asked = time.time() + 15, b"", False
            while time.time() < end:
                try:
                    text = popup(core)
                except OSError:
                    time.sleep(0.2)
                    continue
                # The notes arrive just after the start; the cases without any get the same 3 s.
                if not asked:
                    asked, end = True, time.time() + 3
                if len(text) > len(WELCOME):
                    break
                time.sleep(0.2)
            return text
        finally:
            server.kill()
            server.wait()


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--exe", type=pathlib.Path, default=REPO / "online/rust/target/release/rinkside-blaze.exe")
    exe = p.parse_args().exe.resolve()
    github = http.server.ThreadingHTTPServer(("127.0.0.1", 0), GitHub)
    threading.Thread(target=github.serve_forever, daemon=True).start()
    with concurrent.futures.ThreadPoolExecutor(len(CASES)) as pool:
        texts = dict(zip(CASES, pool.map(lambda n: run(exe, github.server_port, n), CASES)))
    failed, report = 0, []
    for name, raw in texts.items():
        text, want = raw.decode("utf-8", "replace"), CASES[name][1]
        if want is None:
            lines = text.split("\n")
            shown = sum(x.startswith("- ") for x in lines)
            ok = "- Change 1: something players notice" in lines and lines[-1] == f"+ {20 - shown} more" and shown > 5
        else:
            ok = text == WELCOME + want
        ok = ok and len(raw) <= MAX_BYTES and sum(len(textwrap.wrap(x, 57)) for x in text.split("\n")) <= MAX_LINES
        failed += not ok
        report.append(f"{'PASS' if ok else 'FAIL'} {name} ({len(raw)} bytes)\n{text}\n")
    (OUT / "popups.txt").write_text("\n".join(report), encoding="utf-8")
    print("\n".join(report))
    return failed


if __name__ == "__main__":
    sys.exit(main())
