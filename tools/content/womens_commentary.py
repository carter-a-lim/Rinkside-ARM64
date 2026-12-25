"""Splice English commentary from a local game. Only cut points ship with the source."""
import argparse
import array
import csv
import hashlib
import math
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import urllib.request
import wave
import zipfile
import zlib

RATE = 44100
BANK = "pbp_women.sbs"
CUTS = Path(__file__).with_suffix(".csv")
# The Windows publisher can build on a clean checkout. Keep the archive
# outside _mods, verify it on every use and extract into a private temp dir.
DECODER_URL = "https://github.com/vgmstream/vgmstream/releases/download/r2168/vgmstream-win64.zip"
DECODER_SHA256 = "692d45070852a35c1fa42726aa3c9de528e44eec925d37d99b1074256b99a229"

# Use the same speaker as the surrounding audio. Choose a comparable
# delivery of "hurt" or "hurry" to preserve the original pitch.
# Values are sample ID, start and end in milliseconds, gain in percent.
SOUNDS = {
    "sh": (2277, 0, 94, 100),  # "shift"
    "her": (16648, 1149, 1302, 83),
    "her_quick": (16648, 1171, 1296, 72),
    "her_mid": (16648, 1640, 1770, 85),
    "her_high": (4060, 1811, 1967, 95),
    "her_end": (16648, 1130, 1305, 80),
    # Save replay analyst, from "shooter" and "hurt".
    "replay_sh": (57005, 205, 320, 84),
    "replay_her": (56931, 3467, 3636, 90),
    "replay_her_end": (56931, 3467, 3690, 92),
}

# In "her own", the r runs into a vowel. Each entry gives two cuts
# (as above), their overlap, and the fade back into the original line.
# The first cut is from "hurt". The second carries the r into a vowel.
HER_OWN = {
    # The stressed "own" in pickup 2273 matches "your own end" in 1048.
    "her_own_end":  ((16648, 1141, 1249, 71), (1048, 2416, 2596, 122), 24, 36),
    # Unstressed endings of "together on" (2904) and "blocker on" (149).
    "her_own":      ((16648, 1134, 1178, 100), (2904, 1291, 1456, 72), 13, 32),
    "her_own_fast": ((16648, 1142, 1186, 100), (2904, 1312, 1418, 66), 13, 36),
    "her_own_low":  ((16648, 1142, 1186, 100), (149, 589, 704, 85), 13, 36),
    "her_own_soft": ((16648, 1142, 1186, 100), (149, 595, 701, 68), 13, 36),
}


def word(data, pos):
    return struct.unpack_from(">I", data, pos)[0]


def string(data, pos):
    return data[pos:data.index(b"\0", pos)].decode("ascii")


def triggers(root):
    # EVT0 gives the actual order of each context's arguments. A save has
    # both a shooter and a goalie. The cut sheet explicitly names the subject.
    events = (root / "context/pbp_eng_contexteventsubscr.bin").read_bytes()
    if events[:8] != b"EVT0X360":
        raise ValueError("Expected the Xbox 360 English context index")
    fields = {}
    for i in range(word(events, 24)):
        pos = word(events, word(events, 32) + 4*i)
        if word(events, pos) == 3:
            fields[word(events, pos+4)] = string(events, pos+20)
    result = {}
    for i in range(word(events, 20)):
        pos = word(events, word(events, 28) + 4*i)
        count = word(events, pos+4)
        name = string(events, pos+48+count*4)
        args = [fields.get(word(events, pos+48+j*4)) for j in range(count)]
        result[name] = word(events, pos+20), args
    return result


def samples(root):
    # The times in the cut sheet apply to this specific retail bank.
    index = (root / "speech/pbp_eng_samples.sbr").read_bytes()
    if zlib.crc32(index) != 0xb38f97f2:
        raise ValueError("Unknown English sample index. Check the cut sheet against this game first.")
    return {word(index, p): word(index, word(index, word(index, p+6)+2))
            for p in range(182, 182 + word(index, 28)*10, 10)}


def windows_decoder(folder):
    cache = Path(__file__).resolve().parents[2] / "out/tools/vgmstream-r2168-win64.zip"
    if not cache.is_file():
        print("Downloading the Windows commentary decoder", flush=True)
        cache.parent.mkdir(parents=True, exist_ok=True)
        with urllib.request.urlopen(DECODER_URL, timeout=60) as response:
            data = response.read(8 * 1024 * 1024)
        if hashlib.sha256(data).hexdigest() != DECODER_SHA256:
            raise ValueError("unexpected vgmstream download checksum")
        with tempfile.NamedTemporaryFile(dir=cache.parent, delete=False) as tmp:
            tmp.write(data)
        Path(tmp.name).replace(cache)
    with cache.open("rb") as archive:
        if hashlib.sha256(archive.read()).hexdigest() != DECODER_SHA256:
            raise ValueError(f"invalid cached decoder, remove {cache} and retry")
        with zipfile.ZipFile(archive) as package:
            package.extractall(folder)
    return folder / "vgmstream-cli.exe"


def find_decoder(decoder, folder):
    if decoder or os.environ.get("RINKSIDE_VGMSTREAM"):
        return decoder or os.environ["RINKSIDE_VGMSTREAM"]
    installed = shutil.which("vgmstream-cli")
    if installed:
        return installed
    if sys.platform == "win32":
        return windows_decoder(folder)
    raise ValueError("install vgmstream-cli with MPEG support or set RINKSIDE_VGMSTREAM to its path")


def decode(bank, offset, decoder, folder):
    source, dest = folder / "clip.sps", folder / "clip.wav"
    bank.seek(offset)
    with source.open("wb") as out:
        while True:
            header = bank.read(4)
            size = int.from_bytes(header[1:], "big")
            if header[:1] not in (b"H", b"D", b"E") or not 4 <= size <= 65536:
                raise ValueError(f"Invalid SPS block at sample offset {offset}")
            out.write(header)
            out.write(bank.read(size-4))
            if header[:1] == b"E":
                break
    dest.unlink(missing_ok=True)
    subprocess.run([decoder, "-o", dest, source], stdout=subprocess.DEVNULL, check=True, timeout=60)
    return read_wav(dest)


def read_wav(path):
    with wave.open(str(path)) as wav:
        if (wav.getnchannels(), wav.getsampwidth(), wav.getframerate()) != (1, 2, RATE):
            raise ValueError(f"{path}: expected mono 16-bit {RATE} Hz PCM")
        n = wav.getnframes()
        pcm = array.array("h", wav.readframes(n))
    if sys.byteorder != "little":
        pcm.byteswap()
    if not 0 < n <= 30 * RATE or len(pcm) != n or max(map(abs, pcm)) < 100:
        raise ValueError(f"{path}: invalid or silent recording")
    return pcm


def frame(ms):
    return round(int(ms) * RATE / 1000)


def crossfade(first, second, smooth=False):
    n = len(first)
    out = array.array("h")
    for i, (a, b) in enumerate(zip(first, second)):
        if smooth:
            weight = (1 - math.cos(math.pi * i / max(1, n-1))) / 2
            out.append(round(a * (1-weight) + b * weight))
        else:
            out.append(round((a * (n-i) + b * i) / n))
    return out


def prepare_sounds(src, offsets, decoder, folder):
    originals = {}

    def cut(donor, start, end, gain):
        if donor not in originals:
            originals[donor] = decode(src, offsets[donor], decoder, folder)
        segment = originals[donor][frame(start):frame(end)]
        return array.array("h", (round(x * gain / 100) for x in segment))

    sounds = {name: cut(*spec) for name, spec in SOUNDS.items()}
    for name, (onset, vowel, overlap_ms, _) in HER_OWN.items():
        first, second = cut(*onset), cut(*vowel)
        overlap = frame(overlap_ms)
        join = crossfade(first[-overlap:], second[:overlap], smooth=True)
        sounds[name] = first[:-overlap] + join + second[overlap:]
    return sounds


def splice(pcm, cuts, sounds):
    # Work backwards to keep every edit relative to the unmodified recording.
    # Only the joins get a short crossfade. Keep the original level elsewhere.
    limit = len(pcm)
    for cut in reversed(cuts.split()):
        sound, start, end = cut.split(":")
        a, b = frame(start), frame(end)
        if not 0 <= a < b <= limit:
            raise ValueError(f"Invalid or overlapping cut {cut}")
        audio = sounds[sound][:]
        linked = sound in HER_OWN
        fade = 10 if sound.endswith("sh") else 16
        left = min(a, frame(18 if linked else fade))
        right = min(len(pcm)-b, frame(HER_OWN[sound][3] if linked else fade))
        audio[:left] = crossfade(pcm[a-left:a], audio[:left], linked)
        if right:
            audio[-right:] = crossfade(audio[-right:], pcm[b:b+right], linked)
        if sound.endswith("her_end"):
            # These cuts run to the end of a sentence. Fade the vowel into
            # the original trailing silence even when only a few frames remain.
            decay = frame(65)
            for i in range(decay):
                audio[-1-i] = round(audio[-1-i] * i / decay)
        pcm[a-left:b+right] = audio
        limit = a-left
    return pcm


def encode(pcm):
    # EA SPS v1, streamed mono PCM16BE. Each D block starts with its sample count.
    n = len(pcm)
    if sys.byteorder == "little":
        pcm.byteswap()
    data = bytearray(struct.pack(">III", 0x4800000c, 0x12000000 | RATE, 0x40000000 | n))
    for i in range(0, n, 4096):
        block = pcm[i:i+4096].tobytes()
        data.extend(struct.pack(">II", 0x44000000 | (len(block)+8), len(block)//2))
        data.extend(block)
    data.extend(b"E\0\0\x04")
    data.extend(bytes(-len(data) % 16))
    return data


def build(game, *, decoder=None, out=None, recordings=None):
    root = game / "_compiled/audio"
    events, offsets = triggers(root), samples(root)
    with CUTS.open(newline="") as file:
        rows = list(csv.DictReader(file))
    if not 0 < len(rows) <= 16384:
        raise ValueError("invalid commentary edit count")
    data = bytearray(struct.pack(">4s4sII", b"SBKS", b"RSW2", 0, len(rows)))
    data.extend(bytes(len(rows)*16))
    seen = set()
    with (root / "speech/pbp_eng_samples.sbs").open("rb") as src, tempfile.TemporaryDirectory() as tmp:
        sounds = {}
        for i, row in enumerate(rows):
            sample = int(row["sample"])
            trigger, fields = events["trigger_" + row["trigger"]]
            key = trigger, offsets[sample]
            if key in seen or fields.count(row["subject"]) != 1:
                raise ValueError(f"Duplicate or ambiguous entry for {sample}")
            seen.add(key)
            arg = fields.index(row["subject"])
            recording = recordings / f"{sample}.wav" if recordings else None
            if recording and recording.is_file():
                pcm = read_wav(recording)
            else:
                if not sounds:
                    decoder = find_decoder(decoder, Path(tmp))
                    sounds = prepare_sounds(src, offsets, decoder, Path(tmp))
                original = decode(src, offsets[sample], decoder, Path(tmp))
                pcm = splice(original, row["cuts"], sounds)
            struct.pack_into(">IIII", data, 16+i*16, *key, arg, len(data))
            data.extend(encode(pcm))
    if len(data) > 256 * 1024 * 1024:
        raise ValueError("Commentary bank exceeds the playback limit")
    struct.pack_into(">I", data, 8, len(data))
    dest = (out or game / "_mods") / "audio/speech" / BANK
    dest.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=dest.parent) as staging:
        temp = Path(staging) / BANK
        temp.write_bytes(data)
        temp.replace(dest)
    print(f"{len(rows)} edited samples, {len(data)} bytes: {dest}")


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--game", type=Path, required=True)
    ap.add_argument("--decoder", help="path to vgmstream-cli with MPEG support")
    ap.add_argument("--out", type=Path, help="overlay root, defaults to <game>/_mods")
    ap.add_argument("--recordings", type=Path, help="optional replacement WAVs named by sample ID")
    build(**vars(ap.parse_args()))
