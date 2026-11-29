# tests/snapshot/v1 — the screen references

Each `<name>.dl` is one screen's DrawList in the golden text format (`snapshot::writeDl`); the snapshot tests render it
and v2's frame with the same soft renderer and atlas and compare the pixels.

They were v1's own frames (captured from v1 e971b41), the acceptance of the port. Since the GUI moved
to larger, semibold text styles (tokens `font.style`, atlases from `tools/gen/gen_atlas.py`), the screens no longer match
v1 by design, and every file used by a test is v2's own frame (first line `# v2 …`). A test failure now means a frame
changed: check the `-v2.ppm` / `-diff.ppm` in the build's artifacts folder, and when the change is intended, replace
`<name>.dl` with the `<name>-v2.dl` written there (keeping the first line).
