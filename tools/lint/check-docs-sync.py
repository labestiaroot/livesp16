#!/usr/bin/env python3
"""Deterministic documentation sync gate for SP16:LIVE."""

from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
from pathlib import Path

KA_C_HEADINGS = {"Added", "Changed", "Deprecated", "Removed", "Fixed", "Security"}


def normalize_git_path(path: str) -> str:
    # Convert Windows drive paths to WSL mount paths when running under WSL.
    m = re.match(r"^([A-Za-z]):[\\/](.*)$", path)
    if m and sys.platform.startswith("linux"):
        drive = m.group(1).lower()
        rest = m.group(2).replace("\\", "/")
        return f"/mnt/{drive}/{rest}"
    return path.replace("\\", "/")


def run_git(repo_root: Path, args: list[str]) -> tuple[int, str, str]:
    env = os.environ.copy()
    gitdir = None
    gitfile = repo_root / ".git"
    if gitfile.is_file():
        try:
            content = gitfile.read_text(encoding="utf-8").strip()
        except OSError:
            content = ""
        if content.startswith("gitdir:"):
            gitdir = content.split(":", 1)[1].strip()
            gitdir = normalize_git_path(gitdir)
            if not os.path.isabs(gitdir):
                gitdir = str((repo_root / gitdir).resolve())
    if gitdir:
        env["GIT_DIR"] = gitdir
        env["GIT_WORK_TREE"] = str(repo_root)
    try:
        proc = subprocess.run(
            ["git", *args],
            cwd=str(repo_root),
            capture_output=True,
            text=True,
            timeout=60,
            env=env,
            check=False,
        )
    except (OSError, subprocess.SubprocessError):
        return 1, "", "git unavailable"
    return proc.returncode, proc.stdout, proc.stderr


def extract_pr_tokens(text: str) -> set[str]:
    return set(re.findall(r"#(\d+)", text))


def check_changelog(repo_root: Path, errors: list[str]) -> None:
    path = repo_root / "CHANGELOG.md"
    if not path.is_file():
        errors.append("CHANGELOG.md missing")
        return
    text = path.read_text(encoding="utf-8")
    lines = text.splitlines()

    # Locate version blocks.
    blocks: list[tuple[str, list[str]]] = []
    current_header = None
    current_lines: list[str] = []
    for line in lines:
        if re.match(r"^## \[", line):
            if current_header is not None:
                blocks.append((current_header, current_lines))
            current_header = line.strip()
            current_lines = []
        else:
            if current_header is not None:
                current_lines.append(line)
    if current_header is not None:
        blocks.append((current_header, current_lines))



    for header, body in blocks:
        # Determine if historical upstream block.
        is_historical = any(tok in header for tok in ("[0.2.0]", "[0.1.0]", "[0.2.1]", "[0.2.2]", "[0.2.3]"))
        # Collect ### subsections.
        subsections: list[str] = []
        for line in body:
            m = re.match(r"^###\s+(.+?)\s*$", line)
            if m:
                subsections.append(m.group(1).strip())
        # Duplicate check.
        seen: set[str] = set()
        for sub in subsections:
            if sub in seen:
                errors.append(f"CHANGELOG.md: duplicate '### {sub}' in block {header}")
            seen.add(sub)
        # Validity check for non-historical blocks.
        if not is_historical:
            for sub in subsections:
                # Allow standard headings or suffixed variants for upstream lineage? only exact allowlist.
                # Normalize: standard heading may have trailing text only in historical blocks.
                if sub not in KA_C_HEADINGS:
                    errors.append(
                        f"CHANGELOG.md: invalid KaC subsection '### {sub}' in block {header}"
                    )

    # [Unreleased] link reference at bottom.
    if not re.search(r"^\[Unreleased\]:", text, re.MULTILINE):
        errors.append("CHANGELOG.md: missing [Unreleased] link reference at bottom")

    # PR token check.
    rc, stdout, _ = run_git(repo_root, ["log", "--format=%B", "HEAD"])
    if rc == 0 and stdout.strip():
        pr_tokens = extract_pr_tokens(stdout)
        missing = []
        for tok in sorted(pr_tokens, key=lambda x: int(x)):
            if f"#{tok}" not in text:
                missing.append(tok)
        if missing:
            errors.append(
                "CHANGELOG.md: missing PR tokens: " + ", ".join(f"#{t}" for t in missing)
            )


def check_atlas(repo_root: Path, errors: list[str]) -> None:
    json_path = repo_root / "docs" / "atlas" / "livesp16-atlas-index.json"
    if not json_path.is_file():
        errors.append("atlas index json missing")
        return
    try:
        data = json.loads(json_path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        errors.append(f"atlas index json parse error: {exc}")
        return
    metrics = data.get("metrics", {})
    screens = data.get("screens", [])
    popups = data.get("popups", [])

    if metrics.get("screensCount") != len(screens):
        errors.append(
            f"atlas: screensCount {metrics.get('screensCount')} != len(screens) {len(screens)}"
        )
    if metrics.get("registeredPopups") != len(popups):
        errors.append(
            f"atlas: registeredPopups {metrics.get('registeredPopups')} != len(popups) {len(popups)}"
        )

    # INDEX.md contains exact values.
    index_path = repo_root / "docs" / "atlas" / "INDEX.md"
    if index_path.is_file():
        index_text = index_path.read_text(encoding="utf-8")
        normalized = index_text.replace(",", "")
        checks = {
            "sourceFiles": metrics.get("sourceFiles"),
            "testFiles": metrics.get("testFiles"),
            "totalLoc": metrics.get("totalLoc"),
            "functionsCount": metrics.get("functionsCount"),
            "classesCount": metrics.get("classesCount"),
            "screensCount": metrics.get("screensCount"),
            "registeredPopups": metrics.get("registeredPopups"),
            "registeredParams": metrics.get("registeredParams"),
        }
        for key, val in checks.items():
            if val is None:
                continue
            if str(val) not in normalized:
                errors.append(f"INDEX.md: missing value for {key} ({val})")
        # baselineManifestCommit may be in metrics or top-level.
        baseline_val = metrics.get("baselineManifestCommit") or data.get("baselineManifestCommit")
        if baseline_val and str(baseline_val) not in index_text:
            errors.append(f"INDEX.md: missing baselineManifestCommit value ({baseline_val})")
    else:
        errors.append("INDEX.md missing")


def check_manifest(repo_root: Path, args, errors: list[str], json_result: dict) -> None:
    manifest_path = None
    if args.manifest:
        manifest_path = Path(args.manifest)
    else:
        candidate = repo_root / "dist" / "livesp16-atlas" / "index" / "livesp16-manifest.json"
        if candidate.is_file():
            manifest_path = candidate
    if manifest_path is None:
        if args.require_manifest:
            errors.append("manifest required but not found")
        else:
            json_result["manifest"] = "skipped"
        return
    if not manifest_path.is_file():
        if args.require_manifest:
            errors.append(f"manifest not found: {manifest_path}")
        else:
            json_result["manifest"] = "skipped"
        return
    try:
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        errors.append(f"manifest parse error: {exc}")
        return
    # Compare gitCommit and totals.
    json_path = repo_root / "docs" / "atlas" / "livesp16-atlas-index.json"
    data = json.loads(json_path.read_text(encoding="utf-8"))
    metrics = data.get("metrics", {})
    # manifest may store metrics at top-level or under metrics.
    m_metrics = manifest.get("metrics", manifest)
    # gitCommit
    doc_commit = data.get("gitCommit")
    man_commit = manifest.get("gitCommit") or m_metrics.get("gitCommit")
    if doc_commit and man_commit and doc_commit != man_commit:
        errors.append(f"manifest gitCommit mismatch: doc={doc_commit} manifest={man_commit}")
    # totals
    for key in ("sourceFiles", "testFiles", "totalLoc", "functionsCount", "classesCount",
                "screensCount", "registeredPopups", "registeredParams"):
        dv = metrics.get(key)
        mv = m_metrics.get(key)
        if dv is not None and mv is not None and dv != mv:
            errors.append(f"manifest {key} mismatch: doc={dv} manifest={mv}")
    json_result["manifest"] = "checked"


def strip_html_comments(text: str) -> str:
    return re.sub(r"<!--.*?-->", "", text, flags=re.DOTALL)


def check_links(repo_root: Path, errors: list[str]) -> None:
    files = [repo_root / "README.md"]
    docs_dir = repo_root / "docs"
    if docs_dir.is_dir():
        files.extend(docs_dir.rglob("*.md"))
    link_re = re.compile(r"\[[^\]]*\]\(([^)]+)\)")
    for f in files:
        if not f.is_file():
            continue
        text = strip_html_comments(f.read_text(encoding="utf-8"))
        for m in link_re.finditer(text):
            url = m.group(1).strip()
            if not url or url.startswith("#"):
                continue
            if url.startswith(("http://", "https://", "mailto:")):
                continue
            # remove fragment/query
            url = url.split("#", 1)[0].split("?", 1)[0]
            if not url:
                continue
            # skip absolute
            if url.startswith("/"):
                continue
            target = (f.parent / url).resolve()
            try:
                target.relative_to(repo_root.resolve())
            except ValueError:
                # escapes repo root; skip (standalone)
                continue
            if not target.exists():
                errors.append(f"broken link in {f.relative_to(repo_root)}: {url}")


FORBIDDEN_PATTERN = re.compile(r"[Ll]ive\s+[Ss]ixteen|LiveSP16|LiveSixteen")


def changelog_active_text(repo_root: Path) -> str:
    path = repo_root / "CHANGELOG.md"
    if not path.is_file():
        return ""
    text = path.read_text(encoding="utf-8")
    # above historical upstream [0.2.3] line
    idx = text.find("## [0.2.3]")
    if idx != -1:
        return text[:idx]
    return text


def check_naming(repo_root: Path, errors: list[str]) -> None:
    paths = [repo_root / "README.md"]
    docs_dir = repo_root / "docs"
    if docs_dir.is_dir():
        for p in docs_dir.rglob("*"):
            if p.is_file():
                paths.append(p)
    for f in paths:
        if not f.is_file():
            continue
        try:
            text = f.read_text(encoding="utf-8")
        except (OSError, UnicodeDecodeError):
            continue
        if FORBIDDEN_PATTERN.search(text):
            errors.append(f"deprecated legacy naming in {f.relative_to(repo_root)}")
    # active changelog sections
    active = changelog_active_text(repo_root)
    if FORBIDDEN_PATTERN.search(active):
        errors.append("deprecated legacy naming in active CHANGELOG.md sections")


def check_pr_base(repo_root: Path, base_sha: str, errors: list[str]) -> None:
    rc, stdout, _ = run_git(repo_root, ["diff", "--name-only", f"{base_sha}..HEAD"])
    if rc != 0:
        return
    changed = [line.strip() for line in stdout.splitlines() if line.strip()]
    src_changed = any(p.startswith("src/") for p in changed)
    if src_changed and "CHANGELOG.md" not in changed:
        errors.append("--pr-base: src/ changed but CHANGELOG.md not in diff")


def main() -> int:
    parser = argparse.ArgumentParser(description="Check docs sync")
    parser.add_argument("--repo-root", default=".")
    parser.add_argument("--manifest", default=None)
    parser.add_argument("--require-manifest", action="store_true")
    parser.add_argument("--pr-base", default=None)
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()

    repo_root = Path(args.repo_root).resolve()
    errors: list[str] = []
    json_result: dict = {"errors": errors}

    check_changelog(repo_root, errors)
    check_atlas(repo_root, errors)
    check_manifest(repo_root, args, errors, json_result)
    check_links(repo_root, errors)
    check_naming(repo_root, errors)
    if args.pr_base:
        check_pr_base(repo_root, args.pr_base, errors)

    json_result["ok"] = len(errors) == 0
    if args.json:
        print(json.dumps(json_result, indent=2))
    else:
        if errors:
            print("check-docs-sync: FAIL")
            for e in errors:
                print(f" - {e}")
        else:
            print("check-docs-sync: OK")
    return 0 if not errors else 1


if __name__ == "__main__":
    raise SystemExit(main())
