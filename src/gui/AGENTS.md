# `src/gui/` — 0% JUCE UI, Layout Grid & Vivante GC2000 Rules (`livesp16`)

## 1. Purpose & Architecture
`src/gui/` implements the pure C++20 (`0% JUCE`) `1280×768 lpx` canvas UI (`Shell`, `ContextBar`, `SceneView` Dual `4×4|4×4`, `TrackView`, Ableton-style `DeviceView`, `2-Level Mixer`, `KnobStrip`, `Popups`) and render backends (`GlesRenderer`, `SoftRasterizer`, `OffscreenRenderer`) running on **Core 0** (`Role::Ui`, `Role::Render`).

## 2. Module DAG (`tools/lint/check-deps.py`)
- **Allowed includes:** `base/*`, `viewmodel/*`, `params/*`, `hal/*`.
- **Strictly Forbidden includes:** `model/`, `engine/`, `fx/`, `dsp/`, `edit/`, `services/`, `domain/`, `surface/`, `app/`, `platform/*`.
- **Data Flow Boundary:** Read engine telemetry exclusively via `EngineFeeds` (`SeqLock<UiFeed>`, `EventQueue`) and viewmodel pointers (`ScreenHost::view`); mutate state solely via `UiCommand`.

## 3. Layout Grid, Frame Budget & Zero-Mock Contract
1. **4 lpx Grid (`Layout.h`):** Every rect MUST satisfy `onGrid()` (multiple of `4 lpx`), `insideTemplate()`, and touch target height `>= 44 lpx` (`ContextBar` `ctlH = 72`, `slotA`, `TEMPO·Q`, `POS`, `DEVICES (N)`, `SONG`, `UTILITY`).
2. **Zero Per-Frame Allocation:** After warm-up, `Shell::frame()` and widget `build()` MUST allocate zero heap memory (`FixedText<N>`, pre-reserved `DrawList`).
3. **2-Step Pad Flow & Pad Freedom (`ADR-TWL-04`):** `SceneView` handles `Pad Escena -> Pad Track -> TrackView`; inside `TrackView`, physical pads stay free for performance (`PADMODE MUTE` toggles `PadMuteView`). `HOME` opens the 2-level Mixer; `PATTERN + STEP 1..16` dispatches 3-scope switching.
4. **Zero Mocks (`ADR-011`):** Production UI NEVER uses `Math.random()`, dummy lists, or fake meters without real `EngineFeeds` transport.

## 4. Vivante GC2000 GPU, `/dev/fb1` & Safety Gates (`sp16_safety_preflight`)
1. **Preflight Mandatory:** Run `sp16_safety_preflight` before modifying renderer or hardware-facing C++ code.
2. **VBO Ring & Core 0 Budget:** `GlesRenderer` MUST stay within `kVboSlots = 3` (`<= 768 KiB <= 1 MiB` inside Vivante `SZ_16M` pool) with `4` branchless GLSL shaders and `Damage` skip. Combined `Role::Ui` + `Role::Render` load on **Core 0 MUST remain `<= 25%` @ `60 FPS`**.
3. **`/dev/fb1` Overlay:** High-FPS spectrum (`ParametricEQ` SPSC FFT) and animated overlays target `/dev/fb1` (`DISP3 FG` via `hal`/`Imx6Overlay` abstraction) without dirtying static `/dev/fb0` chrome.
4. **Hardware Invariants:** NEVER touch `/sys/class/backlight/backlight*` (`INV-MS-BL` Kernel `Oops`; `/dev/backlight` `156:0` is owned by `platform/imx6`). NEVER call `mlockall(MCL_FUTURE)` (`ERR-12` `galcore` deadlock). Target `armel softfp <= GLIBC_2.13`.

## 5. SoD & Clean-Room Hygiene (`INV-FW-03`)
- **SoD (`src/` vs `tests/`):** Production agents editing `src/gui/` MUST NOT edit `tests/`.
- Zero literal `dm-crypt` key filenames, zero private IPs, zero host paths, zero `TODO`/`FIXME`, pure LF (`\n`).
- **Verification:** `check-deps.py` (`0`), `lint-specifics.py` (`0`).
