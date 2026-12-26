#!/usr/bin/env python3
"""LiveSP16 Function-by-Function Code Corpus Indexer (ADR-025 / CORPUS-SPEC-01..05).

Pure Python 3.10+ (zero external dependencies; cross-platform Windows & Linux/WSL).
Scans all C/C++ source/header files under ``projects/livesp16/src/`` and all test
files under ``projects/livesp16/tests/``, enforces ``check-deps.py`` DAG rules and
``rt-lint.py`` real-time checks, runs a brace-aware C++20 lexer/parser, extracts
screens/popups/viewmodels/params/hardware xrefs, enforces INV-FW-03 clean-room
sanitization, and atomically emits the 6 canonical corpus artifacts under
``dist/livesp16-atlas/index/``.

Usage:
    python tools/atlas/build-livesp16-corpus.py
    python tools/atlas/build-livesp16-corpus.py --repo-root <path> --out-dir <path>
    python tools/atlas/build-livesp16-corpus.py --check
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import subprocess
import sys
import time
import uuid
from collections import defaultdict
from dataclasses import dataclass, field
from datetime import datetime, timezone
from pathlib import Path
from typing import Any


SCHEMA_VERSION = "2.0.0"
PROJECT_NAME = "livesp16"
PROJECT_VERSION = "1.0.0"
PROJECT_LICENSE = "AGPL-3.0-only"

SRC_EXTENSIONS = (".h", ".hpp", ".c", ".cpp", ".cc")
TEST_EXTENSIONS = (".h", ".cpp", ".py")

CANONICAL_MODULES = (
    "app",
    "audio",
    "base",
    "domain",
    "dsp",
    "edit",
    "engine",
    "fx",
    "gui",
    "hal",
    "midi",
    "model",
    "params",
    "platform",
    "plugin",
    "presets",
    "services",
    "surface",
    "sync",
)

ARTIFACT_FILENAMES = (
    "livesp16-functions.jsonl",
    "livesp16-classes.json",
    "livesp16-files-dag.json",
    "livesp16-ui-and-params-map.json",
    "livesp16-strings-and-hw-xrefs.jsonl",
    "livesp16-manifest.json",
)

# ---------------------------------------------------------------------------
# check-deps.py & rt-lint.py parity rules
# ---------------------------------------------------------------------------

L0_4 = [
    "base", "hal", "dsp", "presets", "model", "params", "fx",
    "engine", "edit", "audio", "midi", "sync", "plugin", "services",
]
OS_SUBDIRS = ("linux", "posix", "windows", "macos", "android")

DAG_RULES: dict[str, list[str]] = {
    "base/os": ["base/os", "base/Compiler.h", "base/Result.h"],
    "base": ["base"],
    "hal": ["base"],
    "dsp": ["base"],
    "presets": ["base"],
    "model": ["base"],
    "params": ["base", "model"],
    "fx": ["base", "dsp", "params"],
    "engine": ["base", "dsp", "fx", "model", "params"],
    "edit": ["base", "model", "params"],
    "audio": ["base", "hal", "dsp", "engine"],
    "midi": ["base", "hal", "engine"],
    "sync": ["base", "hal", "engine"],
    "plugin": ["base", "hal", "engine", "presets"],
    "services": ["base", "hal", "model", "params", "edit", "dsp"],
    "domain": L0_4,
    "surface": ["base", "hal", "domain"],
    "viewmodel": ["base", "model", "params", "domain"],
    "gui": ["base", "viewmodel", "params", "hal"],
    "app": L0_4 + ["domain", "surface", "viewmodel", "gui", "platform"],
    "platform/shared/linux": ["base", "hal", "platform/shared"],
    "platform/shared/posix": ["base", "hal", "platform/shared"],
    "platform/shared/windows": ["base", "hal", "platform/shared"],
    "platform/shared/macos": ["base", "hal", "platform/shared"],
    "platform/shared/android": ["base", "hal", "platform/shared"],
    "platform/shared": ["base", "hal"],
    "platform/*": ["base", "hal", "platform/shared"],
}

INCLUDE_QUOTE_RE = re.compile(r'^\s*#\s*include\s+"([^"]+)"')
INCLUDE_ANY_RE = re.compile(r'^\s*#\s*include\s+([<"])([^>"]+)[>"]')

RT_DIRS = (
    "src/engine/",
    "src/dsp/",
    "src/fx/",
    "src/base/rt/",
    "src/audio/bridge/",
    "src/plugin/clap/InstanceProcess.cpp",
    "src/plugin/clap/Events.",
    "src/plugin/adapters/",
)
RT_EXCLUDED = ("src/base/rt/RealtimeContract.cpp",)
RT_RULES = (
    (re.compile(r"\bnew\b"), "operator new"),
    (re.compile(r"\bdelete\b"), "operator delete"),
    (re.compile(r"\b(malloc|calloc|realloc|free)\s*\("), "C allocation"),
    (re.compile(r"\bmake_(unique|shared)\b"), "allocation (make_unique/make_shared)"),
    (re.compile(r"\.\s*(push_back|emplace_back|resize|insert|reserve|emplace)\s*\("), "container growth"),
    (re.compile(r"\bstd::(string|wstring)\b(?!_view)"), "std::string"),
    (re.compile(r"\bstd::function\b"), "std::function"),
    (re.compile(r"\bstd::(mutex|recursive_mutex|shared_mutex|condition_variable|lock_guard|unique_lock|scoped_lock)\b"), "lock"),
    (re.compile(r"\b(printf|fprintf|puts|fputs|perror)\s*\(|\bstd::(cout|cerr|clog)\b"), "logging / console I/O"),
    (re.compile(r"\b(fopen|fwrite|fread|fclose)\s*\(|\bstd::(ofstream|ifstream|fstream)\b"), "file I/O"),
    (re.compile(r"\bthrow\b"), "throw"),
)
RT_OK_RE = re.compile(r"//\s*rt-ok:\s*\S")

# ---------------------------------------------------------------------------
# Layer 1 HAL 12-Subsystem & Hardware Reference Patterns
# ---------------------------------------------------------------------------

HAL_SUBSYSTEM_RULES: tuple[tuple[str, re.Pattern[str]], ...] = (
    ("01-soc-cpu-abi-rt-smp", re.compile(r"ThreadMap|Rtkit|FPSCR|mlockall|MCL_CURRENT|MCL_FUTURE|/proc/stat|ForkJoin|RealtimeContract|setAffinity|sched_setscheduler|nice", re.I)),
    ("02-power-pmic-standby-bootmenu-handoff", re.compile(r"Imx6Power|standby|bootmenu|WR_TIMER_ST|kexec|poweroff|reboot|powerButton", re.I)),
    ("03-gpio-gpiodrv-watchdog-backlight-safety", re.compile(r"/dev/gpiodrv|/dev/watchdog|gpiodrv|gpio\b|SEL_xDSF|LMT_xOFF|XREADY2|\bH-05\b|\bERR-11\b|INV-MS-WDG", re.I)),
    ("04-front-panel-mcus-subucom-spi", re.compile(r"PanelLink|PanelCodec|PanelMap|LampSchedule|subucom_spi|HardMute|0x8408|crc16|panel_spi", re.I)),
    ("05-touch-dsx1128-strip-ad7147", re.compile(r"TouchDecoder|TouchCalibration|CdcStrip|StripCodec|cdc_spi2\.0|DSX1128|AD7147|0x40017006|CDC-SPI-32|touchcalibration|/dev/input/event", re.I)),
    ("06-display-cwx4352-gpu-backlight", re.compile(r"Imx6Display|GlesRenderer|EglSurface|X11Window|SoftRasterizer|/dev/fb0|/dev/backlight|0x40047000|pwm-backlight|CWX4352|galcore|vivante|FBIO_|INV-MS-BL", re.I)),
    ("07-triple-ssi-alsa-akm-codecs", re.compile(r"CodecGroup|CodecMap|Imx6AudioSystem|AlsaPcmDevice|AlsaCards|ak4458|ak4452|ak5386|pcmC\d|SSI[123]|packTdm|packS24|unpackS24|snd_pcm|RED-09|DSI-DEADLOCK", re.I)),
    ("08-prophet6-analog-filter-dsf", re.compile(r"AnalogLoop|AnalogFilterSlot|AnalogBoard|dac_spi4\.0|DAC7811|IC6400|RED-01|Prophet|kSlewTau|sendGain|returnGain|pingLoop", re.I)),
    ("09-din-midi-uart2-usbb-gadget", re.compile(r"UnitMidi|Imx6MidiSystem|RawMidi|SeqMidi|UsbGadget|/dev/din_midi|kDinRealtimeIoctl|dinIoctl|snddinmidi|g_midi|ttymxc", re.I)),
    ("10-ethernet-pdjl-ableton-usba-host", re.compile(r"ProDjLink|Ableton|eth0|SYNC_GUARD|STAGE_LOCK|pdjl", re.I)),
    ("11-storage-boot-kexec", re.compile(r"Imx6Storage|LinuxStorage|BasicStorage|Uevent|/dev/mtd|/dev/ubi|/dev/mmcblk|/media/usb|remount-ro|ZERO-FLASH|FAT32", re.I)),
    ("12-pcb-bom-connectors-diagnostics", re.compile(r"Sp16Board|SysfsSensors|/sys/class/thermal|hwmon|SystemStatus", re.I)),
)

HW_PATTERNS: tuple[tuple[str, re.Pattern[str]], ...] = (
    ("device_node", re.compile(r"/dev/[A-Za-z0-9_./*-]+")),
    ("sysfs_path", re.compile(r"/sys/[A-Za-z0-9_./*-]+")),
    ("procfs_path", re.compile(r"/proc/[A-Za-z0-9_./*-]+")),
    ("ioctl_magic", re.compile(r"\b(?:0x40047000|0x40017006|FBIO_[A-Z0-9_]+|SND_[A-Z0-9_]+|kDinRealtimeIoctl|_IO[WR]{0,2}\([^)]*\))")),
    ("gpio_pin", re.compile(r"\b(?:GPIO\d+_IO\d+|SEL_xDSF|LMT_xOFF|XREADY2|gpiodrv)\b")),
    ("alsa_device", re.compile(r"\b(?:hw:ak445[28]audio,\d+|pcmC\d+D\d+[pc]|SSI[123]|snddinmidi|g_midi)\b")),
    ("spi_frame", re.compile(r"\b(?:AK4458[A-Z]*|AK4452|AK5386[A-Z]*|DAC7811|AD7147|DSX1128|CWX4352|subucom_spi[\d.]*|cdc_spi[\d.]*|dac_spi[\d.]*|galcore|vivante)\b")),
    ("hal_invariant", re.compile(r"\b(?:H-05|ERR-11|ERR-12|RED-01|RED-09|DSI-DEADLOCK|INV-MS-BL|INV-MS-WDG|CDC-SPI-32|ZERO-FLASH|SYNC_GUARD|MCL_CURRENT|MCL_FUTURE)\b")),
    ("env_var", re.compile(r"\b(?:LIVESP16_[A-Z0-9_]+|BOOTMENU_[A-Z0-9_]+)\b")),
)

INVARIANT_REF_RE = re.compile(
    r"\b(H-05|ERR-11|ERR-12|RED-01|RED-09|DSI-DEADLOCK|INV-MS-BL|INV-MS-WDG|CDC-SPI-32|ZERO-FLASH|SYNC_GUARD)\b"
)

# ---------------------------------------------------------------------------
# INV-FW-03 Clean-Room Sanitization Guards
# ---------------------------------------------------------------------------

CLEANROOM_FORBIDDEN_PATTERNS: tuple[tuple[str, re.Pattern[str]], ...] = (
    ("windows_host_path", re.compile(r"(?:^|[\s\"'(=])[A-Za-z]:[/\\]{1,2}[^\s\"'`,;)}\]]+")),
    ("posix_host_path", re.compile(r"(?:^|[\s\"'(=])/(?:Users|home|mnt/[a-z])/[^\s\"'`,;)}\]]+")),
    ("private_lan_ip", re.compile(r"\b(?:192\.168\.\d{1,3}\.\d{1,3}|10\.\d{1,3}\.\d{1,3}\.\d{1,3}|172\.(?:1[6-9]|2\d|3[01])\.\d{1,3}\.\d{1,3})\b")),
    ("aes_key_file", re.compile(r"(?:^|[\s/\\\"'=:;])aes256\.key(?:$|[\s/\\\"',;:])", re.I)),
    ("pem_private_key", re.compile(r"-----BEGIN\s+(?:[A-Z0-9]+\s+)?PRIVATE\s+KEY-----", re.I)),
)

# ---------------------------------------------------------------------------
# Atomic Persistence & Utilities
# ---------------------------------------------------------------------------

RETRY_ERRNOS = {1, 5, 13, 16, 32}  # EPERM, EIO, EACCES, EBUSY, Windows sharing violation


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_text(text: str) -> str:
    return hashlib.sha256(text.encode("utf-8")).hexdigest()


def write_atomic(target: Path, content: str) -> None:
    """Write UTF-8 LF text atomically with fsync and Windows-resilient retries."""
    target.parent.mkdir(parents=True, exist_ok=True)
    normalized = content.replace("\r\n", "\n").replace("\r", "\n")
    nonce = uuid.uuid4().hex[:12]
    tmp_path = target.parent / f".{target.name}.tmp-{os.getpid()}-{nonce}"
    try:
        with open(tmp_path, "w", encoding="utf-8", newline="\n") as fh:
            fh.write(normalized)
            fh.flush()
            os.fsync(fh.fileno())
        delay = 0.02
        for attempt in range(6):
            try:
                os.replace(tmp_path, target)
                return
            except OSError as exc:
                winerr = getattr(exc, "winerror", None)
                if attempt < 5 and (exc.errno in RETRY_ERRNOS or winerr in (5, 32)):
                    time.sleep(delay)
                    delay *= 2.0
                    continue
                raise
    finally:
        if tmp_path.exists():
            try:
                tmp_path.unlink()
            except OSError:
                pass


def sanitize_string(text: str) -> str:
    """Redact any accidental host paths, private IPs, or key references (INV-FW-03)."""
    out = text
    out = re.sub(r"[A-Za-z]:[/\\]{1,2}[^\s\"'`,;)}\]]+", "<HOST_PATH_REDACTED>", out)
    out = re.sub(r"(^|[\s\"'(=])/(?:Users|home|mnt/[a-z])/[^\s\"'`,;)}\]]+", r"\1<HOST_PATH_REDACTED>", out)
    out = re.sub(
        r"\b(?:192\.168\.\d{1,3}\.\d{1,3}|10\.\d{1,3}\.\d{1,3}\.\d{1,3}|172\.(?:1[6-9]|2\d|3[01])\.\d{1,3}\.\d{1,3})\b",
        "<PRIVATE_IP_REDACTED>",
        out,
    )
    out = re.sub(r"aes256\.key", "<UNIT_KEY_REDACTED>", out, flags=re.I)
    out = re.sub(r"-----BEGIN\s+(?:[A-Z0-9]+\s+)?PRIVATE\s+KEY-----", "<PEM_KEY_REDACTED>", out, flags=re.I)
    return out


def sanitize_record(obj: Any) -> Any:
    """Recursively sanitize emitted JSON structures for INV-FW-03 compliance."""
    if isinstance(obj, str):
        return sanitize_string(obj)
    if isinstance(obj, list):
        return [sanitize_record(x) for x in obj]
    if isinstance(obj, dict):
        return {k: sanitize_record(v) for k, v in obj.items()}
    return obj


def verify_clean_room(text: str, label: str = "artifact") -> list[dict[str, str]]:
    """Fail-closed scanner verifying zero INV-FW-03 violations in serialized output."""
    findings: list[dict[str, str]] = []
    for name, pat in CLEANROOM_FORBIDDEN_PATTERNS:
        m = pat.search(text)
        if m:
            findings.append({
                "rule": name,
                "artifact": label,
                "sample": m.group(0)[:64],
            })
    return findings


def git_info(repo_root: Path) -> tuple[str, bool]:
    commit = "unknown"
    dirty = False
    try:
        res = subprocess.run(
            ["git", "rev-parse", "--short=12", "HEAD"],
            cwd=repo_root,
            capture_output=True,
            text=True,
            timeout=5,
        )
        if res.returncode == 0 and res.stdout.strip():
            commit = res.stdout.strip()
        st = subprocess.run(
            ["git", "status", "--porcelain", "--", "src", "tests"],
            cwd=repo_root,
            capture_output=True,
            text=True,
            timeout=5,
        )
        if st.returncode == 0 and st.stdout.strip():
            dirty = True
    except (OSError, subprocess.SubprocessError):
        pass
    return commit, dirty


# ---------------------------------------------------------------------------
# Module & Lint Helpers
# ---------------------------------------------------------------------------

def canonical_module_of(rel_repo_path: str) -> str:
    if rel_repo_path.startswith("src/"):
        sub = rel_repo_path[4:].split("/", 1)[0]
        if sub in CANONICAL_MODULES:
            return sub
        return sub
    if rel_repo_path.startswith("tests/"):
        return "tests"
    return "root"


def dag_module_of(rel_src_path: str) -> str:
    parts = rel_src_path.split("/")
    if parts[0] == "base" and len(parts) > 1 and parts[1] == "os":
        return "base/os"
    if parts[0] == "platform":
        if len(parts) > 2 and parts[1] == "shared":
            if parts[2] in OS_SUBDIRS:
                return f"platform/shared/{parts[2]}"
            return "platform/shared"
        if len(parts) > 1:
            return "platform/" + parts[1]
    return parts[0]


def dag_allowed(src_module: str, target_inc: str) -> bool:
    if src_module == "platform/shared" and any(
        target_inc == f"platform/shared/{os_name}" or target_inc.startswith(f"platform/shared/{os_name}/")
        for os_name in OS_SUBDIRS
    ):
        return False
    if src_module.startswith("platform/shared/"):
        src_os = src_module.split("/", 2)[2]
        if src_os in OS_SUBDIRS and any(
            other_os != src_os
            and (
                target_inc == f"platform/shared/{other_os}"
                or target_inc.startswith(f"platform/shared/{other_os}/")
            )
            for other_os in OS_SUBDIRS
        ):
            return False
    if target_inc == src_module or target_inc.startswith(src_module + "/"):
        return True
    key = (
        "platform/*"
        if src_module.startswith("platform/") and not src_module.startswith("platform/shared")
        else src_module
    )
    return any(target_inc == r or target_inc.startswith(r + "/") for r in DAG_RULES.get(key, []))


def strip_rt_line(line: str, state: dict[str, bool]) -> str:
    out: list[str] = []
    i = 0
    n = len(line)
    while i < n:
        if state["block"]:
            j = line.find("*/", i)
            if j < 0:
                return "".join(out)
            state["block"] = False
            i = j + 2
            continue
        c = line[i]
        if line.startswith("//", i):
            break
        if line.startswith("/*", i):
            state["block"] = True
            i += 2
            continue
        if c in "\"'":
            j = i + 1
            while j < n and line[j] != c:
                j += 2 if line[j] == "\\" else 1
            out.append(" ")
            i = j + 1
            continue
        out.append(c)
        i += 1
    return "".join(out)


def run_rt_lint_on_file(rel_path: str, lines: list[str]) -> list[dict[str, Any]]:
    if not rel_path.startswith(RT_DIRS) or rel_path in RT_EXCLUDED:
        return []
    if not rel_path.endswith((".h", ".hpp", ".cpp")):
        return []
    state = {"block": False}
    findings: list[dict[str, Any]] = []
    for lineno, raw in enumerate(lines, 1):
        code = strip_rt_line(raw, state)
        if not code.strip():
            continue
        hits: list[str] = []
        for rule, what in RT_RULES:
            if what == "operator delete":
                if re.search(r"\bdelete\b", code) and not re.search(r"=\s*delete\b", code):
                    hits.append(what)
            elif rule.search(code):
                hits.append(what)
        if hits and not RT_OK_RE.search(raw):
            findings.append({
                "line": lineno,
                "rules": hits,
                "snippet": raw.strip()[:160],
            })
    return findings


def infer_hal_subsystem(text: str, rel_path: str) -> str | None:
    combined = f"{rel_path}\n{text}"
    for slug, pat in HAL_SUBSYSTEM_RULES:
        if pat.search(combined):
            return slug
    return None


# ---------------------------------------------------------------------------
# C++20 Lexer (Comments, Raw Strings, Normal Strings, Digit Separators, PP)
# ---------------------------------------------------------------------------

@dataclass(slots=True)
class Token:
    kind: str  # IDENT, NUM, OP, PUNCT, STR
    text: str
    line: int


@dataclass(slots=True)
class ExtractedLiteral:
    text: str
    line: int


CPP_MULTI_OPS = (
    "<=>", "->*", "::", "->", ".*", "++", "--", "<<", ">>", "<=", ">=", "==", "!=",
    "&&", "||", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "##",
)


def lex_cpp20(source: str) -> tuple[list[Token], list[ExtractedLiteral], list[tuple[int, str]]]:
    """Lex C++20 source into clean tokens, extracted string literals, and #include lines.

    Handles //, /* */, raw strings R"delim(...)delim", string/char literals with escapes,
    C++14 numeric digit separators (1'000'000), and preprocessor directives with backslash
    line continuations while keeping exact 1-based line numbers.
    """
    tokens: list[Token] = []
    literals: list[ExtractedLiteral] = []
    includes: list[tuple[int, str]] = []

    n = len(source)
    i = 0
    line = 1
    at_line_start = True

    while i < n:
        ch = source[i]

        if ch == "\n":
            line += 1
            i += 1
            at_line_start = True
            continue

        if ch in " \t\r\v\f":
            i += 1
            continue

        # Line comment
        if ch == "/" and i + 1 < n and source[i + 1] == "/":
            nl = source.find("\n", i + 2)
            if nl < 0:
                break
            i = nl
            continue

        # Block comment
        if ch == "/" and i + 1 < n and source[i + 1] == "*":
            end = source.find("*/", i + 2)
            if end < 0:
                line += source[i:].count("\n")
                break
            line += source[i : end + 2].count("\n")
            i = end + 2
            continue

        # Preprocessor directive at logical line start
        if at_line_start and ch == "#":
            start_line = line
            j = i
            buf: list[str] = []
            while j < n:
                nl = source.find("\n", j)
                if nl < 0:
                    buf.append(source[j:])
                    j = n
                    break
                segment = source[j:nl]
                buf.append(segment)
                line += 1
                j = nl + 1
                if segment.rstrip("\r").endswith("\\"):
                    continue
                break
            directive = "".join(buf)
            m_inc = INCLUDE_QUOTE_RE.match(directive)
            if m_inc:
                includes.append((start_line, m_inc.group(1)))
            else:
                m_any = INCLUDE_ANY_RE.match(directive)
                if m_any and m_any.group(1) == '"':
                    includes.append((start_line, m_any.group(2)))
            i = j
            at_line_start = True
            continue

        at_line_start = False

        # Raw string literal: R"delim(...)delim" (or u8R"...", LR"...", uR"...", UR"...")
        raw_prefix_len = 0
        if source.startswith('R"', i):
            raw_prefix_len = 1
        elif source.startswith(('LR"', 'uR"', 'UR"'), i):
            raw_prefix_len = 2
        elif source.startswith('u8R"', i):
            raw_prefix_len = 3

        if raw_prefix_len > 0:
            start_line = line
            delim_start = i + raw_prefix_len + 1
            paren = source.find("(", delim_start)
            if paren >= 0 and paren - delim_start <= 32 and "\n" not in source[delim_start:paren]:
                delim = source[delim_start:paren]
                closing = f"){delim}\""
                end_pos = source.find(closing, paren + 1)
                if end_pos >= 0:
                    raw_val = source[paren + 1 : end_pos]
                    literals.append(ExtractedLiteral(raw_val, start_line))
                    tokens.append(Token("STR", '""', start_line))
                    line += source[i : end_pos + len(closing)].count("\n")
                    i = end_pos + len(closing)
                    continue

        # Normal string literal (with optional encoding prefix)
        str_prefix_len = 0
        if ch == '"':
            str_prefix_len = 0
        elif source.startswith(('L"', 'u"', 'U"'), i):
            str_prefix_len = 1
        elif source.startswith('u8"', i):
            str_prefix_len = 2
        else:
            str_prefix_len = -1

        if str_prefix_len >= 0:
            start_line = line
            j = i + str_prefix_len + 1
            chars: list[str] = []
            while j < n:
                c2 = source[j]
                if c2 == "\\" and j + 1 < n:
                    nxt = source[j + 1]
                    if nxt == "\n":
                        line += 1
                    chars.append(c2)
                    chars.append(nxt)
                    j += 2
                    continue
                if c2 == '"':
                    j += 1
                    break
                if c2 == "\n":
                    line += 1
                chars.append(c2)
                j += 1
            val = "".join(chars)
            literals.append(ExtractedLiteral(val, start_line))
            tokens.append(Token("STR", f'"{val}"', start_line))
            i = j
            continue

        # Char literal (not a numeric separator)
        if ch == "'":
            start_line = line
            j = i + 1
            while j < n:
                c2 = source[j]
                if c2 == "\\" and j + 1 < n:
                    if source[j + 1] == "\n":
                        line += 1
                    j += 2
                    continue
                if c2 == "'":
                    j += 1
                    break
                if c2 == "\n":
                    line += 1
                    break
                j += 1
            tokens.append(Token("NUM", source[i:j], start_line))
            i = j
            continue

        # Numeric literal (including C++14 digit separators 1'000'000)
        if ch.isdigit() or (ch == "." and i + 1 < n and source[i + 1].isdigit()):
            start_line = line
            j = i
            while j < n:
                cj = source[j]
                if cj.isalnum() or cj in "._'":
                    if cj in "eEpP" and j + 1 < n and source[j + 1] in "+-":
                        j += 2
                        continue
                    j += 1
                    continue
                break
            tokens.append(Token("NUM", source[i:j], start_line))
            i = j
            continue

        # Identifier / keyword
        if ch.isalpha() or ch == "_":
            j = i + 1
            while j < n and (source[j].isalnum() or source[j] == "_"):
                j += 1
            tokens.append(Token("IDENT", source[i:j], line))
            i = j
            continue

        # Multi-character operators
        matched_op = None
        for op in CPP_MULTI_OPS:
            if source.startswith(op, i):
                matched_op = op
                break
        if matched_op:
            tokens.append(Token("OP", matched_op, line))
            i += len(matched_op)
            continue

        # Single-character punctuation/operator
        tokens.append(Token("PUNCT", ch, line))
        i += 1

    return tokens, literals, includes


# ---------------------------------------------------------------------------
# Brace-Aware C++20 Parser
# ---------------------------------------------------------------------------

CONTROL_KEYWORDS = frozenset({
    "if", "else", "for", "while", "switch", "catch", "return", "co_return",
    "co_yield", "sizeof", "alignof", "decltype", "static_assert", "requires",
    "throw", "delete", "new", "typedef", "using", "friend",
})

POST_PAREN_QUALIFIERS = frozenset({
    "const", "volatile", "noexcept", "override", "final", "mutable",
    "throw", "requires", "consteval", "constexpr",
})


@dataclass
class ParsedFunction:
    id: str
    name: str
    qualified_name: str
    signature: str
    file: str
    start_line: int
    end_line: int
    module: str
    is_realtime: bool
    hal_subsystem: str | None
    class_name: str | None
    is_virtual: bool
    is_noexcept: bool
    body_sha256: str
    body_tokens: list[Token] = field(default_factory=list)
    body_literals: list[str] = field(default_factory=list)
    is_rt_ok: bool = False


@dataclass
class ParsedClass:
    id: str
    name: str
    qualified_name: str
    kind: str  # class | struct | enum | enum_class
    module: str
    file: str
    line: int
    start_line: int
    end_line: int
    base_classes: list[str] = field(default_factory=list)
    derived_classes: list[str] = field(default_factory=list)
    methods: list[str] = field(default_factory=list)
    fields: list[str] = field(default_factory=list)
    is_realtime_safe: bool = False
    hal_subsystem: str | None = None


def _make_fn_id(module: str, qualified_name: str, file_rel: str, start_line: int, signature: str) -> str:
    digest = sha256_text(f"{file_rel}:{start_line}:{signature}")[:8]
    return f"fn:{module}:{qualified_name}:{digest}"


def _make_class_id(module: str, qualified_name: str, file_rel: str, start_line: int) -> str:
    digest = sha256_text(f"{file_rel}:{start_line}:{qualified_name}")[:8]
    return f"cls:{module}:{qualified_name}:{digest}"


def _format_tokens(toks: list[Token]) -> str:
    if not toks:
        return ""
    parts: list[str] = []
    no_space_before = {"::", "(", ")", "[", "]", ",", ";", ".", "->", "++", "--", ">"}
    no_space_after = {"::", "(", "[", ".", "->", "~"}
    prev = ""
    for t in toks:
        txt = t.text
        if parts and txt not in no_space_before and prev not in no_space_after:
            if not (prev == "operator" and txt in ("(", "[", "==", "!=", "<", ">", "+", "-", "*", "/")):
                parts.append(" ")
        parts.append(txt)
        prev = txt
    return "".join(parts)


def _find_matching(tokens: list[Token], idx: int, open_ch: str, close_ch: str) -> int:
    depth = 0
    n = len(tokens)
    i = idx
    while i < n:
        txt = tokens[i].text
        if txt == open_ch:
            depth += 1
        elif txt == close_ch:
            depth -= 1
            if depth == 0:
                return i
        i += 1
    return n - 1


def _skip_angles(tokens: list[Token], idx: int) -> int:
    """Advance past template <...> balanced bracket group."""
    depth = 0
    n = len(tokens)
    i = idx
    while i < n:
        txt = tokens[i].text
        if txt == "<":
            depth += 1
        elif txt == ">":
            depth -= 1
            if depth <= 0:
                return i
        elif txt == ">>":
            depth -= 2
            if depth <= 0:
                return i
        elif txt in ("{", ";"):
            return i - 1
        i += 1
    return n - 1


def _strip_attributes(tokens: list[Token], idx: int) -> int:
    """Skip C++ [[attr]] or __attribute__((...)) if present at idx."""
    n = len(tokens)
    while idx < n:
        if idx + 1 < n and tokens[idx].text == "[" and tokens[idx + 1].text == "[":
            depth = 0
            while idx < n:
                if tokens[idx].text == "[":
                    depth += 1
                elif tokens[idx].text == "]":
                    depth -= 1
                    if depth == 0:
                        idx += 1
                        break
                idx += 1
            continue
        if tokens[idx].text == "__attribute__" and idx + 1 < n and tokens[idx + 1].text == "(":
            idx = _find_matching(tokens, idx + 1, "(", ")") + 1
            continue
        break
    return idx


def _split_scope_prefix(scopes: list[tuple[str, str, str]]) -> tuple[str, str | None]:
    """Return (namespace_or_class_prefix, enclosing_class_qualified_name)."""
    ns_parts: list[str] = []
    class_parts: list[str] = []
    in_class = False
    for kind, name, _ in scopes:
        if kind == "extern_c":
            continue
        if kind == "namespace":
            ns_parts.append(name if name else "(anon)")
        elif kind in ("class", "struct"):
            ns_parts.append(name)
            if not in_class:
                class_parts = list(ns_parts)
                in_class = True
            else:
                class_parts.append(name)
    prefix = "::".join(ns_parts)
    cls_q = "::".join(class_parts) if in_class else None
    return prefix, cls_q


def _extract_fn_name_and_class(
    pre_paren: list[Token],
    scopes: list[tuple[str, str, str]],
) -> tuple[str, str, str | None] | None:
    """From tokens before `(params)`, extract (short_name, qualified_name, class_name)."""
    if not pre_paren:
        return None
    # Disallow unparenthesized '=' before '(' (variable initialization, lambda assignment)
    angle_d = 0
    bracket_d = 0
    for t in pre_paren:
        if t.text == "<":
            angle_d += 1
        elif t.text == ">":
            angle_d = max(0, angle_d - 1)
        elif t.text == "[":
            bracket_d += 1
        elif t.text == "]":
            bracket_d = max(0, bracket_d - 1)
        elif t.text == "=" and angle_d == 0 and bracket_d == 0:
            # Allow `operator=`!
            idx_t = pre_paren.index(t)
            if idx_t == 0 or pre_paren[idx_t - 1].text != "operator":
                return None

    # Handle `operator ...`
    op_idx = -1
    for k in range(len(pre_paren) - 1, -1, -1):
        if pre_paren[k].text == "operator":
            op_idx = k
            break

    if op_idx >= 0:
        op_tokens = pre_paren[op_idx:]
        short_name = "operator" + "".join(t.text for t in op_tokens[1:])
        if not short_name or short_name == "operator":
            short_name = "operator()"
        qual_parts: list[str] = []
        k = op_idx - 1
        while k >= 1 and pre_paren[k].text == "::":
            if pre_paren[k - 1].text == ">":
                # Skip template args on Class<T>::operator...
                p = k - 1
                ad = 0
                while p >= 0:
                    if pre_paren[p].text == ">":
                        ad += 1
                    elif pre_paren[p].text == "<":
                        ad -= 1
                        if ad == 0:
                            break
                    p -= 1
                k = p - 1
                if k >= 0:
                    qual_parts.insert(0, pre_paren[k].text)
                    k -= 1
            else:
                qual_parts.insert(0, pre_paren[k - 1].text)
                k -= 2
        prefix, cls_q = _split_scope_prefix(scopes)
        if qual_parts:
            out_cls = "::".join(([prefix] if prefix else []) + qual_parts)
            return short_name, f"{out_cls}::{short_name}", out_cls
        qname = f"{prefix}::{short_name}" if prefix else short_name
        return short_name, qname, cls_q

    # Normal function or destructor: walk backwards from end of pre_paren
    end = len(pre_paren) - 1
    # Skip trailing template args on function name e.g. foo<int>(...)
    if pre_paren[end].text == ">":
        ad = 0
        while end >= 0:
            if pre_paren[end].text == ">":
                ad += 1
            elif pre_paren[end].text == "<":
                ad -= 1
                if ad == 0:
                    end -= 1
                    break
            end -= 1
    if end < 0:
        return None

    last = pre_paren[end]
    if last.kind != "IDENT":
        return None
    if last.text in CONTROL_KEYWORDS:
        return None

    short_name = last.text
    pos = end - 1
    if pos >= 0 and pre_paren[pos].text == "~":
        short_name = "~" + short_name
        pos -= 1

    # Collect explicit scope qualifiers `A::B::`
    qual_parts = []
    while pos >= 1 and pre_paren[pos].text == "::":
        q_idx = pos - 1
        if pre_paren[q_idx].text == ">":
            ad = 0
            while q_idx >= 0:
                if pre_paren[q_idx].text == ">":
                    ad += 1
                elif pre_paren[q_idx].text == "<":
                    ad -= 1
                    if ad == 0:
                        q_idx -= 1
                        break
                q_idx -= 1
        if q_idx >= 0 and pre_paren[q_idx].kind == "IDENT":
            qual_parts.insert(0, pre_paren[q_idx].text)
            pos = q_idx - 1
        else:
            break

    prefix, cls_q = _split_scope_prefix(scopes)
    if qual_parts:
        full_prefix = "::".join(([prefix] if prefix else []) + qual_parts)
        qname = f"{full_prefix}::{short_name}"
        # Determine class_name for out-of-line Class::method
        if cls_q is None:
            cls_q = full_prefix
        return short_name, qname, cls_q
    qname = f"{prefix}::{short_name}" if prefix else short_name
    return short_name, qname, cls_q


def parse_cpp20_file(
    rel_path: str,
    source: str,
    literals_by_line: dict[int, list[str]],
    tokens: list[Token],
    is_rt_file: bool,
    rt_ok_lines: set[int],
) -> tuple[list[ParsedFunction], list[ParsedClass], int]:
    """Parse classes, structs, enums, and function/method definitions from tokens."""
    functions: list[ParsedFunction] = []
    classes: list[ParsedClass] = []
    parse_errors = 0
    module = canonical_module_of(rel_path)

    # Stack entries: (kind, name, class_obj_or_None)
    scopes: list[tuple[str, str, ParsedClass | None]] = []
    stmt_start = 0
    i = 0
    n = len(tokens)

    # Track balanced braces globally for parse_errors check
    brace_depth = 0

    while i < n:
        tok = tokens[i]
        txt = tok.text

        # Skip stray template<...> prefix at start of statement so class/fn detection works cleanly
        if i == stmt_start and txt == "template" and i + 1 < n and tokens[i + 1].text == "<":
            end_ang = _skip_angles(tokens, i + 1)
            i = end_ang + 1
            stmt_start = i
            continue

        # Handle attributes at statement start
        if i == stmt_start and (
            (txt == "[" and i + 1 < n and tokens[i + 1].text == "[")
            or txt == "__attribute__"
        ):
            i = _strip_attributes(tokens, i)
            stmt_start = i
            continue

        # extern "C" { ... }
        if i == stmt_start and txt == "extern" and i + 2 < n and tokens[i + 1].kind == "STR" and tokens[i + 2].text == "{":
            scopes.append(("extern_c", "", None))
            brace_depth += 1
            i += 3
            stmt_start = i
            continue

        # namespace [inline] a::b { ... } (ignore `namespace alias = ...;`)
        if txt == "namespace" and (i == stmt_start or (i > stmt_start and tokens[i - 1].text == "inline")):
            j = i + 1
            ns_parts: list[str] = []
            while j < n and tokens[j].kind == "IDENT":
                ns_parts.append(tokens[j].text)
                j += 1
                if j < n and tokens[j].text == "::":
                    j += 1
                    continue
                break
            if j < n and tokens[j].text == "{":
                scopes.append(("namespace", "::".join(ns_parts), None))
                brace_depth += 1
                i = j + 1
                stmt_start = i
                continue

        # class / struct / enum [class|struct] Name [: base] { ... }
        if txt in ("class", "struct", "enum") and (
            i == stmt_start
            or (i == stmt_start + 1 and tokens[stmt_start].text in ("typedef", "friend"))
        ):
            # Ignore `enum class` / `enum struct` vs `class` inside template/param or `friend class Foo;`
            if i > stmt_start and tokens[stmt_start].text == "friend":
                pass
            else:
                kind = txt
                j = i + 1
                if kind == "enum" and j < n and tokens[j].text in ("class", "struct"):
                    kind = "enum_class"
                    j += 1
                j = _strip_attributes(tokens, j)
                if j < n and tokens[j].kind == "IDENT":
                    cname = tokens[j].text
                    c_start_line = tok.line
                    j += 1
                    # Skip optional `final` or template specialization `<...>`
                    if j < n and tokens[j].text == "<":
                        j = _skip_angles(tokens, j) + 1
                    if j < n and tokens[j].text == "final":
                        j += 1
                    # Collect base classes until `{` or `;`
                    bases: list[str] = []
                    if j < n and tokens[j].text == ":":
                        k = j + 1
                        cur_base: list[str] = []
                        ad = 0
                        while k < n and not (tokens[k].text in ("{", ";") and ad == 0):
                            tk = tokens[k].text
                            if tk == "<":
                                ad += 1
                            elif tk == ">":
                                ad = max(0, ad - 1)
                            if tk == "," and ad == 0:
                                bstr = "".join(cur_base).strip()
                                if bstr:
                                    bases.append(bstr)
                                cur_base = []
                            elif tk not in ("public", "protected", "private", "virtual") or ad > 0:
                                cur_base.append(tk)
                            k += 1
                        bstr = "".join(cur_base).strip()
                        if bstr:
                            bases.append(bstr)
                        j = k
                    if j < n and tokens[j].text == "{":
                        prefix, _ = _split_scope_prefix(scopes)
                        qname = f"{prefix}::{cname}" if prefix else cname
                        end_brace_idx = _find_matching(tokens, j, "{", "}")
                        c_end_line = tokens[end_brace_idx].line if end_brace_idx < n else c_start_line
                        cls_obj = ParsedClass(
                            id=_make_class_id(module, qname, rel_path, c_start_line),
                            name=cname,
                            qualified_name=qname,
                            kind=kind,
                            module=module,
                            file=rel_path,
                            line=c_start_line,
                            start_line=c_start_line,
                            end_line=c_end_line,
                            base_classes=bases,
                            is_realtime_safe=is_rt_file,
                            hal_subsystem=infer_hal_subsystem(qname, rel_path),
                        )
                        classes.append(cls_obj)
                        if kind in ("enum", "enum_class"):
                            # Extract enum constants as fields and skip enum body
                            k = j + 1
                            expect_id = True
                            while k < end_brace_idx:
                                if expect_id and tokens[k].kind == "IDENT":
                                    cls_obj.fields.append(tokens[k].text)
                                    expect_id = False
                                elif tokens[k].text == ",":
                                    expect_id = True
                                k += 1
                            i = end_brace_idx + 1
                            if i < n and tokens[i].text == ";":
                                i += 1
                            stmt_start = i
                            continue
                        scopes.append((kind, cname, cls_obj))
                        brace_depth += 1
                        i = j + 1
                        stmt_start = i
                        continue

        # Closing brace of namespace / class / extern "C"
        if txt == "}":
            if brace_depth > 0:
                brace_depth -= 1
            if scopes:
                skind, _, sobj = scopes.pop()
                if sobj is not None:
                    sobj.end_line = tok.line
            i += 1
            if i < n and tokens[i].text == ";":
                i += 1
            stmt_start = i
            continue

        # Statement terminator `;`
        if txt == ";":
            # Check if we are inside a class/struct and this was a field declaration
            if scopes and scopes[-1][0] in ("class", "struct") and scopes[-1][2] is not None:
                stmt_toks = tokens[stmt_start:i]
                if stmt_toks and stmt_toks[0].text not in ("using", "typedef", "static_assert", "friend", "public", "protected", "private"):
                    # Field if no '(' before '=' or '{' (excluding function pointers / lambdas)
                    has_paren = any(t.text == "(" for t in stmt_toks)
                    if not has_paren:
                        # Field name is last IDENT before optional '=' / '{' / '[' / ':'
                        cut = len(stmt_toks)
                        for idx_s, st in enumerate(stmt_toks):
                            if st.text in ("=", "{", "[", ":"):
                                cut = idx_s
                                break
                        for idx_s in range(cut - 1, -1, -1):
                            if stmt_toks[idx_s].kind == "IDENT":
                                scopes[-1][2].fields.append(stmt_toks[idx_s].text)
                                break
            i += 1
            stmt_start = i
            continue

        # Access specifier inside class/struct (`public:`, `protected:`, `private:`)
        if txt in ("public", "protected", "private") and i + 1 < n and tokens[i + 1].text == ":":
            i += 2
            stmt_start = i
            continue

        # Top-level or class-level `{` that is NOT a function (e.g. aggregate initializer `Foo x { ... };` or `static const int arr[] = { ... };`)
        if txt == "{":
            # Check if preceding statement was a function definition!
            stmt_toks = tokens[stmt_start:i]
            fn_parsed = _try_parse_function_header(stmt_toks, scopes)
            end_brace_idx = _find_matching(tokens, i, "{", "}")
            if fn_parsed is not None:
                short_name, qname, cls_q, sig, is_virt, is_noex, start_ln = fn_parsed
                end_ln = tokens[end_brace_idx].line if end_brace_idx < n else tok.line
                body_toks = tokens[i + 1 : end_brace_idx]
                norm_body = " ".join(t.text for t in body_toks)
                body_hash = sha256_text(norm_body)
                body_lits: list[str] = []
                for ln in range(start_ln, end_ln + 1):
                    if ln in literals_by_line:
                        body_lits.extend(literals_by_line[ln])
                rt_ok = any(ln in rt_ok_lines for ln in range(start_ln, end_ln + 1))
                fn_is_rt = is_rt_file and not rt_ok
                fn_text_hint = qname + " " + " ".join(body_lits[:20]) + " " + norm_body[:400]
                hal_sub = infer_hal_subsystem(fn_text_hint, rel_path)
                fn_id = _make_fn_id(module, qname, rel_path, start_ln, sig)
                functions.append(ParsedFunction(
                    id=fn_id,
                    name=short_name,
                    qualified_name=qname,
                    signature=sig,
                    file=rel_path,
                    start_line=start_ln,
                    end_line=end_ln,
                    module=module,
                    is_realtime=fn_is_rt,
                    hal_subsystem=hal_sub,
                    class_name=cls_q,
                    is_virtual=is_virt,
                    is_noexcept=is_noex,
                    body_sha256=body_hash,
                    body_tokens=body_toks,
                    body_literals=body_lits,
                    is_rt_ok=rt_ok,
                ))
                if scopes and scopes[-1][2] is not None and cls_q == scopes[-1][2].qualified_name:
                    scopes[-1][2].methods.append(short_name)
                elif cls_q is not None:
                    # Attach method name to matching class if defined in same file
                    for c in reversed(classes):
                        if c.qualified_name == cls_q:
                            if short_name not in c.methods:
                                c.methods.append(short_name)
                            break
            # Consume balanced `{ ... }` body cleanly
            i = end_brace_idx + 1
            if i < n and tokens[i].text == ";":
                i += 1
            stmt_start = i
            continue

        # Skip balanced `(...)` and `[...]` so internal `{...}` in member-init or attributes aren't split prematurely
        if txt == "(":
            i = _find_matching(tokens, i, "(", ")") + 1
            continue
        if txt == "[":
            i = _find_matching(tokens, i, "[", "]") + 1
            continue

        i += 1

    if brace_depth != 0:
        parse_errors += 1

    return functions, classes, parse_errors


def _try_parse_function_header(
    stmt_toks: list[Token],
    scopes: list[tuple[str, str, str | None]],
) -> tuple[str, str, str | None, str, bool, bool, int] | None:
    """Inspect tokens before `{` to see if this is a C++20 function/method/ctor/dtor definition."""
    if not stmt_toks:
        return None
    first_txt = stmt_toks[0].text
    if first_txt in CONTROL_KEYWORDS or first_txt in ("namespace", "class", "struct", "enum", "union", "extern"):
        return None

    # Find the parameter list `(...)` at depth 0 of angles/brackets, before any `:` member-init
    # Watch out for `operator()` or `operator==`!
    n = len(stmt_toks)
    paren_open = -1
    paren_close = -1
    k = 0
    angle_d = 0
    while k < n:
        t = stmt_toks[k].text
        if t == "<":
            angle_d += 1
        elif t == ">":
            angle_d = max(0, angle_d - 1)
        elif t == ">>":
            angle_d = max(0, angle_d - 2)
        elif t == "operator" and k + 2 < n and stmt_toks[k + 1].text == "(" and stmt_toks[k + 2].text == ")":
            # Skip `operator()`'s empty parens to find parameter list
            k += 3
            continue
        elif t == "(" and angle_d == 0:
            paren_open = k
            paren_close = _find_matching(stmt_toks, k, "(", ")")
            break
        elif t == "=" and angle_d == 0:
            # `=` before `(` means variable init like `auto fn = []() { ... }`
            if k == 0 or stmt_toks[k - 1].text != "operator":
                return None
        k += 1

    if paren_open < 0 or paren_close <= paren_open:
        return None

    pre_paren = stmt_toks[:paren_open]
    post_paren = stmt_toks[paren_close + 1 :]

    # Reject macro invocations like APP_PARAM(...) or TEST_CASE(...) if there's nothing after `)` except... wait:
    # A function definition before `{` can have:
    # - qualifiers: const, volatile, noexcept(...), override, final, &, &&, -> RetType, requires ..., throw(...)
    # - constructor member initializer list starting with `:`
    # Reject if post_paren contains `=` at top level (like `foo(x) = {1}`)
    if post_paren:
        first_post = post_paren[0].text
        if first_post == "=":
            return None
        # Check for member initializer list `:` (single colon, not `::`)
        if first_post == ":":
            pass
        else:
            # Verify first token after `)` is a valid C++ function suffix
            if first_post not in POST_PAREN_QUALIFIERS and first_post not in ("&", "&&", "->", "[[", "__attribute__"):
                return None

    # Disallow `->` or `.` inside pre_paren (that would be a call expression, not a decl)
    for t in pre_paren:
        if t.text in (".", "->") and not (len(pre_paren) >= 2 and "operator" in [x.text for x in pre_paren]):
            return None

    extracted = _extract_fn_name_and_class(pre_paren, scopes)
    if extracted is None:
        return None
    short_name, qname, cls_q = extracted

    # Reject C++ keywords accidentally matched as function name
    if short_name in CONTROL_KEYWORDS or short_name in ("main_discard", "decltype", "alignas"):
        return None

    # Build clean signature without member initializer list
    sig_end = len(stmt_toks)
    for idx_p, pt in enumerate(post_paren):
        if pt.text == ":":
            sig_end = paren_close + 1 + idx_p
            break
    sig_toks = stmt_toks[:sig_end]
    signature = _format_tokens(sig_toks)

    is_virtual = any(t.text in ("virtual", "override") for t in stmt_toks[:sig_end])
    is_noexcept = any(t.text == "noexcept" for t in post_paren)
    start_line = stmt_toks[0].line

    return short_name, qname, cls_q, signature, is_virtual, is_noexcept, start_line


# ---------------------------------------------------------------------------
# UI, Params, ViewModels & Hardware Xref Extractors
# ---------------------------------------------------------------------------

APP_PARAM_RE = re.compile(r"APP_PARAM\s*\(\s*([A-Za-z0-9_]+)\s*,")
APP_MODEL_STRUCT_RE = re.compile(r"APP_MODEL_STRUCT\s*\(\s*([A-Za-z0-9_]+)\s*\)")
APP_FIELD_RE = re.compile(
    r'APP_FIELD\s*\(\s*([A-Za-z0-9_]+)\s*,\s*([A-Za-z0-9_]+)\s*,\s*(\d+)\s*,\s*"([^"]*)"\s*\)'
)
PARAM_KEY_ATTR_RE = re.compile(r'\.key\s*=\s*"([^"]+)"')
PARAM_LABEL_ATTR_RE = re.compile(r'\.label\s*=\s*"([^"]*)"')
PARAM_GROUP_ATTR_RE = re.compile(r'\.group\s*=\s*"([^"]*)"')
PARAM_TYPE_ATTR_RE = re.compile(r'\.type\s*=\s*ParamType::([A-Za-z0-9_]+)')
PARAM_MIN_ATTR_RE = re.compile(r'\.minValue\s*=\s*([+-]?\d+(?:\.\d+)?(?:[eE][+-]?\d+)?)')
PARAM_MAX_ATTR_RE = re.compile(r'\.maxValue\s*=\s*([+-]?\d+(?:\.\d+)?(?:[eE][+-]?\d+)?)')
PARAM_DEF_ATTR_RE = re.compile(r'\.defaultValue\s*=\s*([+-]?\d+(?:\.\d+)?(?:[eE][+-]?\d+)?)')
PARAM_SCOPE_ATTR_RE = re.compile(r'\.scope\s*=\s*ParamScope::([A-Za-z0-9_]+)')


def parse_params_catalogue(repo_root: Path) -> tuple[list[dict[str, Any]], dict[str, dict[str, Any]]]:
    """Extract all ParamId definitions from catalogue.def & model/fields.def."""
    cat_path = repo_root / "src/params/catalogue.def"
    fields_path = repo_root / "src/model/fields.def"

    model_bindings: dict[str, dict[str, Any]] = {}
    if fields_path.is_file():
        for ln, raw in enumerate(fields_path.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
            m = APP_FIELD_RE.search(raw)
            if m:
                struct_name, member, tag, key = m.groups()
                if key:
                    model_bindings[key] = {
                        "struct": struct_name,
                        "member": member,
                        "tag": int(tag),
                        "fieldsDefLine": ln,
                    }

    params: list[dict[str, Any]] = []
    by_key: dict[str, dict[str, Any]] = {}
    if not cat_path.is_file():
        return params, by_key

    lines = cat_path.read_text(encoding="utf-8", errors="replace").splitlines()
    i = 0
    while i < len(lines):
        raw = lines[i]
        m = APP_PARAM_RE.search(raw)
        if not m:
            i += 1
            continue
        param_id = m.group(1)
        start_ln = i + 1
        block_lines = [raw]
        depth = raw.count("(") - raw.count(")")
        j = i + 1
        while j < len(lines) and depth > 0:
            block_lines.append(lines[j])
            depth += lines[j].count("(") - lines[j].count(")")
            j += 1
        block = " ".join(block_lines)

        key_m = PARAM_KEY_ATTR_RE.search(block)
        key = key_m.group(1) if key_m else param_id
        label_m = PARAM_LABEL_ATTR_RE.search(block)
        group_m = PARAM_GROUP_ATTR_RE.search(block)
        type_m = PARAM_TYPE_ATTR_RE.search(block)
        min_m = PARAM_MIN_ATTR_RE.search(block)
        max_m = PARAM_MAX_ATTR_RE.search(block)
        def_m = PARAM_DEF_ATTR_RE.search(block)
        scope_m = PARAM_SCOPE_ATTR_RE.search(block)

        min_v = float(min_m.group(1)) if min_m else 0.0
        max_v = float(max_m.group(1)) if max_m else 1.0
        def_v = float(def_m.group(1)) if def_m else 0.0

        # Match model binding (exact or prefix match for array fields like midi.note)
        mb = model_bindings.get(key)
        if mb is None:
            for mk, mv in model_bindings.items():
                if key.startswith(mk):
                    mb = mv
                    break

        entry = {
            "paramId": param_id,
            "key": key,
            "name": label_m.group(1) if label_m else param_id,
            "group": group_m.group(1) if group_m else "",
            "type": type_m.group(1) if type_m else "Unknown",
            "scope": scope_m.group(1) if scope_m else "Unknown",
            "range": [min_v, max_v],
            "defaultValue": def_v,
            "file": "src/params/catalogue.def",
            "line": start_ln,
            "modelBinding": mb,
            "dspConsumers": [],
            "uiBindings": [],
        }
        params.append(entry)
        by_key[key] = entry
        by_key[param_id] = entry
        i = j

    return params, by_key


def extract_screens_and_popups(repo_root: Path) -> tuple[list[dict[str, Any]], list[dict[str, Any]]]:
    """Extract ScreenSpec & PopupSpec registrations from src/gui/."""
    screens: list[dict[str, Any]] = []
    popups: list[dict[str, Any]] = []
    gui_dir = repo_root / "src/gui"
    if not gui_dir.is_dir():
        return screens, popups

    # Collect string-view constants (e.g. kPitchRangePopup = "utility.touchStrip.pitchRange")
    gui_str_consts: dict[str, str] = {}
    const_re = re.compile(r'\b(k[A-Z][A-Za-z0-9_]*)\s*=\s*"([^"]+)"')
    for hdr in sorted(gui_dir.rglob("*.h")) + sorted(gui_dir.rglob("*.cpp")):
        for m in const_re.finditer(hdr.read_text(encoding="utf-8", errors="replace")):
            gui_str_consts[m.group(1)] = m.group(2)

    # Parse utility::kCategories first for SettingsList.cpp expansion
    categories: list[tuple[str, str]] = []
    cat_h = gui_dir / "screens/utility/Categories.h"
    if cat_h.is_file():
        cat_txt = cat_h.read_text(encoding="utf-8", errors="replace")
        for m in re.finditer(r'\{\s*"(utility\.[^"]+)"\s*,\s*"([^"]+)"', cat_txt):
            categories.append((m.group(1), m.group(2)))

    screen_add_re = re.compile(r"\bscreens\.add\s*\(")
    popup_add_re = re.compile(r"\b(?:r|popups)\.add\s*\(")
    util_page_re = re.compile(r'utility::page\s*\(\s*"([^"]+)"\s*,\s*"([^"]+)"\s*,\s*"([^"]*)"(?:\s*,\s*"([^"]*)")?\s*\)')

    for cpp in sorted(gui_dir.rglob("*.cpp")):
        rel = cpp.relative_to(repo_root).as_posix()
        txt = cpp.read_text(encoding="utf-8", errors="replace")
        lines = txt.splitlines()

        # Find screens.add(...) calls
        for idx, raw in enumerate(lines, 1):
            if screen_add_re.search(raw):
                snippet = "\n".join(lines[idx - 1 : min(len(lines), idx + 14)])
                # Check if utility::kCategories loop
                if "utility::page(c.id" in snippet:
                    for cid, ctitle in categories:
                        screens.append({
                            "id": cid,
                            "name": ctitle,
                            "parent": "utility",
                            "body": "Full",
                            "bodyComponent": "SettingsList",
                            "file": rel,
                            "line": idx,
                            "viewModel": "UtilityView",
                            "params": [],
                            "handlers": ["registerUtility"],
                            "workflows": [],
                        })
                    continue
                up = util_page_re.search(snippet)
                if up:
                    screens.append({
                        "id": up.group(1),
                        "name": up.group(2),
                        "parent": up.group(4) or "utility",
                        "body": "Full",
                        "bodyComponent": "SettingsList",
                        "file": rel,
                        "line": idx,
                        "viewModel": "UtilityView",
                        "params": [],
                        "handlers": ["registerUtility"],
                        "workflows": [],
                    })
                    continue
                id_m = re.search(r'\.id\s*=\s*"([^"]+)"', snippet)
                title_m = re.search(r'\.title\s*=\s*"([^"]*)"', snippet)
                parent_m = re.search(r'\.parent\s*=\s*"([^"]*)"', snippet)
                body_m = re.search(r'\.body\s*=\s*BodyTemplate::([A-Za-z0-9_]+)', snippet)
                comp_m = re.search(r'\.bodyComponent\s*=\s*"([^"]*)"', snippet)
                if id_m:
                    sid = id_m.group(1)
                    # Extract strip param keys if k*Strip referenced or inline
                    strip_params = re.findall(r'"([a-z]+\.[a-zA-Z0-9_.]+)"', snippet)
                    strip_params = [p for p in strip_params if p != sid and p != (parent_m.group(1) if parent_m else "")]
                    screens.append({
                        "id": sid,
                        "name": title_m.group(1) if title_m else sid,
                        "parent": parent_m.group(1) if parent_m else "",
                        "body": body_m.group(1) if body_m else "Full",
                        "bodyComponent": comp_m.group(1) if comp_m else "",
                        "file": rel,
                        "line": idx,
                        "viewModel": None,
                        "params": sorted(set(strip_params)),
                        "handlers": [],
                        "workflows": [],
                    })

            if popup_add_re.search(raw):
                snippet = "\n".join(lines[idx - 1 : min(len(lines), idx + 8)])
                id_m = re.search(r'\.id\s*=\s*(?:"([^"]+)"|(k[A-Z][A-Za-z0-9_]*))', snippet)
                title_m = re.search(r'\.title\s*=\s*"([^"]*)"', snippet)
                kind_m = re.search(r'\.kind\s*=\s*(?:PopupSpec::Kind::|K::)([A-Za-z0-9_]+)', snippet)
                create_m = re.search(r'\.create\s*=\s*&([A-Za-z0-9_:]+)', snippet)
                comp_m = re.search(r'\.bodyComponent\s*=\s*"([^"]*)"', snippet)
                if id_m:
                    pid = id_m.group(1) or gui_str_consts.get(id_m.group(2), id_m.group(2))
                    popups.append({
                        "id": pid,
                        "kind": kind_m.group(1) if kind_m else "Unknown",
                        "name": title_m.group(1) if title_m else pid,
                        "bodyComponent": comp_m.group(1) if comp_m else "",
                        "factory": create_m.group(1) if create_m else None,
                        "file": rel,
                        "line": idx,
                    })

    # Deduplicate by (id, file, line) and sort deterministically
    screens.sort(key=lambda s: (s["id"], s["file"], s["line"]))
    popups.sort(key=lambda p: (p["id"], p["file"], p["line"]))
    return screens, popups


# ---------------------------------------------------------------------------
# Corpus Discovery, Indexing & Verification
# ---------------------------------------------------------------------------

def discover_files(repo_root: Path) -> tuple[list[Path], list[Path], list[Path]]:
    src_dir = repo_root / "src"
    tests_dir = repo_root / "tests"
    src_files = sorted(
        (p for p in src_dir.rglob("*") if p.is_file() and p.suffix in SRC_EXTENSIONS),
        key=lambda p: p.relative_to(repo_root).as_posix(),
    )
    test_files = sorted(
        (p for p in tests_dir.rglob("*") if p.is_file() and p.suffix in TEST_EXTENSIONS),
        key=lambda p: p.relative_to(repo_root).as_posix(),
    )
    extra_defs = sorted(
        (p for p in (src_dir / "params/catalogue.def", src_dir / "model/fields.def", repo_root / "CMakeLists.txt") if p.is_file()),
        key=lambda p: p.relative_to(repo_root).as_posix(),
    )
    return src_files, test_files, extra_defs


def compute_source_tree_digest(repo_root: Path, src_files: list[Path], test_files: list[Path], extra_defs: list[Path]) -> tuple[str, dict[str, str]]:
    file_hashes: dict[str, str] = {}
    h = hashlib.sha256()
    for p in sorted(src_files + test_files + extra_defs, key=lambda x: x.relative_to(repo_root).as_posix()):
        rel = p.relative_to(repo_root).as_posix()
        digest = sha256_bytes(p.read_bytes())
        file_hashes[rel] = digest
        h.update(f"{rel}:{digest}\n".encode("utf-8"))
    return h.hexdigest(), file_hashes


def load_compile_commands_metadata(repo_root: Path) -> dict[str, list[str]]:
    """Map repo-relative src/ paths to build profiles found in build/*/compile_commands.json."""
    profiles_by_file: dict[str, list[str]] = defaultdict(list)
    build_dir = repo_root / "build"
    if not build_dir.is_dir():
        return {}
    for cc_path in sorted(build_dir.glob("*/compile_commands.json")):
        profile = cc_path.parent.name
        try:
            entries = json.loads(cc_path.read_text(encoding="utf-8", errors="replace"))
        except (OSError, json.JSONDecodeError):
            continue
        if not isinstance(entries, list):
            continue
        for entry in entries:
            if not isinstance(entry, dict):
                continue
            f_str = str(entry.get("file", "")).replace("\\", "/")
            idx = f_str.find("/src/")
            if idx >= 0:
                rel = f_str[idx + 1 :]
                if profile not in profiles_by_file[rel]:
                    profiles_by_file[rel].append(profile)
    return {k: sorted(v) for k, v in profiles_by_file.items()}


def build_corpus(repo_root: Path, out_dir: Path) -> dict[str, Any]:
    src_files, test_files, extra_defs = discover_files(repo_root)
    source_tree_digest, file_hashes = compute_source_tree_digest(repo_root, src_files, test_files, extra_defs)
    compile_profiles = load_compile_commands_metadata(repo_root)
    git_commit, git_dirty = git_info(repo_root)
    generated_at = datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")

    params_list, params_by_key = parse_params_catalogue(repo_root)
    screens_list, popups_list = extract_screens_and_popups(repo_root)
    screen_ids = {s["id"] for s in screens_list}
    popup_ids = {p["id"] for p in popups_list}
    all_ui_ids = screen_ids | popup_ids
    param_keys_set = {p["key"] for p in params_list}
    param_ids_set = {p["paramId"] for p in params_list}

    all_functions: list[ParsedFunction] = []
    all_classes: list[ParsedClass] = []
    file_records: list[dict[str, Any]] = []
    hw_xrefs: list[dict[str, Any]] = []

    included_by_map: dict[str, set[str]] = defaultdict(set)
    module_edge_counts: dict[tuple[str, str], dict[str, Any]] = {}
    total_loc = 0
    total_dag_violations = 0
    total_rt_findings = 0
    parse_errors = 0

    src_rel_set = {p.relative_to(repo_root).as_posix() for p in src_files}

    # --- Pass 1: Parse all 930 src/ files ---
    for p in src_files:
        rel = p.relative_to(repo_root).as_posix()
        rel_from_src = rel[4:]
        raw_bytes = p.read_bytes()
        text = raw_bytes.decode("utf-8", errors="replace")
        lines = text.splitlines()
        loc = len(lines)
        total_loc += loc
        mod = canonical_module_of(rel)
        dag_mod = dag_module_of(rel_from_src)
        is_rt_file = rel.startswith(RT_DIRS) and rel not in RT_EXCLUDED and rel.endswith((".h", ".hpp", ".cpp"))

        tokens, literals, includes = lex_cpp20(text)
        literals_by_line: dict[int, list[str]] = defaultdict(list)
        for lit in literals:
            literals_by_line[lit.line].append(lit.text)

        rt_ok_lines = {ln for ln, ln_txt in enumerate(lines, 1) if RT_OK_RE.search(ln_txt)}
        fns, clss, p_errs = parse_cpp20_file(rel, text, literals_by_line, tokens, is_rt_file, rt_ok_lines)
        parse_errors += p_errs

        # Check-deps DAG rules
        inc_targets: list[str] = []
        dag_violations: list[dict[str, Any]] = []
        for inc_line, inc in includes:
            resolved = f"src/{inc}" if f"src/{inc}" in src_rel_set else inc
            inc_targets.append(resolved)
            if resolved.startswith("src/"):
                included_by_map[resolved].add(rel)
            if "/" in inc:
                is_ok = dag_allowed(dag_mod, inc)
                target_mod = dag_module_of(inc)
                edge_key = (dag_mod, target_mod)
                if edge_key not in module_edge_counts:
                    module_edge_counts[edge_key] = {"from": dag_mod, "to": target_mod, "count": 0, "allowed": is_ok}
                module_edge_counts[edge_key]["count"] += 1
                if not is_ok:
                    module_edge_counts[edge_key]["allowed"] = False
                    dag_violations.append({"line": inc_line, "include": inc, "rule": f"{dag_mod} may not include {inc}"})

        total_dag_violations += len(dag_violations)
        rt_findings = run_rt_lint_on_file(rel, lines)
        total_rt_findings += len(rt_findings)

        all_functions.extend(fns)
        all_classes.extend(clss)

        rec: dict[str, Any] = {
            "file": rel,
            "kind": "src",
            "module": mod,
            "dagModule": dag_mod,
            "loc": loc,
            "includes": sorted(set(inc_targets)),
            "includedBy": [],
            "dagViolations": dag_violations,
            "rtLintFindings": rt_findings,
            "functionCount": len(fns),
            "classCount": len(clss),
            "sha256": file_hashes[rel],
        }
        if rel in compile_profiles:
            rec["buildProfiles"] = compile_profiles[rel]
        file_records.append(rec)

        # Extract hardware/string xrefs for this file, linking to enclosing functionId
        seen_xref_keys: set[tuple[int, str, str]] = set()
        for lit in literals:
            lit_val = sanitize_string(lit.text)
            enclosing_fn = None
            for fn in fns:
                if fn.start_line <= lit.line <= fn.end_line:
                    enclosing_fn = fn.id
                    break
            matched_any = False
            for cat, pat in HW_PATTERNS:
                for m in pat.finditer(lit_val):
                    tok_str = m.group(0)
                    k = (lit.line, cat, tok_str)
                    if k in seen_xref_keys:
                        continue
                    seen_xref_keys.add(k)
                    matched_any = True
                    inv_ids = sorted(set(INVARIANT_REF_RE.findall(lit_val)))
                    xref_id = "xref:" + sha256_text(f"{rel}:{lit.line}:{cat}:{tok_str}")[:12]
                    hw_xrefs.append({
                        "id": xref_id,
                        "token": tok_str,
                        "category": cat,
                        "file": rel,
                        "line": lit.line,
                        "functionId": enclosing_fn,
                        "halSubsystem": infer_hal_subsystem(tok_str + " " + lit_val, rel),
                        "invariantIds": inv_ids,
                    })
            if not matched_any and mod in ("platform", "hal", "app") and 4 <= len(lit_val) <= 120:
                if any(w in lit_val.lower() for w in ("error", "fail", "warn", "panic", "standby", "calibration", "backlight", "gpio", "spi", "alsa", "midi")):
                    k = (lit.line, "diagnostic", lit_val)
                    if k not in seen_xref_keys:
                        seen_xref_keys.add(k)
                        xref_id = "xref:" + sha256_text(f"{rel}:{lit.line}:diagnostic:{lit_val}")[:12]
                        hw_xrefs.append({
                            "id": xref_id,
                            "token": lit_val,
                            "category": "diagnostic",
                            "file": rel,
                            "line": lit.line,
                            "functionId": enclosing_fn,
                            "halSubsystem": infer_hal_subsystem(lit_val, rel),
                            "invariantIds": sorted(set(INVARIANT_REF_RE.findall(lit_val))),
                        })

        # Also scan raw code lines for ioctl/GPIO/HAL constants outside string literals
        for lineno, raw in enumerate(lines, 1):
            enclosing_fn = None
            for fn in fns:
                if fn.start_line <= lineno <= fn.end_line:
                    enclosing_fn = fn.id
                    break
            for cat in ("ioctl_magic", "gpio_pin", "hal_invariant", "alsa_device"):
                pat = dict(HW_PATTERNS)[cat]
                for m in pat.finditer(raw):
                    tok_str = m.group(0)
                    k = (lineno, cat, tok_str)
                    if k in seen_xref_keys:
                        continue
                    seen_xref_keys.add(k)
                    xref_id = "xref:" + sha256_text(f"{rel}:{lineno}:{cat}:{tok_str}")[:12]
                    hw_xrefs.append({
                        "id": xref_id,
                        "token": tok_str,
                        "category": cat,
                        "file": rel,
                        "line": lineno,
                        "functionId": enclosing_fn,
                        "halSubsystem": infer_hal_subsystem(tok_str + " " + raw, rel),
                        "invariantIds": sorted(set(INVARIANT_REF_RE.findall(raw))),
                    })

    # --- Pass 2: Scan all 314 tests/ files ---
    test_refs: list[tuple[str, set[str], set[str]]] = []  # (test_rel, included_srcs, tokens_set)
    for p in test_files:
        rel = p.relative_to(repo_root).as_posix()
        text = p.read_text(encoding="utf-8", errors="replace")
        lines = text.splitlines()
        loc = len(lines)
        total_loc += loc
        inc_targets = []
        inc_srcs: set[str] = set()
        for ln, raw in enumerate(lines, 1):
            m = INCLUDE_QUOTE_RE.match(raw)
            if m:
                inc = m.group(1)
                resolved = f"src/{inc}" if f"src/{inc}" in src_rel_set else inc
                inc_targets.append(resolved)
                if resolved.startswith("src/"):
                    included_by_map[resolved].add(rel)
                    inc_srcs.add(resolved)
        ident_set = set(re.findall(r"\b[A-Za-z_][A-Za-z0-9_]{2,}\b", text))
        test_refs.append((rel, inc_srcs, ident_set))
        file_records.append({
            "file": rel,
            "kind": "test",
            "module": "tests",
            "dagModule": "tests",
            "loc": loc,
            "includes": sorted(set(inc_targets)),
            "includedBy": [],
            "dagViolations": [],
            "rtLintFindings": [],
            "functionCount": 0,
            "classCount": 0,
            "sha256": file_hashes[rel],
        })

    # Populate includedBy on file_records
    for rec in file_records:
        rec["includedBy"] = sorted(included_by_map.get(rec["file"], set()))
    file_records.sort(key=lambda r: r["file"])

    # --- Pass 3: Resolve Class Hierarchy (derivedClasses) ---
    class_by_name: dict[str, list[ParsedClass]] = defaultdict(list)
    class_by_qname: dict[str, ParsedClass] = {}
    for cls in all_classes:
        class_by_name[cls.name].append(cls)
        class_by_qname[cls.qualified_name] = cls

    for cls in all_classes:
        for b in cls.base_classes:
            base_clean = b.split("<", 1)[0].strip()
            target_cls = class_by_qname.get(base_clean)
            if target_cls is None and "::" in base_clean:
                short_b = base_clean.rsplit("::", 1)[-1]
                cands = class_by_name.get(short_b, [])
                target_cls = cands[0] if len(cands) == 1 else None
            elif target_cls is None:
                cands = class_by_name.get(base_clean, [])
                target_cls = cands[0] if len(cands) == 1 else None
            if target_cls is not None and cls.qualified_name not in target_cls.derived_classes:
                target_cls.derived_classes.append(cls.qualified_name)

    # --- Pass 4: Build Symbol Tables & Resolve Call Graph, Params, Screens, HW Refs, Tests ---
    fn_by_qname: dict[str, list[ParsedFunction]] = defaultdict(list)
    fn_by_cls_method: dict[tuple[str, str], list[ParsedFunction]] = defaultdict(list)
    fn_by_short: dict[str, list[ParsedFunction]] = defaultdict(list)
    fn_by_file: dict[str, list[ParsedFunction]] = defaultdict(list)

    for fn in all_functions:
        fn_by_qname[fn.qualified_name].append(fn)
        fn_by_short[fn.name].append(fn)
        fn_by_file[fn.file].append(fn)
        if fn.class_name:
            fn_by_cls_method[(fn.class_name, fn.name)].append(fn)
            short_cls = fn.class_name.rsplit("::", 1)[-1]
            fn_by_cls_method[(short_cls, fn.name)].append(fn)

    callees_map: dict[str, set[str]] = defaultdict(set)
    callers_map: dict[str, set[str]] = defaultdict(set)

    # Pre-index header stem -> tests for fast test linkage
    tests_by_header: dict[str, list[str]] = defaultdict(list)
    for trel, inc_srcs, _ in test_refs:
        for s in inc_srcs:
            tests_by_header[s].append(trel)

    tests_by_ident: dict[str, set[str]] = defaultdict(set)
    for trel, _, idents in test_refs:
        for ident in idents:
            tests_by_ident[ident].add(trel)

    fn_records: list[dict[str, Any]] = []
    # Map functionId -> hwRefs / params / screens
    hw_by_fn: dict[str, set[str]] = defaultdict(set)
    for xr in hw_xrefs:
        if xr["functionId"]:
            hw_by_fn[xr["functionId"]].add(xr["token"])

    GENERIC_METHOD_STOPWORDS = frozenset({
        "frame", "reset", "clear", "update", "value", "state", "check", "count",
        "index", "start", "create", "render", "process", "apply", "write", "close",
        "handle", "select", "remove", "insert", "resize", "layout", "paint", "toggle",
        "enable", "disable", "finish", "cancel", "commit", "refresh", "bounds",
    })

    for fn in all_functions:
        bt = fn.body_tokens
        nb = len(bt)
        for idx_t in range(nb - 1):
            t = bt[idx_t]
            if bt[idx_t + 1].text != "(":
                continue
            if t.kind != "IDENT" or t.text in CONTROL_KEYWORDS:
                continue
            callee_name = t.text
            resolved_ids: list[str] = []

            prev_txt = bt[idx_t - 1].text if idx_t > 0 else ""

            # Qualified call `a::b::fn(`
            if idx_t >= 2 and prev_txt == "::":
                qparts = [callee_name]
                p_idx = idx_t - 2
                while p_idx >= 0 and bt[p_idx].kind == "IDENT":
                    qparts.insert(0, bt[p_idx].text)
                    if p_idx >= 2 and bt[p_idx - 1].text == "::":
                        p_idx -= 2
                        continue
                    break
                qcand = "::".join(qparts)
                if qcand in fn_by_qname:
                    resolved_ids = [f.id for f in fn_by_qname[qcand]]
                elif len(qparts) >= 2 and (qparts[-2], qparts[-1]) in fn_by_cls_method:
                    resolved_ids = [f.id for f in fn_by_cls_method[(qparts[-2], qparts[-1])]]
            elif prev_txt in (".", "->"):
                # Member call: match unique class method in same module or globally if non-generic
                if callee_name not in GENERIC_METHOD_STOPWORDS and len(callee_name) >= 5:
                    cands = [f for f in fn_by_short.get(callee_name, []) if f.class_name is not None]
                    if len(cands) == 1:
                        resolved_ids = [cands[0].id]
                    elif 1 < len(cands) <= 4:
                        mod_cands = [f.id for f in cands if f.module == fn.module]
                        if len(mod_cands) == 1:
                            resolved_ids = mod_cands
            else:
                # Bare call `fn(`: same-class method, same-file free/method, or unique free function
                if fn.class_name and (fn.class_name, callee_name) in fn_by_cls_method:
                    resolved_ids = [f.id for f in fn_by_cls_method[(fn.class_name, callee_name)]]
                else:
                    same_file_cands = [
                        f.id for f in fn_by_file[fn.file]
                        if f.name == callee_name and (f.class_name is None or f.class_name == fn.class_name)
                    ]
                    if same_file_cands:
                        resolved_ids = same_file_cands
                    else:
                        free_cands = [f for f in fn_by_short.get(callee_name, []) if f.class_name is None]
                        if len(free_cands) == 1:
                            resolved_ids = [free_cands[0].id]
                        elif 1 < len(free_cands) <= 4:
                            mod_cands = [f.id for f in free_cands if f.module == fn.module]
                            if len(mod_cands) == 1:
                                resolved_ids = mod_cands

            for cid in resolved_ids:
                if cid != fn.id:
                    callees_map[fn.id].add(cid)
                    callers_map[cid].add(fn.id)

        # Params referenced in function
        fn_params: set[str] = set()
        for lit in fn.body_literals:
            if lit in param_keys_set:
                fn_params.add(lit)
                if lit in params_by_key:
                    target_list = "dspConsumers" if fn.module in ("dsp", "engine", "fx", "audio") else "uiBindings"
                    if fn.qualified_name not in params_by_key[lit][target_list]:
                        params_by_key[lit][target_list].append(fn.qualified_name)
        for idx_t in range(2, nb):
            if bt[idx_t - 2].text == "ParamId" and bt[idx_t - 1].text == "::" and bt[idx_t].text in param_ids_set:
                pname = bt[idx_t].text
                fn_params.add(pname)
                if pname in params_by_key:
                    target_list = "dspConsumers" if fn.module in ("dsp", "engine", "fx", "audio") else "uiBindings"
                    if fn.qualified_name not in params_by_key[pname][target_list]:
                        params_by_key[pname][target_list].append(fn.qualified_name)

        # Screens / popups referenced
        fn_screens: set[str] = set()
        for lit in fn.body_literals:
            if lit in all_ui_ids:
                fn_screens.add(lit)

        # Hardware refs
        fn_hw = set(hw_by_fn.get(fn.id, set()))

        # Matching tests (by corresponding header include OR symbol/class mention in tests)
        fn_tests: set[str] = set()
        hdr_candidate = fn.file[:-4] + ".h" if fn.file.endswith(".cpp") else fn.file
        for trel in tests_by_header.get(hdr_candidate, []):
            fn_tests.add(trel)
        if len(fn.name) >= 6 and not fn.name.startswith("~") and fn.name not in GENERIC_METHOD_STOPWORDS:
            fn_tests.update(tests_by_ident.get(fn.name, set()))
        if fn.class_name:
            short_cls = fn.class_name.rsplit("::", 1)[-1]
            if len(short_cls) >= 4 and short_cls != "(anon)":
                fn_tests.update(tests_by_ident.get(short_cls, set()))

        fn_records.append({
            "id": fn.id,
            "name": fn.name,
            "qualifiedName": fn.qualified_name,
            "signature": fn.signature,
            "file": fn.file,
            "startLine": fn.start_line,
            "endLine": fn.end_line,
            "module": fn.module,
            "isRealtime": fn.is_realtime,
            "halSubsystem": fn.hal_subsystem,
            "className": fn.class_name,
            "isVirtual": fn.is_virtual,
            "isNoexcept": fn.is_noexcept,
            "callers": [],
            "callees": [],
            "params": sorted(fn_params),
            "hwRefs": sorted(fn_hw),
            "screens": sorted(fn_screens),
            "tests": sorted(fn_tests),
            "bodySha256": fn.body_sha256,
        })

    # Attach resolved callers/callees
    edges_count = 0
    for rec in fn_records:
        fid = rec["id"]
        rec["callees"] = sorted(callees_map.get(fid, set()))
        rec["callers"] = sorted(callers_map.get(fid, set()))
        edges_count += len(rec["callees"])

    fn_records.sort(key=lambda r: (r["file"], r["startLine"], r["id"]))
    hw_xrefs.sort(key=lambda r: (r["file"], r["line"], r["id"]))

    # Format classes JSON
    class_records: list[dict[str, Any]] = []
    for cls in sorted(all_classes, key=lambda c: (c.file, c.line, c.id)):
        class_records.append({
            "id": cls.id,
            "name": cls.name,
            "qualifiedName": cls.qualified_name,
            "kind": cls.kind,
            "module": cls.module,
            "file": cls.file,
            "line": cls.line,
            "startLine": cls.start_line,
            "endLine": cls.end_line,
            "baseClasses": cls.base_classes,
            "derivedClasses": sorted(cls.derived_classes),
            "methods": cls.methods,
            "fields": cls.fields,
            "isRealtimeSafe": cls.is_realtime_safe,
            "halSubsystem": cls.hal_subsystem,
        })

    # Extract ViewModels from *View structs
    view_models = [
        {
            "name": c["name"],
            "qualifiedName": c["qualifiedName"],
            "file": c["file"],
            "line": c["line"],
            "fields": c["fields"],
        }
        for c in class_records
        if c["name"].endswith("View") or c["file"].startswith("src/app/views/")
    ]

    # Sort param consumer lists
    for p in params_list:
        p["dspConsumers"] = sorted(set(p["dspConsumers"]))
        p["uiBindings"] = sorted(set(p["uiBindings"]))

    # Hardware bindings summary from platform/imx6 & hal
    hw_bindings = [
        {
            "token": xr["token"],
            "category": xr["category"],
            "file": xr["file"],
            "line": xr["line"],
            "functionId": xr["functionId"],
            "halSubsystem": xr["halSubsystem"],
            "invariantIds": xr["invariantIds"],
        }
        for xr in hw_xrefs
        if xr["category"] in ("device_node", "sysfs_path", "ioctl_magic", "gpio_pin", "alsa_device", "spi_frame")
    ]

    module_counts: dict[str, dict[str, int]] = {}
    for mod in CANONICAL_MODULES:
        module_counts[mod] = {
            "files": sum(1 for r in file_records if r["kind"] == "src" and r["module"] == mod),
            "loc": sum(r["loc"] for r in file_records if r["kind"] == "src" and r["module"] == mod),
            "functions": sum(1 for f in fn_records if f["module"] == mod),
            "classes": sum(1 for c in class_records if c["module"] == mod),
        }

    # --- Build 6 JSON/JSONL Payload Strings (sanitized + clean-room verified) ---
    fn_lines = [json.dumps(sanitize_record(r), separators=(",", ":"), ensure_ascii=False) for r in fn_records]
    functions_text = ("\n".join(fn_lines) + "\n") if fn_lines else ""

    classes_obj = sanitize_record({
        "schemaVersion": SCHEMA_VERSION,
        "generatedAt": generated_at,
        "totalClasses": len(class_records),
        "classes": class_records,
    })
    classes_text = json.dumps(classes_obj, indent=2, ensure_ascii=False) + "\n"

    dag_obj = sanitize_record({
        "schemaVersion": SCHEMA_VERSION,
        "generatedAt": generated_at,
        "rulesSource": "projects/livesp16/tools/lint/check-deps.py",
        "modules": list(CANONICAL_MODULES),
        "sourceFilesCount": len(src_files),
        "testFilesCount": len(test_files),
        "dagViolations": total_dag_violations,
        "rtLintFindings": total_rt_findings,
        "moduleEdges": sorted(module_edge_counts.values(), key=lambda e: (e["from"], e["to"])),
        "files": file_records,
    })
    dag_text = json.dumps(dag_obj, indent=2, ensure_ascii=False) + "\n"

    ui_params_obj = sanitize_record({
        "schemaVersion": SCHEMA_VERSION,
        "generatedAt": generated_at,
        "screensCount": len(screens_list),
        "popupsCount": len(popups_list),
        "paramsCount": len(params_list),
        "viewModelsCount": len(view_models),
        "screens": screens_list,
        "popups": popups_list,
        "viewModels": view_models,
        "params": params_list,
        "hardwareBindings": hw_bindings,
        "zynCatalog": {
            "pluginsCount": 0,
            "pagesCount": 0,
            "plugins": [],
            "note": "livesp16 v2 hosts external CLAP plugins via src/plugin/",
        },
    })
    ui_params_text = json.dumps(ui_params_obj, indent=2, ensure_ascii=False) + "\n"

    xref_lines = [json.dumps(sanitize_record(r), separators=(",", ":"), ensure_ascii=False) for r in hw_xrefs]
    xrefs_text = ("\n".join(xref_lines) + "\n") if xref_lines else ""

    emitted_texts: dict[str, tuple[str, int]] = {
        "livesp16-functions.jsonl": (functions_text, len(fn_records)),
        "livesp16-classes.json": (classes_text, len(class_records)),
        "livesp16-files-dag.json": (dag_text, len(file_records)),
        "livesp16-ui-and-params-map.json": (ui_params_text, len(screens_list) + len(popups_list) + len(params_list)),
        "livesp16-strings-and-hw-xrefs.jsonl": (xrefs_text, len(hw_xrefs)),
    }

    files_meta: dict[str, dict[str, Any]] = {}
    for fname, (txt, rec_count) in emitted_texts.items():
        leaks = verify_clean_room(txt, fname)
        if leaks:
            raise RuntimeError(f"INV-FW-03 clean-room violation in {fname}: {leaks[0]}")
        b = txt.encode("utf-8")
        files_meta[fname] = {
            "bytes": len(b),
            "lines": txt.count("\n"),
            "records": rec_count,
            "sha256": sha256_bytes(b),
        }

    src_ext_counts = {
        "cpp": sum(1 for p in src_files if p.suffix == ".cpp"),
        "h": sum(1 for p in src_files if p.suffix == ".h"),
        "hpp": sum(1 for p in src_files if p.suffix == ".hpp"),
        "c": sum(1 for p in src_files if p.suffix == ".c"),
        "cc": sum(1 for p in src_files if p.suffix == ".cc"),
    }
    test_ext_counts = {
        "cpp": sum(1 for p in test_files if p.suffix == ".cpp"),
        "h": sum(1 for p in test_files if p.suffix == ".h"),
        "py": sum(1 for p in test_files if p.suffix == ".py"),
    }

    manifest_obj = sanitize_record({
        "schemaVersion": SCHEMA_VERSION,
        "project": PROJECT_NAME,
        "version": PROJECT_VERSION,
        "license": PROJECT_LICENSE,
        "gitCommit": git_commit,
        "gitDirty": git_dirty,
        "generatedAt": generated_at,
        "totals": {
            "srcFiles": len(src_files),
            "srcByExt": src_ext_counts,
            "testFiles": len(test_files),
            "testByExt": test_ext_counts,
            "totalLoc": total_loc,
            "functionsCount": len(fn_records),
            "classesCount": len(class_records),
            "edgesCount": edges_count,
            "dagViolations": total_dag_violations,
            "rtLintFindings": total_rt_findings,
            "screensCount": len(screens_list),
            "popupsCount": len(popups_list),
            "paramsCount": len(params_list),
            "hwXrefsCount": len(hw_xrefs),
            "parseErrors": parse_errors,
        },
        "counts": {
            "modules": len(CANONICAL_MODULES),
            "sourceFiles": len(src_files),
            "testFiles": len(test_files),
            "functions": len(fn_records),
            "classes": len(class_records),
            "screens": len(screens_list),
            "popups": len(popups_list),
            "params": len(params_list),
            "hwXrefs": len(hw_xrefs),
        },
        "moduleCounts": module_counts,
        "sourceTreeDigestSha256": source_tree_digest,
        "files": files_meta,
        "artifacts": files_meta,
    })
    manifest_text = json.dumps(manifest_obj, indent=2, ensure_ascii=False) + "\n"
    leaks = verify_clean_room(manifest_text, "livesp16-manifest.json")
    if leaks:
        raise RuntimeError(f"INV-FW-03 clean-room violation in livesp16-manifest.json: {leaks[0]}")

    for fname, (txt, _) in emitted_texts.items():
        write_atomic(out_dir / fname, txt)
    write_atomic(out_dir / "livesp16-manifest.json", manifest_text)

    return manifest_obj


def check_corpus(repo_root: Path, out_dir: Path) -> tuple[bool, dict[str, Any]]:
    """Verify corpus freshness, checksums, JSON/JSONL validity, and INV-FW-03 without mutating disk."""
    mismatches: list[dict[str, Any]] = []
    manifest_path = out_dir / "livesp16-manifest.json"
    if not manifest_path.is_file():
        return False, {
            "ok": False,
            "status": "MISSING_ARTIFACT",
            "mismatches": [{"file": "livesp16-manifest.json", "reason": "missing"}],
        }

    try:
        manifest_raw = manifest_path.read_text(encoding="utf-8")
        manifest = json.loads(manifest_raw)
    except (OSError, UnicodeDecodeError, json.JSONDecodeError) as exc:
        return False, {
            "ok": False,
            "status": "CORRUPT_MANIFEST",
            "mismatches": [{"file": "livesp16-manifest.json", "reason": str(exc)}],
        }

    leaks = verify_clean_room(manifest_raw, "livesp16-manifest.json")
    if leaks:
        mismatches.append({"file": "livesp16-manifest.json", "reason": "clean_room_leak", "detail": leaks[0]})

    files_meta = manifest.get("files") or manifest.get("artifacts") or {}
    for fname in ARTIFACT_FILENAMES:
        fpath = out_dir / fname
        if not fpath.is_file():
            mismatches.append({"file": fname, "reason": "missing"})
            continue
        if fname == "livesp16-manifest.json":
            continue
        meta = files_meta.get(fname)
        if not isinstance(meta, dict):
            mismatches.append({"file": fname, "reason": "missing_manifest_entry"})
            continue
        raw_bytes = fpath.read_bytes()
        actual_sha = sha256_bytes(raw_bytes)
        if actual_sha != meta.get("sha256"):
            mismatches.append({
                "file": fname,
                "reason": "CHECKSUM_MISMATCH",
                "expected": meta.get("sha256"),
                "actual": actual_sha,
            })
            continue
        if len(raw_bytes) != meta.get("bytes"):
            mismatches.append({
                "file": fname,
                "reason": "SIZE_MISMATCH",
                "expected": meta.get("bytes"),
                "actual": len(raw_bytes),
            })
            continue
        text = raw_bytes.decode("utf-8", errors="replace")
        art_leaks = verify_clean_room(text, fname)
        if art_leaks:
            mismatches.append({"file": fname, "reason": "clean_room_leak", "detail": art_leaks[0]})
        try:
            if fname.endswith(".jsonl"):
                for ln_no, ln in enumerate(text.splitlines(), 1):
                    if ln.strip():
                        json.loads(ln)
            else:
                json.loads(text)
        except json.JSONDecodeError as exc:
            mismatches.append({"file": fname, "reason": "INVALID_JSON", "line": getattr(exc, "lineno", 0), "detail": str(exc)})

    # Recompute source tree digest and per-file hashes against livesp16-files-dag.json
    src_files, test_files, extra_defs = discover_files(repo_root)
    actual_digest, actual_hashes = compute_source_tree_digest(repo_root, src_files, test_files, extra_defs)
    expected_digest = manifest.get("sourceTreeDigestSha256")
    if actual_digest != expected_digest:
        mismatches.append({
            "file": "sourceTree",
            "reason": "STALE_CORPUS",
            "expected": expected_digest,
            "actual": actual_digest,
        })
        dag_path = out_dir / "livesp16-files-dag.json"
        if dag_path.is_file():
            try:
                dag_obj = json.loads(dag_path.read_text(encoding="utf-8"))
                recorded = {f["file"]: f["sha256"] for f in dag_obj.get("files", []) if "file" in f and "sha256" in f}
                for rel, sha in actual_hashes.items():
                    if rel.startswith(("src/", "tests/")) and (rel.endswith(SRC_EXTENSIONS) or rel.endswith(TEST_EXTENSIONS)):
                        if rel not in recorded:
                            mismatches.append({"file": rel, "reason": "NEW_SOURCE_FILE"})
                        elif recorded[rel] != sha:
                            mismatches.append({"file": rel, "reason": "SOURCE_MODIFIED"})
                for rel in recorded:
                    if rel not in actual_hashes:
                        mismatches.append({"file": rel, "reason": "DELETED_SOURCE_FILE"})
            except (OSError, json.JSONDecodeError):
                pass

    if mismatches:
        status = mismatches[0].get("reason", "STALE_CORPUS")
        return False, {
            "ok": False,
            "status": status,
            "mismatchCount": len(mismatches),
            "mismatches": mismatches[:25],
        }

    return True, {
        "ok": True,
        "status": "FRESH",
        "sourceTreeDigestSha256": actual_digest,
        "totals": manifest.get("totals", {}),
    }


def main(argv: list[str] | None = None) -> int:
    default_repo = Path(__file__).resolve().parents[2]
    default_out = default_repo.parents[1] / "dist" / "livesp16-atlas" / "index"

    parser = argparse.ArgumentParser(description="Build or verify the LiveSP16 v2 code corpus index (ADR-025).")
    parser.add_argument("--repo-root", type=Path, default=default_repo, help="Path to projects/livesp16")
    parser.add_argument("--out-dir", type=Path, default=default_out, help="Output directory for index artifacts")
    parser.add_argument("--check", action="store_true", help="Verify freshness and checksums without modifying disk")
    args = parser.parse_args(argv)

    repo_root = args.repo_root.resolve()
    out_dir = args.out_dir.resolve()

    if not (repo_root / "src").is_dir() or not (repo_root / "tests").is_dir():
        print(json.dumps({"ok": False, "status": "INVALID_REPO_ROOT", "error": "Missing src/ or tests/"}), file=sys.stderr)
        return 2

    if args.check:
        ok, report = check_corpus(repo_root, out_dir)
        print(json.dumps(report, indent=2))
        return 0 if ok else 1

    try:
        manifest = build_corpus(repo_root, out_dir)
    except Exception as exc:
        print(json.dumps({"ok": False, "status": "BUILD_FAILED", "error": str(exc)}), file=sys.stderr)
        return 1

    print(json.dumps({
        "ok": True,
        "status": "BUILT",
        "totals": manifest["totals"],
        "sourceTreeDigestSha256": manifest["sourceTreeDigestSha256"],
    }, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
