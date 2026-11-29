# tools/

Helpers the build, CI and the tests call. Shell entry points (unit build, armel check, smoke boots) live in `scripts/`;
run everything from the repository root.

| Folder | What |
| --- | --- |
| `lint/` | CI checks: `check-deps.py` (layer rules), `lint-specifics.py` (OS headers, OS macros, literal counts), `rt-lint.py` (real-time rules) |
| `gen/` | generators: `gen_theme.py` (theme header, run by the build), `gen_app_info.py` (app-info note, run by the build), `gen_atlas.py` (glyph atlases in `resources/atlas/`, run by hand) |
| `prj-dump/` | reference project reader / synthesiser (the interop tests' fixtures) |
| `sixteen-dump/` | canonical JSON dump of a project (C++, built by `tools/CMakeLists.txt`) |
