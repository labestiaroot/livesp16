#!/usr/bin/env python3
"""Executable unit and CLI tests for tools/gen/{gen_app_info,gen_atlas,gen_theme}.py."""

from __future__ import annotations

import copy
import importlib.util
import io
import json
import pathlib
import struct
import subprocess
import sys
import tempfile
import types
import unittest
import zlib
from contextlib import redirect_stdout
from unittest import mock

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
GEN_DIR = REPO_ROOT / "tools" / "gen"
GEN_APP_INFO = GEN_DIR / "gen_app_info.py"
GEN_ATLAS = GEN_DIR / "gen_atlas.py"
GEN_THEME = GEN_DIR / "gen_theme.py"
TOKENS_JSON = REPO_ROOT / "resources" / "design" / "tokens.json"
FONTS_DIR = REPO_ROOT / "resources" / "fonts"
HAS_PIL = importlib.util.find_spec("PIL") is not None


def _load_module(name: str, path: pathlib.Path, stub_pil: bool = False):
    spec = importlib.util.spec_from_file_location(name, path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"Could not load spec for {path}")
    module = importlib.util.module_from_spec(spec)
    if stub_pil and not HAS_PIL:
        fake_image = types.SimpleNamespace(new=None)
        fake_draw = types.SimpleNamespace(Draw=None)
        fake_font = types.SimpleNamespace(truetype=None, FreeTypeFont=object, Layout=types.SimpleNamespace(BASIC=0))
        fake_pil = types.SimpleNamespace(Image=fake_image, ImageDraw=fake_draw, ImageFont=fake_font)
        with mock.patch.dict(sys.modules, {"PIL": fake_pil}):
            spec.loader.exec_module(module)
    else:
        spec.loader.exec_module(module)
    return module


def _png_chunk(kind: bytes, body: bytes) -> bytes:
    crc = zlib.crc32(kind + body) & 0xFFFFFFFF
    return struct.pack(">I4s", len(body), kind) + body + struct.pack(">I", crc)


def _make_png(
    w: int,
    h: int,
    rows: list[bytes],
    *,
    depth: int = 8,
    ctype: int = 6,
    interlace: int = 0,
    filters: list[int] | None = None,
    extra_chunks: list[tuple[bytes, bytes]] | None = None,
    include_iend: bool = True,
) -> bytes:
    sig = b"\x89PNG\r\n\x1a\n"
    ihdr = struct.pack(">IIBBBBB", w, h, depth, ctype, 0, 0, interlace)
    raw = bytearray()
    for y, row in enumerate(rows):
        flt = filters[y] if filters is not None else 0
        raw.append(flt)
        raw.extend(row)
    parts = [sig, _png_chunk(b"IHDR", ihdr)]
    for kind, body in extra_chunks or []:
        parts.append(_png_chunk(kind, body))
    parts.append(_png_chunk(b"IDAT", zlib.compress(bytes(raw))))
    if include_iend:
        parts.append(_png_chunk(b"IEND", b""))
    return b"".join(parts)


def _make_appinfo_desc(
    name: bytes = b"DemoApp",
    version: bytes = b"1.2.3",
    app_id: bytes = b"org.example.demo",
    *,
    magic: bytes = b"AINF",
    fmt: int = 1,
    header: int = 128,
    w: int = 16,
    h: int = 16,
    pf: int = 1,
    pixel_bytes: bytes | None = None,
) -> bytes:
    desc = bytearray(128)
    desc[0:8] = struct.pack("<4sHH", magic, fmt, header)
    desc[8:8 + min(len(name), 48)] = name[:48]
    desc[56:56 + min(len(version), 24)] = version[:24]
    desc[80:80 + min(len(app_id), 40)] = app_id[:40]
    desc[120:128] = struct.pack("<HHI", w, h, pf)
    pixels = pixel_bytes if pixel_bytes is not None else (b"\x01\x02\x03\xff" * (w * h))
    return bytes(desc) + pixels


def _make_note_bytes(owner: bytes, desc: bytes, kind: int = 1) -> bytes:
    namesz = len(owner)
    descsz = len(desc)
    pad_name = owner.ljust((namesz + 3) & ~3, b"\0")
    pad_desc = desc.ljust((descsz + 3) & ~3, b"\0")
    return struct.pack("<III", namesz, descsz, kind) + pad_name + pad_desc


def _make_elf(
    note_bytes: bytes,
    *,
    is64: bool = False,
    endian: int = 1,
    phentsize: int | None = None,
    phnum_prefix: int = 0,
    pt_type: int = 4,
    override_offset: int | None = None,
    override_filesz: int | None = None,
) -> bytes:
    phoff = 64 if is64 else 52
    ent = phentsize if phentsize is not None else (56 if is64 else 32)
    phnum = phnum_prefix + 1
    ident = b"\x7fELF" + bytes([2 if is64 else 1, endian, 1]) + b"\0" * 9
    hdr = bytearray(phoff)
    hdr[0:16] = ident
    if is64:
        struct.pack_into("<Q", hdr, 32, phoff)
        struct.pack_into("<HH", hdr, 54, ent, phnum)
    else:
        struct.pack_into("<I", hdr, 28, phoff)
        struct.pack_into("<HH", hdr, 42, ent, phnum)
    note_off = phoff + ent * phnum
    use_off = note_off if override_offset is None else override_offset
    use_sz = len(note_bytes) if override_filesz is None else override_filesz
    phdrs = bytearray()
    for i in range(phnum):
        ph = bytearray(ent)
        if i == phnum - 1:
            if is64 and ent >= 56:
                struct.pack_into("<IIQQQQQQ", ph, 0, pt_type, 0, use_off, 0, 0, use_sz, use_sz, 4)
            elif not is64 and ent >= 32:
                struct.pack_into("<IIIIIIII", ph, 0, pt_type, use_off, 0, 0, use_sz, use_sz, 0, 4)
            elif ent >= 4:
                struct.pack_into("<I", ph, 0, pt_type)
        else:
            struct.pack_into("<I", ph, 0, 1)  # PT_LOAD
        phdrs.extend(ph)
    return bytes(hdr) + bytes(phdrs) + note_bytes


def _make_synthetic_ttf(
    *,
    cmap_fmt: int = 4,
    use_range_offset: bool = False,
) -> bytes:
    head = bytearray(54)
    struct.pack_into(">H", head, 18, 1000)  # unitsPerEm
    hhea = bytearray(36)
    struct.pack_into(">hh", hhea, 4, 800, -200)
    if cmap_fmt == 4:
        if use_range_offset:
            # Segment 1 maps 'A' (65) via idRangeOffset into glyphIdArray; segment 2 ends with 0xFFFF.
            sub = struct.pack(
                ">HHHHHHH",
                4,   # format
                34,  # length
                0,   # language
                4,   # segCountX2 (2 segments)
                4,   # searchRange
                1,   # entrySelector
                0,   # rangeShift
            )
            sub += struct.pack(">HH", 65, 0xFFFF)  # endCount
            sub += struct.pack(">H", 0)            # reservedPad
            sub += struct.pack(">HH", 65, 0xFFFF)  # startCount
            sub += struct.pack(">hh", 1, 1)        # idDelta
            sub += struct.pack(">HH", 4, 0)        # idRangeOffset (points past seg1 into glyphIdArray)
            sub += struct.pack(">H", 2)            # glyphIdArray[0] -> non-zero glyph
        else:
            # Segment 1 maps 'A'-'C' (65-67) with delta, segment 2 is 0xFFFF sentinel.
            sub = struct.pack(
                ">HHHHHHH",
                4, 32, 0, 4, 4, 1, 0,
            )
            sub += struct.pack(">HH", 67, 0xFFFF)
            sub += struct.pack(">H", 0)
            sub += struct.pack(">HH", 65, 0xFFFF)
            sub += struct.pack(">hh", -64, 1)
            sub += struct.pack(">HH", 0, 0)
        cmap = struct.pack(">HH", 0, 1) + struct.pack(">HHI", 3, 1, 12) + sub
    else:
        # Format 12 covering U+0041..U+0043 -> glyphs 1..3
        cmap_sub = struct.pack(">HHIII", 12, 0, 28, 0, 1) + struct.pack(">III", 0x41, 0x43, 1)
        cmap = struct.pack(">HH", 0, 1) + struct.pack(">HHI", 3, 10, 12) + cmap_sub

    tables = [("head", bytes(head)), ("hhea", bytes(hhea)), ("cmap", cmap)]
    offset = 12 + 16 * len(tables)
    header = struct.pack(">IHHHH", 0x00010000, len(tables), 0, 0, 0)
    directory = bytearray()
    payload = bytearray()
    for tag, data in tables:
        directory.extend(struct.pack(">4sIII", tag.encode("ascii"), 0, offset, len(data)))
        payload.extend(data)
        offset += len(data)
    return header + bytes(directory) + bytes(payload)


class TestGenAppInfo(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.mod = _load_module("gen_app_info_mod", GEN_APP_INFO)

    def test_read_png_rgba_and_rgb_and_filters_0_to_4(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tdir = pathlib.Path(tmp)
            # 2x2 RGBA image covering filter 0 (none) and 1 (sub)
            row0 = bytes([10, 20, 30, 255, 40, 50, 60, 128])
            row1_raw = bytes([5, 5, 5, 0, 1, 2, 3, 10])
            rgba_path = tdir / "rgba.png"
            rgba_path.write_bytes(
                _make_png(
                    2,
                    2,
                    [row0, row1_raw],
                    ctype=6,
                    filters=[0, 1],
                    extra_chunks=[(b"tEXt", b"k\0v")],
                )
            )
            w, h, px = self.mod.read_png(rgba_path)
            self.assertEqual((w, h), (2, 2))
            self.assertEqual(bytes(px[0:8]), row0)
            self.assertEqual(bytes(px[8:16]), bytes([5, 5, 5, 0, 6, 7, 8, 10]))

            # 2x3 RGB image exercising filters 2 (up), 3 (average), 4 (Paeth: all 3 branches)
            r0 = bytes([100, 10, 50, 20, 200, 50])
            r1 = bytes([10, 20, 30, 40, 50, 60])   # filter 2 (up)
            r2 = bytes([5, 5, 5, 5, 5, 5])         # filter 3 (avg)
            r3 = bytes([1, 2, 3, 250, 4, 252])     # filter 4 (Paeth)
            rgb_path = tdir / "rgb.png"
            rgb_path.write_bytes(_make_png(2, 4, [r0, r1, r2, r3], ctype=2, filters=[0, 2, 3, 4], include_iend=False))
            w2, h2, px2 = self.mod.read_png(rgb_path)
            self.assertEqual((w2, h2), (2, 4))
            self.assertEqual(px2[3], 255)
            self.assertEqual(px2[7], 255)
            # Row 1 pixel 0 R = (10 + 100) & 255 = 110
            self.assertEqual(px2[8], 110)

            # Paeth branch exercise with 3x2 RGB so a, b, c vary cleanly
            p0 = bytes([10, 200, 100, 200, 10, 100, 100, 100, 100])
            p1 = bytes([0, 0, 0, 0, 0, 0, 0, 0, 0])
            paeth_path = tdir / "paeth.png"
            paeth_path.write_bytes(_make_png(3, 2, [p0, p1], ctype=2, filters=[0, 4]))
            _, _, px3 = self.mod.read_png(paeth_path)
            self.assertEqual(len(px3), 3 * 2 * 4)

    def test_read_png_rejects_malformed_inputs(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tdir = pathlib.Path(tmp)
            cases: list[tuple[str, bytes, str]] = [
                ("short.png", b"\x89PNG", "not a PNG"),
                ("badmagic.png", b"NOTAPNG!!", "not a PNG"),
                ("trunchdr.png", b"\x89PNG\r\n\x1a\n\x00\x00", "truncated PNG chunk header"),
                ("truncchunk.png", b"\x89PNG\r\n\x1a\n" + struct.pack(">I4s", 100, b"IHDR") + b"abc", "truncated PNG chunk"),
                ("truncihdr.png", b"\x89PNG\r\n\x1a\n" + _png_chunk(b"IHDR", b"short"), "truncated IHDR"),
                ("baddepth.png", _make_png(1, 1, [b"\x00\x00\x00\xff"], depth=16), "8-bit RGB or RGBA"),
                ("badctype.png", _make_png(1, 1, [b"\x00"], ctype=0), "8-bit RGB or RGBA"),
                ("interlaced.png", _make_png(1, 1, [b"\x00\x00\x00\xff"], interlace=1), "not interlaced"),
                ("noihdr.png", b"\x89PNG\r\n\x1a\n" + _png_chunk(b"IEND", b""), "missing IHDR"),
                ("badzlib.png", b"\x89PNG\r\n\x1a\n" + _png_chunk(b"IHDR", struct.pack(">IIBBBBB", 1, 1, 8, 6, 0, 0, 0)) + _png_chunk(b"IDAT", b"notzlib"), "corrupt PNG data"),
                ("truncimg.png", _make_png(2, 2, [b"\x00" * 8]), "truncated PNG image data"),
                ("badfilter.png", _make_png(1, 1, [b"\x00\x00\x00\xff"], filters=[9]), "bad PNG filter"),
            ]
            for name, payload, expected in cases:
                p = tdir / name
                p.write_bytes(payload)
                with self.subTest(case=name), self.assertRaises(SystemExit) as ctx:
                    self.mod.read_png(p)
                self.assertIn(expected, str(ctx.exception))

    def test_shrink_and_c_string_and_note_text(self) -> None:
        # 4x4 RGBA shrunk to 2x2: top-left opaque red+green -> weighted average, bottom-right transparent -> 0s
        px = bytearray(4 * 4 * 4)
        px[0:4] = bytes([200, 0, 0, 255])
        px[4:8] = bytes([0, 100, 0, 255])
        out = self.mod.shrink(4, 4, px, 2)
        self.assertEqual(bytes(out[0:4]), bytes([100, 50, 0, 128]))
        self.assertEqual(bytes(out[12:16]), bytes([0, 0, 0, 0]))

        with self.assertRaises(SystemExit):
            self.mod.shrink(3, 4, bytearray(3 * 4 * 4), 2)
        with self.assertRaises(SystemExit):
            self.mod.shrink(5, 5, bytearray(5 * 5 * 4), 2)

        self.assertTrue(self.mod.c_string("ok", 4, "name").startswith("{111,107,0,0}"))
        with self.assertRaises(SystemExit):
            self.mod.c_string("abcd", 4, "name")
        with self.assertRaises(SystemExit):
            self.mod.c_string("éé", 4, "name")  # 4 UTF-8 bytes >= n

        self.assertEqual(self.mod._note_text(b"hi\xff\0rest", 0, 8), "hi\ufffd")

    def test_check_elf32_elf64_phnum_over_32_and_malformed_notes(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tdir = pathlib.Path(tmp)
            # Valid 32-bit ELF with note past index 32 (regression for 246adf67 cap removal)
            elf32 = tdir / "app32.elf"
            elf32.write_bytes(_make_elf(_make_note_bytes(b"APPINFO\0", _make_appinfo_desc(b"My\xffApp", b"0.1", b"io.sp16")), is64=False, phnum_prefix=35))
            buf = io.StringIO()
            with redirect_stdout(buf):
                self.mod.check(elf32)
            self.assertIn("app-info: My\ufffdApp 0.1 (io.sp16), icon 16 x 16", buf.getvalue())

            # Valid 64-bit ELF
            elf64 = tdir / "app64.elf"
            elf64.write_bytes(_make_elf(_make_note_bytes(b"OTHER\0\0\0", b"skip", kind=9) + _make_note_bytes(b"APPINFO\0", _make_appinfo_desc()), is64=True))
            buf64 = io.StringIO()
            with redirect_stdout(buf64):
                self.mod.check(elf64)
            self.assertIn("DemoApp 1.2.3 (org.example.demo), icon 16 x 16", buf64.getvalue())

            # Error paths
            bad_cases: list[tuple[str, bytes, str]] = [
                ("short.elf", b"\x7fEL", "not a little-endian ELF"),
                ("be.elf", _make_elf(b"", endian=2), "not a little-endian ELF"),
                ("trunc32.elf", b"\x7fELF\x01\x01" + b"\0" * 10, "truncated 32-bit ELF header"),
                ("trunc64.elf", b"\x7fELF\x02\x01" + b"\0" * 20, "truncated 64-bit ELF header"),
                ("badphent32.elf", _make_elf(b"", is64=False, phentsize=16), "invalid ELF program header size"),
                ("badphent64.elf", _make_elf(b"", is64=True, phentsize=32), "invalid ELF program header size"),
                ("phout.elf", _make_elf(b"", is64=False)[:-1], "no app-info note"),
                ("offout.elf", _make_elf(b"", is64=False, override_offset=9999), "no app-info note"),
                ("notrunc.elf", _make_elf(_make_note_bytes(b"APPINFO\0", _make_appinfo_desc())[:40], is64=False), "no app-info note"),
                ("badmagic.elf", _make_elf(_make_note_bytes(b"APPINFO\0", _make_appinfo_desc(magic=b"NOPE"))), "malformed app-info note"),
                ("badfmt.elf", _make_elf(_make_note_bytes(b"APPINFO\0", _make_appinfo_desc(fmt=2))), "malformed app-info note"),
                ("badhdr.elf", _make_elf(_make_note_bytes(b"APPINFO\0", _make_appinfo_desc(header=64))), "malformed app-info note"),
                ("badpf.elf", _make_elf(_make_note_bytes(b"APPINFO\0", _make_appinfo_desc(pf=2))), "malformed app-info note"),
                ("nonsq.elf", _make_elf(_make_note_bytes(b"APPINFO\0", _make_appinfo_desc(w=16, h=32))), "malformed app-info note"),
                ("notpow2.elf", _make_elf(_make_note_bytes(b"APPINFO\0", _make_appinfo_desc(w=24, h=24))), "malformed app-info note"),
                ("toosmall.elf", _make_elf(_make_note_bytes(b"APPINFO\0", _make_appinfo_desc(w=8, h=8))), "malformed app-info note"),
                ("shortpx.elf", _make_elf(_make_note_bytes(b"APPINFO\0", _make_appinfo_desc(pixel_bytes=b"\0" * 4))), "malformed app-info note"),
                ("nonote.elf", _make_elf(b"", pt_type=1), "no app-info note"),
            ]
            for name, payload, expected in bad_cases:
                p = tdir / name
                p.write_bytes(payload)
                with self.subTest(case=name), self.assertRaises(SystemExit) as ctx:
                    self.mod.check(p)
                self.assertIn(expected, str(ctx.exception))

    def test_cli_generate_idempotency_check_and_bad_size(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tdir = pathlib.Path(tmp)
            icon = tdir / "icon.png"
            row = bytes([255, 0, 128, 255] * 16)
            icon.write_bytes(_make_png(16, 16, [row] * 16, ctype=6))
            out_cpp = tdir / "nested" / "app_info.cpp"

            res1 = subprocess.run(
                [sys.executable, str(GEN_APP_INFO), str(icon), str(out_cpp), "LiveSP16", "0.2.0", "io.livesp16", "--size", "16"],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(res1.returncode, 0, msg=res1.stderr)
            self.assertIn("app-info: LiveSP16 0.2.0 (io.livesp16), icon 16 x 16", res1.stdout)
            content1 = out_cpp.read_text(encoding="utf-8")
            self.assertIn("struct AppInfoNote", content1)
            self.assertIn('".note.appinfo"', content1)
            mtime1 = out_cpp.stat().st_mtime_ns

            # Second run is deterministic and does not rewrite identical content.
            res2 = subprocess.run(
                [sys.executable, str(GEN_APP_INFO), str(icon), str(out_cpp), "LiveSP16", "0.2.0", "io.livesp16", "--size", "16"],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(res2.returncode, 0, msg=res2.stderr)
            self.assertEqual(out_cpp.read_text(encoding="utf-8"), content1)
            self.assertEqual(out_cpp.stat().st_mtime_ns, mtime1)

            # Invalid size rejected
            res_bad = subprocess.run(
                [sys.executable, str(GEN_APP_INFO), str(icon), str(out_cpp), "A", "1", "id", "--size", "24"],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertNotEqual(res_bad.returncode, 0)
            self.assertIn("--size must be a power of two", res_bad.stderr)

            # CLI --check passes for valid ELF and fails for invalid ELF
            elf = tdir / "ok.elf"
            elf.write_bytes(_make_elf(_make_note_bytes(b"APPINFO\0", _make_appinfo_desc())))
            chk_ok = subprocess.run([sys.executable, str(GEN_APP_INFO), "--check", str(elf)], capture_output=True, text=True, check=False)
            self.assertEqual(chk_ok.returncode, 0, msg=chk_ok.stderr)
            self.assertIn("DemoApp", chk_ok.stdout)

            chk_fail = subprocess.run([sys.executable, str(GEN_APP_INFO), "--check", str(icon)], capture_output=True, text=True, check=False)
            self.assertNotEqual(chk_fail.returncode, 0)


class TestGenAtlas(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.mod = _load_module("gen_atlas_mod", GEN_ATLAS, stub_pil=True)

    def test_fnv_face_for_weight_and_charset(self) -> None:
        h0 = 0xCBF29CE484222325
        self.assertEqual(self.mod.fnv(b""), h0)
        self.assertNotEqual(self.mod.fnv(b"abc"), h0)
        self.assertNotEqual(self.mod.fnv(b"12345678"), self.mod.fnv(b"12345679"))
        self.assertNotEqual(self.mod.fnv(b"123456789"), self.mod.fnv(b"12345678"))
        self.assertNotEqual(self.mod.fnv(b"data", h=123), self.mod.fnv(b"data"))

        self.assertEqual(self.mod.face_for_weight(300), "light")
        self.assertEqual(self.mod.face_for_weight(350), "light")
        self.assertEqual(self.mod.face_for_weight(400), "regular")
        self.assertEqual(self.mod.face_for_weight(500), "medium")
        self.assertEqual(self.mod.face_for_weight(600), "semibold")

        ranges, syms = self.mod.charset()
        self.assertIn((0x0020, 0x007E), ranges)
        self.assertIn(0x2013, syms)

    def test_face_cmap_formats_and_real_font(self) -> None:
        real_face = self.mod.Face(FONTS_DIR / "Inter-Regular.subset.ttf")
        self.assertGreater(real_face.upm, 0)
        self.assertIn(ord("A"), real_face.cmap)

        with tempfile.TemporaryDirectory() as tmp:
            tdir = pathlib.Path(tmp)
            f4_direct = tdir / "f4d.ttf"
            f4_direct.write_bytes(_make_synthetic_ttf(cmap_fmt=4, use_range_offset=False))
            self.assertEqual(self.mod.Face(f4_direct).cmap, {65, 66, 67})

            f4_offset = tdir / "f4o.ttf"
            f4_offset.write_bytes(_make_synthetic_ttf(cmap_fmt=4, use_range_offset=True))
            self.assertEqual(self.mod.Face(f4_offset).cmap, {65})

            f12 = tdir / "f12.ttf"
            f12.write_bytes(_make_synthetic_ttf(cmap_fmt=12))
            self.assertEqual(self.mod.Face(f12).cmap, {0x41, 0x42, 0x43})

    def test_build_handles_empty_tnum_and_missing_question_mark(self) -> None:
        class _DummyImg:
            def __init__(self, w: int, h: int) -> None:
                self.width = w
                self.height = h
                self.mode = "L"

            def paste(self, img, pos) -> None:
                del img, pos

            def tobytes(self) -> bytes:
                return b"\x00" * (self.width * self.height)

        class _DummyFace:
            upm = 1000
            ascender = 800
            descender = -200
            data = b"fontdata"

            def __init__(self, cmap: set[int]) -> None:
                self.cmap = cmap

            def x_height(self, px: float) -> float:
                return px * 0.5

        empty_face = _DummyFace(set())
        faces = {k: empty_face for k in ("light", "regular", "medium", "semibold")}
        styles = [{"size": 16, "weight": 400, "features": "tnum"} for _ in self.mod.STYLE_ORDER]
        fake_image = types.SimpleNamespace(new=lambda mode, size, color: _DummyImg(size[0], size[1]))
        with mock.patch.object(self.mod, "Image", fake_image):
            data = self.mod.build(0.625, styles, faces, empty_face, [(0x20, 0x7E)], [0x2013])
            self.assertTrue(data.startswith(b"SXATLAS\0"))
            ver, bom, key_hash, scale, width, height = struct.unpack_from("<IIQfii", data, 8)
            self.assertEqual((ver, bom, width), (3, 0x01020304, 1024))
            self.assertAlmostEqual(scale, 0.625)
            self.assertGreater(key_hash, 0)
            self.assertEqual(height, 2)
            expected_crc = self.mod.fnv(data[:-8])
            (actual_crc,) = struct.unpack_from("<Q", data, len(data) - 8)
            self.assertEqual(actual_crc, expected_crc)

            # Determinism check
            data2 = self.mod.build(0.625, styles, faces, empty_face, [(0x20, 0x7E)], [0x2013])
            self.assertEqual(data, data2)

            # Large scale selects width 2048
            data_hi = self.mod.build(1.0, styles, faces, empty_face, [(0x20, 0x7E)], [])
            self.assertEqual(struct.unpack_from("<i", data_hi, 28)[0], 2048)

    def test_add_glyph_and_tnum_centering_and_overflow_guard(self) -> None:
        class _BoxImg:
            def __init__(self, w: int, h: int) -> None:
                self.width = w
                self.height = h
                self.pasted = []

            def paste(self, img, pos) -> None:
                self.pasted.append((img.width, img.height, pos))

            def tobytes(self) -> bytes:
                return b"\x00" * (self.width * self.height)

        class _GlyphFace:
            upm = 1000
            ascender = 800
            descender = -200
            data = b"g"

            def __init__(self, cmap: set[int]) -> None:
                self.cmap = cmap

            def x_height(self, px: float) -> float:
                return px * 0.5

        pending: list = []
        primary = _GlyphFace({ord("0"), ord("1"), ord("?")})
        symbols = _GlyphFace({0x2013})
        with mock.patch.object(
            self.mod,
            "rasterise",
            side_effect=lambda f, ch, px, tr: (_BoxImg(12 if ch == "0" else 6, 10), 0.0, -8.0, 12.0 if ch == "0" else 6.0),
        ):
            self.mod._add_glyph(pending, 0, ord("0"), primary, symbols, 16.0, 0.0)
            self.mod._add_glyph(pending, 0, 0x2013, primary, symbols, 16.0, 0.0)
            self.mod._add_glyph(pending, 0, 0x9999, primary, symbols, 16.0, 0.0)
        self.assertEqual(len(pending), 3)
        self.assertTrue(pending[0][6])
        self.assertTrue(pending[1][6])
        self.assertFalse(pending[2][6])

        faces = {k: primary for k in ("light", "regular", "medium", "semibold")}
        styles = [{"size": 16, "weight": 400, "features": "tnum"} for _ in self.mod.STYLE_ORDER]
        fake_image = types.SimpleNamespace(new=lambda mode, size, color: _BoxImg(size[0], size[1]))
        with (
            mock.patch.object(self.mod, "Image", fake_image),
            mock.patch.object(
                self.mod,
                "rasterise",
                side_effect=lambda f, ch, px, tr: (_BoxImg(600, 10), 0.0, -8.0, 12.0 if ch == "0" else 6.0),
            ),
        ):
            out = self.mod.build(0.625, styles, faces, symbols, [(ord("0"), ord("1")), (ord("?"), ord("?"))], [0x2013])
            self.assertTrue(out.startswith(b"SXATLAS\0"))

        with (
            mock.patch.object(self.mod, "Image", fake_image),
            mock.patch.object(
                self.mod,
                "rasterise",
                side_effect=lambda f, ch, px, tr: (_BoxImg(600, 9000), 0.0, -8.0, 10.0),
            ),
            self.assertRaises(SystemExit) as ctx,
        ):
            self.mod.build(0.625, styles, faces, symbols, [(ord("0"), ord("0"))], [])
        self.assertIn("8192 rows", str(ctx.exception))

    def test_main_creates_nested_out_dir_with_mock_build(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            out_dir = pathlib.Path(tmp) / "a" / "b" / "atlas"
            with (
                mock.patch.object(self.mod, "build", return_value=b"SXATLAS\0fake"),
                mock.patch.object(self.mod, "Face", side_effect=lambda p: p),
                mock.patch.object(sys, "argv", ["gen_atlas.py", "--out", str(out_dir), "--tokens", str(TOKENS_JSON), "--scale", "0.625"]),
            ):
                buf = io.StringIO()
                with redirect_stdout(buf):
                    self.mod.main()
            target = out_dir / "atlas-inter-4.1-0.625.bin"
            self.assertEqual(target.read_bytes(), b"SXATLAS\0fake")
            self.assertIn("atlas-inter-4.1-0.625.bin", buf.getvalue())

    @unittest.skipUnless(HAS_PIL, "Pillow (PIL) is not installed")
    def test_real_pillow_cli_generates_deterministic_atlas(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            out1 = pathlib.Path(tmp) / "run1"
            out2 = pathlib.Path(tmp) / "run2"
            for out_dir in (out1, out2):
                res = subprocess.run(
                    [sys.executable, str(GEN_ATLAS), "--out", str(out_dir), "--tokens", str(TOKENS_JSON), "--scale", "0.625"],
                    capture_output=True,
                    text=True,
                    check=False,
                )
                self.assertEqual(res.returncode, 0, msg=res.stderr)
            f1 = (out1 / "atlas-inter-4.1-0.625.bin").read_bytes()
            f2 = (out2 / "atlas-inter-4.1-0.625.bin").read_bytes()
            self.assertEqual(f1, f2)
            self.assertTrue(f1.startswith(b"SXATLAS\0"))


class TestGenTheme(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.mod = _load_module("gen_theme_mod", GEN_THEME)
        cls.base_tokens = json.loads(TOKENS_JSON.read_text(encoding="utf-8"))

    def _run_with_tokens(self, tokens_obj: dict, out_path: pathlib.Path) -> subprocess.CompletedProcess[str]:
        src = out_path.parent / "tokens.json"
        src.write_text(json.dumps(tokens_obj), encoding="utf-8")
        return subprocess.run(
            [sys.executable, str(GEN_THEME), str(src), str(out_path)],
            capture_output=True,
            text=True,
            check=False,
        )

    def test_helpers_ident_argb_shadows_and_check_known(self) -> None:
        self.assertEqual(self.mod.ident("surface-1"), "surface1")
        self.assertEqual(self.mod.ident("1-foo_bar baz"), "n1FooBarBaz")
        self.assertEqual(self.mod.argb("#112233"), "0xFF112233u")
        self.assertEqual(self.mod.argb("#11223344"), "0x44112233u")
        self.assertEqual(self.mod.argb("#aabbccdd"), "0xDDAABBCCu")
        with self.assertRaises(SystemExit):
            self.mod.argb("#12345")
        with self.assertRaises(SystemExit):
            self.mod.argb("#ZZZZZZ")

        self.assertEqual(self.mod.need({"a": 1}, "a", "x"), 1)
        with self.assertRaises(SystemExit):
            self.mod.need({}, "a", "x")
        self.mod.check_known({"$doc": "ignored", "a": 1}, ["a"], "x")
        with self.assertRaises(SystemExit):
            self.mod.check_known({"bogus": 1}, ["a"], "x")

        self.assertEqual(
            self.mod.shadows("0 1px 0 #00000040, 0 8px 24px 2px #112233", "elev"),
            [(0, 1, 0, 0, "0x40000000u"), (0, 8, 24, 2, "0xFF112233u")],
        )
        with self.assertRaises(SystemExit):
            self.mod.shadows("not a shadow", "elev")

    def test_cli_generates_valid_header_is_deterministic_and_handles_space_metadata(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tdir = pathlib.Path(tmp)
            out_h = tdir / "nested" / "ThemeTokens.h"
            out_h.parent.mkdir(parents=True)
            tokens = copy.deepcopy(self.base_tokens)
            # Regression for 246adf67: $-prefixed metadata inside space must be ignored.
            tokens["space"]["$description"] = "4 lpx grid"
            r1 = self._run_with_tokens(tokens, out_h)
            self.assertEqual(r1.returncode, 0, msg=r1.stderr)
            text1 = out_h.read_text(encoding="utf-8")
            self.assertIn("namespace gui::tokens", text1)
            self.assertIn("inline constexpr int canvasWidth = 1280;", text1)
            self.assertIn("inline constexpr Palette dark", text1)
            self.assertIn("inline constexpr TrackColour track[16]", text1)
            self.assertIn("inline constexpr float motionEase[4]", text1)
            mtime1 = out_h.stat().st_mtime_ns

            # Second run writes nothing when identical
            r2 = self._run_with_tokens(tokens, out_h)
            self.assertEqual(r2.returncode, 0, msg=r2.stderr)
            self.assertEqual(out_h.stat().st_mtime_ns, mtime1)

    def test_cli_rejects_bad_argc_malformed_json_and_schema_errors(self) -> None:
        bad_argc = subprocess.run([sys.executable, str(GEN_THEME)], capture_output=True, text=True, check=False)
        self.assertEqual(bad_argc.returncode, 2)
        self.assertIn("usage:", bad_argc.stderr)

        with tempfile.TemporaryDirectory() as tmp:
            tdir = pathlib.Path(tmp)
            bad_json = tdir / "bad.json"
            bad_json.write_text("{not valid json", encoding="utf-8")
            r_json = subprocess.run([sys.executable, str(GEN_THEME), str(bad_json), str(tdir / "out.h")], capture_output=True, text=True, check=False)
            self.assertNotEqual(r_json.returncode, 0)

            mutations: list[tuple[str, object, str]] = [
                ("unknown_top", lambda d: d.__setitem__("extra", {}), "unknown top-level"),
                ("missing_color_dark_key", lambda d: d["color"]["dark"].pop("bg"), "missing color.dark.bg"),
                ("unknown_color_dark_key", lambda d: d["color"]["dark"].__setitem__("extra", {"$value": "#000000"}), "unknown color.dark"),
                ("missing_space_index", lambda d: (d["space"].pop("0"), d["space"].__setitem__("99", 8)), "missing space.0"),
                ("elevation2_no_drop", lambda d: d["elevation"]["2"].__setitem__("$value", "0 0 0 2px #424C5E"), "drop shadow with blur > 0"),
                ("elevation2_no_ring", lambda d: d["elevation"]["2"].__setitem__("$value", "0 8px 24px #00000070"), "border ring"),
                ("motion_no_duration", lambda d: d["motion"]["instant"].clear(), "neither duration nor period"),
                ("motion_bad_easing", lambda d: d["motion"]["fast"].__setitem__("easing", "linear"), "not a cubic-bezier"),
                ("motion_diff_easing", lambda d: d["motion"]["slow"].__setitem__("easing", "cubic-bezier(0.1, 0, 0, 1)"), "easings differ"),
                ("motion_no_easing", lambda d: [d["motion"][k].pop("easing", None) for k in ("fast", "base", "slow")], "no motion easing"),
            ]
            for label, mutate, expected in mutations:
                tokens = copy.deepcopy(self.base_tokens)
                mutate(tokens)
                with self.subTest(case=label):
                    res = self._run_with_tokens(tokens, tdir / f"{label}.h")
                    self.assertNotEqual(res.returncode, 0)
                    self.assertIn(expected, res.stderr)


if __name__ == "__main__":
    unittest.main()
