#!/usr/bin/env python3
"""Extract or verify a version section in CHANGELOG.md.

Usage:
    python3 tools/release/changelog.py [--file PATH] [--check] [--allow-base-fallback] <version>
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent.parent
DEFAULT_CHANGELOG = REPO_ROOT / "CHANGELOG.md"


def strip_v(version: str) -> str:
    return version[1:] if version.startswith("v") else version


def extract_section(text: str, version: str) -> str | None:
    pattern = rf"^## \[{re.escape(version)}\][^\n]*\n(.*?)(?=^## |^\[[^\]]+\]:|\Z)"
    match = re.search(pattern, text, re.S | re.M)
    if not match:
        return None
    body = match.group(1).strip()
    return body if body else None


def resolve_section(
    changelog_path: Path,
    version: str,
    allow_base_fallback: bool = False,
) -> tuple[str | None, str]:
    clean_version = strip_v(version.strip())
    text = changelog_path.read_text(encoding="utf-8")
    body = extract_section(text, clean_version)
    if body is not None:
        return body, clean_version
    if allow_base_fallback and "-" in clean_version:
        base_version = clean_version.split("-", 1)[0]
        body = extract_section(text, base_version)
        if body is not None:
            return body, base_version
    return None, clean_version


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Extract or validate a CHANGELOG.md release section."
    )
    parser.add_argument(
        "--file",
        type=Path,
        default=DEFAULT_CHANGELOG,
        help="Path to CHANGELOG.md (default: repo root CHANGELOG.md)",
    )
    parser.add_argument(
        "--check",
        action="store_true",
        help="Validate section existence and non-emptiness without printing it",
    )
    parser.add_argument(
        "--allow-base-fallback",
        action="store_true",
        help="If a prerelease like 0.1.0-rc.1 is absent, fall back to ## [0.1.0]",
    )
    parser.add_argument("version", help="Release version or tag (e.g. 0.1.0 or v0.1.0)")
    args = parser.parse_args(argv)

    if not args.file.is_file():
        print(f"::error::CHANGELOG file not found: {args.file}", file=sys.stderr)
        return 1

    try:
        body, _ = resolve_section(
            args.file,
            args.version,
            allow_base_fallback=args.allow_base_fallback,
        )
    except (OSError, UnicodeDecodeError) as exc:
        print(f"::error::Failed to read {args.file}: {exc}", file=sys.stderr)
        return 1
    if body is None:
        clean = strip_v(args.version.strip())
        print(
            f"::error::{args.file.name} has no non-empty '## [{clean}]' section",
            file=sys.stderr,
        )
        return 1

    if not args.check:
        print(body)
    return 0


if __name__ == "__main__":
    sys.exit(main())
