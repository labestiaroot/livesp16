#!/usr/bin/env python3
"""Generate crisp 1:1 (800x480) side-by-side before/after visual diff sheets and manifest.

100% pure Python standard library (reuses SSOT palette, StdlibCanvas, and PNG codec from
build-ui-audit-sheets.py via importlib.util).

Usage:
    python3 tools/media/build-before-after-sheets.py \
        --before <before-dir> \
        --after <after-dir> \
        --out <out-dir> \
        [--before-label "ANTES (PR #165)"] \
        [--after-label "DESPUES (Bloque 4)"] \
        [--rows-per-sheet 4]
"""

from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
import sys
from pathlib import Path
from types import ModuleType
from typing import Any


def _load_audit_sheets_module() -> ModuleType:
    sibling = Path(__file__).with_name("build-ui-audit-sheets.py")
    spec = importlib.util.spec_from_file_location("build_ui_audit_sheets", sibling)
    if spec is None or spec.loader is None:
        raise ImportError(f"Unable to load sibling module: {sibling}")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


_AUDIT = _load_audit_sheets_module()

ACCENT: tuple[int, int, int] = _AUDIT.ACCENT
BG: tuple[int, int, int] = _AUDIT.BG
BORDER: tuple[int, int, int] = _AUDIT.BORDER
SURFACE1: tuple[int, int, int] = _AUDIT.SURFACE1
SURFACE2: tuple[int, int, int] = _AUDIT.SURFACE2
TEXT1: tuple[int, int, int] = _AUDIT.TEXT1
TEXT2: tuple[int, int, int] = _AUDIT.TEXT2
StdlibCanvas = _AUDIT.StdlibCanvas
read_png_rgb = _AUDIT.read_png_rgb

MODIFIED_COLOR: tuple[int, int, int] = (245, 166, 35)
ADDED_COLOR: tuple[int, int, int] = (56, 193, 114)
PURGED_COLOR: tuple[int, int, int] = (232, 74, 95)

PANEL_W = 800
PANEL_H = 480
PAD = 24
CARD_PAD = 12
PANEL_GAP = 24
ROW_GAP = 24
HEADER_H = 76
ROW_HEADER_H = 56


def resolve_png_dir(base_dir: Path) -> Path:
    """Resolve <dir>/screens when present, otherwise use <dir> directly."""
    screens_dir = base_dir / "screens"
    if screens_dir.is_dir():
        return screens_dir
    return base_dir


def scan_pngs(directory: Path) -> dict[str, Path]:
    """Scan direct *.png files in directory, returning sorted stem -> Path mapping."""
    files = sorted(p for p in directory.glob("*.png") if p.is_file())
    return {p.stem: p for p in files}


def sha256_file(path: Path) -> str:
    """Compute SHA-256 hex digest of a file."""
    return hashlib.sha256(path.read_bytes()).hexdigest()


def count_changed_pixels(
    w1: int,
    h1: int,
    rgb1: bytes,
    w2: int,
    h2: int,
    rgb2: bytes,
) -> tuple[int, int]:
    """Compare two RGB buffers row-by-row and return (changed_pixels, total_pixels)."""
    total_pixels = max(w1 * h1, w2 * h2)
    if total_pixels == 0:
        return 0, 0

    min_w = min(w1, w2)
    min_h = min(h1, h2)
    overlap_row_bytes = min_w * 3
    stride1 = w1 * 3
    stride2 = w2 * 3

    mv1 = memoryview(rgb1)
    mv2 = memoryview(rgb2)
    changed = 0

    for y in range(min_h):
        off1 = y * stride1
        off2 = y * stride2
        b_row = mv1[off1 : off1 + overlap_row_bytes]
        a_row = mv2[off2 : off2 + overlap_row_bytes]
        if b_row == a_row:
            continue
        for x in range(0, overlap_row_bytes, 3):
            if (
                b_row[x] != a_row[x]
                or b_row[x + 1] != a_row[x + 1]
                or b_row[x + 2] != a_row[x + 2]
            ):
                changed += 1

    if (w1, h1) != (w2, h2):
        changed += total_pixels - (min_w * min_h)

    return changed, total_pixels


def blit_rgb_1to1(
    canvas: Any,
    src_w: int,
    src_h: int,
    src_rgb: bytes,
    dst_x: int,
    dst_y: int,
) -> None:
    """Fast 1:1 row-by-row copy onto StdlibCanvas when image fits inside bounds."""
    if (
        dst_x < 0
        or dst_y < 0
        or dst_x + src_w > canvas.width
        or dst_y + src_h > canvas.height
    ):
        canvas.blit_scaled(src_w, src_h, src_rgb, dst_x, dst_y, src_w, src_h)
        return
    row_bytes = src_w * 3
    canvas_stride = canvas.width * 3
    mv_src = memoryview(src_rgb)
    for y in range(src_h):
        src_off = y * row_bytes
        dst_off = (dst_y + y) * canvas_stride + dst_x * 3
        canvas.buf[dst_off : dst_off + row_bytes] = mv_src[src_off : src_off + row_bytes]


def _text_width(label: str, scale: int) -> int:
    if not label:
        return 0
    return len(label) * (6 * scale) - scale


def _draw_centered_text(
    canvas: Any,
    box_x: int,
    box_w: int,
    y: int,
    label: str,
    color: tuple[int, int, int],
    scale: int,
) -> None:
    tw = _text_width(label, scale)
    tx = box_x + max(8, (box_w - tw) // 2)
    canvas.text(tx, y, label, color, scale=scale)


def _draw_panel_image(
    canvas: Any,
    img: tuple[int, int, bytes],
    x: int,
    y: int,
) -> None:
    sw, sh, srgb = img
    if sw == PANEL_W and sh == PANEL_H:
        blit_rgb_1to1(canvas, sw, sh, srgb, x, y)
    else:
        canvas.blit_scaled(sw, sh, srgb, x, y, PANEL_W, PANEL_H)
    canvas.stroke_rect(x - 1, y - 1, x + PANEL_W + 1, y + PANEL_H + 1, BORDER, width=1)


def _draw_placeholder_panel(
    canvas: Any,
    x: int,
    y: int,
    banner: str,
    shot_name: str,
    accent_color: tuple[int, int, int],
) -> None:
    canvas.fill_rect(x, y, x + PANEL_W, y + PANEL_H, SURFACE2)
    canvas.stroke_rect(x, y, x + PANEL_W, y + PANEL_H, accent_color, width=2)

    banner_box_w = min(PANEL_W - 80, max(440, _text_width(banner, 3) + 64))
    banner_box_h = 56
    bx = x + (PANEL_W - banner_box_w) // 2
    by = y + (PANEL_H // 2) - 62
    canvas.fill_rect(bx, by, bx + banner_box_w, by + banner_box_h, SURFACE1)
    canvas.stroke_rect(bx, by, bx + banner_box_w, by + banner_box_h, accent_color, width=2)
    _draw_centered_text(canvas, bx, banner_box_w, by + 18, banner, accent_color, scale=3)

    shot_scale = 2 if _text_width(shot_name, 2) <= PANEL_W - 48 else 1
    _draw_centered_text(canvas, x, PANEL_W, by + banner_box_h + 24, shot_name, TEXT1, scale=shot_scale)


def _badge_spec(entry: dict[str, Any]) -> tuple[str, tuple[int, int, int]]:
    status = entry["status"]
    if status == "modified":
        label = f"MODIFIED  {entry['changed_pct']:.2f}% ({entry['changed_pixels']} px)"
        return label, MODIFIED_COLOR
    if status == "added":
        return "ADDED  (NEW IN BLOQUE 4)", ADDED_COLOR
    return "PURGED  (PURGED IN BLOQUE 4)", PURGED_COLOR


def render_sheet(
    sheet_idx: int,
    total_sheets: int,
    rows: list[dict[str, Any]],
    decoded_cache: dict[tuple[str, str], tuple[int, int, bytes]],
    before_map: dict[str, Path],
    after_map: dict[str, Path],
    before_label: str,
    after_label: str,
    counts: dict[str, int],
    out_path: Path,
) -> None:
    """Render one paginated side-by-side comparison sheet to PNG."""
    card_w = CARD_PAD * 2 + PANEL_W * 2 + PANEL_GAP
    row_h = CARD_PAD + ROW_HEADER_H + PANEL_H + CARD_PAD
    canvas_w = PAD * 2 + card_w
    canvas_h = HEADER_H + PAD + len(rows) * row_h + max(0, len(rows) - 1) * ROW_GAP + PAD

    canvas = StdlibCanvas(canvas_w, canvas_h, BG)

    # Global sheet header
    canvas.fill_rect(0, 0, canvas_w, HEADER_H, SURFACE1)
    canvas.hline(0, canvas_w, HEADER_H - 2, BORDER, width=2)
    title = f"BEFORE vs AFTER VISUAL DIFF  [SHEET {sheet_idx:02d}/{total_sheets:02d}]"
    canvas.text(PAD, 14, title, TEXT1, scale=3)
    totals = (
        f"MOD:{counts['modified']}  "
        f"ADD:{counts['added']}  "
        f"PURGED:{counts['purged']}  "
        f"SAME:{counts['unchanged']}"
    )
    canvas.text(canvas_w - PAD, 19, totals, ACCENT, scale=2, anchor="ra")
    canvas.text(PAD, 48, f"{before_label}  VS  {after_label}", TEXT2, scale=2)

    card_x = PAD
    left_x = card_x + CARD_PAD
    right_x = left_x + PANEL_W + PANEL_GAP

    for row_i, entry in enumerate(rows):
        shot = entry["shot"]
        status = entry["status"]
        card_y = HEADER_H + PAD + row_i * (row_h + ROW_GAP)

        canvas.fill_rect(card_x, card_y, card_x + card_w, card_y + row_h, SURFACE1)
        canvas.stroke_rect(card_x, card_y, card_x + card_w, card_y + row_h, BORDER, width=1)

        # Row top bar: shot ID, status badge, and column sub-labels
        bar_y = card_y + CARD_PAD
        badge_text, badge_color = _badge_spec(entry)
        canvas.fill_rect(left_x, bar_y, left_x + 6, bar_y + 18, badge_color)
        canvas.text(left_x + 14, bar_y + 2, shot, TEXT1, scale=2)

        badge_w = _text_width(badge_text, 2) + 20
        badge_x1 = right_x + PANEL_W
        badge_x0 = badge_x1 - badge_w
        canvas.fill_rect(badge_x0, bar_y - 2, badge_x1, bar_y + 20, SURFACE2)
        canvas.stroke_rect(badge_x0, bar_y - 2, badge_x1, bar_y + 20, badge_color, width=1)
        canvas.text(badge_x1 - 10, bar_y + 2, badge_text, badge_color, scale=2, anchor="ra")

        sub_y = bar_y + 32
        canvas.text(left_x, sub_y, before_label, TEXT2, scale=2)
        canvas.text(right_x, sub_y, after_label, TEXT2, scale=2)

        panel_y = card_y + CARD_PAD + ROW_HEADER_H

        if status == "modified":
            before_img = decoded_cache.pop(("before", shot), None) or read_png_rgb(before_map[shot])
            after_img = decoded_cache.pop(("after", shot), None) or read_png_rgb(after_map[shot])
            _draw_panel_image(canvas, before_img, left_x, panel_y)
            _draw_panel_image(canvas, after_img, right_x, panel_y)
        elif status == "purged":
            before_img = decoded_cache.pop(("before", shot), None) or read_png_rgb(before_map[shot])
            _draw_panel_image(canvas, before_img, left_x, panel_y)
            _draw_placeholder_panel(canvas, right_x, panel_y, "PURGED IN BLOQUE 4", shot, PURGED_COLOR)
        elif status == "added":
            after_img = decoded_cache.pop(("after", shot), None) or read_png_rgb(after_map[shot])
            _draw_placeholder_panel(canvas, left_x, panel_y, "NEW IN BLOQUE 4", shot, ADDED_COLOR)
            _draw_panel_image(canvas, after_img, right_x, panel_y)

    canvas.save_png(out_path)


def build_before_after(
    before_arg: Path,
    after_arg: Path,
    out_dir: Path,
    before_label: str,
    after_label: str,
    rows_per_sheet: int,
) -> dict[str, Any]:
    """Compare PNG sets, render paginated side-by-side sheets, and write manifest JSON."""
    before_dir = resolve_png_dir(before_arg)
    after_dir = resolve_png_dir(after_arg)

    if not before_dir.is_dir():
        raise FileNotFoundError(f"Before directory not found: {before_dir}")
    if not after_dir.is_dir():
        raise FileNotFoundError(f"After directory not found: {after_dir}")

    before_map = scan_pngs(before_dir)
    after_map = scan_pngs(after_dir)

    all_shots = sorted(before_map.keys() | after_map.keys())
    decoded_cache: dict[tuple[str, str], tuple[int, int, bytes]] = {}
    entries_by_shot: dict[str, dict[str, Any]] = {}

    for shot in all_shots:
        b_path = before_map.get(shot)
        a_path = after_map.get(shot)

        if b_path is not None and a_path is not None:
            b_sha = sha256_file(b_path)
            a_sha = sha256_file(a_path)
            if b_sha == a_sha:
                status = "unchanged"
                changed_pixels = 0
                changed_pct = 0.0
            else:
                b_img = read_png_rgb(b_path)
                a_img = read_png_rgb(a_path)
                changed_pixels, total_pixels = count_changed_pixels(
                    b_img[0], b_img[1], b_img[2], a_img[0], a_img[1], a_img[2]
                )
                changed_pct = round((changed_pixels * 100.0) / total_pixels, 4) if total_pixels > 0 else 0.0
                if changed_pixels > 0:
                    status = "modified"
                    decoded_cache[("before", shot)] = b_img
                    decoded_cache[("after", shot)] = a_img
                else:
                    status = "unchanged"
            entries_by_shot[shot] = {
                "shot": shot,
                "status": status,
                "before_sha256": b_sha,
                "after_sha256": a_sha,
                "changed_pixels": changed_pixels,
                "changed_pct": changed_pct,
                "sheet": None,
            }
        elif b_path is not None:
            b_sha = sha256_file(b_path)
            b_img = read_png_rgb(b_path)
            decoded_cache[("before", shot)] = b_img
            entries_by_shot[shot] = {
                "shot": shot,
                "status": "purged",
                "before_sha256": b_sha,
                "after_sha256": None,
                "changed_pixels": b_img[0] * b_img[1],
                "changed_pct": 100.0,
                "sheet": None,
            }
        else:
            assert a_path is not None
            a_sha = sha256_file(a_path)
            a_img = read_png_rgb(a_path)
            decoded_cache[("after", shot)] = a_img
            entries_by_shot[shot] = {
                "shot": shot,
                "status": "added",
                "before_sha256": None,
                "after_sha256": a_sha,
                "changed_pixels": a_img[0] * a_img[1],
                "changed_pct": 100.0,
                "sheet": None,
            }

    modified_rows = [entries_by_shot[s] for s in all_shots if entries_by_shot[s]["status"] == "modified"]
    added_rows = [entries_by_shot[s] for s in all_shots if entries_by_shot[s]["status"] == "added"]
    purged_rows = [entries_by_shot[s] for s in all_shots if entries_by_shot[s]["status"] == "purged"]
    unchanged_count = sum(1 for s in all_shots if entries_by_shot[s]["status"] == "unchanged")

    rendered_rows = modified_rows + added_rows + purged_rows
    chunks = [rendered_rows[i : i + rows_per_sheet] for i in range(0, len(rendered_rows), rows_per_sheet)]

    counts = {
        "total_before": len(before_map),
        "total_after": len(after_map),
        "modified": len(modified_rows),
        "unchanged": unchanged_count,
        "purged": len(purged_rows),
        "added": len(added_rows),
        "rendered_rows": len(rendered_rows),
        "sheets": len(chunks),
    }

    out_dir.mkdir(parents=True, exist_ok=True)
    sheet_records: list[dict[str, Any]] = []
    total_sheets = len(chunks)

    for idx, chunk in enumerate(chunks, start=1):
        filename = f"before-after-{idx:02d}.png"
        for entry in chunk:
            entry["sheet"] = filename
        render_sheet(
            sheet_idx=idx,
            total_sheets=total_sheets,
            rows=chunk,
            decoded_cache=decoded_cache,
            before_map=before_map,
            after_map=after_map,
            before_label=before_label,
            after_label=after_label,
            counts=counts,
            out_path=out_dir / filename,
        )
        sheet_records.append(
            {
                "file": filename,
                "row_count": len(chunk),
                "shots": [entry["shot"] for entry in chunk],
            }
        )

    manifest = {
        "before_dir": str(before_dir),
        "after_dir": str(after_dir),
        "before_label": before_label,
        "after_label": after_label,
        "rows_per_sheet": rows_per_sheet,
        "counts": counts,
        "sheets": sheet_records,
        "shots": [entries_by_shot[s] for s in all_shots],
    }
    (out_dir / "before-after-manifest.json").write_text(
        json.dumps(manifest, indent=2) + "\n",
        encoding="utf-8",
    )
    return manifest


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--before", required=True, type=Path, help="baseline PNG directory (or parent with screens/)")
    ap.add_argument("--after", required=True, type=Path, help="new PNG directory (or parent with screens/)")
    ap.add_argument("--out", required=True, type=Path, help="output directory for sheets and manifest")
    ap.add_argument("--before-label", default="ANTES (PR #165)", help="label for before column")
    ap.add_argument("--after-label", default="DESPUES (Bloque 4)", help="label for after column")
    ap.add_argument("--rows-per-sheet", type=int, default=4, help="number of side-by-side rows per PNG sheet (>= 1)")
    args = ap.parse_args(argv)

    if args.rows_per_sheet < 1:
        print(f"ERROR: --rows-per-sheet must be >= 1, got {args.rows_per_sheet}", file=sys.stderr)
        return 2

    try:
        manifest = build_before_after(
            before_arg=args.before,
            after_arg=args.after,
            out_dir=args.out,
            before_label=args.before_label,
            after_label=args.after_label,
            rows_per_sheet=args.rows_per_sheet,
        )
    except (OSError, ValueError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1

    c = manifest["counts"]
    print(
        f"build-before-after-sheets: before={c['total_before']} after={c['total_after']} "
        f"modified={c['modified']} added={c['added']} purged={c['purged']} unchanged={c['unchanged']} "
        f"rendered_rows={c['rendered_rows']} sheets={c['sheets']} -> {args.out}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
