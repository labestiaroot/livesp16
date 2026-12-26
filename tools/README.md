# tools/

Helpers the build, CI and the tests call. Shell entry points (unit build, armel check, smoke boots) live in `scripts/`;
run everything from the repository root.

| Folder | What |
| --- | --- |
| `lint/` | CI checks: `check-deps.py` (layer rules), `lint-specifics.py` (OS headers, OS macros, literal counts), `rt-lint.py` (real-time rules) |
| `gen/` | generators: `gen_theme.py` (theme header, run by the build), `gen_app_info.py` (app-info note, run by the build), `gen_atlas.py` (glyph atlases in `resources/atlas/`, run by hand) |
| `prj-dump/` | reference project reader / synthesiser (the interop tests' fixtures) |
| `sixteen-dump/` | canonical JSON dump of a project (C++, built by `tools/CMakeLists.txt`) |
| `demo/` | documentation demo: `synth-samples.py` (a techno kit synthesised from sines, noise and FM — no third-party audio), `make-demo-project.cpp` (target `sp16live-demo-project`: 6 named, coloured racks with patterns and device chains, saved as a data folder's resume project) |
| `media/` | documentation media: `capture-media.cpp` (target `sp16live-media-capture`: the app's GUI, engine, document and samples offscreen, driven by `*.capture` scripts of panel controls and taps, with `catalog.json` export and FX/popup/runtime modal verbs), `ui-sheets.cpp` (target `sp16live-ui-sheet`: renders 800×480 `icon-effects-sheet.ppm` and `icon-glyphs-sheet.ppm`), `all-screens-and-bars.capture` (100% 46/46 screens, 66/66 popups, 24/24 FX visuals), `build-ui-audit-sheets.py` (pure stdlib PNG encoder + 5×7 bitmap font with optional Pillow acceleration, `--catalog` gate, 11 contact sheets + `audit-manifest.json`), and `compose-media.py` (PNGs, `hero.gif`, banner, social preview, `logo.svg`, icon drafts; Pillow). Entry point: `scripts/capture-docs-media.sh` (`--audit-sheets` for the 11 UI audit sheets) |
