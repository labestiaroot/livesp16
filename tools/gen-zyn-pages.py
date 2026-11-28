#!/usr/bin/env python3
"""Offline 6-encoder page compiler and Zynthian Oram plugin catalog generator.

Parses curated LV2 .ttl manifests (from dist/re-workspace/zynthian-upstream/zynthian-data/lv2-custom/
when present, or embedded curated fallback definitions when running standalone in CI), packs controls
by pg:group and lv2:displayPriority into banks of 6 encoders (BAR 1..4 compatible, labels <= 8 chars),
and emits zyn-catalog.json and zyn-ui-pages.json.

Usage:
  python3 tools/gen-zyn-pages.py --check
  python3 tools/gen-zyn-pages.py --out-dir <dir> [--ttl-dir <lv2-custom-dir>]
"""
import argparse
import json
import math
import pathlib
import re
import sys
from typing import Any, Dict, List, Optional, Tuple


SCHEMA_VERSION = 1
ENCODERS_PER_PAGE = 6
BARS_PER_BANK = 4
MAX_LABEL_LEN = 8

LV2_NS = "http://lv2plug.in/ns/lv2core#"
RDF_NS = "http://www.w3.org/1999/02/22-rdf-syntax-ns#"
RDFS_NS = "http://www.w3.org/2000/01/rdf-schema#"
DOAP_NS = "http://usefulinc.com/ns/doap#"
PG_NS = "http://lv2plug.in/ns/ext/port-groups#"
PPROP_NS = "http://lv2plug.in/ns/ext/port-props#"
PATCH_NS = "http://lv2plug.in/ns/ext/patch#"
PARAM_NS = "http://lv2plug.in/ns/ext/parameters#"
ATOM_NS = "http://lv2plug.in/ns/ext/atom#"

PLUGIN_RDF_TYPES = {
    LV2_NS + "Plugin",
    LV2_NS + "InstrumentPlugin",
    LV2_NS + "ReverbPlugin",
    LV2_NS + "DelayPlugin",
    LV2_NS + "CompressorPlugin",
    LV2_NS + "DynamicsPlugin",
    LV2_NS + "DistortionPlugin",
    LV2_NS + "WaveshaperPlugin",
    LV2_NS + "ChorusPlugin",
    LV2_NS + "FlangerPlugin",
    LV2_NS + "PhaserPlugin",
    LV2_NS + "FilterPlugin",
    LV2_NS + "ModulatorPlugin",
    LV2_NS + "SimulatorPlugin",
    LV2_NS + "AmplifierPlugin",
    LV2_NS + "UtilityPlugin",
    LV2_NS + "MixerPlugin",
    LV2_NS + "SpatialPlugin",
    LV2_NS + "SpectralPlugin",
    LV2_NS + "GeneratorPlugin",
    LV2_NS + "OscillatorPlugin",
    LV2_NS + "EnvelopePlugin",
    LV2_NS + "ConverterPlugin",
    LV2_NS + "AnalyzerPlugin",
}

# Curated hardware/CPU metadata for Pioneer SP-16 (i.MX6Quad Cortex-A9 @ 1 GHz, 1 GiB RAM).
# Keyed by lowercase bundle name or URI substring.
CURATED_META: Dict[str, Dict[str, Any]] = {
    "jc303": {"cpuTier": "S", "allowInRack64": True, "category": "Synth", "backend": "lv2"},
    "dexed": {"cpuTier": "S", "allowInRack64": True, "category": "Synth", "backend": "lv2"},
    "obxd": {"cpuTier": "A", "allowInRack64": False, "category": "Synth", "backend": "lv2"},
    "ob-xf": {"cpuTier": "A", "allowInRack64": False, "category": "Synth", "backend": "lv2"},
    "tal-noisemaker": {"cpuTier": "A", "allowInRack64": True, "category": "Synth", "backend": "lv2"},
    "tal-u-no-lx-v2": {"cpuTier": "A", "allowInRack64": False, "category": "Synth", "backend": "lv2"},
    "tal-reverb-3": {"cpuTier": "S", "allowInRack64": True, "category": "Reverb", "backend": "lv2"},
    "tal-dub-3": {"cpuTier": "S", "allowInRack64": True, "category": "Delay", "backend": "lv2"},
    "helm": {"cpuTier": "B", "allowInRack64": False, "category": "Synth", "backend": "lv2"},
    "odin2": {"cpuTier": "B", "allowInRack64": False, "category": "Synth", "backend": "lv2"},
    "surge xt": {"cpuTier": "B", "allowInRack64": False, "category": "Synth", "backend": "lv2"},
    "amsynth": {"cpuTier": "S", "allowInRack64": True, "category": "Synth", "backend": "lv2"},
    "padthv1": {"cpuTier": "A", "allowInRack64": False, "category": "Synth", "backend": "lv2"},
    "synthv1": {"cpuTier": "A", "allowInRack64": False, "category": "Synth", "backend": "lv2"},
    "drmr": {"cpuTier": "A", "allowInRack64": True, "category": "Drum", "backend": "lv2", "midnam": "GM-Drumkits"},
    "avldrums": {"cpuTier": "A", "allowInRack64": True, "category": "Drum", "backend": "lv2", "midnam": "AVL-Drumkits"},
    "zeroconvo": {"cpuTier": "A", "allowInRack64": False, "category": "Reverb", "backend": "lv2"},
    "aida-x": {"cpuTier": "A", "allowInRack64": False, "category": "Amp", "backend": "lv2"},
    "neural_amp_modeler": {"cpuTier": "B", "allowInRack64": False, "category": "Amp", "backend": "lv2"},
    "calf": {"cpuTier": "S", "allowInRack64": True, "category": "Synth", "backend": "lv2"},
    "mod-mda-dx10": {"cpuTier": "S", "allowInRack64": True, "category": "Synth", "backend": "lv2"},
    "mod-mda-jx10": {"cpuTier": "S", "allowInRack64": True, "category": "Synth", "backend": "lv2"},
    "mod-mda-testtone": {"cpuTier": "S", "allowInRack64": True, "category": "Utility", "backend": "lv2"},
    "raffo": {"cpuTier": "S", "allowInRack64": True, "category": "Synth", "backend": "lv2"},
    "ripplerx": {"cpuTier": "A", "allowInRack64": False, "category": "Synth", "backend": "lv2"},
    "ultramaster kr-106": {"cpuTier": "A", "allowInRack64": False, "category": "Synth", "backend": "lv2"},
    "cloudreverb": {"cpuTier": "A", "allowInRack64": False, "category": "Reverb", "backend": "lv2"},
    "regrader": {"cpuTier": "S", "allowInRack64": True, "category": "Delay", "backend": "lv2"},
    "argotlunar2": {"cpuTier": "A", "allowInRack64": False, "category": "Effect", "backend": "lv2"},
    "os-251": {"cpuTier": "A", "allowInRack64": False, "category": "Synth", "backend": "lv2"},
    "ratatouille": {"cpuTier": "A", "allowInRack64": False, "category": "Amp", "backend": "lv2"},
    "novachord": {"cpuTier": "A", "allowInRack64": False, "category": "Synth", "backend": "lv2"},
    "vex": {"cpuTier": "A", "allowInRack64": False, "category": "Synth", "backend": "lv2"},
}


# Standalone curated definitions used when dist/re-workspace/zynthian-upstream is absent (e.g. CI).
EMBEDDED_PLUGINS: List[Dict[str, Any]] = [
    {
        "uri": "urn:tier_s:sfizz",
        "name": "Sfizz SFZ",
        "backend": "tier_s",
        "category": "Sampler",
        "cpuTier": "S",
        "allowInRack64": True,
        "hasSidechain": False,
        "midiFxCapable": False,
        "midnam": "SFZ-TR808",
        "controlPorts": [
            {"index": 0, "symbol": "volume", "name": "Volume", "group": "MAIN", "displayPriority": 300,
             "default": 0.0, "min": -60.0, "max": 12.0, "isLog": False, "isInt": False, "isToggle": False},
            {"index": 1, "symbol": "polyphony", "name": "Polyphony", "group": "MAIN", "displayPriority": 290,
             "default": 32.0, "min": 1.0, "max": 64.0, "isLog": False, "isInt": True, "isToggle": False},
            {"index": 2, "symbol": "oversampling", "name": "Oversample", "group": "MAIN", "displayPriority": 280,
             "default": 1.0, "min": 1.0, "max": 4.0, "isLog": False, "isInt": True, "isToggle": False},
            {"index": 3, "symbol": "preload_size", "name": "Preload", "group": "MAIN", "displayPriority": 270,
             "default": 8192.0, "min": 1024.0, "max": 65536.0, "isLog": True, "isInt": True, "isToggle": False},
        ],
    },
    {
        "uri": "urn:tier_s:fluidsynth",
        "name": "FluidSynth SF2",
        "backend": "tier_s",
        "category": "Sampler",
        "cpuTier": "S",
        "allowInRack64": True,
        "hasSidechain": False,
        "midiFxCapable": False,
        "midnam": "GM-Drumkits",
        "controlPorts": [
            {"index": 0, "symbol": "gain", "name": "Gain", "group": "MAIN", "displayPriority": 300,
             "default": 0.6, "min": 0.0, "max": 2.0, "isLog": False, "isInt": False, "isToggle": False},
            {"index": 1, "symbol": "reverb_send", "name": "Reverb", "group": "FX", "displayPriority": 290,
             "default": 0.2, "min": 0.0, "max": 1.0, "isLog": False, "isInt": False, "isToggle": False},
            {"index": 2, "symbol": "chorus_send", "name": "Chorus", "group": "FX", "displayPriority": 280,
             "default": 0.1, "min": 0.0, "max": 1.0, "isLog": False, "isInt": False, "isToggle": False},
            {"index": 3, "symbol": "polyphony", "name": "Voices", "group": "MAIN", "displayPriority": 270,
             "default": 48.0, "min": 1.0, "max": 128.0, "isLog": False, "isInt": True, "isToggle": False},
        ],
    },
    {
        "uri": "urn:tier_s:aeolus",
        "name": "Aeolus Organ",
        "backend": "tier_s",
        "category": "Synth",
        "cpuTier": "S",
        "allowInRack64": False,
        "hasSidechain": False,
        "midiFxCapable": False,
        "controlPorts": [
            {"index": 0, "symbol": "volume", "name": "Volume", "group": "MAIN", "displayPriority": 300,
             "default": 0.8, "min": 0.0, "max": 1.0, "isLog": False, "isInt": False, "isToggle": False},
            {"index": 1, "symbol": "swell", "name": "Swell", "group": "MAIN", "displayPriority": 290,
             "default": 0.7, "min": 0.0, "max": 1.0, "isLog": False, "isInt": False, "isToggle": False},
            {"index": 2, "symbol": "tremulant", "name": "Tremulant", "group": "MOD", "displayPriority": 280,
             "default": 0.0, "min": 0.0, "max": 1.0, "isLog": False, "isInt": False, "isToggle": True},
        ],
    },
    {
        "uri": "urn:tier_s:libpd",
        "name": "PureData Patch",
        "backend": "tier_s",
        "category": "Synth",
        "cpuTier": "S",
        "allowInRack64": True,
        "hasSidechain": True,
        "midiFxCapable": False,
        "controlPorts": [
            {"index": 0, "symbol": "macro_1", "name": "Macro 1", "group": "MACROS", "displayPriority": 300,
             "default": 0.5, "min": 0.0, "max": 1.0, "isLog": False, "isInt": False, "isToggle": False},
            {"index": 1, "symbol": "macro_2", "name": "Macro 2", "group": "MACROS", "displayPriority": 299,
             "default": 0.5, "min": 0.0, "max": 1.0, "isLog": False, "isInt": False, "isToggle": False},
            {"index": 2, "symbol": "macro_3", "name": "Macro 3", "group": "MACROS", "displayPriority": 298,
             "default": 0.5, "min": 0.0, "max": 1.0, "isLog": False, "isInt": False, "isToggle": False},
            {"index": 3, "symbol": "macro_4", "name": "Macro 4", "group": "MACROS", "displayPriority": 297,
             "default": 0.5, "min": 0.0, "max": 1.0, "isLog": False, "isInt": False, "isToggle": False},
            {"index": 4, "symbol": "macro_5", "name": "Macro 5", "group": "MACROS", "displayPriority": 296,
             "default": 0.5, "min": 0.0, "max": 1.0, "isLog": False, "isInt": False, "isToggle": False},
            {"index": 5, "symbol": "macro_6", "name": "Macro 6", "group": "MACROS", "displayPriority": 295,
             "default": 0.5, "min": 0.0, "max": 1.0, "isLog": False, "isInt": False, "isToggle": False},
        ],
    },
    {
        "uri": "http://gareus.org/oss/lv2/darc#stereo",
        "name": "x42-comp-SC",
        "backend": "lv2",
        "category": "Effect",
        "cpuTier": "S",
        "allowInRack64": True,
        "hasSidechain": True,
        "midiFxCapable": False,
        "controlPorts": [
            {"index": 0, "symbol": "threshold", "name": "Threshold", "group": "DYNAMICS", "displayPriority": 300,
             "default": -18.0, "min": -50.0, "max": 0.0, "isLog": False, "isInt": False, "isToggle": False},
            {"index": 1, "symbol": "ratio", "name": "Ratio", "group": "DYNAMICS", "displayPriority": 299,
             "default": 4.0, "min": 1.0, "max": 20.0, "isLog": True, "isInt": False, "isToggle": False},
            {"index": 2, "symbol": "attack", "name": "Attack", "group": "DYNAMICS", "displayPriority": 298,
             "default": 10.0, "min": 0.1, "max": 200.0, "isLog": True, "isInt": False, "isToggle": False},
            {"index": 3, "symbol": "release", "name": "Release", "group": "DYNAMICS", "displayPriority": 297,
             "default": 100.0, "min": 10.0, "max": 1000.0, "isLog": True, "isInt": False, "isToggle": False},
            {"index": 4, "symbol": "makeup", "name": "Makeup", "group": "DYNAMICS", "displayPriority": 296,
             "default": 0.0, "min": -12.0, "max": 24.0, "isLog": False, "isInt": False, "isToggle": False},
            {"index": 5, "symbol": "sidechain", "name": "Sidechain", "group": "DYNAMICS", "displayPriority": 295,
             "default": 1.0, "min": 0.0, "max": 1.0, "isLog": False, "isInt": False, "isToggle": True},
        ],
    },
]

EMBEDDED_LV2_FALLBACK: List[Dict[str, Any]] = [
    {
        "uri": "http://github.com/midilab/JC303/",
        "name": "JC303",
        "backend": "lv2",
        "category": "Synth",
        "cpuTier": "S",
        "allowInRack64": True,
        "hasSidechain": False,
        "midiFxCapable": False,
        "controlPorts": [
            {"index": 0, "symbol": "waveform", "name": "Waveform", "group": "Main - Filter", "displayPriority": 299,
             "default": 1.0, "min": 0.0, "max": 1.0, "isLog": False, "isInt": False, "isToggle": False},
            {"index": 1, "symbol": "tuning", "name": "Tuning", "group": "Main - Filter", "displayPriority": 298,
             "default": 0.5, "min": 0.0, "max": 1.0, "isLog": False, "isInt": False, "isToggle": False},
            {"index": 2, "symbol": "cutoff", "name": "Cutoff", "group": "Main - Filter", "displayPriority": 297,
             "default": 0.0, "min": 0.0, "max": 1.0, "isLog": False, "isInt": False, "isToggle": False},
            {"index": 3, "symbol": "resonance", "name": "Resonance", "group": "Main - Filter", "displayPriority": 296,
             "default": 0.0, "min": 0.0, "max": 1.0, "isLog": False, "isInt": False, "isToggle": False},
            {"index": 4, "symbol": "envmod", "name": "EnvMod", "group": "Main - Env", "displayPriority": 289,
             "default": 0.0, "min": 0.0, "max": 1.0, "isLog": False, "isInt": False, "isToggle": False},
            {"index": 5, "symbol": "decay", "name": "Decay", "group": "Main - Env", "displayPriority": 288,
             "default": 0.85, "min": 0.0, "max": 1.0, "isLog": False, "isInt": False, "isToggle": False},
            {"index": 6, "symbol": "accent", "name": "Accent", "group": "Main - Env", "displayPriority": 287,
             "default": 0.5, "min": 0.0, "max": 1.0, "isLog": False, "isInt": False, "isToggle": False},
            {"index": 7, "symbol": "volume", "name": "Volume", "group": "Main - Env", "displayPriority": 286,
             "default": 0.85, "min": 0.0, "max": 1.0, "isLog": False, "isInt": False, "isToggle": False},
            {"index": 8, "symbol": "switchModState", "name": "Switch Mod", "group": "Modifications", "displayPriority": 199,
             "default": 0.0, "min": 0.0, "max": 1.0, "isLog": False, "isInt": True, "isToggle": True},
            {"index": 9, "symbol": "normalDecay", "name": "Normal Decay", "group": "Modifications", "displayPriority": 198,
             "default": 0.3, "min": 0.0, "max": 1.0, "isLog": False, "isInt": False, "isToggle": False},
            {"index": 10, "symbol": "accentDecay", "name": "Accent Decay", "group": "Modifications", "displayPriority": 197,
             "default": 0.1, "min": 0.0, "max": 1.0, "isLog": False, "isInt": False, "isToggle": False},
            {"index": 11, "symbol": "slideTime", "name": "Slide time", "group": "Modifications", "displayPriority": 194,
             "default": 0.55, "min": 0.0, "max": 1.0, "isLog": False, "isInt": False, "isToggle": False},
        ],
    },
    {
        "uri": "https://github.com/dcoredump/dexed.lv2",
        "name": "Dexed",
        "backend": "lv2",
        "category": "Synth",
        "cpuTier": "S",
        "allowInRack64": True,
        "hasSidechain": False,
        "midiFxCapable": False,
        "controlPorts": [
            {"index": 2, "symbol": "cutoff", "name": "Cutoff", "group": "GENERAL", "displayPriority": 100,
             "default": 1.0, "min": 0.0, "max": 1.0, "isLog": False, "isInt": False, "isToggle": False},
            {"index": 3, "symbol": "resonance", "name": "Resonance", "group": "GENERAL", "displayPriority": 99,
             "default": 0.0, "min": 0.0, "max": 1.0, "isLog": False, "isInt": False, "isToggle": False},
            {"index": 4, "symbol": "output", "name": "Gain", "group": "GENERAL", "displayPriority": 98,
             "default": 1.0, "min": 0.0, "max": 2.0, "isLog": False, "isInt": False, "isToggle": False},
            {"index": 5, "symbol": "engine", "name": "Engine", "group": "GENERAL", "displayPriority": 97,
             "default": 0.0, "min": 0.0, "max": 2.0, "isLog": False, "isInt": True, "isToggle": False},
        ],
    },
    {
        "uri": "http://linuxsynths.com/Obxd",
        "name": "Obxd",
        "backend": "lv2",
        "category": "Synth",
        "cpuTier": "A",
        "allowInRack64": False,
        "hasSidechain": False,
        "midiFxCapable": False,
        "controlPorts": [
            {"index": 0, "symbol": "volume", "name": "Volume", "group": "MAIN", "displayPriority": 100,
             "default": 0.5, "min": 0.0, "max": 1.0, "isLog": False, "isInt": False, "isToggle": False},
            {"index": 1, "symbol": "cutoff", "name": "Cutoff", "group": "FILTER", "displayPriority": 99,
             "default": 0.8, "min": 0.0, "max": 1.0, "isLog": False, "isInt": False, "isToggle": False},
            {"index": 2, "symbol": "resonance", "name": "Resonance", "group": "FILTER", "displayPriority": 98,
             "default": 0.2, "min": 0.0, "max": 1.0, "isLog": False, "isInt": False, "isToggle": False},
        ],
    },
    {
        "uri": "http://linuxaudio.org/plugins/avldrums",
        "name": "AVLDrums",
        "backend": "lv2",
        "category": "Drum",
        "cpuTier": "A",
        "allowInRack64": True,
        "hasSidechain": False,
        "midiFxCapable": False,
        "midnam": "AVL-Drumkits",
        "controlPorts": [
            {"index": 0, "symbol": "gain", "name": "Gain", "group": "MAIN", "displayPriority": 100,
             "default": 0.0, "min": -20.0, "max": 12.0, "isLog": False, "isInt": False, "isToggle": False},
        ],
    },
]


def short_label(name: str) -> str:
    """Shorten a parameter display name deterministically to <= 8 characters."""
    cleaned = re.sub(r"[^A-Za-z0-9 +\-/%]", " ", name).strip().upper()
    if not cleaned:
        return "PARAM"
    if len(cleaned) <= MAX_LABEL_LEN:
        return cleaned
    replacements = [
        ("FREQUENCY", "FREQ"),
        ("RESONANCE", "RESO"),
        ("CUTOFF", "CUTOFF"),
        ("MODULATION", "MOD"),
        ("FEEDBACK", "FDBK"),
        ("ENVELOPE", "ENV"),
        ("ATTACK", "ATK"),
        ("DECAY", "DEC"),
        ("SUSTAIN", "SUS"),
        ("RELEASE", "REL"),
        ("VOLUME", "VOL"),
        ("FILTER", "FILT"),
        ("OSCILLATOR", "OSC"),
        ("DETUNE", "DETUNE"),
        ("WAVEFORM", "WAVE"),
        ("ACCENT", "ACCENT"),
        ("NORMAL", "NORM"),
        ("DRIVER", "DRV"),
        ("SQUARE", "SQR"),
        ("SWITCH", "SW"),
        ("AMOUNT", "AMT"),
        ("RATIO", "RATIO"),
        ("THRESHOLD", "THRSH"),
        ("MAKEUP", "MAKEUP"),
        ("POLYPHONY", "POLY"),
        ("OVERSAMPLE", "OSMP"),
    ]
    compact = cleaned
    for src, dst in replacements:
        compact = compact.replace(src, dst)
    compact = re.sub(r"\s+", " ", compact).strip()
    if len(compact) <= MAX_LABEL_LEN:
        return compact
    no_space = compact.replace(" ", "")
    if len(no_space) <= MAX_LABEL_LEN:
        return no_space
    # Remove vowels from the middle if still > 8, keeping first cha
    words = compact.split()
    if len(words) >= 2:
        merged = words[0][:4] + words[1][:4]
        return merged[:MAX_LABEL_LEN]
    return no_space[:MAX_LABEL_LEN]


# ---------------------------------------------------------------------------
# Lightweight deterministic Turtle (.ttl) parser (stdlib only)
# ---------------------------------------------------------------------------
class TtlError(Exception):
    pass


def tokenize_ttl(text: str) -> List[Tuple[str, str]]:
    tokens: List[Tuple[str, str]] = []
    i = 0
    n = len(text)
    while i < n:
        c = text[i]
        if c.isspace():
            i += 1
            continue
        if c == "#":
            nl = text.find("\n", i)
            i = n if nl < 0 else nl + 1
            continue
        if c in "[]();,.":
            tokens.append((c, c))
            i += 1
            continue
        if text.startswith("^^", i):
            tokens.append(("^^", "^^"))
            i += 2
            continue
        if c == "<":
            j = text.find(">", i + 1)
            if j < 0:
                raise TtlError("Unterminated IRI")
            tokens.append(("IRI", text[i + 1:j]))
            i = j + 1
            continue
        if text.startswith('"""', i) or text.startswith("'''", i):
            quote = text[i:i + 3]
            j = i + 3
            buf = []
            while j < n and not text.startswith(quote, j):
                if text[j] == "\\" and j + 1 < n:
                    buf.append(text[j + 1])
                    j += 2
                else:
                    buf.append(text[j])
                    j += 1
            tokens.append(("STR", "".join(buf)))
            i = min(n, j + 3)
            continue
        if c in ('"', "'"):
            quote = c
            j = i + 1
            buf = []
            while j < n and text[j] != quote:
                if text[j] == "\\" and j + 1 < n:
                    buf.append(text[j + 1])
                    j += 2
                else:
                    buf.append(text[j])
                    j += 1
            tokens.append(("STR", "".join(buf)))
            i = min(n, j + 1)
            continue
        if c == "@":
            j = i + 1
            while j < n and (text[j].isalnum() or text[j] in "-_"):
                j += 1
            tokens.append(("AT", text[i:j]))
            i = j
            continue
        # Number or keyword/prefixed name
        j = i
        while j < n and not text[j].isspace() and text[j] not in "[]();,<>\"'#^":
            if text[j] == "." and (j + 1 >= n or text[j + 1].isspace() or text[j + 1] in "[]();,#"):
                break
            j += 1
        word = text[i:j]
        if word:
            if word == "a":
                tokens.append(("A", "a"))
            elif re.fullmatch(r"[+-]?(?:\d+\.?\d*|\.\d+)(?:[eE][+-]?\d+)?", word):
                tokens.append(("NUM", word))
            elif word in ("true", "false"):
                tokens.append(("BOOL", word))
            else:
                tokens.append(("QNAME", word))
        i = j if j > i else i + 1
    return tokens


class TtlGraph:
    def __init__(self) -> None:
        self.prefixes: Dict[str, str] = {}
        self.triples: Dict[str, Dict[str, List[Any]]] = {}
        self._bnode_counter = 0

    def new_bnode(self) -> str:
        self._bnode_counter += 1
        return f"_:b{self._bnode_counter}"

    def expand(self, tok_type: str, tok_val: str) -> str:
        if tok_type == "IRI":
            return tok_val
        if tok_type == "A":
            return RDF_NS + "type"
        if tok_type == "QNAME" and ":" in tok_val:
            pfx, local = tok_val.split(":", 1)
            if pfx in self.prefixes:
                return self.prefixes[pfx] + local
        return tok_val

    def add(self, s: str, p: str, o: Any) -> None:
        self.triples.setdefault(s, {}).setdefault(p, []).append(o)


def parse_ttl_files(files: List[pathlib.Path]) -> TtlGraph:
    graph = TtlGraph()
    for f in files:
        tokens = tokenize_ttl(f.read_text(encoding="utf-8", errors="replace"))
        pos = 0
        n = len(tokens)

        def parse_node() -> Any:
            nonlocal pos
            if pos >= n:
                return None
            tt, tv = tokens[pos]
            if tt == "[":
                pos += 1
                bnode = graph.new_bnode()
                if pos < n and tokens[pos][0] != "]":
                    parse_predicate_object_list(bnode, stop_tokens={"]"})
                if pos < n and tokens[pos][0] == "]":
                    pos += 1
                return bnode
            if tt == "(":
                pos += 1
                items = []
                while pos < n and tokens[pos][0] != ")":
                    items.append(parse_node())
                if pos < n and tokens[pos][0] == ")":
                    pos += 1
                return items
            if tt == "STR":
                pos += 1
                if pos < n and tokens[pos][0] == "^^":
                    pos += 2  # skip datatype token
                elif pos < n and tokens[pos][0] == "AT":
                    pos += 1  # skip language tag
                return tv
            if tt == "NUM":
                pos += 1
                return float(tv)
            if tt == "BOOL":
                pos += 1
                return tv == "true"
            pos += 1
            return graph.expand(tt, tv)

        def parse_predicate_object_list(subj: str, stop_tokens: set) -> None:
            nonlocal pos
            while pos < n and tokens[pos][0] not in stop_tokens:
                pt, pv = tokens[pos]
                if pt == ";":
                    pos += 1
                    continue
                pos += 1
                pred = graph.expand(pt, pv)
                while pos < n and tokens[pos][0] not in stop_tokens and tokens[pos][0] != ";":
                    obj = parse_node()
                    if obj is not None:
                        graph.add(subj, pred, obj)
                    if pos < n and tokens[pos][0] == ",":
                        pos += 1
                        continue
                    break
                if pos < n and tokens[pos][0] == ";":
                    pos += 1

        while pos < n:
            tt, tv = tokens[pos]
            if tt == "AT" and tv == "@prefix":
                pos += 1
                if pos + 1 < n:
                    pfx_tok = tokens[pos][1]
                    iri_tok = tokens[pos + 1][1]
                    pfx = pfx_tok[:-1] if pfx_tok.endswith(":") else pfx_tok
                    graph.prefixes[pfx] = iri_tok
                    pos += 2
                while pos < n and tokens[pos][0] != ".":
                    pos += 1
                if pos < n and tokens[pos][0] == ".":
                    pos += 1
                continue
            if tt == "AT" and tv == "@base":
                pos += 1
                while pos < n and tokens[pos][0] != ".":
                    pos += 1
                if pos < n and tokens[pos][0] == ".":
                    pos += 1
                continue
            if tt == ".":
                pos += 1
                continue
            subj = parse_node()
            if isinstance(subj, str):
                parse_predicate_object_list(subj, stop_tokens={"."})
            if pos < n and tokens[pos][0] == ".":
                pos += 1
    return graph


def _first_str(props: Dict[str, List[Any]], key: str, default: str = "") -> str:
    vals = props.get(key)
    if not vals:
        return default
    for v in vals:
        if isinstance(v, str):
            return v
    return default


def _first_float(props: Dict[str, List[Any]], key: str, default: float) -> float:
    vals = props.get(key)
    if not vals:
        return default
    for v in vals:
        if isinstance(v, (int, float)) and not isinstance(v, bool) and math.isfinite(float(v)):
            return float(v)
        if isinstance(v, str):
            try:
                parsed = float(v)
                if math.isfinite(parsed):
                    return parsed
            except ValueError:
                pass
    return default


def _as_set(props: Dict[str, List[Any]], key: str) -> set:
    return {v for v in props.get(key, []) if isinstance(v, str)}


def _infer_category(types: set, meta: Dict[str, Any]) -> str:
    if "category" in meta:
        return str(meta["category"])
    for t in types:
        if t.endswith("#InstrumentPlugin"):
            return "Synth"
        if t.endswith("#ReverbPlugin"):
            return "Reverb"
        if t.endswith("#DelayPlugin"):
            return "Delay"
        if t.endswith("#CompressorPlugin") or t.endswith("#DynamicsPlugin"):
            return "Dynamics"
        if t.endswith("#DistortionPlugin") or t.endswith("#WaveshaperPlugin") or t.endswith("#AmplifierPlugin"):
            return "Amp"
        if t.endswith("#FilterPlugin"):
            return "Filter"
        if t.endswith("#UtilityPlugin"):
            return "Utility"
    return "Effect"


def _normalize_port(p: Dict[str, Any]) -> Dict[str, Any]:
    lo = float(p.get("min", 0.0))
    hi = float(p.get("max", 1.0))
    if not math.isfinite(lo):
        lo = 0.0
    if not math.isfinite(hi):
        hi = 1.0
    if lo > hi:
        lo, hi = hi, lo
    dfl = float(p.get("default", lo))
    if not math.isfinite(dfl):
        dfl = lo
    dfl = max(lo, min(hi, dfl))
    return {
        "index": int(p.get("index", 0)),
        "symbol": str(p.get("symbol", "param")),
        "uri": str(p.get("uri", "")),
        "name": str(p.get("name", p.get("symbol", "Param"))),
        "shortLabel": short_label(str(p.get("name", p.get("symbol", "Param")))),
        "group": str(p.get("group", "MAIN")) or "MAIN",
        "groupIndex": int(p.get("groupIndex", 999)),
        "displayPriority": int(p.get("displayPriority", 0)),
        "default": dfl,
        "min": lo,
        "max": hi,
        "isLog": bool(p.get("isLog", False)),
        "isInt": bool(p.get("isInt", False)),
        "isToggle": bool(p.get("isToggle", False)),
    }


def extract_bundle_plugins(bundle_dir: pathlib.Path) -> List[Dict[str, Any]]:
    ttl_files = sorted(p for p in bundle_dir.glob("*.ttl") if p.name != "ui.ttl")
    if not ttl_files:
        return []
    graph = parse_ttl_files(ttl_files)
    bundle_key = bundle_dir.name.replace(".lv2", "").lower()
    meta = CURATED_META.get(bundle_key, {})

    groups: Dict[str, Tuple[int, str]] = {}
    for subj, props in graph.triples.items():
        types = _as_set(props, RDF_NS + "type")
        if PG_NS + "InputGroup" in types or PG_NS + "Group" in types:
            gname = _first_str(props, LV2_NS + "name", _first_str(props, RDFS_NS + "label", "MAIN"))
            gidx = int(_first_float(props, LV2_NS + "index", 999))
            groups[subj] = (gidx, gname)

    plugins: List[Dict[str, Any]] = []
    for subj, props in sorted(graph.triples.items()):
        if subj.startswith("_:"):
            continue
        types = _as_set(props, RDF_NS + "type")
        if not (types & PLUGIN_RDF_TYPES):
            continue
        name = _first_str(props, DOAP_NS + "name", bundle_dir.name.replace(".lv2", ""))
        ports: List[Dict[str, Any]] = []

        # 1) Standard lv2:ControlPort inputs
        for pnode in props.get(LV2_NS + "port", []):
            if not isinstance(pnode, str) or pnode not in graph.triples:
                continue
            pprops = graph.triples[pnode]
            ptypes = _as_set(pprops, RDF_NS + "type")
            if LV2_NS + "ControlPort" not in ptypes or LV2_NS + "InputPort" not in ptypes:
                continue
            port_props = _as_set(pprops, LV2_NS + "portProperty")
            desig = _first_str(pprops, LV2_NS + "designation")
            if (PPROP_NS + "notOnGUI") in port_props:
                continue
            if desig in (LV2_NS + "freeWheeling", LV2_NS + "enabled", LV2_NS + "latency"):
                continue
            sym = _first_str(pprops, LV2_NS + "symbol", f"p{len(ports)}")
            pname = _first_str(pprops, LV2_NS + "name", sym)
            grp_uri = _first_str(pprops, PG_NS + "group")
            gidx, gname = groups.get(grp_uri, (999, "MAIN"))
            is_toggle = (LV2_NS + "toggled") in port_props
            is_int = (LV2_NS + "integer") in port_props or (LV2_NS + "enumeration") in port_props
            is_log = (PPROP_NS + "logarithmic") in port_props
            lo = _first_float(pprops, LV2_NS + "minimum", 0.0)
            hi = _first_float(pprops, LV2_NS + "maximum", 1.0)
            dfl = _first_float(pprops, LV2_NS + "default", lo)
            idx = int(_first_float(pprops, LV2_NS + "index", float(len(ports))))
            prio = int(_first_float(pprops, LV2_NS + "displayPriority", 0))
            ports.append(_normalize_port({
                "index": idx, "symbol": sym, "name": pname, "group": gname,
                "groupIndex": gidx, "displayPriority": prio,
                "default": dfl, "min": lo, "max": hi,
                "isLog": is_log, "isInt": is_int, "isToggle": is_toggle,
            }))

        # 2) patch:writable lv2:Parameter subjects (e.g. JC303)
        seen_symbols = {p["symbol"] for p in ports}
        for pnode in props.get(PATCH_NS + "writable", []):
            if not isinstance(pnode, str) or pnode not in graph.triples:
                continue
            pprops = graph.triples[pnode]
            port_props = _as_set(pprops, LV2_NS + "portProperty")
            if (PPROP_NS + "notOnGUI") in port_props:
                continue
            sym = pnode.rsplit("#", 1)[-1].rsplit("/", 1)[-1].rsplit(":", 1)[-1]
            if sym in seen_symbols:
                continue
            seen_symbols.add(sym)
            pname = _first_str(pprops, RDFS_NS + "label", sym)
            grp_uri = _first_str(pprops, PG_NS + "group")
            gidx, gname = groups.get(grp_uri, (999, "MAIN"))
            is_toggle = (LV2_NS + "toggled") in port_props
            is_int = (LV2_NS + "integer") in port_props or (LV2_NS + "enumeration") in port_props
            is_log = (PPROP_NS + "logarithmic") in port_props
            lo = _first_float(pprops, LV2_NS + "minimum", 0.0)
            hi = _first_float(pprops, LV2_NS + "maximum", 1.0)
            dfl = _first_float(pprops, LV2_NS + "default", lo)
            prio = int(_first_float(pprops, LV2_NS + "displayPriority", 0))
            ports.append(_normalize_port({
                "index": len(ports), "symbol": sym, "uri": pnode, "name": pname,
                "group": gname, "groupIndex": gidx, "displayPriority": prio,
                "default": dfl, "min": lo, "max": hi,
                "isLog": is_log, "isInt": is_int, "isToggle": is_toggle,
            }))

        # Sort deterministically: groupIndex asc, group name asc, displayPriority desc, index asc
        ports.sort(key=lambda x: (x["groupIndex"], x["group"], -x["displayPriority"], x["index"], x["symbol"]))
        cat = _infer_category(types, meta)
        cpu_tier = str(meta.get("cpuTier", "A"))
        allow_rack = bool(meta.get("allowInRack64", cpu_tier == "S"))
        has_sidechain = bool(meta.get("hasSidechain", False))
        midi_fx = bool(meta.get("midiFxCapable", cat in ("MidiFX", "MIDI FX")))
        entry: Dict[str, Any] = {
            "uri": subj,
            "name": name,
            "backend": str(meta.get("backend", "lv2")),
            "category": cat,
            "cpuTier": cpu_tier,
            "allowInRack64": allow_rack,
            "hasSidechain": has_sidechain,
            "midiFxCapable": midi_fx,
            "controlPorts": [{k: v for k, v in p.items() if k not in ("groupIndex",)} for p in ports],
        }
        if "midnam" in meta:
            entry["midnam"] = meta["midnam"]
        plugins.append(entry)
    return plugins


def pack_six_encoder_pages(plugin: Dict[str, Any]) -> Dict[str, Any]:
    ports = list(plugin.get("controlPorts", []))
    if not ports:
        # Ensure at least one minimal empty-safe page metadata if a utility plugin has 0 controls
        return {"name": plugin["name"], "pages": []}

    # Group controls while preserving sorted group orde
    grouped: List[Tuple[str, List[Dict[str, Any]]]] = []
    group_map: Dict[str, List[Dict[str, Any]]] = {}
    for p in ports:
        g = str(p.get("group", "MAIN")) or "MAIN"
        if g not in group_map:
            group_map[g] = []
            grouped.append((g, group_map[g]))
        group_map[g].append(p)

    pages: List[Dict[str, Any]] = []
    page_idx = 0
    for group_name, items in grouped:
        items.sort(key=lambda x: (-int(x.get("displayPriority", 0)), int(x.get("index", 0)), str(x.get("symbol", ""))))
        for offset in range(0, len(items), ENCODERS_PER_PAGE):
            chunk = items[offset:offset + ENCODERS_PER_PAGE]
            encoders = []
            for slot, p in enumerate(chunk):
                encoders.append({
                    "slot": slot,
                    "index": int(p["index"]),
                    "symbol": str(p["symbol"]),
                    "label": short_label(str(p.get("shortLabel") or p.get("name") or p["symbol"])),
                    "default": float(p["default"]),
                    "min": float(p["min"]),
                    "max": float(p["max"]),
                    "isLog": bool(p["isLog"]),
                    "isInt": bool(p["isInt"]),
                    "isToggle": bool(p["isToggle"]),
                })
            pages.append({
                "pageIndex": page_idx,
                "bank": page_idx // BARS_PER_BANK,
                "bar": (page_idx % BARS_PER_BANK) + 1,
                "group": group_name,
                "encoders": encoders,
            })
            page_idx += 1

    return {"name": plugin["name"], "pages": pages}


def canonical_resources_dir() -> pathlib.Path:
    return pathlib.Path(__file__).resolve().parent.parent / "resources" / "plugins"


def _load_canonical_fallback() -> List[Dict[str, Any]]:
    cat_path = canonical_resources_dir() / "zyn-catalog.json"
    if not cat_path.is_file():
        return []
    try:
        data = json.loads(cat_path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return []
    plugins = data.get("plugins")
    if not isinstance(plugins, list) or not plugins:
        return []
    out: List[Dict[str, Any]] = []
    for p in plugins:
        if not isinstance(p, dict) or not isinstance(p.get("uri"), str):
            continue
        entry = dict(p)
        cports = entry.get("controlPorts")
        if isinstance(cports, list):
            norm_ports = [_normalize_port(cp) for cp in cports if isinstance(cp, dict)]
            entry["controlPorts"] = [{k: v for k, v in cp.items() if k != "groupIndex"} for cp in norm_ports]
        else:
            entry["controlPorts"] = []
        out.append(entry)
    return out


def build_artifacts(ttl_dir: Optional[pathlib.Path]) -> Tuple[Dict[str, Any], Dict[str, Any]]:
    by_uri: Dict[str, Dict[str, Any]] = {}

    for p in EMBEDDED_PLUGINS:
        norm_ports = [_normalize_port(cp) for cp in p["controlPorts"]]
        norm_ports.sort(key=lambda x: (x["groupIndex"], x["group"], -x["displayPriority"], x["index"], x["symbol"]))
        entry = dict(p)
        entry["controlPorts"] = [{k: v for k, v in cp.items() if k != "groupIndex"} for cp in norm_ports]
        by_uri[entry["uri"]] = entry

    parsed_lv2: List[Dict[str, Any]] = []
    if ttl_dir is not None and ttl_dir.is_dir():
        for bundle in sorted(ttl_dir.iterdir()):
            if bundle.is_dir() and bundle.suffix == ".lv2":
                parsed_lv2.extend(extract_bundle_plugins(bundle))

    if not parsed_lv2:
        parsed_lv2 = _load_canonical_fallback()

    if not parsed_lv2:
        for p in EMBEDDED_LV2_FALLBACK:
            norm_ports = [_normalize_port(cp) for cp in p["controlPorts"]]
            norm_ports.sort(key=lambda x: (x["groupIndex"], x["group"], -x["displayPriority"], x["index"], x["symbol"]))
            entry = dict(p)
            entry["controlPorts"] = [{k: v for k, v in cp.items() if k != "groupIndex"} for cp in norm_ports]
            parsed_lv2.append(entry)

    for entry in parsed_lv2:
        by_uri.setdefault(entry["uri"], entry)

    plugins_sorted = sorted(by_uri.values(), key=lambda x: (x["cpuTier"], x["name"].lower(), x["uri"]))
    catalog = {
        "schemaVersion": SCHEMA_VERSION,
        "generator": "gen-zyn-pages.py",
        "plugins": plugins_sorted,
    }
    pages_by_uri = {p["uri"]: pack_six_encoder_pages(p) for p in plugins_sorted}
    ui_pages = {
        "schemaVersion": SCHEMA_VERSION,
        "encodersPerPage": ENCODERS_PER_PAGE,
        "barsPerBank": BARS_PER_BANK,
        "plugins": pages_by_uri,
    }
    return catalog, ui_pages


def validate_artifacts(catalog: Dict[str, Any], ui_pages: Dict[str, Any]) -> List[str]:
    errors: List[str] = []
    if catalog.get("schemaVersion") != SCHEMA_VERSION:
        errors.append("catalog.schemaVersion != 1")
    if ui_pages.get("schemaVersion") != SCHEMA_VERSION:
        errors.append("ui_pages.schemaVersion != 1")
    if ui_pages.get("encodersPerPage") != ENCODERS_PER_PAGE:
        errors.append("ui_pages.encodersPerPage != 6")
    if ui_pages.get("barsPerBank") != BARS_PER_BANK:
        errors.append("ui_pages.barsPerBank != 4")

    plugins = catalog.get("plugins")
    if not isinstance(plugins, list) or not plugins:
        errors.append("catalog.plugins empty or not a list")
        return errors

    pages_map = ui_pages.get("plugins", {})
    seen_uris = set()
    for p in plugins:
        uri = p.get("uri")
        if not isinstance(uri, str) or not uri:
            errors.append("plugin missing uri")
            continue
        if uri in seen_uris:
            errors.append(f"duplicate uri: {uri}")
        seen_uris.add(uri)
        if p.get("cpuTier") not in ("S", "A", "B"):
            errors.append(f"{uri}: invalid cpuTier {p.get('cpuTier')!r}")
        if not isinstance(p.get("allowInRack64"), bool):
            errors.append(f"{uri}: allowInRack64 must be bool")
        if p.get("backend") not in ("lv2", "clap", "tier_s"):
            errors.append(f"{uri}: invalid backend {p.get('backend')!r}")

        cports = p.get("controlPorts")
        if not isinstance(cports, list):
            errors.append(f"{uri}: controlPorts must be list")
            continue
        for cp in cports:
            for req in ("default", "min", "max", "isLog", "isInt", "isToggle"):
                if req not in cp:
                    errors.append(f"{uri}: port missing {req}")
            lo, hi, dfl = cp.get("min"), cp.get("max"), cp.get("default")
            if not all(isinstance(x, (int, float)) and not isinstance(x, bool) and math.isfinite(x) for x in (lo, hi, dfl)):
                errors.append(f"{uri}: non-finite port bounds")
            elif lo > hi:
                errors.append(f"{uri}: min > max ({lo} > {hi})")
            for bkey in ("isLog", "isInt", "isToggle"):
                if not isinstance(cp.get(bkey), bool):
                    errors.append(f"{uri}: {bkey} must be bool")

        pentry = pages_map.get(uri)
        if not isinstance(pentry, dict) or not isinstance(pentry.get("pages"), list):
            errors.append(f"{uri}: missing ui pages entry")
            continue
        for pg in pentry["pages"]:
            bar = pg.get("bar")
            if bar not in (1, 2, 3, 4):
                errors.append(f"{uri}: invalid bar {bar!r}")
            encs = pg.get("encoders")
            if not isinstance(encs, list) or not (1 <= len(encs) <= ENCODERS_PER_PAGE):
                errors.append(f"{uri}: page encoder count out of 1..6")
                continue
            for enc in encs:
                lbl = enc.get("label", "")
                if not isinstance(lbl, str) or not (1 <= len(lbl) <= MAX_LABEL_LEN):
                    errors.append(f"{uri}: encoder label {lbl!r} exceeds 8 chars")
    return errors


def default_ttl_dir() -> Optional[pathlib.Path]:
    here = pathlib.Path(__file__).resolve()
    # <repo>/tools/gen-zyn-pages.py -> workspace root is 3 levels up
    for ancestor in (here.parent.parent.parent.parent, here.parent.parent):
        cand = ancestor / "dist" / "re-workspace" / "zynthian-upstream" / "zynthian-data" / "lv2-custom"
        if cand.is_dir():
            return cand
    return None


def run_check(ttl_dir: Optional[pathlib.Path]) -> int:
    # 1) Standalone CI fallback check (without ttl_dir)
    cat_fb, pg_fb = build_artifacts(None)
    errs = validate_artifacts(cat_fb, pg_fb)
    if errs:
        for e in errs:
            print("gen-zyn-pages --check (fallback):", e, file=sys.stderr)
        return 1

    # 2) Full workspace TTL check (if ttl_dir exists) + determinism check
    cat1, pg1 = build_artifacts(ttl_dir)
    cat2, pg2 = build_artifacts(ttl_dir)
    errs = validate_artifacts(cat1, pg1)
    if errs:
        for e in errs:
            print("gen-zyn-pages --check (ttl):", e, file=sys.stderr)
        return 1
    if json.dumps(cat1, sort_keys=True) != json.dumps(cat2, sort_keys=True):
        print("gen-zyn-pages --check: catalog output is non-deterministic", file=sys.stderr)
        return 1
    if json.dumps(pg1, sort_keys=True) != json.dumps(pg2, sort_keys=True):
        print("gen-zyn-pages --check: pages output is non-deterministic", file=sys.stderr)
        return 1

    total_pages = sum(len(v["pages"]) for v in pg1["plugins"].values())
    print(f"gen-zyn-pages: ok ({len(cat1['plugins'])} plugins, {total_pages} 6-encoder pages, fallback={len(cat_fb['plugins'])})")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="Compile Zynthian Oram LV2 .ttl controls into 6-encoder pages and catalog JSON.")
    ap.add_argument("--check", action="store_true", help="Run deterministic schema & invariant self-test without writing files.")
    ap.add_argument("--ttl-dir", type=pathlib.Path, default=None, help="Path to lv2-custom/*.lv2 directory.")
    ap.add_argument("--out-dir", type=pathlib.Path, default=None, help="Directory to write zyn-catalog.json and zyn-ui-pages.json.")
    args = ap.parse_args()

    ttl_dir = args.ttl_dir if args.ttl_dir is not None else default_ttl_dir()
    if args.check:
        return run_check(ttl_dir)

    if args.out_dir is None:
        ap.error("Specify --check or --out-dir <dir>")

    catalog, ui_pages = build_artifacts(ttl_dir)
    errs = validate_artifacts(catalog, ui_pages)
    if errs:
        for e in errs:
            print("gen-zyn-pages:", e, file=sys.stderr)
        return 1

    args.out_dir.mkdir(parents=True, exist_ok=True)
    (args.out_dir / "zyn-catalog.json").write_text(json.dumps(catalog, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    (args.out_dir / "zyn-ui-pages.json").write_text(json.dumps(ui_pages, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())
