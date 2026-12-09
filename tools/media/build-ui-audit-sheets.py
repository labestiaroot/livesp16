#!/usr/bin/env python3
"""Convert 800x480 capture PPMs into PNGs, verify 53/53 ScreenSpec coverage, and build 8 audit contact sheets.

    python3 tools/media/build-ui-audit-sheets.py \
        --raw <ppm-dir> \
        --capture tools/media/all-screens-and-bars.capture \
        --out <out-dir>
"""

import argparse
import json
import math
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parents[2]
FONTS = ROOT / "resources" / "fonts"

ALL_53_SCREENS = (
    "home",
    "device.matrix",
    "device.fx",
    "arranger",
    "mixer",
    "trackSetting",
    "sceneManager",
    "track.fx1",
    "track.fx2",
    "mixer.busFx",
    "mixer.output",
    "mixer.afs",
    "track.menu",
    "track.playback",
    "track.playback.setScale",
    "track.playback.setSlice",
    "track.browse",
    "track.ampEnvelope",
    "track.lfo",
    "track.sequence",
    "track.motion",
    "track.note",
    "track.cc1",
    "track.cc2",
    "track.setScaleMidi",
    "track.plugin",
    "sampling.edit",
    "sampling.live",
    "project",
    "project.open",
    "project.delete",
    "project.importScene",
    "project.renderAudio",
    "utility",
    "utility.playback",
    "utility.sync",
    "utility.midi",
    "utility.pads",
    "utility.audio",
    "utility.display",
    "utility.system",
    "utility.info",
    "utility.channelMapIn",
    "utility.channelMapOut",
    "utility.midiPorts",
    "utility.controllers",
    "utility.touchStrip.user1",
    "utility.touchStrip.user2",
    "utility.touchCalibration",
    "utility.library",
    "utility.audioDevice",
    "utility.outputMap",
    "utility.keyboardMap",
)

BG = (11, 13, 16)
SURFACE1 = (20, 24, 31)
SURFACE2 = (29, 35, 45)
BORDER = (43, 51, 64)
TEXT1 = (230, 236, 242)
TEXT2 = (154, 166, 184)
ACCENT = (78, 161, 255)

SHEETS = [
    (
        "sheet-01-core-performance.png",
        "01 / CORE PERFORMANCE & BUSES MATRIX (800x480)",
        4,
        [
            "core-home-global",
            "core-home-rack-focused",
            "core-buses-tracks",
            "core-buses-racks",
            "core-buses-global",
            "core-buses-outputs",
            "core-device-fx-trk",
            "core-device-fx-rck",
            "core-device-fx-senda",
            "core-device-fx-sendb",
            "core-device-fx-mst",
            "core-arranger",
            "core-mixer-racks",
            "core-mixer-tracks",
        ],
    ),
    (
        "sheet-02-unused-legacy.png",
        "02 / UNUSED, LEGACY & MIXER SUB-SCREENS (800x480)",
        4,
        [
            "unused-track-setting",
            "unused-scene-manager-pattern",
            "unused-scene-manager-seq",
            "unused-scene-manager-track",
            "unused-track-fx1",
            "unused-track-fx2",
            "unused-mixer-busfx-send",
            "unused-mixer-busfx-master",
            "mixer-output",
            "mixer-afs",
        ],
    ),
    (
        "sheet-03-track-menu-variants.png",
        "03 / TRACK MENU (ALL 7 STATES, 800x480)",
        4,
        [
            "track-menu-sample",
            "track-menu-shift",
            "track-menu-bypass",
            "track-menu-midi",
            "track-menu-thru",
            "track-menu-as1",
            "track-menu-plugin",
        ],
    ),
    (
        "sheet-04-track-modules-and-sampling.png",
        "04 / ALL 13 TRACK MODULE SCREENS & SAMPLING (800x480)",
        4,
        [
            "mod-playback",
            "mod-set-scale",
            "mod-set-slice",
            "mod-browse",
            "mod-amp-envelope",
            "mod-lfo",
            "mod-sequence",
            "mod-motion",
            "mod-midi-note",
            "mod-midi-cc1",
            "mod-midi-cc2",
            "mod-midi-set-scale",
            "mod-plugin",
            "sampling-edit",
            "sampling-live",
        ],
    ),
    (
        "sheet-05-project-and-utility-hub.png",
        "05 / PROJECT, RENDER & UTILITY HUB + 8 CATEGORIES (800x480)",
        4,
        [
            "proj-main",
            "proj-open",
            "proj-delete",
            "proj-import-scene",
            "proj-render-audio",
            "util-hub",
            "util-playback",
            "util-sync",
            "util-midi",
            "util-pads",
            "util-audio",
            "util-display",
            "util-system",
            "util-info",
        ],
    ),
    (
        "sheet-06-utility-subpages-and-conditionals.png",
        "06 / UTILITY SUB-PAGES & 5 CONDITIONALS (800x480)",
        4,
        [
            "util-chmap-in",
            "util-chmap-out",
            "util-midi-ports",
            "util-controllers",
            "util-strip-user1",
            "util-strip-user2",
            "util-touch-cal",
            "util-library",
            "util-audio-device",
            "util-output-map",
            "util-keyboard-map",
        ],
    ),
    (
        "sheet-07-bars-and-chrome-atlas.png",
        "07 / BARS & CHROME ATLAS (FULL + CROPPED 1:1/2x COMPARISONS)",
        5,
        [
            "bar-status-dsp-norm-toast",
            "bar-status-dsp-warn-caution",
            "bar-status-mute-badge",
            "bar-status-solo-badge",
            "bar-status-deep-ellipsis",
            "bar-context-back-menu",
            "bar-context-track",
            "bar-context-type-bypass",
            "bar-context-preset-card",
            "bar-strip-plock-step",
        ],
    ),
    (
        "sheet-08-popups-and-overlays.png",
        "08 / POPUPS & OVERLAYS (800x480)",
        4,
        [
            "pop-bpm-quantize",
            "pop-copy-track-to-track",
            "pop-copy-track-to-scene",
            "pop-copy-scene-to-scene",
            "pop-confirm-delete-track",
            "pop-fx-select",
            "pop-track-type",
            "pop-sampling-source",
            "pop-confirm-mass-storage",
            "pop-dialog-keyboard",
            "pop-message-standby",
            "pop-progress",
        ],
    ),
]


def load_font(name: str, size: int) -> ImageFont.FreeTypeFont:
    path = FONTS / name
    if path.exists():
        return ImageFont.truetype(str(path), size)
    return ImageFont.load_default()


def parse_capture(capture_path: Path):
    """Parse capture script into ordered list of (shot_name, screen_id)."""
    current_screen = "home"
    shots = []
    for raw_line in capture_path.read_text(encoding="utf-8").splitlines():
        line = raw_line.split("#", 1)[0].strip()
        if not line:
            continue
        parts = line.split()
        verb = parts[0]
        if verb in ("open", "expect") and len(parts) >= 2:
            current_screen = parts[1]
        elif verb == "home":
            current_screen = "home"
        elif verb == "shot" and len(parts) >= 2:
            shots.append((parts[1], current_screen))
    return shots


def convert_ppms(raw_dir: Path, screens_dir: Path, expected_shots):
    screens_dir.mkdir(parents=True, exist_ok=True)
    shot_meta = {}
    for shot_name, screen_id in expected_shots:
        ppm_path = raw_dir / f"{shot_name}.ppm"
        if not ppm_path.exists():
            raise FileNotFoundError(f"Missing raw capture: {ppm_path}")
        png_path = screens_dir / f"{shot_name}.png"
        with Image.open(ppm_path) as im:
            rgb = im.convert("RGB")
            rgb.save(png_path, format="PNG", optimize=True)
            shot_meta[shot_name] = {
                "name": shot_name,
                "screen_id": screen_id,
                "width": rgb.width,
                "height": rgb.height,
                "file": f"screens/{shot_name}.png",
            }
    return shot_meta


def build_grid_sheet(title: str, cols: int, shot_names, screens_dir: Path, shot_meta, out_path: Path):
    f_title = load_font("Inter-SemiBold.subset.ttf", 28)
    f_label = load_font("JetBrainsMono-Regular.subset.ttf", 18)
    f_sub = load_font("JetBrainsMono-Regular.subset.ttf", 14)

    pad = 28
    gap = 20
    header_h = 68
    card_w = 560
    card_h = int(round(card_w * 480 / 800))  # 336 px
    label_h = 54

    rows = math.ceil(len(shot_names) / cols)
    canvas_w = pad * 2 + cols * card_w + (cols - 1) * gap
    canvas_h = header_h + pad + rows * (card_h + label_h) + (rows - 1) * gap + pad

    canvas = Image.new("RGB", (canvas_w, canvas_h), BG)
    draw = ImageDraw.Draw(canvas)
    draw.rectangle((0, 0, canvas_w, header_h), fill=SURFACE1)
    draw.line((0, header_h, canvas_w, header_h), fill=BORDER, width=2)
    draw.text((pad, 20), title, font=f_title, fill=TEXT1)
    draw.text((canvas_w - pad, 26), f"{len(shot_names)} shots", font=f_label, fill=ACCENT, anchor="ra")

    for idx, name in enumerate(shot_names):
        r, c = divmod(idx, cols)
        x = pad + c * (card_w + gap)
        y = header_h + pad + r * (card_h + label_h + gap)
        draw.rounded_rectangle((x - 2, y - 2, x + card_w + 1, y + card_h + label_h + 1), radius=8, fill=SURFACE2, outline=BORDER)
        with Image.open(screens_dir / f"{name}.png") as im:
            thumb = im.resize((card_w, card_h), Image.LANCZOS)
            canvas.paste(thumb, (x, y))
        screen_id = shot_meta[name]["screen_id"]
        draw.text((x + 12, y + card_h + 8), name, font=f_label, fill=TEXT1)
        draw.text((x + 12, y + card_h + 31), f"screen: {screen_id}", font=f_sub, fill=TEXT2)

    canvas.save(out_path, format="PNG", optimize=True)


def build_bars_atlas_sheet(title: str, shot_names, screens_dir: Path, shot_meta, out_path: Path):
    """Sheet 07: full-frame bar shots (top) + 2x sharp crops of StatusRow, ContextBar, KnobStrip, Left Rail, and sub-bars."""
    f_title = load_font("Inter-SemiBold.subset.ttf", 28)
    f_sec = load_font("Inter-SemiBold.subset.ttf", 22)
    f_label = load_font("JetBrainsMono-Regular.subset.ttf", 18)
    f_sub = load_font("JetBrainsMono-Regular.subset.ttf", 14)

    pad = 28
    gap = 18
    header_h = 68

    # Top grid: 5 cols x 2 rows of 480x288 thumbnails
    cols = 5
    card_w = 480
    card_h = 288
    label_h = 50
    top_rows = math.ceil(len(shot_names) / cols)
    top_h = top_rows * (card_h + label_h) + (top_rows - 1) * gap

    # Middle-bottom: 2x crops of 800px wide regions (PR-D2 compact chrome at 0.625 * 1280x768):
    #   StatusRow:  (0,   0, 800, 20)  (32 lpx)
    #   ContextBar: (0,  20, 800, 70)  (80 lpx)
    #   KnobStrip:  (0, 420, 800, 480) (96 lpx)
    #   Left Rail:  (10, 80, 114, 410) (160 lpx wide)
    #   Sub-bar:    Track Shift Bar (0, 345, 800, 395)
    status_items = [
        ("bar-status-dsp-norm-toast", "StatusRow: Playing + DSP 37% + Toast"),
        ("bar-status-dsp-warn-caution", "StatusRow: REC + DSP 92% WARN + Caution Chip"),
        ("bar-status-mute-badge", "StatusRow: MUTE Mode Badge + Mode Detail"),
        ("bar-status-solo-badge", "StatusRow: SOLO Held Badge"),
        ("bar-status-deep-ellipsis", "StatusRow: Deep Breadcrumb Ellipsis"),
        ("core-buses-tracks", "StatusRow: BUSES Matrix"),
    ]
    context_items = [
        ("core-home-global", "ContextBar: PR-D2 Menu (MIXER / BUSES / XY FX / SONG / UTILITY)"),
        ("bar-context-back-menu", "ContextBar: Back + Menu (Project)"),
        ("bar-context-track", "ContextBar: TrackContext (Playback)"),
        ("bar-context-type-bypass", "ContextBar: TrackTypeBypass (Bypass Active)"),
        ("bar-context-preset-card", "ContextBar: PresetCard (Track FX1)"),
        ("core-buses-tracks", "ContextBar: BUSES Active Tab"),
    ]
    strip_items = [
        ("core-home-rack-focused", "KnobStrip: Track Parameters (96 lpx)"),
        ("bar-strip-plock-step", "KnobStrip: Step 1 P-Lock Mod Tab"),
        ("core-device-fx-trk", "KnobStrip: Device FX (Studio EQ)"),
        ("core-buses-tracks", "KnobStrip: Auto-Collapsed (h=0)"),
    ]
    rail_items = [
        ("mod-playback", "Rail: Playback (160 lpx)"),
        ("mod-set-slice", "Rail: Set Slice"),
        ("unused-scene-manager-pattern", "Rail: SceneMgr Tabs"),
        ("sampling-edit", "Rail: Sampling Edit"),
        ("sampling-live", "Rail: Live Sampling"),
        ("core-arranger", "Rail: Arranger"),
        ("mixer-output", "Rail: Mixer Output"),
        ("mixer-afs", "Rail: AFS"),
    ]

    canvas_w = max(pad * 2 + cols * card_w + (cols - 1) * gap, pad * 2 + 1600 + 24 + 800)
    # Use a 2-column layout for the 800x* 1:1/1.4x crops: scale 1.45x -> 1160px wide so 2 cols fit in ~2472px
    grid_w = pad * 2 + cols * card_w + (cols - 1) * gap  # 2528 px
    crop_col_w = (grid_w - pad * 2 - gap) // 2  # ~1227 px
    crop_scale = crop_col_w / 800.0

    def scaled_h(px_h):
        return int(round(px_h * crop_scale))

    sec_gap = 36
    row_pad = 34  # caption above crop

    h_status = len(status_items) * (scaled_h(20) + row_pad)
    h_context = len(context_items) * (scaled_h(50) + row_pad)
    h_strip = len(strip_items) * (scaled_h(60) + row_pad)
    h_shift = scaled_h(50) + row_pad
    rail_w, rail_h = 104 * 2, 330 * 2  # 208 x 660 (2x crisp)
    rail_block_h = 44 + rail_h + 36

    col_left_h = 44 + h_status + 24 + 44 + h_strip
    col_right_h = 44 + h_context + 24 + 44 + h_shift
    middle_h = max(col_left_h, col_right_h)

    canvas_h = header_h + pad + top_h + sec_gap + middle_h + sec_gap + rail_block_h + pad

    canvas = Image.new("RGB", (grid_w, canvas_h), BG)
    draw = ImageDraw.Draw(canvas)
    draw.rectangle((0, 0, grid_w, header_h), fill=SURFACE1)
    draw.line((0, header_h, grid_w, header_h), fill=BORDER, width=2)
    draw.text((pad, 20), title, font=f_title, fill=TEXT1)
    draw.text((grid_w - pad, 26), f"{len(shot_names)} shots + cropped chrome comparisons", font=f_label, fill=ACCENT, anchor="ra")

    # Top full-frame grid
    for idx, name in enumerate(shot_names):
        r, c = divmod(idx, cols)
        x = pad + c * (card_w + gap)
        y = header_h + pad + r * (card_h + label_h + gap)
        draw.rounded_rectangle((x - 2, y - 2, x + card_w + 1, y + card_h + label_h + 1), radius=8, fill=SURFACE2, outline=BORDER)
        with Image.open(screens_dir / f"{name}.png") as im:
            canvas.paste(im.resize((card_w, card_h), Image.LANCZOS), (x, y))
        draw.text((x + 10, y + card_h + 6), name, font=f_label, fill=TEXT1)
        draw.text((x + 10, y + card_h + 28), f"screen: {shot_meta[name]['screen_id']}", font=f_sub, fill=TEXT2)

    mid_y0 = header_h + pad + top_h + sec_gap
    draw.line((pad, mid_y0 - 18, grid_w - pad, mid_y0 - 18), fill=BORDER, width=2)

    def draw_crop_stack(x0, y0, sec_title, items, crop_box):
        draw.text((x0, y0), sec_title, font=f_sec, fill=ACCENT)
        cy = y0 + 38
        ch = scaled_h(crop_box[3] - crop_box[1])
        for name, label in items:
            draw.text((x0, cy), f"{label}  [{name}]", font=f_sub, fill=TEXT2)
            cy += 22
            with Image.open(screens_dir / f"{name}.png") as im:
                region = im.crop(crop_box).resize((crop_col_w, ch), Image.NEAREST)
                canvas.paste(region, (x0, cy))
            draw.rectangle((x0 - 1, cy - 1, x0 + crop_col_w, cy + ch), outline=BORDER)
            cy += ch + 12
        return cy

    ly = draw_crop_stack(pad, mid_y0, "STATUS ROW CROPS (0..20px @ 1.5x)", status_items, (0, 0, 800, 20))
    draw_crop_stack(pad, ly + 20, "KNOB STRIP CROPS (420..480px @ 1.5x)", strip_items, (0, 420, 800, 480))

    rx = pad + crop_col_w + gap
    ry = draw_crop_stack(rx, mid_y0, "CONTEXT BAR CROPS (20..70px @ 1.5x)", context_items, (0, 20, 800, 70))
    draw_crop_stack(
        rx,
        ry + 20,
        "SUB-BAR CROP: TRACK SHIFT OVERLAY (345..395px @ 1.5x)",
        [("track-menu-shift", "TrackMenu Shift Action Bar")],
        (0, 345, 800, 395),
    )

    rail_y0 = mid_y0 + middle_h + sec_gap
    draw.line((pad, rail_y0 - 18, grid_w - pad, rail_y0 - 18), fill=BORDER, width=2)
    draw.text((pad, rail_y0), "LEFT RAIL CROPS (10..114 x 80..410px @ 2x)", font=f_sec, fill=ACCENT)
    rx0 = pad
    ry0 = rail_y0 + 38
    rail_gap = (grid_w - pad * 2 - len(rail_items) * rail_w) // max(1, len(rail_items) - 1)
    for idx, (name, label) in enumerate(rail_items):
        x = rx0 + idx * (rail_w + rail_gap)
        with Image.open(screens_dir / f"{name}.png") as im:
            crop = im.crop((10, 80, 114, 410)).resize((rail_w, rail_h), Image.NEAREST)
            canvas.paste(crop, (x, ry0))
        draw.rectangle((x - 1, ry0 - 1, x + rail_w, ry0 + rail_h), outline=BORDER)
        draw.text((x, ry0 + rail_h + 8), label, font=f_sub, fill=TEXT1)

    canvas.save(out_path, format="PNG", optimize=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--raw", required=True, type=Path, help="directory of raw PPM files")
    ap.add_argument("--capture", required=True, type=Path, help="path to all-screens-and-bars.capture")
    ap.add_argument("--out", required=True, type=Path, help="output directory for PNGs, sheets, manifest")
    args = ap.parse_args()

    shots = parse_capture(args.capture)
    covered = {screen_id for _, screen_id in shots}
    missing = [s for s in ALL_53_SCREENS if s not in covered]
    if missing:
        print(f"ERROR: {len(missing)}/53 ScreenSpec IDs missing from {args.capture}: {missing}", file=sys.stderr)
        return 1

    args.out.mkdir(parents=True, exist_ok=True)
    screens_dir = args.out / "screens"
    shot_meta = convert_ppms(args.raw, screens_dir, shots)

    # Also ensure every shot listed in SHEETS exists
    sheet_outputs = []
    for filename, title, cols, names in SHEETS:
        for n in names:
            if n not in shot_meta:
                print(f"ERROR: Sheet {filename} references missing shot '{n}'", file=sys.stderr)
                return 1
        out_path = args.out / filename
        if filename == "sheet-07-bars-and-chrome-atlas.png":
            build_bars_atlas_sheet(title, names, screens_dir, shot_meta, out_path)
        else:
            build_grid_sheet(title, cols, names, screens_dir, shot_meta, out_path)
        sheet_outputs.append({"file": filename, "title": title, "shot_count": len(names), "shots": names})

    manifest = {
        "resolution": f"{next(iter(shot_meta.values()))['width']}x{next(iter(shot_meta.values()))['height']}",
        "total_screens_registered": len(ALL_53_SCREENS),
        "screens_covered": len(ALL_53_SCREENS) - len(missing),
        "missing_screens": missing,
        "total_shots": len(shot_meta),
        "sheets": sheet_outputs,
        "shots": [shot_meta[name] for name, _ in shots],
    }
    (args.out / "audit-manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(f"build-ui-audit-sheets: 53/53 screens covered, {len(shot_meta)} PNGs, {len(sheet_outputs)} sheets -> {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
