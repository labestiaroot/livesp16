#!/usr/bin/env python3
"""Detect circular #include "..." dependencies among headers under src/.

Uses iterative Tarjan's strongly connected components (SCC) algorithm with
Python stdlib only. Exits non-zero if any header cycle exists.
"""

from __future__ import annotations

import argparse
import collections
import pathlib
import re
import sys

HEADER_SUFFIXES = (".h", ".hpp", ".inc")
COMMENT_OR_STRING_RE = re.compile(
    r'R"([^\s()\\]{0,16})\([\s\S]*?\)\1"'
    r'|"(?:\\.|[^"\\\n])*"'
    r"|\b\d(?:[0-9a-fA-FxXbBoO]|'(?=[0-9a-fA-F]))*"
    r"|'(?:\\.|[^'\\\n])*'"
    r"|//[^\n]*"
    r"|/\*[\s\S]*?\*/"
)
INCLUDE_RE = re.compile(r'^\s*#\s*include\s+"([^"]+)"', re.MULTILINE)


def strip_comments(source: str) -> str:
    """Strip C/C++ comments while preserving string/char literals."""

    def _replace(match: re.Match[str]) -> str:
        token = match.group(0)
        if token.startswith("//"):
            return ""
        if token.startswith("/*"):
            if "\n" in token:
                return "\n" * token.count("\n")
            return " "
        return token

    return COMMENT_OR_STRING_RE.sub(_replace, source)


def is_within(path: pathlib.Path, directory: pathlib.Path) -> bool:
    try:
        path.relative_to(directory)
        return True
    except ValueError:
        return False


def resolve_include(
    header_path: pathlib.Path,
    inc: str,
    src_dir: pathlib.Path,
) -> pathlib.Path | None:
    if "/" not in inc:
        candidates = (header_path.parent / inc, src_dir / inc)
    else:
        candidates = (src_dir / inc, header_path.parent / inc)

    for candidate in candidates:
        try:
            resolved = candidate.resolve()
        except OSError:
            continue
        if resolved.suffix in HEADER_SUFFIXES and resolved.is_file() and is_within(resolved, src_dir):
            return resolved
    return None


def tarjan_scc(nodes: list[str], adj: dict[str, list[str]]) -> list[list[str]]:
    """Iterative Tarjan's SCC algorithm across sorted nodes."""
    index: dict[str, int] = {}
    lowlink: dict[str, int] = {}
    on_stack: set[str] = set()
    tarjan_stack: list[str] = []
    current_index = 0
    sccs: list[list[str]] = []

    for start in nodes:
        if start in index:
            continue
        call_stack: list[tuple[str, int]] = [(start, 0)]
        index[start] = current_index
        lowlink[start] = current_index
        current_index += 1
        tarjan_stack.append(start)
        on_stack.add(start)

        while call_stack:
            v, ni = call_stack[-1]
            neighbors = adj[v]
            if ni < len(neighbors):
                call_stack[-1] = (v, ni + 1)
                w = neighbors[ni]
                if w not in index:
                    index[w] = current_index
                    lowlink[w] = current_index
                    current_index += 1
                    tarjan_stack.append(w)
                    on_stack.add(w)
                    call_stack.append((w, 0))
                elif w in on_stack and index[w] < lowlink[v]:
                    lowlink[v] = index[w]
            else:
                call_stack.pop()
                if call_stack:
                    parent = call_stack[-1][0]
                    if lowlink[v] < lowlink[parent]:
                        lowlink[parent] = lowlink[v]
                if lowlink[v] == index[v]:
                    scc: list[str] = []
                    while True:
                        w = tarjan_stack.pop()
                        on_stack.remove(w)
                        scc.append(w)
                        if w == v:
                            break
                    sccs.append(sorted(scc))

    sccs.sort()
    return sccs


def find_cycle_in_scc(scc: list[str], adj: dict[str, list[str]]) -> list[str]:
    """Extract a deterministic shortest cycle path within a cyclic SCC."""
    start = scc[0]
    if len(scc) == 1:
        return [start, start]
    scc_set = set(scc)
    queue: collections.deque[str] = collections.deque()
    parent: dict[str, str] = {}

    for nb in adj[start]:
        if nb not in scc_set:
            continue
        if nb == start:
            return [start, start]
        if nb not in parent:
            parent[nb] = start
            queue.append(nb)

    while queue:
        cur = queue.popleft()
        for nb in adj[cur]:
            if nb not in scc_set:
                continue
            if nb == start:
                rev: list[str] = []
                node = cur
                while node != start:
                    rev.append(node)
                    node = parent[node]
                return [start, *reversed(rev), start]
            if nb not in parent:
                parent[nb] = cur
                queue.append(nb)

    return [start, start]


def check_include_cycles(root: pathlib.Path) -> int:
    root = root.resolve()
    src_dir = (root / "src").resolve()
    if not src_dir.is_dir():
        print(f"check-include-cycles: src directory not found: {src_dir}", file=sys.stderr)
        return 2

    header_paths = [
        p.resolve()
        for p in sorted(src_dir.rglob("*"))
        if p.is_file() and p.suffix in HEADER_SUFFIXES
    ]
    nodes_set = {p.relative_to(root).as_posix() for p in header_paths}
    nodes = sorted(nodes_set)
    adj: dict[str, list[str]] = {node: [] for node in nodes}

    for header_path in header_paths:
        src_rel = header_path.relative_to(root).as_posix()
        text = header_path.read_text(encoding="utf-8", errors="replace")
        cleaned = strip_comments(text)
        targets: set[str] = set()
        for match in INCLUDE_RE.finditer(cleaned):
            resolved = resolve_include(header_path, match.group(1), src_dir)
            if resolved is not None:
                tgt_rel = resolved.relative_to(root).as_posix()
                if tgt_rel in nodes_set:
                    targets.add(tgt_rel)
        adj[src_rel] = sorted(targets)

    sccs = tarjan_scc(nodes, adj)
    cyclic_sccs = [scc for scc in sccs if len(scc) > 1 or scc[0] in adj[scc[0]]]

    if cyclic_sccs:
        for scc in cyclic_sccs:
            cycle = find_cycle_in_scc(scc, adj)
            print(" -> ".join(cycle))
        print(
            f"check-include-cycles: {len(cyclic_sccs)} cycle(s) across {len(nodes)} headers",
            file=sys.stderr,
        )
        return 1

    print(f"check-include-cycles: ok ({len(nodes)} headers, 0 cycles)")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Check for #include cycles in src/ headers.")
    parser.add_argument(
        "--root",
        type=pathlib.Path,
        default=pathlib.Path(__file__).resolve().parents[2],
        help="Repository root directory (defaults to repo root).",
    )
    args = parser.parse_args(argv)
    return check_include_cycles(args.root)


if __name__ == "__main__":
    sys.exit(main())
