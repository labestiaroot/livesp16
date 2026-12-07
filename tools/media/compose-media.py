#!/usr/bin/env python3
"""Compose the SP16:LIVE documentation media from the program's own frames.

    python3 tools/media/compose-media.py --raw build/docs-media/raw --out docs/media

Input: the PPM frames tools/media/capture-media.cpp wrote (scripts/capture-docs-media.sh). Output (docs/media/):
the screen PNGs, hero.gif, banner.png (1600 x 400), social-preview.png (1280 x 640, < 1 MB), logo.svg and
drafts/app-icon-draft-{128,512}.png. Colours come from the app theme (resources/design/tokens.json), type from the
repository's own fonts (resources/fonts: Inter and JetBrains Mono, SIL OFL 1.1). Needs Python 3 and Pillow.
"""

import argparse
import json
import struct
import sys
from pathlib import Path

from PIL import Image, ImageChops, ImageDraw, ImageFilter, ImageFont

ROOT = Path(__file__).resolve().parents[2]
FONTS = ROOT / "resources" / "fonts"
TAGLINE = "16\u00d716 multi-rack live performance OS for the Pioneer DJ TORAIZ SP-16"
SUBTITLE = "livesp16"

# Raw capture name -> published file.
STILLS = {
    "sceneview": "sceneview.png",
    "deviceview": "deviceview.png",
    "mixer-racks": "mixer-racks.png",
    "mixer-tracks": "mixer-tracks.png",
    "sampler-editor": "sampler-editor.png",
    "plugin-clap": "plugin-clap.png",
}


# ---- theme -----------------------------------------------------------------------------------------------------------

def load_theme():
    tokens = json.loads((ROOT / "resources" / "design" / "tokens.json").read_text(encoding="utf-8"))
    dark = tokens["color"]["dark"]

    def rgb(key):
        value = dark[key]["$value"].lstrip("#")
        return tuple(int(value[i:i + 2], 16) for i in (0, 2, 4))

    theme = {k: rgb(k) for k in ("bg", "surface-1", "surface-2", "surface-3", "border", "border-strong", "text-1",
                                 "text-2", "text-3", "accent", "play", "rec", "warn", "mod")}
    tracks = []
    for key in sorted((k for k in tokens["color"]["track"] if not k.startswith("$")), key=_track_order):
        entry = tokens["color"]["track"][key]
        base = entry["base"]["$value"] if isinstance(entry, dict) and "base" in entry else entry["$value"]
        tracks.append(tuple(int(base.lstrip("#")[i:i + 2], 16) for i in (0, 2, 4)))
    theme["tracks"] = tracks
    return theme


def _track_order(key):
    digits = "".join(ch for ch in key if ch.isdigit())
    return int(digits) if digits else 0


def font(name, size):
    return ImageFont.truetype(str(FONTS / name), size)


# ---- a minimal TrueType outline reader (logo.svg: the wordmark as paths, no font needed to view it) -------------------

class TrueType:
    def __init__(self, path):
        self.data = Path(path).read_bytes()
        count = struct.unpack(">H", self.data[4:6])[0]
        self.tables = {}
        for i in range(count):
            tag, _, offset, length = struct.unpack(">4sIII", self.data[12 + 16 * i:28 + 16 * i])
            self.tables[tag.decode("latin-1")] = (offset, length)
        head = self.tables["head"][0]
        self.units = struct.unpack(">H", self.data[head + 18:head + 20])[0]
        self.long_loca = struct.unpack(">h", self.data[head + 50:head + 52])[0] == 1
        hhea = self.tables["hhea"][0]
        self.ascender, self.descender = struct.unpack(">hh", self.data[hhea + 4:hhea + 8])
        self.metrics = struct.unpack(">H", self.data[hhea + 34:hhea + 36])[0]
        self.cmap = self._cmap()

    def u16(self, at):
        return struct.unpack(">H", self.data[at:at + 2])[0]

    def i16(self, at):
        return struct.unpack(">h", self.data[at:at + 2])[0]

    def _cmap(self):
        base = self.tables["cmap"][0]
        mapping = {}
        for i in range(self.u16(base + 2)):
            platform, encoding, offset = struct.unpack(">HHI", self.data[base + 4 + 8 * i:base + 12 + 8 * i])
            sub = base + offset
            fmt = self.u16(sub)
            if fmt == 4 and platform in (0, 3):
                segs = self.u16(sub + 6) // 2
                ends, starts = sub + 14, sub + 16 + 2 * segs
                deltas, ranges = starts + 2 * segs, starts + 4 * segs
                for s in range(segs):
                    end, start = self.u16(ends + 2 * s), self.u16(starts + 2 * s)
                    delta, rng = self.i16(deltas + 2 * s), self.u16(ranges + 2 * s)
                    for code in range(start, end + 1):
                        if code == 0xFFFF:
                            continue
                        if rng == 0:
                            glyph = (code + delta) & 0xFFFF
                        else:
                            at = ranges + 2 * s + rng + 2 * (code - start)
                            glyph = self.u16(at)
                            glyph = (glyph + delta) & 0xFFFF if glyph else 0
                        mapping.setdefault(code, glyph)
            elif fmt == 12:
                groups = struct.unpack(">I", self.data[sub + 12:sub + 16])[0]
                for g in range(groups):
                    start, end, glyph = struct.unpack(">III", self.data[sub + 16 + 12 * g:sub + 28 + 12 * g])
                    for code in range(start, end + 1):
                        mapping.setdefault(code, glyph + code - start)
        return mapping

    def advance(self, glyph):
        hmtx = self.tables["hmtx"][0]
        index = min(glyph, self.metrics - 1)
        return self.u16(hmtx + 4 * index)

    def _glyph_range(self, glyph):
        loca = self.tables["loca"][0]
        if self.long_loca:
            a, b = struct.unpack(">II", self.data[loca + 4 * glyph:loca + 4 * glyph + 8])
        else:
            a, b = (2 * v for v in struct.unpack(">HH", self.data[loca + 2 * glyph:loca + 2 * glyph + 4]))
        return self.tables["glyf"][0] + a, b - a

    def contours(self, glyph):
        """The glyph's contours as lists of (x, y, on_curve), composites resolved (offsets only)."""
        at, length = self._glyph_range(glyph)
        if length == 0:
            return []
        n = self.i16(at)
        if n < 0:
            return self._composite(at + 10)
        ends = [self.u16(at + 10 + 2 * i) for i in range(n)]
        points = ends[-1] + 1 if ends else 0
        p = at + 10 + 2 * n
        p += 2 + self.u16(p)  # instructions
        flags = []
        while len(flags) < points:
            f = self.data[p]
            p += 1
            flags.append(f)
            if f & 8:
                repeat = self.data[p]
                p += 1
                flags.extend([f] * repeat)
        xs, ys = [], []
        for coords, short_bit, same_bit in ((xs, 2, 16), (ys, 4, 32)):
            value = 0
            for f in flags[:points]:
                if f & short_bit:
                    delta = self.data[p]
                    p += 1
                    value += delta if f & same_bit else -delta
                elif not f & same_bit:
                    value += self.i16(p)
                    p += 2
                coords.append(value)
        out, start = [], 0
        for end in ends:
            out.append([(xs[i], ys[i], bool(flags[i] & 1)) for i in range(start, end + 1)])
            start = end + 1
        return out

    def _composite(self, p):
        out = []
        while True:
            flags, glyph = self.u16(p), self.u16(p + 2)
            p += 4
            if flags & 1:
                dx, dy = self.i16(p), self.i16(p + 2)
                p += 4
            else:
                dx, dy = struct.unpack(">bb", self.data[p:p + 2])
                p += 2
            if flags & 8:
                p += 2
            elif flags & 0x40:
                p += 4
            elif flags & 0x80:
                p += 8
            for contour in self.contours(glyph):
                out.append([(x + dx, y + dy, on) for x, y, on in contour])
            if not flags & 0x20:
                return out


def contour_path(contour, ox, oy, scale):
    """SVG path data of one quadratic contour (implied on-curve midpoints restored), y flipped."""
    pts = [(ox + x * scale, oy - y * scale, on) for x, y, on in contour]
    if not pts:
        return ""
    if not pts[0][2]:
        last = pts[-1]
        start = last if last[2] else ((last[0] + pts[0][0]) / 2, (last[1] + pts[0][1]) / 2, True)
        pts = [start] + pts if not last[2] else [last] + pts[:-1]
    d = [f"M{pts[0][0]:.2f} {pts[0][1]:.2f}"]
    i, n = 1, len(pts)
    while i <= n:
        cur = pts[i % n]
        if cur[2]:
            d.append(f"L{cur[0]:.2f} {cur[1]:.2f}")
            i += 1
            continue
        nxt = pts[(i + 1) % n]
        end = nxt if nxt[2] else ((cur[0] + nxt[0]) / 2, (cur[1] + nxt[1]) / 2, True)
        d.append(f"Q{cur[0]:.2f} {cur[1]:.2f} {end[0]:.2f} {end[1]:.2f}")
        i += 2 if nxt[2] else 1
    d.append("Z")
    return "".join(d)


def write_logo(out, theme):
    tt = TrueType(FONTS / "Inter-SemiBold.subset.ttf")
    size = 96.0
    scale = size / tt.units
    tracking = 0.02 * size
    parts = [("SP16", theme["text-1"]), (":", theme["rec"]), ("LIVE", theme["rec"])]
    pad_x, height = 40.0, 160.0
    baseline = height / 2 + (tt.ascender * 0.72 * scale) / 2
    x = pad_x
    groups = []
    for text, colour in parts:
        paths = []
        for ch in text:
            glyph = tt.cmap.get(ord(ch), 0)
            paths.extend(contour_path(c, x, baseline, scale) for c in tt.contours(glyph))
            x += tt.advance(glyph) * scale + tracking
        groups.append((colour, "".join(paths)))
    width = x - tracking + pad_x
    hexc = lambda c: "#%02X%02X%02X" % c
    svg = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{width:.0f}" height="{height:.0f}" '
           f'viewBox="0 0 {width:.0f} {height:.0f}" role="img" aria-label="SP16:LIVE">',
           f'<title>SP16:LIVE</title>',
           f'<rect width="{width:.0f}" height="{height:.0f}" rx="24" fill="{hexc(theme["bg"])}"/>']
    for colour, d in groups:
        svg.append(f'<path fill="{hexc(colour)}" d="{d}"/>')
    svg.append("</svg>")
    (out / "logo.svg").write_text("\n".join(svg) + "\n", encoding="utf-8", newline="\n")


# ---- raster helpers --------------------------------------------------------------------------------------------------

def rounded(img, radius):
    mask = Image.new("L", img.size, 0)
    ImageDraw.Draw(mask).rounded_rectangle((0, 0, img.size[0] - 1, img.size[1] - 1), radius, fill=255)
    out = img.convert("RGBA")
    out.putalpha(mask)
    return out


def paste_card(canvas, shot, box_xy, radius, theme, shadow=28):
    card = rounded(shot, radius)
    w, h = card.size
    x, y = box_xy
    glow = Image.new("RGBA", (w + shadow * 4, h + shadow * 4), (0, 0, 0, 0))
    ImageDraw.Draw(glow).rounded_rectangle((shadow * 2, shadow * 2, shadow * 2 + w, shadow * 2 + h), radius,
                                           fill=(0, 0, 0, 190))
    glow = glow.filter(ImageFilter.GaussianBlur(shadow))
    canvas.alpha_composite(glow, (x - shadow * 2, y - shadow * 2 + shadow // 2))
    canvas.alpha_composite(card, (x, y))
    ImageDraw.Draw(canvas).rounded_rectangle((x, y, x + w - 1, y + h - 1), radius, outline=theme["border-strong"],
                                             width=2)


def background(size, theme, pads=True):
    w, h = size
    img = Image.new("RGBA", size, theme["bg"] + (255,))
    top, bottom = theme["bg"], theme["surface-1"]
    grad = Image.new("RGBA", (1, h))
    for yy in range(h):
        t = yy / max(1, h - 1)
        grad.putpixel((0, yy), tuple(int(top[i] + (bottom[i] - top[i]) * t) for i in range(3)) + (255,))
    img.alpha_composite(grad.resize(size))
    draw = ImageDraw.Draw(img)
    # A machined panel: a fine dot grid, as the unit's faceplate.
    for yy in range(12, h, 24):
        for xx in range(12, w, 24):
            draw.point((xx, yy), fill=theme["surface-3"] + (255,))
    if pads:
        # The 16 track colours as a lit pad row along the bottom edge.
        n = len(theme["tracks"])
        seg = w / n
        for i, c in enumerate(theme["tracks"]):
            draw.rectangle((int(i * seg) + 2, h - 6, int((i + 1) * seg) - 2, h - 1), fill=c + (255,))
    return img


def draw_wordmark(draw, xy, size, theme):
    x, y = xy
    f = font("Inter-SemiBold.subset.ttf", size)
    tracking = int(size * 0.02)
    for text, colour in (("SP16", theme["text-1"]), (":", theme["rec"]), ("LIVE", theme["rec"])):
        for ch in text:
            draw.text((x, y), ch, font=f, fill=colour)
            x += int(draw.textlength(ch, font=f)) + tracking
    return x


def wrap(draw, text, fnt, width):
    words, lines, line = text.split(), [], ""
    for word in words:
        trial = (line + " " + word).strip()
        if draw.textlength(trial, font=fnt) <= width:
            line = trial
        else:
            lines.append(line)
            line = word
    if line:
        lines.append(line)
    return lines


def save_png(img, path):
    img = img.convert("RGB")
    img.save(path, optimize=True)


def save_png_palette(img, path, colours=256):
    """Lossy-by-palette PNG for the composed artwork when the truecolour file is too large."""
    img.convert("RGB").quantize(colours, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE).save(
        path, optimize=True)


# ---- products --------------------------------------------------------------------------------------------------------

def stills(raw, out):
    written = []
    for name, target in STILLS.items():
        src = raw / f"{name}.ppm"
        if src.exists():
            save_png(Image.open(src), out / target)
            written.append(target)
    return written


def hero(raw, out, max_bytes=4 * 1024 * 1024):
    frames = sorted(raw.glob("hero-*.ppm"))
    if not frames:
        return None
    images = [Image.open(f).convert("RGB") for f in frames]
    for stride in (1, 2, 3):
        picked = images[::stride]
        palette_src = Image.new("RGB", (picked[0].width, picked[0].height * 3))
        for i, k in enumerate((0, len(picked) // 2, len(picked) - 1)):
            palette_src.paste(picked[k], (0, picked[0].height * i))
        palette = palette_src.quantize(255, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE)
        quantised = [im.quantize(palette=palette, dither=Image.Dither.NONE) for im in picked]
        path = out / "hero.gif"
        quantised[0].save(path, save_all=True, append_images=quantised[1:], duration=40 * stride, loop=0,
                          optimize=True, disposal=1)
        if path.stat().st_size <= max_bytes:
            return path, len(quantised), 40 * stride
    return path, len(quantised), 40 * stride


def banner(raw, out, theme):
    w, h = 1600, 400
    img = background((w, h), theme)
    draw = ImageDraw.Draw(img)
    shots = [raw / "deviceview.ppm", raw / "sceneview.ppm"]
    back = Image.open(shots[0]).convert("RGB").resize((520, 312), Image.LANCZOS)
    front = Image.open(shots[1]).convert("RGB").resize((520, 312), Image.LANCZOS)
    paste_card(img, back, (1036, 22), 14, theme)
    paste_card(img, front, (900, 58), 14, theme)
    x = 72
    draw_wordmark(draw, (x, 92), 104, theme)
    draw.text((x + 4, 222), SUBTITLE, font=font("JetBrainsMono-Regular.subset.ttf", 30), fill=theme["accent"])
    tag = font("Inter-Regular.subset.ttf", 27)
    for i, line in enumerate(wrap(draw, TAGLINE, tag, 740)):
        draw.text((x + 4, 274 + i * 38), line, font=tag, fill=theme["text-2"])
    save_png(img, out / "banner.png")


def social(raw, out, theme, max_bytes=1000 * 1000):
    w, h = 1280, 640
    img = background((w, h), theme)
    draw = ImageDraw.Draw(img)
    shot = Image.open(raw / "sceneview.ppm").convert("RGB").resize((800, 480), Image.LANCZOS)
    paste_card(img, shot, (420, 128), 16, theme)
    x = 64
    draw_wordmark(draw, (x, 40), 76, theme)
    draw.text((x + 2, 140), SUBTITLE, font=font("JetBrainsMono-Regular.subset.ttf", 26), fill=theme["accent"])
    tag = font("Inter-Medium.subset.ttf", 24)
    for i, line in enumerate(wrap(draw, TAGLINE, tag, 320)):
        draw.text((x + 2, 200 + i * 34), line, font=tag, fill=theme["text-2"])
    path = out / "social-preview.png"
    save_png(img, path)
    if path.stat().st_size > max_bytes:
        save_png_palette(img, path)
    return path


def icon(out, theme, size):
    """Draft: the app icon's 4 x 4 pad grid, its bottom row merged into a lit LIVE bar."""
    s = 1024
    img = Image.new("RGBA", (s, s), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    d.rounded_rectangle((0, 0, s - 1, s - 1), 200, fill=(0x13, 0x16, 0x1B, 255))
    pad, gap, margin = 164, 24, 140
    off = (0x3A, 0x41, 0x4E)
    # The current icon's rising diagonal (red, orange, green), continued by the LIVE bar in place of the blue pad.
    lit = {(0, 3): theme["rec"], (1, 2): theme["warn"], (2, 1): theme["play"]}
    for row in range(3):
        for col in range(4):
            x0 = margin + col * (pad + gap)
            y0 = margin + row * (pad + gap)
            colour = lit.get((row, col), off)
            d.rounded_rectangle((x0, y0, x0 + pad, y0 + pad), 36, fill=colour)
    y0 = margin + 3 * (pad + gap)
    x0, x1 = margin, margin + 4 * pad + 3 * gap
    glow = Image.new("RGBA", (s, s), (0, 0, 0, 0))
    ImageDraw.Draw(glow).rounded_rectangle((x0, y0, x1, y0 + pad), 36, fill=theme["rec"] + (150,))
    img.alpha_composite(glow.filter(ImageFilter.GaussianBlur(26)))
    d.rounded_rectangle((x0, y0, x1, y0 + pad), 36, fill=theme["rec"])
    f = font("Inter-SemiBold.subset.ttf", 120)
    text = "LIVE"
    tw = d.textlength(text, font=f) + 3 * 10
    tx = (x0 + x1) / 2 - tw / 2 + 36
    ty = y0 + pad / 2
    dot_r = 26
    d.ellipse((tx - 76 - dot_r, ty - dot_r, tx - 76 + dot_r, ty + dot_r), fill=(0x0B, 0x0D, 0x10))
    for ch in text:
        d.text((tx, ty), ch, font=f, fill=(0x0B, 0x0D, 0x10), anchor="lm")
        tx += d.textlength(ch, font=f) + 10
    drafts = out / "drafts"
    drafts.mkdir(parents=True, exist_ok=True)
    img.resize((size, size), Image.LANCZOS).save(drafts / f"app-icon-draft-{size}.png", optimize=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--raw", required=True, type=Path)
    ap.add_argument("--out", required=True, type=Path)
    args = ap.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    theme = load_theme()
    written = stills(args.raw, args.out)
    result = hero(args.raw, args.out)
    banner(args.raw, args.out, theme)
    social(args.raw, args.out, theme)
    write_logo(args.out, theme)
    for size in (128, 512):
        icon(args.out, theme, size)
    print("compose-media: " + ", ".join(written))
    if result:
        print(f"compose-media: hero.gif {result[1]} frames x {result[2]} ms, {result[0].stat().st_size} bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main())
