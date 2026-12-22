#!/usr/bin/env python3
"""Convert 800x480 capture PPMs into PNGs, verify 54/54 ScreenSpec + catalog coverage, and build 12 audit sheets.

    python3 tools/media/build-ui-audit-sheets.py \
        --raw <ppm-dir> \
        --capture tools/media/all-screens-and-bars.capture \
        --catalog <ppm-dir>/catalog.json \
        --out <out-dir>
"""

import argparse
import json
import math
import struct
import sys
import zlib
from pathlib import Path

try:
    from PIL import Image, ImageDraw, ImageFont

    HAS_PIL = True
except ImportError:
    Image = None  # type: ignore[assignment]
    ImageDraw = None  # type: ignore[assignment]
    ImageFont = None  # type: ignore[assignment]
    HAS_PIL = False

ROOT = Path(__file__).resolve().parents[2]
FONTS = ROOT / "resources" / "fonts"

ALL_54_SCREENS = (
    "home",
    "device.matrix",
    "device.fx",
    "arranger",
    "xyfx",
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

ATLAS_PREFIX = "__atlas__"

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
            "core-xyfx",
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
        "sheet-07-popups-1.png",
        "07 / POPUPS-1 & REGISTERED OVERLAYS (800x480)",
        4,
        [
            "pop-bpm-quantize",
            "pop-track-type",
            "pop-copy-to-track",
            "pop-copy-to-scene",
            "pop-confirm-delete-track",
            "pop-copy-scene-to-scene",
            "pop-confirm-delete-scene",
            "pop-midi-channel",
            "pop-midi-bank-select",
            "pop-midi-prog-change",
            "pop-midi-scale-type",
            "pop-as1-bank-select",
            "pop-as1-prog-change",
            "pop-plugin-select",
            "pop-plugin-presets",
            "pop-fx1-ducker-type1",
            "pop-fx-plugin-select",
            "pop-fx-select",
            "pop-fx2-ducker-type1",
            "pop-track-source",
            "pop-playback-sample-edit",
            "pop-scale-type",
            "pop-slice-grid",
        ],
    ),
    (
        "sheet-08-popups-2.png",
        "08 / POPUPS-2 & REGISTERED OVERLAYS (800x480)",
        4,
        [
            "pop-lfo-shape",
            "pop-lfo-setting",
            "pop-lfo-destination",
            "pop-env-setting",
            "pop-motion-add-parameter",
            "pop-browse-filter-type",
            "pop-browse-setting",
            "pop-sampling-source",
            "pop-sampling-discard",
            "pop-sampling-edit-list",
            "pop-sampling-save-selection",
            "pop-touchstrip-pitch-range",
            "pop-touchstrip-select",
            "pop-touchstrip-delete",
            "pop-channelmap-reset-in",
            "pop-channelmap-reset-out",
            "pop-library-add",
            "pop-library-remove",
            "pop-controllers-profile",
            "pop-controllers-learn-control",
            "pop-confirm-mass-storage",
            "pop-scene-bpm-prompt",
        ],
    ),
    (
        "sheet-09-runtime-modals-toasts.png",
        "09 / RUNTIME MODALS, DIALOGS, KEYBOARD, PROGRESS & TOASTS (800x480)",
        4,
        [
            "rt-dialog-keyboard",
            "rt-dialog-error",
            "rt-message-info",
            "rt-message-caution",
            "rt-message-error",
            "rt-progress-0",
            "rt-progress-065",
            "rt-progress-1",
            "rt-toast-plain",
            "rt-toast-check",
            "rt-toast-info",
            "rt-toast-caution",
            "rt-toast-error",
            "rt-toast-progress",
            "rt-toast-long",
            "rt-preset-browser",
        ],
    ),
    (
        "sheet-10-fx-visuals.png",
        "10 / ALL 24 FX VISUALS (EFFECTPANEL, 800x480)",
        4,
        [
            "fx-autoFilter",
            "fx-chorus",
            "fx-compressor",
            "fx-distortion",
            "fx-ducker",
            "fx-flanger",
            "fx-gainTest",
            "fx-delay",
            "fx-lofi",
            "fx-masterLimiter",
            "fx-multiDelay",
            "fx-filter",
            "fx-multiReverb",
            "fx-none",
            "fx-eq2",
            "fx-phaser",
            "fx-plugin",
            "fx-reverb",
            "fx-saturator",
            "fx-delayBus",
            "fx-studioComp",
            "fx-studioEq",
            "fx-utility",
            "fx-vpitch",
        ],
    ),
    (
        "sheet-11-bars-and-chrome-atlas.png",
        "11 / BARS & CHROME ATLAS (FULL + CROPPED 1:1/2x COMPARISONS)",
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
        "sheet-12-icons-glyphs-atlas.png",
        "12 / ICON & GLYPH ATLAS SHEETS (800x480)",
        2,
        [
            "__atlas__icon-effects-sheet",
            "__atlas__icon-glyphs-sheet",
        ],
    ),
]

# Embedded 5x7 bitmap font (each entry is 7 rows of 5-bit patterns, MSB on left).
FONT_5X7 = {
    " ": (0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00),
    "!": (0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x04),
    '"': (0x0A, 0x0A, 0x00, 0x00, 0x00, 0x00, 0x00),
    "#": (0x0A, 0x0A, 0x1F, 0x0A, 0x1F, 0x0A, 0x0A),
    "$": (0x04, 0x0F, 0x14, 0x0E, 0x05, 0x1E, 0x04),
    "%": (0x18, 0x19, 0x02, 0x04, 0x08, 0x13, 0x03),
    "&": (0x0C, 0x12, 0x14, 0x08, 0x15, 0x12, 0x0D),
    "'": (0x04, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00),
    "(": (0x02, 0x04, 0x08, 0x08, 0x08, 0x04, 0x02),
    ")": (0x08, 0x04, 0x02, 0x02, 0x02, 0x04, 0x08),
    "*": (0x00, 0x0A, 0x04, 0x1F, 0x04, 0x0A, 0x00),
    "+": (0x00, 0x04, 0x04, 0x1F, 0x04, 0x04, 0x00),
    ",": (0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x08),
    "-": (0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00),
    ".": (0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x00),
    "/": (0x01, 0x01, 0x02, 0x04, 0x08, 0x10, 0x10),
    "0": (0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E),
    "1": (0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E),
    "2": (0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F),
    "3": (0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E),
    "4": (0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02),
    "5": (0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E),
    "6": (0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E),
    "7": (0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08),
    "8": (0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E),
    "9": (0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C),
    ":": (0x00, 0x04, 0x00, 0x00, 0x04, 0x00, 0x00),
    ";": (0x00, 0x04, 0x00, 0x00, 0x04, 0x04, 0x08),
    "<": (0x02, 0x04, 0x08, 0x10, 0x08, 0x04, 0x02),
    "=": (0x00, 0x00, 0x1F, 0x00, 0x1F, 0x00, 0x00),
    ">": (0x08, 0x04, 0x02, 0x01, 0x02, 0x04, 0x08),
    "?": (0x0E, 0x11, 0x01, 0x02, 0x04, 0x00, 0x04),
    "@": (0x0E, 0x11, 0x17, 0x15, 0x17, 0x10, 0x0E),
    "A": (0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11),
    "B": (0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E),
    "C": (0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E),
    "D": (0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C),
    "E": (0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F),
    "F": (0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10),
    "G": (0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F),
    "H": (0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11),
    "I": (0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E),
    "J": (0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C),
    "K": (0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11),
    "L": (0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F),
    "M": (0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11),
    "N": (0x11, 0x11, 0x19, 0x15, 0x13, 0x11, 0x11),
    "O": (0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E),
    "P": (0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10),
    "Q": (0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D),
    "R": (0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11),
    "S": (0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E),
    "T": (0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04),
    "U": (0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E),
    "V": (0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04),
    "W": (0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11),
    "X": (0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11),
    "Y": (0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04),
    "Z": (0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F),
    "[": (0x0E, 0x08, 0x08, 0x08, 0x08, 0x08, 0x0E),
    "\\": (0x10, 0x10, 0x08, 0x04, 0x02, 0x01, 0x01),
    "]": (0x0E, 0x02, 0x02, 0x02, 0x02, 0x02, 0x0E),
    "^": (0x04, 0x0A, 0x11, 0x00, 0x00, 0x00, 0x00),
    "_": (0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F),
    "`": (0x08, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00),
    "a": (0x00, 0x00, 0x0E, 0x01, 0x0F, 0x11, 0x0F),
    "b": (0x10, 0x10, 0x16, 0x19, 0x11, 0x11, 0x1E),
    "c": (0x00, 0x00, 0x0E, 0x11, 0x10, 0x11, 0x0E),
    "d": (0x01, 0x01, 0x0D, 0x13, 0x11, 0x11, 0x0F),
    "e": (0x00, 0x00, 0x0E, 0x11, 0x1F, 0x10, 0x0E),
    "f": (0x06, 0x09, 0x08, 0x1C, 0x08, 0x08, 0x08),
    "g": (0x00, 0x0F, 0x11, 0x11, 0x0F, 0x01, 0x0E),
    "h": (0x10, 0x10, 0x16, 0x19, 0x11, 0x11, 0x11),
    "i": (0x04, 0x00, 0x0C, 0x04, 0x04, 0x04, 0x0E),
    "j": (0x02, 0x00, 0x06, 0x02, 0x02, 0x12, 0x0C),
    "k": (0x10, 0x10, 0x12, 0x14, 0x18, 0x14, 0x12),
    "l": (0x0C, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E),
    "m": (0x00, 0x00, 0x1A, 0x15, 0x15, 0x11, 0x11),
    "n": (0x00, 0x00, 0x16, 0x19, 0x11, 0x11, 0x11),
    "o": (0x00, 0x00, 0x0E, 0x11, 0x11, 0x11, 0x0E),
    "p": (0x00, 0x00, 0x1E, 0x11, 0x1E, 0x10, 0x10),
    "q": (0x00, 0x00, 0x0F, 0x11, 0x0F, 0x01, 0x01),
    "r": (0x00, 0x00, 0x16, 0x19, 0x10, 0x10, 0x10),
    "s": (0x00, 0x00, 0x0E, 0x10, 0x0E, 0x01, 0x1E),
    "t": (0x08, 0x08, 0x1C, 0x08, 0x08, 0x09, 0x06),
    "u": (0x00, 0x00, 0x11, 0x11, 0x11, 0x13, 0x0D),
    "v": (0x00, 0x00, 0x11, 0x11, 0x11, 0x0A, 0x04),
    "w": (0x00, 0x00, 0x11, 0x11, 0x15, 0x15, 0x0A),
    "x": (0x00, 0x00, 0x11, 0x0A, 0x04, 0x0A, 0x11),
    "y": (0x00, 0x00, 0x11, 0x11, 0x0F, 0x01, 0x0E),
    "z": (0x00, 0x00, 0x1F, 0x02, 0x04, 0x08, 0x1F),
    "{": (0x02, 0x04, 0x04, 0x08, 0x04, 0x04, 0x02),
    "|": (0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04),
    "}": (0x08, 0x04, 0x04, 0x02, 0x04, 0x04, 0x08),
    "~": (0x00, 0x00, 0x08, 0x15, 0x02, 0x00, 0x00),
}

CHROME_ITEMS = {
    "status": [
        ("bar-status-dsp-norm-toast", "StatusRow: Playing + DSP 37% + Toast"),
        ("bar-status-dsp-warn-caution", "StatusRow: REC + DSP 92% WARN + Caution Chip"),
        ("bar-status-mute-badge", "StatusRow: MUTE Mode Badge + Mode Detail"),
        ("bar-status-solo-badge", "StatusRow: SOLO Held Badge"),
        ("bar-status-deep-ellipsis", "StatusRow: Deep Breadcrumb Ellipsis"),
        ("core-buses-tracks", "StatusRow: BUSES Matrix"),
    ],
    "context": [
        ("core-home-global", "ContextBar: PR-D2 Menu (MIXER / BUSES / XY FX / SONG / UTILITY)"),
        ("bar-context-back-menu", "ContextBar: Back + Menu (Project)"),
        ("bar-context-track", "ContextBar: TrackContext (Playback)"),
        ("bar-context-type-bypass", "ContextBar: TrackTypeBypass (Bypass Active)"),
        ("bar-context-preset-card", "ContextBar: PresetCard (Track FX1)"),
        ("core-buses-tracks", "ContextBar: BUSES Active Tab"),
    ],
    "strip": [
        ("core-home-rack-focused", "KnobStrip: Track Parameters (96 lpx)"),
        ("bar-strip-plock-step", "KnobStrip: Step 1 P-Lock Mod Tab"),
        ("core-device-fx-trk", "KnobStrip: Device FX (Studio EQ)"),
        ("core-buses-tracks", "KnobStrip: Auto-Collapsed (h=0)"),
    ],
    "rail": [
        ("mod-playback", "Rail: Playback (160 lpx)"),
        ("mod-set-slice", "Rail: Set Slice"),
        ("unused-scene-manager-pattern", "Rail: SceneMgr Tabs"),
        ("sampling-edit", "Rail: Sampling Edit"),
        ("sampling-live", "Rail: Live Sampling"),
        ("core-arranger", "Rail: Arranger"),
        ("mixer-output", "Rail: Mixer Output"),
        ("mixer-afs", "Rail: AFS"),
    ],
}


def parse_ppm(path: Path) -> tuple[int, int, bytes]:
    data = path.read_bytes()
    n = len(data)
    pos = 0

    def next_token() -> bytes:
        nonlocal pos
        while pos < n:
            b = data[pos]
            if b in (9, 10, 13, 32):
                pos += 1
            elif b == 35:  # '#'
                while pos < n and data[pos] != 10:
                    pos += 1
            else:
                break
        start = pos
        while pos < n and data[pos] not in (9, 10, 13, 32, 35):
            pos += 1
        return data[start:pos]

    magic = next_token()
    if magic != b"P6":
        raise ValueError(f"Unsupported PPM format in {path}: {magic!r}")
    w = int(next_token())
    h = int(next_token())
    maxval = int(next_token())
    if maxval != 255 or w <= 0 or h <= 0:
        raise ValueError(f"Invalid PPM header in {path}: {w}x{h} max={maxval}")
    if pos >= n or data[pos] not in (9, 10, 13, 32):
        raise ValueError(f"Missing PPM whitespace before raster in {path}")
    pos += 1
    expected = w * h * 3
    pixels = data[pos : pos + expected]
    if len(pixels) != expected:
        raise ValueError(f"Truncated PPM raster in {path}: got {len(pixels)}, expected {expected}")
    return w, h, pixels


def encode_png(w: int, h: int, rgb: bytes | bytearray) -> bytes:
    stride = w * 3
    raw = bytearray((stride + 1) * h)
    mv = memoryview(rgb)
    for y in range(h):
        dst_off = y * (stride + 1)
        raw[dst_off] = 0
        raw[dst_off + 1 : dst_off + 1 + stride] = mv[y * stride : (y + 1) * stride]

    def chunk(tag: bytes, payload: bytes) -> bytes:
        crc = zlib.crc32(tag + payload) & 0xFFFFFFFF
        return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", crc)

    ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    idat = zlib.compress(bytes(raw), level=6)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", idat) + chunk(b"IEND", b"")


def _paeth(a: int, b: int, c: int) -> int:
    p = a + b - c
    pa = abs(p - a)
    pb = abs(p - b)
    pc = abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    if pb <= pc:
        return b
    return c


def read_png_rgb(path: Path) -> tuple[int, int, bytes]:
    data = path.read_bytes()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"Not a PNG file: {path}")
    pos = 8
    w = h = bit_depth = color_type = 0
    idat_parts: list[bytes] = []
    while pos + 8 <= len(data):
        length, ctype = struct.unpack(">I4s", data[pos : pos + 8])
        pos += 8
        payload = data[pos : pos + length]
        pos += length + 4  # skip CRC
        if ctype == b"IHDR":
            w, h, bit_depth, color_type, _comp, _flt, _interlace = struct.unpack(">IIBBBBB", payload)
        elif ctype == b"IDAT":
            idat_parts.append(payload)
        elif ctype == b"IEND":
            break
    if bit_depth != 8 or color_type not in (2, 6):
        raise ValueError(f"Unsupported PNG format in {path}: bit_depth={bit_depth}, color_type={color_type}")
    bpp = 3 if color_type == 2 else 4
    stride = w * bpp
    raw = zlib.decompress(b"".join(idat_parts))
    out = bytearray(w * h * 3)
    prev = bytearray(stride)
    for y in range(h):
        row_off = y * (stride + 1)
        flt = raw[row_off]
        cur = bytearray(raw[row_off + 1 : row_off + 1 + stride])
        if flt == 1:
            for i in range(bpp, stride):
                cur[i] = (cur[i] + cur[i - bpp]) & 0xFF
        elif flt == 2:
            for i in range(stride):
                cur[i] = (cur[i] + prev[i]) & 0xFF
        elif flt == 3:
            for i in range(stride):
                left = cur[i - bpp] if i >= bpp else 0
                cur[i] = (cur[i] + ((left + prev[i]) >> 1)) & 0xFF
        elif flt == 4:
            for i in range(stride):
                left = cur[i - bpp] if i >= bpp else 0
                up = prev[i]
                up_left = prev[i - bpp] if i >= bpp else 0
                cur[i] = (cur[i] + _paeth(left, up, up_left)) & 0xFF
        elif flt != 0:
            raise ValueError(f"Unsupported PNG filter {flt} in {path}")
        if bpp == 3:
            out[y * w * 3 : (y + 1) * w * 3] = cur
        else:
            dst_base = y * w * 3
            for x in range(w):
                out[dst_base + x * 3 : dst_base + x * 3 + 3] = cur[x * 4 : x * 4 + 3]
        prev = cur
    return w, h, bytes(out)


class StdlibCanvas:
    """Minimal zero-dependency RGB canvas with nearest-neighbour scaling and 5x7 bitmap text."""

    def __init__(self, width: int, height: int, fill: tuple[int, int, int]) -> None:
        self.width = width
        self.height = height
        self.buf = bytearray(bytes(fill) * (width * height))

    def fill_rect(self, x0: int, y0: int, x1: int, y1: int, color: tuple[int, int, int]) -> None:
        cx0 = max(0, x0)
        cy0 = max(0, y0)
        cx1 = min(self.width, x1)
        cy1 = min(self.height, y1)
        if cx0 >= cx1 or cy0 >= cy1:
            return
        span = bytes(color) * (cx1 - cx0)
        row_bytes = len(span)
        for y in range(cy0, cy1):
            off = (y * self.width + cx0) * 3
            self.buf[off : off + row_bytes] = span

    def stroke_rect(self, x0: int, y0: int, x1: int, y1: int, color: tuple[int, int, int], width: int = 1) -> None:
        self.fill_rect(x0, y0, x1, y0 + width, color)
        self.fill_rect(x0, y1 - width, x1, y1, color)
        self.fill_rect(x0, y0, x0 + width, y1, color)
        self.fill_rect(x1 - width, y0, x1, y1, color)

    def hline(self, x0: int, x1: int, y: int, color: tuple[int, int, int], width: int = 1) -> None:
        self.fill_rect(x0, y, x1, y + width, color)

    def blit_scaled(
        self,
        src_w: int,
        src_h: int,
        src_rgb: bytes,
        dst_x: int,
        dst_y: int,
        dst_w: int,
        dst_h: int,
        crop_box: tuple[int, int, int, int] | None = None,
    ) -> None:
        if dst_w <= 0 or dst_h <= 0:
            return
        if crop_box is None:
            sx0, sy0, sx1, sy1 = 0, 0, src_w, src_h
        else:
            sx0, sy0, sx1, sy1 = crop_box
        cw = max(1, sx1 - sx0)
        ch = max(1, sy1 - sy0)
        src_x_off = [min(src_w - 1, sx0 + (dx * cw) // dst_w) * 3 for dx in range(dst_w)]
        row_buf = bytearray(dst_w * 3)
        for dy in range(dst_h):
            yy = dst_y + dy
            if yy < 0 or yy >= self.height:
                continue
            sy = min(src_h - 1, sy0 + (dy * ch) // dst_h)
            row_src_base = sy * src_w * 3
            for dx, x_off in enumerate(src_x_off):
                p = row_src_base + x_off
                row_buf[dx * 3 : dx * 3 + 3] = src_rgb[p : p + 3]
            dst_off = (yy * self.width + dst_x) * 3
            self.buf[dst_off : dst_off + dst_w * 3] = row_buf

    def text(
        self,
        x: int,
        y: int,
        label: str,
        color: tuple[int, int, int],
        scale: int = 2,
        anchor: str = "la",
    ) -> None:
        if not label:
            return
        adv = 6 * scale
        total_w = len(label) * adv - scale
        if anchor == "ra":
            x -= total_w
        c_bytes = bytes(color)
        for ch in label:
            glyph = FONT_5X7.get(ch, FONT_5X7.get(ch.upper(), FONT_5X7["?"]))
            for gy, bits in enumerate(glyph):
                if bits == 0:
                    continue
                for gx in range(5):
                    if bits & (1 << (4 - gx)):
                        px0 = x + gx * scale
                        py0 = y + gy * scale
                        for sy in range(scale):
                            yy = py0 + sy
                            if yy < 0 or yy >= self.height:
                                continue
                            for sx in range(scale):
                                xx = px0 + sx
                                if 0 <= xx < self.width:
                                    off = (yy * self.width + xx) * 3
                                    self.buf[off : off + 3] = c_bytes
            x += adv

    def save_png(self, out_path: Path) -> None:
        out_path.write_bytes(encode_png(self.width, self.height, self.buf))


def load_font(name: str, size: int):
    if not HAS_PIL:
        return None
    path = FONTS / name
    if path.exists():
        return ImageFont.truetype(str(path), size)
    return ImageFont.load_default()


def parse_capture_details(capture_path: Path):
    """Parse capture script into (shots, covered_screens, covered_popups, covered_effects)."""
    current_screen = "home"
    shots: list[tuple[str, str]] = []
    covered_screens: set[str] = set()
    covered_popups: set[str] = set()
    covered_effects: set[str] = set()

    for raw_line in capture_path.read_text(encoding="utf-8").splitlines():
        line = raw_line.split("#", 1)[0].strip()
        if not line:
            continue
        parts = line.split()
        verb = parts[0]
        if verb == "open" and len(parts) >= 2:
            current_screen = parts[1]
            covered_screens.add(current_screen)
        elif verb == "expect" and len(parts) >= 2:
            if parts[1] == "popup" and len(parts) >= 3:
                covered_popups.add(parts[2])
            elif parts[1] != "popup":
                current_screen = parts[1]
                covered_screens.add(current_screen)
        elif verb == "home":
            current_screen = "home"
            covered_screens.add("home")
        elif verb == "popup" and len(parts) >= 2:
            covered_popups.add(parts[1])
        elif verb == "effect" and len(parts) >= 3:
            covered_effects.add(parts[2])
        elif verb == "shot" and len(parts) >= 2:
            shots.append((parts[1], current_screen))
    return shots, covered_screens, covered_popups, covered_effects


def parse_capture(capture_path: Path):
    """Parse capture script into ordered list of (shot_name, screen_id)."""
    shots, _screens, _popups, _effects = parse_capture_details(capture_path)
    return shots


def convert_single_ppm(ppm_path: Path, png_path: Path) -> tuple[int, int]:
    if not ppm_path.exists():
        raise FileNotFoundError(f"Missing raw capture: {ppm_path}")
    if HAS_PIL:
        with Image.open(ppm_path) as im:
            rgb = im.convert("RGB")
            rgb.save(png_path, format="PNG", optimize=True)
            return rgb.width, rgb.height
    w, h, pixels = parse_ppm(ppm_path)
    png_path.write_bytes(encode_png(w, h, pixels))
    return w, h


def convert_ppms(raw_dir: Path, screens_dir: Path, expected_shots):
    screens_dir.mkdir(parents=True, exist_ok=True)
    shot_meta = {}
    for shot_name, screen_id in expected_shots:
        ppm_path = raw_dir / f"{shot_name}.ppm"
        png_path = screens_dir / f"{shot_name}.png"
        w, h = convert_single_ppm(ppm_path, png_path)
        shot_meta[shot_name] = {
            "name": shot_name,
            "screen_id": screen_id,
            "width": w,
            "height": h,
            "file": f"screens/{shot_name}.png",
        }
    return shot_meta


def _resolve_image_path(name: str, screens_dir: Path) -> Path:
    if name.startswith(ATLAS_PREFIX):
        stem = name[len(ATLAS_PREFIX) :]
        return screens_dir / f"{stem}.png"
    return screens_dir / f"{name}.png"


def _screen_id_for(name: str, shot_meta: dict) -> str:
    if name.startswith(ATLAS_PREFIX):
        return "atlas"
    return shot_meta[name]["screen_id"]


def build_grid_sheet(title: str, cols: int, shot_names, screens_dir: Path, shot_meta, out_path: Path) -> None:
    pad = 28
    gap = 20
    header_h = 68
    card_w = 560
    card_h = int(round(card_w * 480 / 800))  # 336 px
    label_h = 54

    rows = math.ceil(len(shot_names) / cols)
    canvas_w = pad * 2 + cols * card_w + (cols - 1) * gap
    canvas_h = header_h + pad + rows * (card_h + label_h) + (rows - 1) * gap + pad

    if HAS_PIL:
        f_title = load_font("Inter-SemiBold.subset.ttf", 28)
        f_label = load_font("JetBrainsMono-Regular.subset.ttf", 18)
        f_sub = load_font("JetBrainsMono-Regular.subset.ttf", 14)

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
            draw.rounded_rectangle(
                (x - 2, y - 2, x + card_w + 1, y + card_h + label_h + 1),
                radius=8,
                fill=SURFACE2,
                outline=BORDER,
            )
            with Image.open(_resolve_image_path(name, screens_dir)) as im:
                thumb = im.resize((card_w, card_h), Image.LANCZOS)
                canvas.paste(thumb, (x, y))
            draw.text((x + 12, y + card_h + 8), name, font=f_label, fill=TEXT1)
            draw.text((x + 12, y + card_h + 31), f"screen: {_screen_id_for(name, shot_meta)}", font=f_sub, fill=TEXT2)

        canvas.save(out_path, format="PNG", optimize=True)
        return

    canvas = StdlibCanvas(canvas_w, canvas_h, BG)
    canvas.fill_rect(0, 0, canvas_w, header_h, SURFACE1)
    canvas.hline(0, canvas_w, header_h, BORDER, width=2)
    canvas.text(pad, 24, title, TEXT1, scale=3)
    canvas.text(canvas_w - pad, 27, f"{len(shot_names)} shots", ACCENT, scale=2, anchor="ra")

    for idx, name in enumerate(shot_names):
        r, c = divmod(idx, cols)
        x = pad + c * (card_w + gap)
        y = header_h + pad + r * (card_h + label_h + gap)
        canvas.fill_rect(x - 2, y - 2, x + card_w + 2, y + card_h + label_h + 2, SURFACE2)
        canvas.stroke_rect(x - 2, y - 2, x + card_w + 2, y + card_h + label_h + 2, BORDER, width=1)
        sw, sh, srgb = read_png_rgb(_resolve_image_path(name, screens_dir))
        canvas.blit_scaled(sw, sh, srgb, x, y, card_w, card_h)
        canvas.text(x + 12, y + card_h + 10, name, TEXT1, scale=2)
        canvas.text(x + 12, y + card_h + 33, f"screen: {_screen_id_for(name, shot_meta)}", TEXT2, scale=1)

    canvas.save_png(out_path)


def build_bars_atlas_sheet(title: str, shot_names, screens_dir: Path, shot_meta, out_path: Path) -> None:
    """Bars & Chrome atlas: full-frame bar shots (top) + sharp crops of StatusRow, ContextBar, KnobStrip, and Rail."""
    pad = 28
    gap = 18
    header_h = 68

    cols = 5
    card_w = 480
    card_h = 288
    label_h = 50
    top_rows = math.ceil(len(shot_names) / cols)
    top_h = top_rows * (card_h + label_h) + (top_rows - 1) * gap

    status_items = CHROME_ITEMS["status"]
    context_items = CHROME_ITEMS["context"]
    strip_items = CHROME_ITEMS["strip"]
    rail_items = CHROME_ITEMS["rail"]

    grid_w = pad * 2 + cols * card_w + (cols - 1) * gap  # 2528 px
    crop_col_w = (grid_w - pad * 2 - gap) // 2
    crop_scale = crop_col_w / 800.0

    def scaled_h(px_h: int) -> int:
        return int(round(px_h * crop_scale))

    sec_gap = 36
    row_pad = 34

    h_status = len(status_items) * (scaled_h(20) + row_pad)
    h_context = len(context_items) * (scaled_h(50) + row_pad)
    h_strip = len(strip_items) * (scaled_h(60) + row_pad)
    h_shift = scaled_h(50) + row_pad
    rail_w, rail_h = 104 * 2, 330 * 2
    rail_block_h = 44 + rail_h + 36

    col_left_h = 44 + h_status + 24 + 44 + h_strip
    col_right_h = 44 + h_context + 24 + 44 + h_shift
    middle_h = max(col_left_h, col_right_h)

    canvas_h = header_h + pad + top_h + sec_gap + middle_h + sec_gap + rail_block_h + pad

    if HAS_PIL:
        f_title = load_font("Inter-SemiBold.subset.ttf", 28)
        f_sec = load_font("Inter-SemiBold.subset.ttf", 22)
        f_label = load_font("JetBrainsMono-Regular.subset.ttf", 18)
        f_sub = load_font("JetBrainsMono-Regular.subset.ttf", 14)

        canvas = Image.new("RGB", (grid_w, canvas_h), BG)
        draw = ImageDraw.Draw(canvas)
        draw.rectangle((0, 0, grid_w, header_h), fill=SURFACE1)
        draw.line((0, header_h, grid_w, header_h), fill=BORDER, width=2)
        draw.text((pad, 20), title, font=f_title, fill=TEXT1)
        draw.text(
            (grid_w - pad, 26),
            f"{len(shot_names)} shots + cropped chrome comparisons",
            font=f_label,
            fill=ACCENT,
            anchor="ra",
        )

        for idx, name in enumerate(shot_names):
            r, c = divmod(idx, cols)
            x = pad + c * (card_w + gap)
            y = header_h + pad + r * (card_h + label_h + gap)
            draw.rounded_rectangle(
                (x - 2, y - 2, x + card_w + 1, y + card_h + label_h + 1),
                radius=8,
                fill=SURFACE2,
                outline=BORDER,
            )
            with Image.open(screens_dir / f"{name}.png") as im:
                canvas.paste(im.resize((card_w, card_h), Image.LANCZOS), (x, y))
            draw.text((x + 10, y + card_h + 6), name, font=f_label, fill=TEXT1)
            draw.text((x + 10, y + card_h + 28), f"screen: {shot_meta[name]['screen_id']}", font=f_sub, fill=TEXT2)

        mid_y0 = header_h + pad + top_h + sec_gap
        draw.line((pad, mid_y0 - 18, grid_w - pad, mid_y0 - 18), fill=BORDER, width=2)

        def draw_crop_stack_pil(x0, y0, sec_title, items, crop_box):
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

        ly = draw_crop_stack_pil(pad, mid_y0, "STATUS ROW CROPS (0..20px @ 1.5x)", status_items, (0, 0, 800, 20))
        draw_crop_stack_pil(pad, ly + 20, "KNOB STRIP CROPS (420..480px @ 1.5x)", strip_items, (0, 420, 800, 480))

        rx = pad + crop_col_w + gap
        ry = draw_crop_stack_pil(rx, mid_y0, "CONTEXT BAR CROPS (20..70px @ 1.5x)", context_items, (0, 20, 800, 70))
        draw_crop_stack_pil(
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
        return

    canvas = StdlibCanvas(grid_w, canvas_h, BG)
    canvas.fill_rect(0, 0, grid_w, header_h, SURFACE1)
    canvas.hline(0, grid_w, header_h, BORDER, width=2)
    canvas.text(pad, 24, title, TEXT1, scale=3)
    canvas.text(
        grid_w - pad,
        27,
        f"{len(shot_names)} shots + cropped chrome comparisons",
        ACCENT,
        scale=2,
        anchor="ra",
    )

    img_cache: dict[str, tuple[int, int, bytes]] = {}

    def get_img(name: str) -> tuple[int, int, bytes]:
        if name not in img_cache:
            img_cache[name] = read_png_rgb(screens_dir / f"{name}.png")
        return img_cache[name]

    for idx, name in enumerate(shot_names):
        r, c = divmod(idx, cols)
        x = pad + c * (card_w + gap)
        y = header_h + pad + r * (card_h + label_h + gap)
        canvas.fill_rect(x - 2, y - 2, x + card_w + 2, y + card_h + label_h + 2, SURFACE2)
        canvas.stroke_rect(x - 2, y - 2, x + card_w + 2, y + card_h + label_h + 2, BORDER, width=1)
        sw, sh, srgb = get_img(name)
        canvas.blit_scaled(sw, sh, srgb, x, y, card_w, card_h)
        canvas.text(x + 10, y + card_h + 8, name, TEXT1, scale=2)
        canvas.text(x + 10, y + card_h + 30, f"screen: {shot_meta[name]['screen_id']}", TEXT2, scale=1)

    mid_y0 = header_h + pad + top_h + sec_gap
    canvas.hline(pad, grid_w - pad, mid_y0 - 18, BORDER, width=2)

    def draw_crop_stack_std(
        x0: int,
        y0: int,
        sec_title: str,
        items: list[tuple[str, str]],
        crop_box: tuple[int, int, int, int],
    ) -> int:
        canvas.text(x0, y0, sec_title, ACCENT, scale=2)
        cy = y0 + 38
        ch = scaled_h(crop_box[3] - crop_box[1])
        for name, label in items:
            canvas.text(x0, cy, f"{label}  [{name}]", TEXT2, scale=1)
            cy += 22
            sw, sh, srgb = get_img(name)
            canvas.blit_scaled(sw, sh, srgb, x0, cy, crop_col_w, ch, crop_box=crop_box)
            canvas.stroke_rect(x0 - 1, cy - 1, x0 + crop_col_w + 1, cy + ch + 1, BORDER, width=1)
            cy += ch + 12
        return cy

    ly = draw_crop_stack_std(pad, mid_y0, "STATUS ROW CROPS (0..20px @ 1.5x)", status_items, (0, 0, 800, 20))
    draw_crop_stack_std(pad, ly + 20, "KNOB STRIP CROPS (420..480px @ 1.5x)", strip_items, (0, 420, 800, 480))

    rx = pad + crop_col_w + gap
    ry = draw_crop_stack_std(rx, mid_y0, "CONTEXT BAR CROPS (20..70px @ 1.5x)", context_items, (0, 20, 800, 70))
    draw_crop_stack_std(
        rx,
        ry + 20,
        "SUB-BAR CROP: TRACK SHIFT OVERLAY (345..395px @ 1.5x)",
        [("track-menu-shift", "TrackMenu Shift Action Bar")],
        (0, 345, 800, 395),
    )

    rail_y0 = mid_y0 + middle_h + sec_gap
    canvas.hline(pad, grid_w - pad, rail_y0 - 18, BORDER, width=2)
    canvas.text(pad, rail_y0, "LEFT RAIL CROPS (10..114 x 80..410px @ 2x)", ACCENT, scale=2)
    rx0 = pad
    ry0 = rail_y0 + 38
    rail_gap = (grid_w - pad * 2 - len(rail_items) * rail_w) // max(1, len(rail_items) - 1)
    for idx, (name, label) in enumerate(rail_items):
        x = rx0 + idx * (rail_w + rail_gap)
        sw, sh, srgb = get_img(name)
        canvas.blit_scaled(sw, sh, srgb, x, ry0, rail_w, rail_h, crop_box=(10, 80, 114, 410))
        canvas.stroke_rect(x - 1, ry0 - 1, x + rail_w + 1, ry0 + rail_h + 1, BORDER, width=1)
        canvas.text(x, ry0 + rail_h + 8, label, TEXT1, scale=1)

    canvas.save_png(out_path)


def _load_catalog(catalog_path: Path | None):
    if catalog_path is None:
        return list(ALL_54_SCREENS), [], [], False
    if not catalog_path.is_file():
        raise FileNotFoundError(f"Catalog file not found: {catalog_path}")
    data = json.loads(catalog_path.read_text(encoding="utf-8"))
    screens = list(dict.fromkeys(str(s) for s in data.get("screens", [])))
    popups = list(dict.fromkeys(str(p) for p in data.get("popups", [])))
    effects = list(
        dict.fromkeys(str(e["id"] if isinstance(e, dict) else e) for e in data.get("effects", []))
    )
    return screens, popups, effects, True


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--raw", required=True, type=Path, help="directory of raw PPM files")
    ap.add_argument("--capture", required=True, type=Path, help="path to all-screens-and-bars.capture")
    ap.add_argument("--catalog", default=None, type=Path, help="optional catalog.json for dynamic parity")
    ap.add_argument("--out", required=True, type=Path, help="output directory for PNGs, sheets, manifest")
    args = ap.parse_args()

    try:
        expected_screens, expected_popups, expected_effects, catalog_used = _load_catalog(args.catalog)
    except (OSError, json.JSONDecodeError) as exc:
        print(f"ERROR: failed to load catalog {args.catalog}: {exc}", file=sys.stderr)
        return 1

    shots, covered_screens, covered_popups, covered_effects = parse_capture_details(args.capture)
    missing_screens = [s for s in expected_screens if s not in covered_screens]
    missing_popups = [p for p in expected_popups if p not in covered_popups]
    missing_effects = [e for e in expected_effects if e not in covered_effects]

    if missing_screens:
        print(
            f"ERROR: {len(missing_screens)}/{len(expected_screens)} ScreenSpec IDs missing from {args.capture}: "
            f"{missing_screens}",
            file=sys.stderr,
        )
        return 1
    if missing_popups:
        print(
            f"ERROR: {len(missing_popups)}/{len(expected_popups)} PopupSpec IDs missing from {args.capture}: "
            f"{missing_popups}",
            file=sys.stderr,
        )
        return 1
    if missing_effects:
        print(
            f"ERROR: {len(missing_effects)}/{len(expected_effects)} Effect IDs missing from {args.capture}: "
            f"{missing_effects}",
            file=sys.stderr,
        )
        return 1

    args.out.mkdir(parents=True, exist_ok=True)
    screens_dir = args.out / "screens"
    shot_meta = convert_ppms(args.raw, screens_dir, shots)

    # Convert standalone atlas PPMs referenced by sheet 12.
    for _filename, _title, _cols, names in SHEETS:
        for n in names:
            if n.startswith(ATLAS_PREFIX):
                stem = n[len(ATLAS_PREFIX) :]
                convert_single_ppm(args.raw / f"{stem}.ppm", screens_dir / f"{stem}.png")
            elif n not in shot_meta:
                print(f"ERROR: Sheet {_filename} references missing shot '{n}'", file=sys.stderr)
                return 1

    sheet_outputs = []
    for filename, title, cols, names in SHEETS:
        out_path = args.out / filename
        if filename == "sheet-11-bars-and-chrome-atlas.png":
            build_bars_atlas_sheet(title, names, screens_dir, shot_meta, out_path)
        else:
            build_grid_sheet(title, cols, names, screens_dir, shot_meta, out_path)
        sheet_outputs.append({"file": filename, "title": title, "shot_count": len(names), "shots": names})

    first = next(iter(shot_meta.values()))
    manifest = {
        "resolution": f"{first['width']}x{first['height']}",
        "catalog_used": catalog_used,
        "total_screens_registered": len(expected_screens),
        "screens_covered": len(expected_screens) - len(missing_screens),
        "missing_screens": missing_screens,
        "total_popups_registered": len(expected_popups),
        "popups_covered": len(expected_popups) - len(missing_popups),
        "missing_popups": missing_popups,
        "total_effects_registered": len(expected_effects),
        "effects_covered": len(expected_effects) - len(missing_effects),
        "missing_effects": missing_effects,
        "total_shots": len(shot_meta),
        "sheets": sheet_outputs,
        "shots": [shot_meta[name] for name, _ in shots],
    }
    (args.out / "audit-manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(
        f"build-ui-audit-sheets: {manifest['screens_covered']}/{manifest['total_screens_registered']} screens, "
        f"{manifest['popups_covered']}/{manifest['total_popups_registered']} popups, "
        f"{manifest['effects_covered']}/{manifest['total_effects_registered']} effects, "
        f"{len(shot_meta)} PNGs, {len(sheet_outputs)} sheets -> {args.out}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
