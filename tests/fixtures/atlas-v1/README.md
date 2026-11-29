# tests/fixtures/atlas-v1 — v1's glyph atlases, for the renderer's pixel oracle

The atlases v1's builder wrote (its capture tool, against `feat/external-audio-interface` e971b41)
for v1's text styles, as `resources/atlas` carried them until the GUI moved to larger, semibold text styles
(`tools/gen/gen_atlas.py`). `tests/unit/gui/test_render_parity.cpp` draws its reference DrawList with these files, so the
soft backend (and NEON, `scripts/armel-check.sh`) is still checked against the hashes of v1's own renderer. The app never
loads them.
