# Third-party components

The repository's own code is dual-licensed, AGPL-3.0-only (`LICENSE`) or commercial (`LICENSING.md`); the plug-in SDK
(`sdk/sp16-clap`) is MIT. So that the code can also be sold under the commercial licence, only dependencies under
permissive licences (MIT, BSD, zlib, BSL-1.0, Apache-2.0, OFL, …) may be linked or bundled; a copyleft one (GPL, AGPL,
statically linked LGPL) needs a commercial licence from its owner first. Add a row here in the same change.

| Component | Version / pin | Licence | Where | Used for |
|---|---|---|---|---|
| zlib | 1.3.2, the copy the stock firmware deflates with (so exports are byte-identical); library sources only (no `gz*`, `infback.c`, minizip); unchanged except include guards in `inflate.h` / `inftrees.h` | zlib licence (`third_party/zlib/LICENSE`) | `third_party/zlib` → linked | stock `.prj` container and step/section blobs (inflate on import, deflate byte-identical on export) |
| CLAP C headers | 1.2.9 (`include/clap/**`, unchanged; taken from the PR #16 vendoring) | MIT (`third_party/clap/LICENSE`) | `third_party/clap/include` (header-only) | the PLUGIN track's plug-in ABI (`src/plugin/clap`), the SDK example and the test fixtures |
| sp16plugins conformance report header | `conformance/include/sp16plugins/conformance.h` at sp16plugins `52f165b` (unchanged) | MIT (`third_party/sp16plugins/LICENSE`) | `third_party/sp16plugins/include` (header-only) | the host conformance test (`tests/unit/plugin/test_sp16plugins_conformance.cpp`) reads the conformance plug-in's report through it; tests only, not shipped. The plug-in itself is built outside the tree |
| Catch2 | v3.7.1, amalgamated (`catch_amalgamated.{hpp,cpp}`, `extras/Catch*.cmake`) | BSL-1.0 (`third_party/catch2/LICENSE.txt`) | `third_party/catch2` | unit tests (host only, not shipped) |
| DejaVu Sans (symbol subset) | 2.37 (SHA-256 `abdc775b21b1bc470d50c97e790d276f2054b7504e56e5bd3e64f48d68582322`; only the subset is in the repository) | Bitstream Vera + public-domain changes (`resources/fonts/DEJAVU-LICENSE.txt`) | `resources/fonts/DejaVuSans-Symbols.subset.ttf` | atlas fallback for the 11 UI symbols Inter lacks (✕ ⟲ ▸ ▾ ⌂ …) |
| Inter | 4.1, `Inter-4.1.zip` from github.com/rsms/inter/releases/tag/v4.1, SHA-256 `9883fdd4a49d4fb66bd8177ba6625ef9a64aa45899767dde3d36aa425756b11e` | SIL OFL 1.1, no Reserved Font Name (`resources/fonts/INTER-LICENSE.txt`) | `resources/fonts/Inter-{Light,Regular,Medium,SemiBold}.subset.ttf`, rasterised into the glyph atlas (`resources/atlas/`) | UI font in the token weights 300/400/500/600; subsets (Latin-1, Latin Extended-A, UI symbols; Light/Medium with tnum+ss01 frozen) made by `resources/fonts/subset.py` |
| JetBrains Mono | 2.304, `JetBrainsMono-2.304.zip` from github.com/JetBrains/JetBrainsMono/releases/tag/v2.304, SHA-256 `6f6376c6ed2960ea8a963cd7387ec9d76e3f629125bc33d1fdcd7eb7012f7bbf` | SIL OFL 1.1, no Reserved Font Name (`resources/fonts/JETBRAINSMONO-LICENSE.txt`) | `resources/fonts/JetBrainsMono-Regular.subset.ttf` | debug readouts (02-tokens.md font.family.mono) |
| fontTools | 4.55.0 (pip, developer tool only, not shipped) | MIT | — | `resources/fonts/subset.py` (font subsetting, run by hand) |
| Khronos EGL/GLES headers | Debian bookworm `libegl-dev`/`libgles-dev` (toolchain image), the desktop's packages | MIT / Apache-2.0 (Khronos) | toolchain sysroot, the developer's system | compiling the GLES2 renderer (`src/hal/Gles2.h`, the EGL surfaces); no Khronos code is linked, EGL/GLES are loaded at run time |
| Linux desktop system libraries (libasound, libX11, libXext, libXi; Wayland: libwayland-client, libwayland-egl, libxkbcommon; Mesa / libglvnd EGL + GLES2; JACK) | the desktop's packages (Ubuntu: `libasound2-dev`, `libx11-dev`, `libxext-dev`, `libxi-dev`, `libegl-dev`, `libgles-dev`; Wayland: `libwayland-dev`, `libxkbcommon-dev`, `wayland-protocols`) | LGPL-2.1 (alsa-lib, JACK's libjack) / MIT (X11, Wayland, xkbcommon, Mesa, libglvnd) | the developer's system | the `linux` platform: libasound, the X11 and Wayland libraries are linked; EGL/GLES and libjack are loaded at run time (no GL or JACK library is linked); not redistributed |
| Debian wheezy armel sysroot (eglibc 2.13, libasound, libX11, fontconfig, …) | archive.debian.org, built in `toolchain/Dockerfile` | LGPL / MIT / various (Debian) | toolchain image | cross-linking against the device's libraries; not redistributed |
| GCC 11.4 + binutils 2.40 | built in `toolchain/Dockerfile` | GPLv3 + GCC Runtime Library Exception | toolchain image | cross compiler; libstdc++/libgcc statically linked under the runtime exception |
| QEMU user mode (`qemu-arm`) | Debian bookworm `qemu-user` (toolchain image only) | GPLv2 | toolchain image | runs the armel unit tests and a boot in the armel check (`scripts/armel-check.sh`); a build tool, never linked or shipped |
| FreeType | 2.13.3 (build tool only: `tools/gen/gen_atlas.py`) | FreeType License (BSD-style) or GPLv2 | developer system / toolchain image | rasterising the glyph atlas at build time; not linked into the app |
| fdlibm `logf` / `log10f` / `powf` (float versions, as in glibc ≤ 2.27) | the public algorithm (Sun Microsystems 1993, float conversion by Ian Lance Taylor, Cygnus Support), ported in C++ from the research's MIT transliteration `tools/fx/fdlibm_powf.py` at `8901c97` | fdlibm notice (permissive: use, copy, modify, distribute with the notice kept), kept in the file | `src/dsp/kernels/filter_fdlibm.h` → linked | exact glide step counts of the Filter and 2-band EQ, and the EQ's parity-maths frequency law (FX-054) |
| Design tokens and mockups | Sixteen spec, `07-ui-design/tokens.json`, `mockups/*.svg` (pinned copies listed with their SHA-256 in `resources/design/SPEC_VERSION`) | AGPL-3.0-only or commercial, like this repository (the spec is the project's own design document) | `resources/design/` | theme generation, snapshot test |

Planned: Ableton Link (GPLv2+, or Ableton's proprietary licence; commercially licensed builds need the latter).

Time-stretch: no third-party library. The MASTER TEMPO backends are the project's own code
(`src/engine/voice/stretch/`: `pvoc` phase vocoder with its own FFT, `wsola` time-domain, `none` resample only).
Signalsmith Stretch (MIT) and Rubber Band (GPLv2+ or a commercial licence from its authors, R2 engine) stay candidates should the device bench and a
listening test reject the own backends; either would then be vendored at a pinned release and listed above.

Research inputs used only to generate test data, never shipped: the research repository's `docs/` (CC BY 4.0) and
`tools/fx/` Python models (MIT; `glibc_expf.py` LGPL-2.1-or-later; fdlibm notices). No firmware.
The cases under `tests/golden/` were generated from them (by v1's `tools/golden-gen/`, from a separate checkout at the
spec's pinned commit `8901c97`; not vendored, not linked). Each case lists the model files it ran with their licence and
SHA-256. Committed goldens are
generated signals run through those models; nothing firmware-derived is loaded (the table loaders are stubbed out).
