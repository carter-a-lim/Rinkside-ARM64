"""tools/content/art_pack.py on a made-up game folder.

    cd tools/content; python -B -m unittest test_art_pack
"""
import gzip
import hashlib
import json
import pathlib
import sys
import tempfile
import unittest
from unittest import mock

import art_pack

FILES = [
    "rendering/jersey/texlib_1_10_0.rx2", "rendering/jersey/texlib_1_10_1.rx2",
    "rendering/jersey/texlib_1_3_0.rx2", "rendering/pant/texlib_1_10.rx2",
    "rendering/sock/texlib_2_3_0.rx2", "rendering/ice/ice.rx2",
    "fe/ion/artassets/teamlogos/logo1.big", "fe/ion/artassets/playerheads/p0_4000/p401.big",
]


def write(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


class ArtPackTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        root = pathlib.Path(self.tmp.name)
        self.game, self.out, self.option = root / "game", root / "out", root / "jerseys"
        for rel in FILES:
            write(self.game / "_compiled" / rel, rel.encode() * 50)
            write(self.game / "_mods" / rel, rel.encode() * 50 + b"edited")
        write(self.option / "rendering/jersey/texlib_1_10_0.rx2", b"2026-27" * 50)

    def tearDown(self):
        self.tmp.cleanup()

    def run_pack(self, *extra):
        argv = ["art_pack.py", "--game", str(self.game), "--out", str(self.out), *extra]
        with mock.patch.object(sys, "argv", argv), mock.patch("builtins.print"):
            art_pack.main()
        return json.loads((self.out / "index.json").read_text())["chunks"]

    def test_chunk_names(self):
        self.assertEqual(art_pack.chunk_of("rendering/jersey/texlib_1_10_0.rx2"), "3d-jersey-010")
        self.assertEqual(art_pack.chunk_of("rendering/pant/texlib_1_10.rx2"), "3d-pant-010")
        # The names the served packs hold for socks and the 2026-27 name masks.
        self.assertEqual(art_pack.chunk_of("rendering/sock/sock_1_10_0_cm.rx2"), "3d-sock-010")
        self.assertEqual(art_pack.chunk_of("rendering/jersey/name_1_10_2_cm.rx2"), "3d-jersey-010")
        self.assertEqual(art_pack.chunk_of("rendering/icesurface/centerlogo_3_cm.rx2"), "3d-icesurface")
        self.assertEqual(art_pack.chunk_of("rendering/ice/ice.rx2"), "3d-ice")
        self.assertEqual(art_pack.chunk_of("rendering/jersey/other.rx2"), "3d-jersey")
        self.assertEqual(art_pack.chunk_of("fe/ion/artassets/playerheads/p0_4000/p401.big"), "playerheads-001")

    def test_textures_split_by_team_with_gz_copies(self):
        chunks = {c["name"]: c for c in self.run_pack()}
        self.assertEqual(sorted(chunks), ["3d-ice", "3d-jersey-003", "3d-jersey-010", "3d-pant-010",
                                          "3d-sock-003", "playerheads-001", "teamlogos"])
        self.assertEqual(chunks["3d-jersey-010"]["files"], 2)
        for c in chunks.values():
            data = (self.out / c["file"]).read_bytes()
            self.assertEqual(hashlib.sha256(data).hexdigest(), c["sha256"])
            self.assertEqual(gzip.decompress((self.out / (c["file"] + ".gz")).read_bytes()), data)

    def test_english_bank_is_built_before_scanning_and_packed_once(self):
        index = "audio/speech/pbp_eng_samples.sbr"
        bank = "audio/speech/pbp_women.sbs"
        write(self.game / "_compiled" / index, b"English sample index")
        target = self.game / "_mods" / bank

        def generate(game, **kwargs):
            self.assertEqual(game, self.game)
            write(target, b"generated recording")

        with mock.patch("womens_commentary.build", side_effect=generate) as build:
            chunks = self.run_pack()
            build.assert_called_once()
        [speech] = [c for c in chunks if c["name"] == "audio-speech"]
        data = (self.out / speech["file"]).read_bytes()
        header = json.loads(data[12:12 + int.from_bytes(data[8:12], "little")])
        [entry] = header["files"]
        self.assertEqual((entry["path"], entry["source"]), (bank, index))
        self.assertEqual(entry["target_sha256"], hashlib.sha256(target.read_bytes()).hexdigest())

    def test_failed_generation_keeps_previous_release(self):
        self.run_pack()
        before = {p.name: p.read_bytes() for p in self.out.iterdir()}
        write(self.game / "_compiled/audio/speech/pbp_eng_samples.sbs", b"partial inputs")
        with self.assertRaises(SystemExit):
            self.run_pack()
        self.assertEqual({p.name: p.read_bytes() for p in self.out.iterdir()}, before)

    def test_publisher_requires_english_inputs(self):
        with self.assertRaises(SystemExit):
            self.run_pack("--require-commentary")
        self.assertFalse((self.out / "index.json").exists())

    def test_option_replaces_the_team_chunk_it_touches(self):
        self.run_pack("--option", f"jerseys2627={self.option}")
        listing = json.loads((self.out / "option-jerseys2627.json").read_text())
        self.assertEqual(listing["replaces"], ["3d-jersey-010"])
        [chunk] = listing["chunks"]
        self.assertEqual((chunk["name"], chunk["files"]), ("jerseys2627-3d-jersey-010", 2))
        self.assertTrue((self.out / (chunk["file"] + ".gz")).is_file())
        # Packed again without the option: its list and chunks are gone.
        self.run_pack()
        self.assertEqual(sorted(p.name for p in self.out.glob("option-*")), [])
        self.assertEqual([p for p in self.out.glob("jerseys2627-*")], [])


if __name__ == "__main__":
    unittest.main()
