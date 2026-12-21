#!/usr/bin/env python3
"""Verify release tag/version consistency against CMakeLists.txt and CHANGELOG.md.

Usage:
    python3 tools/release/check-release.py --print-version [--cmake PATH]
    python3 tools/release/check-release.py --verify <tag_or_version> [--cmake PATH] [--changelog PATH]
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

THIS_DIR = Path(__file__).resolve().parent
if str(THIS_DIR) not in sys.path:
    sys.path.insert(0, str(THIS_DIR))

import changelog  # noqa: E402

REPO_ROOT = THIS_DIR.parent.parent
DEFAULT_CMAKE = REPO_ROOT / "CMakeLists.txt"
DEFAULT_CHANGELOG = REPO_ROOT / "CHANGELOG.md"

SEMVER_RE = re.compile(r"^([0-9]+\.[0-9]+\.[0-9]+)(-[0-9A-Za-z.-]+)?$")
CMAKE_PROJECT_RE = re.compile(
    r"project\s*\(\s*livesp16\b[^)]*\bVERSION\s+([0-9]+\.[0-9]+\.[0-9]+)\b",
    re.S,
)


def read_cmake_version(cmake_path: Path) -> str:
    text = cmake_path.read_text(encoding="utf-8")
    uncommented = "\n".join(re.sub(r"#.*$", "", line) for line in text.splitlines())
    match = CMAKE_PROJECT_RE.search(uncommented)
    if not match:
        raise ValueError(f"Could not find 'project(livesp16 VERSION X.Y.Z ...)' in {cmake_path}")
    return match.group(1)


def verify_release(tag_or_version: str, cmake_path: Path, changelog_path: Path) -> str:
    clean = changelog.strip_v(tag_or_version.strip())
    match = SEMVER_RE.fullmatch(clean)
    if not match:
        raise ValueError(
            f"Invalid SemVer version '{tag_or_version}'. Expected X.Y.Z or X.Y.Z-prerelease (optional leading 'v')."
        )
    base_version = match.group(1)
    has_prerelease = match.group(2) is not None

    cmake_version = read_cmake_version(cmake_path)
    if base_version != cmake_version:
        raise ValueError(
            f"Version mismatch: release '{clean}' has base {base_version}, "
            f"but {cmake_path.name} defines VERSION {cmake_version}."
        )

    if not changelog_path.is_file():
        raise ValueError(f"CHANGELOG file not found: {changelog_path}")

    body, _ = changelog.resolve_section(
        changelog_path,
        clean,
        allow_base_fallback=has_prerelease,
    )
    if body is None:
        raise ValueError(
            f"{changelog_path.name} has no non-empty '## [{clean}]' section"
            + (f" (or fallback '## [{base_version}]')" if has_prerelease else "")
        )

    return f"release-check ok: version={clean} (cmake={cmake_version})"


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Check release version against CMakeLists.txt and CHANGELOG.md."
    )
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument(
        "--print-version",
        action="store_true",
        help="Print project(livesp16 VERSION ...) from CMakeLists.txt",
    )
    group.add_argument(
        "--verify",
        metavar="TAG_OR_VERSION",
        help="Verify tag/version matches CMakeLists.txt and CHANGELOG.md",
    )
    parser.add_argument(
        "--cmake",
        type=Path,
        default=DEFAULT_CMAKE,
        help="Path to CMakeLists.txt",
    )
    parser.add_argument(
        "--changelog",
        type=Path,
        default=DEFAULT_CHANGELOG,
        help="Path to CHANGELOG.md",
    )
    args = parser.parse_args(argv)

    try:
        if args.print_version:
            print(read_cmake_version(args.cmake))
            return 0
        msg = verify_release(args.verify, args.cmake, args.changelog)
        print(msg)
        return 0
    except (ValueError, OSError, UnicodeDecodeError) as exc:
        print(f"::error::{exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
