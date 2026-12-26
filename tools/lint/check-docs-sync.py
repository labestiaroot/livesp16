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
FORBIDDEN_PATTERN = re.compile(r"[Ll]ive\s+[Ss]ixteen|LiveSP16|LiveSixteen")
FORBIDDEN_LEGACY_NAME = re.compile(r"freesp16|\bfreesp\b", re.IGNORECASE)
PR_TOKEN_RE = re.compile(r"#(\d+)\b")
MAX_PR_TOKENS_PER_LINE = 8
CMAKE_PROJECT_RE = re.compile(
    r"project\s*\(\s*livesp16\b[^)]*\bVERSION\s+([0-9]+\.[0-9]+\.[0-9]+)\b",
    re.S,
)


def read_cmake_version(repo_root: Path) -> str | None:
    cmake_path = repo_root / "CMakeLists.txt"
    if not cmake_path.is_file():
        return None
    try:
        text = cmake_path.read_text(encoding="utf-8")
    except (OSError, UnicodeDecodeError):
        return None
    uncommented = "\n".join(re.sub(r"#.*$", "", line) for line in text.splitlines())
    match = CMAKE_PROJECT_RE.search(uncommented)
    return match.group(1) if match else None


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


TRAILING_PR_RE = re.compile(r"\(#([1-9][0-9]*)\)\s*$")


def extract_pr_tokens(text: str) -> set[str]:
    return set(PR_TOKEN_RE.findall(text))


def extract_trailing_pr_tokens(subjects_stdout: str) -> set[str]:
    tokens: set[str] = set()
    for line in subjects_stdout.splitlines():
        m = TRAILING_PR_RE.search(line)
        if m:
            tokens.add(m.group(1))
    return tokens


def changelog_active_text(text: str) -> str:
    idx = text.find("## [0.2.3]")
    if idx != -1:
        return text[:idx]
    return text


def check_changelog(repo_root: Path, errors: list[str]) -> None:
    path = repo_root / "CHANGELOG.md"
    if not path.is_file():
        errors.append("CHANGELOG.md missing")
        return
    text = path.read_text(encoding="utf-8")
    lines = text.splitlines()

    if not any(re.match(r"^#\s+Changelog\b", line.strip(), re.IGNORECASE) for line in lines[:20]):
        errors.append("CHANGELOG.md: missing '# Changelog' title")

    # Anti-cheat: forbid lazy PR dump / coverage-index lines in active sections.
    active_text = changelog_active_text(text)
    for lineno, line in enumerate(active_text.splitlines(), start=1):
        if re.search(r"\bpr\s+coverage\s+index\b", line, re.IGNORECASE):
            errors.append(f"CHANGELOG.md:{lineno}: lazy 'PR coverage index' shortcut is forbidden")
        line_tokens = PR_TOKEN_RE.findall(line)
        if len(line_tokens) > MAX_PR_TOKENS_PER_LINE:
            errors.append(
                f"CHANGELOG.md:{lineno}: line packs {len(line_tokens)} PR tokens "
                f"(max {MAX_PR_TOKENS_PER_LINE}); write real per-change Keep a Changelog bullets"
            )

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
        elif current_header is not None:
            current_lines.append(line)
    if current_header is not None:
        blocks.append((current_header, current_lines))

    if not blocks or not blocks[0][0].startswith("## [Unreleased]"):
        errors.append("CHANGELOG.md: first version block must be '## [Unreleased]'")

    has_001 = any(header.startswith("## [0.0.1]") for header, _ in blocks)

    for header, body in blocks:
        is_historical = any(
            tok in header for tok in ("[0.2.0]", "[0.1.0]", "[0.2.1]", "[0.2.2]", "[0.2.3]")
        )
        is_unreleased = header.startswith("## [Unreleased]")
        subsections: list[str] = []
        current_sub: str | None = None
        sub_bullets: dict[str, int] = {}

        for line in body:
            if re.match(r"^\[[^\]]+\]:\s+\S+", line.strip()):
                continue
            m = re.match(r"^###\s+(.+?)\s*$", line)
            if m:
                current_sub = m.group(1).strip()
                subsections.append(current_sub)
                sub_bullets.setdefault(current_sub, 0)
                continue
            stripped = line.lstrip()
            if stripped.startswith("- "):
                if is_unreleased and current_sub is None:
                    errors.append(
                        f"CHANGELOG.md: bullet '{line.strip()[:60]}' in {header} sits outside a '###' heading"
                    )
                elif current_sub is not None:
                    sub_bullets[current_sub] = sub_bullets.get(current_sub, 0) + 1

        seen: set[str] = set()
        for sub in subsections:
            if sub in seen:
                errors.append(f"CHANGELOG.md: duplicate '### {sub}' in block {header}")
            seen.add(sub)
        if not is_historical:
            for sub in subsections:
                if sub not in KA_C_HEADINGS:
                    errors.append(
                        f"CHANGELOG.md: invalid KaC subsection '### {sub}' in block {header}"
                    )
        if is_unreleased:
            if not subsections:
                errors.append("CHANGELOG.md: '## [Unreleased]' must contain at least one '###' subsection")
            for sub, count in sub_bullets.items():
                if count == 0:
                    errors.append(f"CHANGELOG.md: empty '### {sub}' subsection in {header}")

    if not re.search(r"^\[Unreleased\]:\s+\S+", text, re.MULTILINE):
        errors.append("CHANGELOG.md: missing [Unreleased] link reference at bottom")
    if has_001 and not re.search(r"^\[0\.0\.1\]:\s+\S+", text, re.MULTILINE):
        errors.append("CHANGELOG.md: missing [0.0.1] link reference at bottom")

    # PR token check with word boundary matching against v0.0.1..HEAD subjects when tagged,
    # falling back to full HEAD log messages on untagged test fixtures.
    rc_tag, _, _ = run_git(repo_root, ["rev-parse", "--verify", "--quiet", "refs/tags/v0.0.1"])
    if rc_tag == 0:
        rc, stdout, _ = run_git(repo_root, ["log", "v0.0.1..HEAD", "--format=%s"])
        pr_tokens = extract_trailing_pr_tokens(stdout) if rc == 0 and stdout.strip() else set()
    else:
        rc, stdout, _ = run_git(repo_root, ["log", "--format=%B", "HEAD"])
        pr_tokens = extract_pr_tokens(stdout) if rc == 0 and stdout.strip() else set()

    if pr_tokens:
        missing = [
            tok
            for tok in sorted(pr_tokens, key=int)
            if not re.search(rf"#{re.escape(tok)}\b", text)
        ]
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

    cmake_version = read_cmake_version(repo_root)
    if cmake_version is not None:
        doc_version = data.get("version")
        if doc_version != cmake_version:
            errors.append(
                f"atlas version mismatch: doc={doc_version} cmake={cmake_version}"
            )

    if metrics.get("screensCount") != len(screens):
        errors.append(
            f"atlas: screensCount {metrics.get('screensCount')} != len(screens) {len(screens)}"
        )
    if metrics.get("registeredPopups") != len(popups):
        errors.append(
            f"atlas: registeredPopups {metrics.get('registeredPopups')} != len(popups) {len(popups)}"
        )

    index_path = repo_root / "docs" / "atlas" / "INDEX.md"
    if index_path.is_file():
        index_text = index_path.read_text(encoding="utf-8")
        normalized = index_text.replace(",", "")
        checks = {
            "dagModules": metrics.get("dagModules"),
            "sourceFiles": metrics.get("sourceFiles"),
            "cppFiles": metrics.get("cppFiles"),
            "headerFiles": metrics.get("headerFiles"),
            "testFiles": metrics.get("testFiles"),
            "totalLoc": metrics.get("totalLoc"),
            "functionsCount": metrics.get("functionsCount"),
            "classesCount": metrics.get("classesCount"),
            "callgraphEdges": metrics.get("callgraphEdges"),
            "dagViolations": metrics.get("dagViolations"),
            "rtLintFindings": metrics.get("rtLintFindings"),
            "screensCount": metrics.get("screensCount"),
            "uniqueScreenIds": metrics.get("uniqueScreenIds"),
            "registeredPopups": metrics.get("registeredPopups"),
            "registeredParams": metrics.get("registeredParams"),
            "hwXrefsCount": metrics.get("hwXrefsCount"),
        }
        for key, val in checks.items():
            if val is None:
                continue
            if not re.search(rf"(?<!\d){re.escape(str(val))}(?!\d)", normalized):
                errors.append(f"INDEX.md: missing value for {key} ({val})")
        baseline_val = metrics.get("baselineManifestCommit") or data.get("baselineManifestCommit")
        if baseline_val and str(baseline_val) not in index_text:
            errors.append(f"INDEX.md: missing baselineManifestCommit value ({baseline_val})")
    else:
        errors.append("INDEX.md missing")


def manifest_metric(manifest: dict, key: str):
    m_metrics = manifest.get("metrics")
    if isinstance(m_metrics, dict) and key in m_metrics:
        return m_metrics[key]
    if key in manifest and key not in ("totals", "counts", "metrics"):
        return manifest[key]

    totals = manifest.get("totals", {})
    counts = manifest.get("counts", {})
    src_by_ext = totals.get("srcByExt", {}) if isinstance(totals, dict) else {}

    mapping = {
        "sourceFiles": totals.get("srcFiles"),
        "cppFiles": src_by_ext.get("cpp"),
        "headerFiles": src_by_ext.get("h"),
        "testFiles": totals.get("testFiles"),
        "totalLoc": totals.get("totalLoc"),
        "functionsCount": totals.get("functionsCount"),
        "classesCount": totals.get("classesCount"),
        "callgraphEdges": totals.get("edgesCount"),
        "dagViolations": totals.get("dagViolations"),
        "rtLintFindings": totals.get("rtLintFindings"),
        "screensCount": totals.get("screensCount"),
        "registeredPopups": totals.get("popupsCount"),
        "registeredParams": totals.get("paramsCount"),
        "hwXrefsCount": totals.get("hwXrefsCount"),
        "dagModules": counts.get("modules"),
    }
    return mapping.get(key)


def check_manifest(repo_root: Path, args, errors: list[str], json_result: dict) -> None:
    manifest_path = None
    if args.manifest:
        manifest_path = Path(args.manifest)
    else:
        for candidate in (
            repo_root / "dist" / "livesp16-atlas" / "index" / "livesp16-manifest.json",
            repo_root.parent.parent / "dist" / "livesp16-atlas" / "index" / "livesp16-manifest.json",
        ):
            if candidate.is_file():
                manifest_path = candidate
                break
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

    json_path = repo_root / "docs" / "atlas" / "livesp16-atlas-index.json"
    if not json_path.is_file():
        errors.append("atlas index json missing for manifest comparison")
        return
    try:
        data = json.loads(json_path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        errors.append(f"atlas index json parse error: {exc}")
        return

    metrics = data.get("metrics", {})
    m_metrics = manifest.get("metrics", manifest)

    cmake_version = read_cmake_version(repo_root)
    man_version = manifest.get("version")
    doc_version = data.get("version")
    if cmake_version is not None and man_version != cmake_version:
        errors.append(
            f"manifest version mismatch: manifest={man_version} cmake={cmake_version}"
        )
    elif doc_version is not None and man_version is not None and doc_version != man_version:
        errors.append(
            f"manifest version mismatch: doc={doc_version} manifest={man_version}"
        )

    doc_commit = data.get("gitCommit")
    base_commit = metrics.get("baselineManifestCommit")
    man_commit = manifest.get("gitCommit") or (
        m_metrics.get("gitCommit") if isinstance(m_metrics, dict) else None
    )
    if doc_commit and man_commit and doc_commit != man_commit:
        errors.append(f"manifest gitCommit mismatch: doc={doc_commit} manifest={man_commit}")
    if base_commit and man_commit and base_commit != man_commit:
        errors.append(
            f"manifest baselineManifestCommit mismatch: doc={base_commit} manifest={man_commit}"
        )

    for key in (
        "dagModules",
        "sourceFiles",
        "cppFiles",
        "headerFiles",
        "testFiles",
        "totalLoc",
        "functionsCount",
        "classesCount",
        "callgraphEdges",
        "dagViolations",
        "rtLintFindings",
        "screensCount",
        "registeredPopups",
        "registeredParams",
        "hwXrefsCount",
    ):
        dv = metrics.get(key)
        mv = manifest_metric(manifest, key)
        if dv is not None and mv is not None and dv != mv:
            errors.append(f"manifest {key} mismatch: doc={dv} manifest={mv}")
    json_result["manifest"] = "checked"


def strip_ignored_markdown(text: str) -> str:
    text = re.sub(r"<!--.*?-->", "", text, flags=re.DOTALL)
    text = re.sub(r"```.*?```", "", text, flags=re.DOTALL)
    return text


def check_links(repo_root: Path, errors: list[str]) -> None:
    files = [repo_root / "README.md"]
    docs_dir = repo_root / "docs"
    if docs_dir.is_dir():
        files.extend(docs_dir.rglob("*.md"))
    link_re = re.compile(r"\[[^\]]*\]\(([^)]+)\)")
    resolved_root = repo_root.resolve()
    for f in files:
        if not f.is_file():
            continue
        text = strip_ignored_markdown(f.read_text(encoding="utf-8"))
        for m in link_re.finditer(text):
            raw = m.group(1).strip()
            if not raw or raw.startswith("#"):
                continue
            url = raw.strip("<>").split()[0]
            if url.startswith(("http://", "https://", "mailto:", "data:")):
                continue
            url = url.split("#", 1)[0].split("?", 1)[0]
            if not url or url.startswith("/"):
                continue
            target = (f.parent / url).resolve()
            try:
                target.relative_to(resolved_root)
            except ValueError:
                continue
            if not target.exists():
                errors.append(f"broken link in {f.relative_to(repo_root)}: {url}")


def check_naming(repo_root: Path, errors: list[str]) -> None:
    docs_dir = repo_root / "docs"
    all_doc_paths = [repo_root / "README.md"]
    active_doc_paths = [repo_root / "README.md"]

    if docs_dir.is_dir():
        for p in sorted(docs_dir.rglob("*")):
            if not p.is_file():
                continue
            all_doc_paths.append(p)
            rel = p.relative_to(repo_root).as_posix()
            # Historical inception/verification records document [LEGACY-SYMBOL] ELF audit gates.
            if rel.startswith("docs/00-inception/") or rel.startswith("docs/02-verification/"):
                continue
            active_doc_paths.append(p)

    for f in all_doc_paths:
        if not f.is_file():
            continue
        try:
            text = f.read_text(encoding="utf-8")
        except (OSError, UnicodeDecodeError):
            continue
        if FORBIDDEN_PATTERN.search(text):
            errors.append(f"deprecated PascalCase naming in {f.relative_to(repo_root)}")

    for f in active_doc_paths:
        if not f.is_file():
            continue
        try:
            text = f.read_text(encoding="utf-8")
        except (OSError, UnicodeDecodeError):
            continue
        if FORBIDDEN_LEGACY_NAME.search(text):
            errors.append(f"prohibited legacy project naming in {f.relative_to(repo_root)}")

    changelog_path = repo_root / "CHANGELOG.md"
    if changelog_path.is_file():
        active = changelog_active_text(changelog_path.read_text(encoding="utf-8"))
        if FORBIDDEN_PATTERN.search(active):
            errors.append("deprecated PascalCase naming in active CHANGELOG.md sections")
        if FORBIDDEN_LEGACY_NAME.search(active):
            errors.append("prohibited legacy project naming in active CHANGELOG.md sections")


def check_pr_base(repo_root: Path, base_sha: str, errors: list[str]) -> None:
    rc, stdout, stderr = run_git(repo_root, ["diff", "--name-only", f"{base_sha}..HEAD"])
    if rc != 0:
        detail = stderr.strip() or f"exit {rc}"
        errors.append(f"--pr-base: failed to diff {base_sha}..HEAD ({detail})")
        return
    changed = [line.strip() for line in stdout.splitlines() if line.strip()]
    src_changed = any(p.startswith("src/") for p in changed)
    if src_changed and "CHANGELOG.md" not in changed:
        errors.append("--pr-base: src/ changed but CHANGELOG.md not in diff")


def check_pr_number(repo_root: Path, pr_number: int, errors: list[str]) -> None:
    path = repo_root / "CHANGELOG.md"
    if not path.is_file():
        return
    text = path.read_text(encoding="utf-8")
    if not re.search(rf"#{pr_number}\b", text):
        errors.append(f"--pr-number: CHANGELOG.md missing PR token #{pr_number}")


def main() -> int:
    parser = argparse.ArgumentParser(description="Check docs sync")
    parser.add_argument("--repo-root", default=".")
    parser.add_argument("--manifest", default=None)
    parser.add_argument("--require-manifest", action="store_true")
    parser.add_argument("--pr-base", default=None)
    parser.add_argument(
        "--pr-number",
        type=int,
        default=None,
        help="verify CHANGELOG.md already contains #<N> before merge",
    )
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
    if args.pr_number is not None:
        check_pr_number(repo_root, args.pr_number, errors)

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
