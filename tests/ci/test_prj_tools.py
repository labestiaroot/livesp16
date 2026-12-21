#!/usr/bin/env python3
"""Executable unit and CLI tests for tools/prj-dump/{sp16prj,prj-dump,prj-synth}.py."""

from __future__ import annotations

import base64
import importlib.util
import io
import json
import pathlib
import struct
import subprocess
import sys
import tempfile
import unittest
import wave
import zlib
from contextlib import redirect_stdout
from unittest import mock

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
PRJ_DIR = REPO_ROOT / "tools" / "prj-dump"
SP16PRJ_PY = PRJ_DIR / "sp16prj.py"
PRJ_DUMP_PY = PRJ_DIR / "prj-dump.py"
PRJ_SYNTH_PY = PRJ_DIR / "prj-synth.py"


def _load_module(name: str, path: pathlib.Path):
    spec = importlib.util.spec_from_file_location(name, path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"Could not load spec for {path}")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


class TestSp16Prj(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.P = _load_module("sp16prj_mod", SP16PRJ_PY)

    def test_values_from_json_to_json_and_node_ops(self) -> None:
        P = self.P
        self.assertEqual(P.I(5), P.V("int", 5))
        self.assertIn("V(int, 5)", repr(P.I(5)))
        self.assertNotEqual(P.I(5), 5)

        samples = [
            ({"int": 7}, P.I(7)),
            ({"int64": 10**12}, P.L(10**12)),
            ({"double": 2.5}, P.D(2.5)),
            ({"bool": True}, P.B(True)),
            ({"string": "abc"}, P.S("abc")),
            ({"binary": base64.b64encode(b"\x01\x02").decode()}, P.BIN(b"\x01\x02")),
            ({"array": [1, "x"]}, P.A([P.I(1), P.S("x")])),
            ({"void": None}, P.VOID),
            ({"undefined": None}, P.V("undefined")),
            (True, P.B(True)),
            (42, P.I(42)),
            (1.25, P.D(1.25)),
            ("hi", P.S("hi")),
            ([False, None], P.A([P.B(False), P.VOID])),
            (None, P.VOID),
            (P.I(9), P.I(9)),
        ]
        for raw, expected in samples:
            self.assertEqual(P.from_json(raw), expected)

        with self.assertRaises(ValueError):
            P.from_json({"a": 1, "b": 2})

        n = P.Node("Root")
        n.set("k", 1)
        self.assertEqual(n.get("k"), P.I(1))
        n.set("k", 2)
        self.assertEqual(n.get("k"), P.I(2))
        n.remove("k")
        self.assertIsNone(n.get("k"))
        c = P.Node("Child")
        n.children.append(c)
        self.assertIs(n.child("Child"), c)
        self.assertIsNone(n.child("Missing"))

        js = P.node_json(
            P.Node(
                "N",
                [
                    ("v", P.VOID),
                    ("u", P.V("undefined")),
                    ("b", P.BIN(b"hi")),
                    ("a", P.A([P.I(1)])),
                    ("s", P.S("ok")),
                ],
                [P.Node("Sub")],
            )
        )
        self.assertEqual(js["props"]["b"]["bytes"], 2)
        self.assertEqual(js["props"]["v"], {"void": None})
        self.assertEqual(js["children"][0]["type"], "Sub")

    def test_encode_decode_all_var_kinds_and_container(self) -> None:
        P = self.P
        root = P.Node(
            "Root",
            [
                ("void", P.VOID),
                ("undef", P.V("undefined")),
                ("int", P.I(-123456)),
                ("boolT", P.B(True)),
                ("boolF", P.B(False)),
                ("dbl", P.D(3.5)),
                ("i64", P.L(-(1 << 50))),
                ("str", P.S("café")),
                ("bin", P.BIN(b"\x00\xff\x10")),
                ("arr", P.A([P.I(1), P.S("two"), P.B(True)])),
            ],
            [P.Node("Leaf", [("n", P.I(0))])],
        )
        for v in (0, 1, 256, 70000, 1 << 25, -1, -70000, -(1 << 25)):
            self.assertEqual(P.Reader(P.cint(v)).cint(), v)

        blob = P.container(root)
        self.assertTrue(blob.startswith(P.MAGIC))
        decoded, compressed = P.read_file(blob)
        self.assertTrue(compressed)
        self.assertEqual(P.enc_node(decoded), P.enc_node(root))

        plain = P.wav_dat(0.5, 128.0, 3)
        dat_node, dat_comp = P.read_file(plain)
        self.assertFalse(dat_comp)
        self.assertEqual(dat_node.type, "SampleAdjunctData")
        self.assertEqual(dat_node.get("sampleNum"), P.I(3))

        with self.assertRaises(ValueError):
            P.enc_var(P.V("bogus"))

    def test_reader_hardening_rejects_corrupt_and_oversized_inputs(self) -> None:
        P = self.P
        bad_vars = [
            ("neg_len", P.cint(-1)),
            ("oob_len", P.cint(100) + b"\x01\x00"),
            ("bad_int_len", P.cint(3) + b"\x01\x00\x00"),
            ("bad_bool_true_len", P.cint(2) + b"\x02\x00"),
            ("bad_bool_false_len", P.cint(2) + b"\x03\x00"),
            ("bad_double_len", P.cint(5) + b"\x04\x00\x00\x00\x00"),
            ("bad_int64_len", P.cint(5) + b"\x06\x00\x00\x00\x00"),
            ("bad_undef_len", P.cint(2) + b"\x09\x00"),
            ("array_neg_count", P.cint(1 + len(P.cint(-1))) + b"\x07" + P.cint(-1)),
            ("array_huge_count", P.cint(1 + len(P.cint(99))) + b"\x07" + P.cint(99)),
            ("array_trailing", P.cint(3) + b"\x07" + P.cint(0) + b"\xff"),
            ("unknown_marker", P.cint(1) + b"\x7f"),
        ]
        for label, payload in bad_vars:
            with self.subTest(case=label), self.assertRaises(ValueError):
                P.Reader(payload).var()

        # Truncated buffer & invalid compressed int (> 4 bytes) & trailing bytes
        with self.assertRaises(ValueError):
            P.Reader(b"").take(1)
        with self.assertRaises(ValueError):
            P.Reader(b"\x05\x00\x00\x00\x00\x00").cint()
        with self.assertRaises(ValueError):
            P.Reader(b"no_nul").cstr()
        with self.assertRaises(ValueError):
            P.decode_tree(P.enc_node(P.Node("A")) + b"\x00")

        # Node property count / child count bounds and max depth (> 64)
        for bad_node in (
            b"N\x00" + P.cint(-1),
            b"N\x00" + P.cint(100),
            b"N\x00" + P.cint(0) + P.cint(-1),
            b"N\x00" + P.cint(0) + P.cint(100),
        ):
            with self.assertRaises(ValueError):
                P.Reader(bad_node).node()

        deep = P.Node("D0")
        cur = deep
        for i in range(66):
            nxt = P.Node(f"D{i + 1}")
            cur.children.append(nxt)
            cur = nxt
        with self.assertRaises(ValueError) as ctx:
            P.decode_tree(P.enc_node(deep))
        self.assertIn("too deep", str(ctx.exception))

    def test_blobs_pack_unpack_steps_and_sections_validation(self) -> None:
        P = self.P
        self.assertEqual(P.none_index(0), 0)
        self.assertEqual(P.none_index(22), 22)
        self.assertEqual(P.none_index(23), 5)
        self.assertEqual(P.none_index(29), 5)
        self.assertEqual(P.record_index(3, 2), 2 * P.STEPS + 3)

        packed = P.pack_word(-42, 4, vct=2)
        u = P.unpack_word(packed)
        self.assertEqual((u["vct"], u["value"], u["idx"], u["empty"]), (2, -42, 4, False))
        self.assertTrue(P.unpack_word(P.none_word(0))["empty"])

        rec = P.programmed_record(5, 2, typ=11)
        rec[3 + 4] = P.pack_word(123, 4)
        cells = P.decode_steps(P.steps_blob({(5, 2): rec}))
        self.assertEqual(cells[(5, 2)][:3], (2, 5, 11))
        self.assertEqual(P.unpack_word(cells[(5, 2)][3][4])["value"], 123)
        self.assertEqual(cells[(0, 0)][:2], (-127, -126))

        with self.assertRaises(ValueError):
            P.steps_blob({(0, 0): [1, 2, 3]})
        with self.assertRaises(ValueError):
            P.decode_steps(zlib.compress(b"short"))

        sec = zlib.decompress(P.sections_blob({0: [1, 2]}))
        self.assertEqual(struct.unpack_from("<ii", sec, 0), (1, 2))
        self.assertEqual(struct.unpack_from("<ii", sec, 8), (65536, 0))
        for bad_idx in (-1, P.SECTIONS, True, False, "0"):
            with self.assertRaises(ValueError):
                P.sections_blob({bad_idx: (1, 2)})
        for bad_rec in ((1,), (1, 2, 3)):
            with self.assertRaises(ValueError):
                P.sections_blob({0: bad_rec})


class TestPrjSynthAndDump(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.P = _load_module("sp16prj_mod_2", SP16PRJ_PY)
        cls.synth = _load_module("prj_synth_mod", PRJ_SYNTH_PY)
        cls.dump = _load_module("prj_dump_mod", PRJ_DUMP_PY)

    def test_sanitize_filename_blocks_traversal_and_specials(self) -> None:
        self.assertEqual(self.synth.sanitize_filename("MyProject_01"), "MyProject_01")
        self.assertEqual(self.synth.sanitize_filename("kick.wav"), "kick.wav")
        bad_names = [
            "",
            "   ",
            None,
            123,
            ".",
            "..",
            "../../etc/passwd",
            "sub/kick.wav",
            "sub\\kick.wav",
            "kick\x00.wav",
            "/etc/passwd",
            "C:\\Windows\\System32\\cmd.exe",
            "C:relative",
            "foo..bar",
        ]
        for bad in bad_names:
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                self.synth.sanitize_filename(bad, "sample")

    def test_sanitize_sample_path_allows_subpaths_and_blocks_escapes(self) -> None:
        self.assertEqual(self.synth.sanitize_sample_path("kick.wav"), "kick.wav")
        self.assertEqual(self.synth.sanitize_sample_path("Kit/kick.wav"), "Kit/kick.wav")
        self.assertEqual(self.synth.sanitize_sample_path("Bank/Kit/kick_01.wav"), "Bank/Kit/kick_01.wav")
        bad_paths = [
            "",
            "   ",
            None,
            123,
            "\x00",
            "kick\x00.wav",
            "Kit\\kick.wav",
            "/abs/a.wav",
            "Kit/",
            "../../etc/passwd",
            "Kit/../x.wav",
            "Kit/./x.wav",
            "Kit//a.wav",
            "Kit/ /a.wav",
            ".",
            "..",
            "foo..bar",
            "Kit/a..b.wav",
            "C:relative",
            "C:/abs/a.wav",
            "C:\\Windows\\System32\\cmd.exe",
            "Kit/C:a.wav",
        ]
        for bad in bad_paths:
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                self.synth.sanitize_sample_path(bad, "sample filename")

    def test_roundtrip_synth_to_dump_all_modes_and_schemas(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tdir = pathlib.Path(tmp)
            desc = {
                "name": "DemoKit",
                "schema": "observed",
                "version": [3, 1],
                "defaultPatterns": 2,
                "patternNames": "global",
                "omitScenes": [16],
                "project": {"projectBpm": 132.0},
                "scenes": {
                    "1": {
                        "props": {"name": "Intro"},
                        "dropPatterns": [2],
                        "tracks": {"1": {"TrackData": {"volume": 90}, "PlaybackData": {"bLoop": True}}},
                        "patterns": {
                            "1": {
                                "Length": 16,
                                "mutes": [2],
                                "solos": [1],
                                "steps": [
                                    {
                                        "step": 1,
                                        "track": 1,
                                        "locks": {
                                            "0": {"raw": 100},
                                            "1": {"frames": self.P.FRAME_BASE + 123},
                                            "5": {"k127": 64},
                                            "6": {"norm": 0.5},
                                            "9": {"word": self.P.pack_word(77, 10, vct=1)},
                                        },
                                    },
                                    {
                                        "step": 2,
                                        "track": 1,
                                        "trigger": 3,
                                        "value2": 7,
                                    },
                                    {
                                        "step": 3,
                                        "track": 1,
                                        "empty": True,
                                        "locks": {"4": {"raw": 12}},
                                    },
                                ],
                            }
                        },
                        "SendFx": {"effectType": "Reverb"},
                    }
                },
                "arrangement": {"length": 2, "records": {"0": [0, 1]}},
                "extraProps": [{"path": "SceneData0/TrackData0", "name": "extraProp", "value": {"int": 7}}],
                "extraNodes": [{"path": "", "node": {"type": "Mystery", "props": {"a": 1}}}],
                "removeProps": [{"path": "SceneData0/TrackData0/PlaybackData", "name": "bBypass"}],
                "samples": {
                    "kick.wav": {"freq": 60, "ms": 40, "gain": 0.8, "dat": {"bar": 0.25, "bpm": 132.0, "sampleNum": 1}},
                    "Kit/kick.wav": {"freq": 80, "ms": 40, "gain": 0.7, "dat": {"bar": 0.5, "bpm": 132.0, "sampleNum": 2}},
                },
            }
            desc_path = tdir / "desc.json"
            desc_path.write_text(json.dumps(desc), encoding="utf-8")
            out_dir = tdir / "out"

            res = subprocess.run(
                [sys.executable, str(PRJ_SYNTH_PY), str(desc_path), str(out_dir), "--print"],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(res.returncode, 0, msg=res.stderr)
            prj_path = out_dir / self.synth.ROOT_FOLDER / "Projects" / "DemoKit.prj"
            rsm_path = out_dir / self.synth.ROOT_FOLDER / "System" / "data.rsm"
            wav_path = out_dir / self.synth.ROOT_FOLDER / "Samples" / "kick.wav"
            dat_path = out_dir / self.synth.ROOT_FOLDER / "Samples" / "kick.wav.dat"
            sub_wav = out_dir / self.synth.ROOT_FOLDER / "Samples" / "Kit" / "kick.wav"
            sub_dat = out_dir / self.synth.ROOT_FOLDER / "Samples" / "Kit" / "kick.wav.dat"
            self.assertEqual(prj_path.read_bytes(), rsm_path.read_bytes())
            self.assertTrue(dat_path.is_file())
            self.assertTrue(sub_wav.is_file())
            self.assertTrue(sub_dat.is_file())
            with wave.open(str(wav_path), "rb") as w:
                self.assertEqual((w.getnchannels(), w.getsampwidth(), w.getframerate()), (1, 2, 44100))
            with wave.open(str(sub_wav), "rb") as w:
                self.assertEqual((w.getnchannels(), w.getsampwidth(), w.getframerate()), (1, 2, 44100))

            # Deterministic rebuild produces identical bytes
            out_dir2 = tdir / "out2"
            res2 = subprocess.run(
                [sys.executable, str(PRJ_SYNTH_PY), str(desc_path), str(out_dir2)],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(res2.returncode, 0, msg=res2.stderr)
            prj_path2 = out_dir2 / self.synth.ROOT_FOLDER / "Projects" / "DemoKit.prj"
            self.assertEqual(prj_path.read_bytes(), prj_path2.read_bytes())

            # Dump modes: --roundtrip, --json, --names, text + --steps, and .wav.dat
            rt = subprocess.run([sys.executable, str(PRJ_DUMP_PY), str(prj_path), "--roundtrip"], capture_output=True, text=True, check=False)
            self.assertEqual(rt.returncode, 0, msg=rt.stdout + rt.stderr)
            self.assertIn("roundtrip: identical", rt.stdout)

            js_res = subprocess.run([sys.executable, str(PRJ_DUMP_PY), str(prj_path), "--json"], capture_output=True, text=True, check=False)
            self.assertEqual(js_res.returncode, 0, msg=js_res.stderr)
            parsed = json.loads(js_res.stdout)
            self.assertEqual(parsed["props"]["projectBpm"], {"double": 132.0})
            self.assertEqual(parsed["props"]["versionNo"], {"int": 3})

            nm = subprocess.run([sys.executable, str(PRJ_DUMP_PY), str(prj_path), "--names"], capture_output=True, text=True, check=False)
            self.assertEqual(nm.returncode, 0, msg=nm.stderr)
            self.assertIn("ProjectData:", nm.stdout)
            self.assertIn("Mystery: a:int", nm.stdout)

            st = subprocess.run([sys.executable, str(PRJ_DUMP_PY), str(prj_path), "--steps"], capture_output=True, text=True, check=False)
            self.assertEqual(st.returncode, 0, msg=st.stderr)
            self.assertIn("coords=ok", st.stdout)
            self.assertIn("coords=MISMATCH(track 4 step 8)", st.stdout)
            self.assertIn("vct1", st.stdout)
            self.assertIn("idx10", st.stdout)

            dat_dump = subprocess.run([sys.executable, str(PRJ_DUMP_PY), str(dat_path), "--roundtrip"], capture_output=True, text=True, check=False)
            self.assertEqual(dat_dump.returncode, 0, msg=dat_dump.stderr)
            self.assertIn("roundtrip: identical", dat_dump.stdout)

            # Recompressed with zlib level 9 differs from level 1 -> exit 1
            raw_tree = zlib.decompress(prj_path.read_bytes()[8:])
            recomp = tdir / "recomp.prj"
            recomp.write_bytes(self.P.MAGIC + zlib.compress(raw_tree, 9))
            rt_diff = subprocess.run([sys.executable, str(PRJ_DUMP_PY), str(recomp), "--roundtrip"], capture_output=True, text=True, check=False)
            self.assertEqual(rt_diff.returncode, 1)
            self.assertIn("DIFFERS", rt_diff.stdout)

    def test_synth_default_spec_fill_and_errors(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tdir = pathlib.Path(tmp)
            default_prj = tdir / "default.prj"
            res = subprocess.run([sys.executable, str(PRJ_SYNTH_PY), "--default", str(default_prj)], capture_output=True, text=True, check=False)
            self.assertEqual(res.returncode, 0, msg=res.stderr)
            self.assertTrue(default_prj.read_bytes().startswith(self.P.MAGIC))

            # Build spec schema with patternNames="none" and fill
            tree = self.synth.build({"schema": "spec", "patternNames": "none", "defaultPatterns": 1, "fill": {"seed": 2, "cells": 0.2, "locks": 2}}, "SpecFill")
            self.assertIsNotNone(tree.child("SceneData0").child("PatternData"))

            with self.assertRaises(ValueError):
                self.synth.lock_words({"unknown": 1}, 0)
            with self.assertRaises(KeyError):
                self.synth.find(tree, "DoesNotExist")

            # Missing args
            bad_args = subprocess.run([sys.executable, str(PRJ_SYNTH_PY), str(default_prj)], capture_output=True, text=True, check=False)
            self.assertEqual(bad_args.returncode, 2)

            # Traversal rejected via --name and via sample key
            desc_trav = tdir / "trav.json"
            desc_trav.write_text(json.dumps({"samples": {"../../etc/passwd": {"freq": 60, "ms": 20}}}), encoding="utf-8")
            r_trav_name = subprocess.run([sys.executable, str(PRJ_SYNTH_PY), str(desc_trav), str(tdir / "o1"), "--name", "../escape"], capture_output=True, text=True, check=False)
            self.assertNotEqual(r_trav_name.returncode, 0)
            self.assertIn("Invalid project name", r_trav_name.stderr)

            r_trav_samp = subprocess.run([sys.executable, str(PRJ_SYNTH_PY), str(desc_trav), str(tdir / "o2")], capture_output=True, text=True, check=False)
            self.assertNotEqual(r_trav_samp.returncode, 0)
            self.assertIn("Invalid sample filename", r_trav_samp.stderr)

    def test_prj_dump_short_corrupt_steps_and_cli_errors(self) -> None:
        self.assertEqual(self.dump.short(self.P.A([self.P.I(k) for k in range(10)])).count("…"), 1)
        self.assertEqual(self.dump.short(self.P.VOID), "void")
        buf = io.StringIO()
        bad_pat = self.P.Node("PatternData0", [("Steps", self.P.BIN(b"not-zlib"))])
        with redirect_stdout(buf):
            self.dump.steps(bad_pat)
        self.assertIn("Steps unreadable", buf.getvalue())

        with tempfile.TemporaryDirectory() as tmp:
            tdir = pathlib.Path(tmp)
            missing = tdir / "missing.prj"
            bad_zlib = tdir / "badzlib.prj"
            bad_zlib.write_bytes(self.P.MAGIC + b"garbage")
            bad_tree = tdir / "badtree.prj"
            bad_tree.write_bytes(self.P.MAGIC + zlib.compress(b"Root\x00" + self.P.cint(-5)))
            for target in (missing, bad_zlib, bad_tree):
                with self.subTest(target=target.name):
                    res = subprocess.run([sys.executable, str(PRJ_DUMP_PY), str(target)], capture_output=True, text=True, check=False)
                    self.assertEqual(res.returncode, 1)
                    self.assertIn("prj-dump: error:", res.stderr)

    def test_prj_synth_is_relative_to_guard_blocks_escape(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tdir = pathlib.Path(tmp)
            desc = tdir / "d.json"
            desc.write_text(json.dumps({"name": "SafeName"}), encoding="utf-8")
            with (
                mock.patch.object(sys, "argv", ["prj-synth.py", str(desc), str(tdir / "out")]),
                mock.patch.object(pathlib.Path, "is_relative_to", return_value=False),
                self.assertRaises(ValueError) as ctx,
            ):
                self.synth.main()
            self.assertIn("escapes output root", str(ctx.exception))


if __name__ == "__main__":
    unittest.main()
