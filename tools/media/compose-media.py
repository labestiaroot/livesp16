#!/usr/bin/env python3
"""Compose the SP16:LIVE documentation media from the program's own frames.

    python3 tools/media/compose-media.py --raw build/docs-media/raw --out docs/media
    python3 tools/media/compose-media.py --brand-only --out docs/media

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


BRAND_CANVAS = 1024
BRAND_RX = 180
BRAND_TARGET_W = 736
BRAND_LINE1_TRACKING = 0.02
BRAND_LINE2_TRACKING = 0.06
BRAND_LINE_GAP_RATIO = 0.24
BRAND_WHITE = (255, 255, 255)
BRAND_BLACK = (0, 0, 0)


def _exact_quad_extrema(p0, p1, p2):
    """Exact ink extrema (minx, maxx, miny, maxy) of a quadratic Bezier segment."""
    xs, ys = [p0[0], p2[0]], [p0[1], p2[1]]
    for idx, arr in ((0, xs), (1, ys)):
        denom = p0[idx] - 2 * p1[idx] + p2[idx]
        if abs(denom) > 1e-12:
            t = (p0[idx] - p1[idx]) / denom
            if 0.0 < t < 1.0:
                arr.append((1 - t) ** 2 * p0[idx] + 2 * (1 - t) * t * p1[idx] + t ** 2 * p2[idx])
    return min(xs), max(xs), min(ys), max(ys)


def _contour_bbox(contour):
    """Exact tight ink bounding box (minx, maxx, miny, maxy) of a TrueType contour."""
    pts = contour
    if not pts:
        return None
    if not pts[0][2]:
        last = pts[-1]
        start = last if last[2] else ((last[0] + pts[0][0]) / 2, (last[1] + pts[0][1]) / 2, True)
        pts = [start] + pts if not last[2] else [last] + pts[:-1]
    minx = maxx = pts[0][0]
    miny = maxy = pts[0][1]
    cur_pt = pts[0]
    i, n = 1, len(pts)
    while i <= n:
        cur = pts[i % n]
        if cur[2]:
            minx, maxx = min(minx, cur[0]), max(maxx, cur[0])
            miny, maxy = min(miny, cur[1]), max(maxy, cur[1])
            cur_pt = cur
            i += 1
            continue
        nxt = pts[(i + 1) % n]
        end = nxt if nxt[2] else ((cur[0] + nxt[0]) / 2, (cur[1] + nxt[1]) / 2, True)
        x0, x1, y0, y1 = _exact_quad_extrema(cur_pt, cur, end)
        minx, maxx = min(minx, x0), max(maxx, x1)
        miny, maxy = min(miny, y0), max(maxy, y1)
        cur_pt = end
        i += 2 if nxt[2] else 1
    return minx, maxx, miny, maxy


def _tt_line_bbox(tt, text, tracking_em):
    """Exact ink bounding box (x_min, x_max, y_min, y_max) in 1.0-em units."""
    x = 0.0
    xs, ys = [], []
    for i, ch in enumerate(text):
        glyph = tt.cmap.get(ord(ch), 0)
        for contour in tt.contours(glyph):
            box = _contour_bbox(contour)
            if box:
                xs.extend((x + box[0] / tt.units, x + box[1] / tt.units))
                ys.extend((box[2] / tt.units, box[3] / tt.units))
        x += tt.advance(glyph) / tt.units + (tracking_em if i < len(text) - 1 else 0.0)
    return min(xs), max(xs), min(ys), max(ys)


def write_logo(out, theme):
    tt = TrueType(FONTS / "Inter-SemiBold.subset.ttf")
    canvas = float(BRAND_CANVAS)
    target_w = float(BRAND_TARGET_W)
    left_x = (canvas - target_w) / 2.0

    b1 = _tt_line_bbox(tt, "SP16:", BRAND_LINE1_TRACKING)
    b2 = _tt_line_bbox(tt, "LIVE", BRAND_LINE2_TRACKING)

    size_1 = target_w / (b1[1] - b1[0])
    size_2 = target_w / (b2[1] - b2[0])
    scale_1, scale_2 = size_1 / tt.units, size_2 / tt.units

    line1_h = (b1[3] - b1[2]) * size_1
    line2_h = (b2[3] - b2[2]) * size_2
    gap = BRAND_LINE_GAP_RATIO * line1_h
    top_y = (canvas - (line1_h + gap + line2_h)) / 2.0

    baseline_1 = top_y + b1[3] * size_1
    baseline_2 = top_y + line1_h + gap + b2[3] * size_2

    def line_paths(segments, start_x, baseline, size, scale, tracking_em):
        x = start_x
        out_groups = []
        for text, colour in segments:
            paths = []
            for ch in text:
                glyph = tt.cmap.get(ord(ch), 0)
                paths.extend(contour_path(c, x, baseline, scale) for c in tt.contours(glyph))
                x += tt.advance(glyph) * scale + tracking_em * size
            out_groups.append((colour, "".join(paths)))
        return out_groups

    groups = []
    groups.extend(line_paths([("SP16", BRAND_WHITE), (":", theme["rec"])],
                             left_x - b1[0] * size_1, baseline_1, size_1, scale_1, BRAND_LINE1_TRACKING))
    groups.extend(line_paths([("LIVE", theme["rec"])],
                             left_x - b2[0] * size_2, baseline_2, size_2, scale_2, BRAND_LINE2_TRACKING))

    hexc = lambda c: "#%02X%02X%02X" % c
    svg = [
        f'<svg xmlns="http://www.w3.org/2000/svg" width="512" height="512" '
        f'viewBox="0 0 {BRAND_CANVAS} {BRAND_CANVAS}" role="img" aria-label="SP16:LIVE">',
        f'<title>SP16:LIVE</title>',
        f'<rect width="{BRAND_CANVAS}" height="{BRAND_CANVAS}" rx="{BRAND_RX}" fill="{hexc(BRAND_BLACK)}"/>',
    ]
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


def _render_pillow_line(font_path, text, size, tracking_em, start_x=100.0, baseline=450.0):
    fnt = ImageFont.truetype(str(font_path), size)
    probe = Image.new("L", (1400, 600), 0)
    d = ImageDraw.Draw(probe)
    x = start_x
    for i, ch in enumerate(text):
        d.text((x, baseline), ch, font=fnt, fill=255, anchor="ls")
        x += d.textlength(ch, font=fnt) + (tracking_em * size if i < len(text) - 1 else 0.0)
    return fnt, probe.getbbox()


def _fit_pillow_line(font_path, text, size_est, tracking_em, target_w):
    """Find the uniform font size whose rendered ink width matches target_w within <= 1 px."""
    best = None
    start = int(round((size_est - 3.0) * 10))
    stop = int(round((size_est + 3.0) * 10))
    for s_tenths in range(start, stop + 1):
        size = s_tenths / 10.0
        fnt, bb = _render_pillow_line(font_path, text, size, tracking_em)
        err = abs((bb[2] - bb[0]) - target_w)
        cand = (err, abs(size - size_est), size, fnt, bb)
        if best is None or cand[:2] < best[:2]:
            best = cand
        if err == 0 and abs(size - size_est) < 0.35:
            break
    _, _, size, fnt, bb = best
    return size, fnt, bb


def _compose_brand_icon(theme):
    """Render the 1024x1024 pure-black squircle SP16: / LIVE icon master."""
    s = BRAND_CANVAS
    font_path = FONTS / "Inter-SemiBold.subset.ttf"
    tt = TrueType(font_path)
    b1_tt = _tt_line_bbox(tt, "SP16:", BRAND_LINE1_TRACKING)
    b2_tt = _tt_line_bbox(tt, "LIVE", BRAND_LINE2_TRACKING)

    s1_est = BRAND_TARGET_W / (b1_tt[1] - b1_tt[0])
    s2_est = BRAND_TARGET_W / (b2_tt[1] - b2_tt[0])
    size_1, fnt_1, bb_1 = _fit_pillow_line(font_path, "SP16:", s1_est, BRAND_LINE1_TRACKING, BRAND_TARGET_W)
    size_2, fnt_2, bb_2 = _fit_pillow_line(font_path, "LIVE", s2_est, BRAND_LINE2_TRACKING, BRAND_TARGET_W)

    left_x = (s - BRAND_TARGET_W) // 2
    line1_h = bb_1[3] - bb_1[1]
    line2_h = bb_2[3] - bb_2[1]
    gap = round(BRAND_LINE_GAP_RATIO * line1_h)
    top_y = round((s - (line1_h + gap + line2_h)) / 2.0)

    # Probe baseline was 450.0, probe start_x was 100.0; integer shifts preserve subpixel phase.
    baseline_1 = top_y + (450 - bb_1[1])
    baseline_2 = top_y + line1_h + gap + (450 - bb_2[1])
    start_x_1 = 100 + (left_x - bb_1[0])
    start_x_2 = 100 + (left_x - bb_2[0])

    img = Image.new("RGBA", (s, s), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    d.rounded_rectangle((0, 0, s - 1, s - 1), BRAND_RX, fill=BRAND_BLACK + (255,))

    def draw_segments(segments, start_x, baseline, fnt, size, tracking_em):
        x = float(start_x)
        for text, colour in segments:
            for ch in text:
                d.text((x, baseline), ch, font=fnt, fill=colour + (255,), anchor="ls")
                x += d.textlength(ch, font=fnt) + tracking_em * size

    draw_segments([("SP16", BRAND_WHITE), (":", theme["rec"])],
                  start_x_1, baseline_1, fnt_1, size_1, BRAND_LINE1_TRACKING)
    draw_segments([("LIVE", theme["rec"])],
                  start_x_2, baseline_2, fnt_2, size_2, BRAND_LINE2_TRACKING)
    return img


def icon(out, theme, size, master=None):
    """Write a draft app icon PNG at the requested square size."""
    img = master if master is not None else _compose_brand_icon(theme)
    drafts = out / "drafts"
    drafts.mkdir(parents=True, exist_ok=True)
    img.resize((size, size), Image.LANCZOS).save(drafts / f"app-icon-draft-{size}.png", optimize=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--raw", type=Path, help="directory of raw PPM frames from capture-media")
    ap.add_argument("--out", required=True, type=Path)
    ap.add_argument("--brand-only", action="store_true",
                    help="regenerate only logo.svg and drafts/app-icon-draft-{128,512}.png")
    args = ap.parse_args()
    if not args.brand_only and args.raw is None:
        ap.error("--raw is required unless --brand-only is specified")
    args.out.mkdir(parents=True, exist_ok=True)
    theme = load_theme()
    written, result = [], None
    if not args.brand_only:
        written = stills(args.raw, args.out)
        result = hero(args.raw, args.out)
        banner(args.raw, args.out, theme)
        social(args.raw, args.out, theme)
    write_logo(args.out, theme)
    master = _compose_brand_icon(theme)
    for size in (128, 512):
        icon(args.out, theme, size, master=master)
    if args.brand_only:
        print("compose-media: brand-only -> logo.svg, drafts/app-icon-draft-128.png, drafts/app-icon-draft-512.png")
    else:
        print("compose-media: " + ", ".join(written))
        if result:
            print(f"compose-media: hero.gif {result[1]} frames x {result[2]} ms, {result[0].stat().st_size} bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main())
