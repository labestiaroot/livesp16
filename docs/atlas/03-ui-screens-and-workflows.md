---
id: livesp16-atlas-03-ui-screens-workflows
title: "SP16:LIVE Atlas 03 — UI Screens, Rendering Backends, Widgets & E2E Workflows"
version: "0.0.1"
parent: "./INDEX.md"
status: active
date: "2026-12-22"
clean_room_policy: "INV-FW-03"
---

# 03 — UI Screens, Rendering Pipeline & E2E Workflows

> **Parent Atlas:** [`INDEX.md`](./INDEX.md) · **Previous:** [`02-audio-dsp-and-plugins.md`](./02-audio-dsp-and-plugins.md) · **Next:** [`04-hal-storage-network-and-formats.md`](./04-hal-storage-network-and-formats.md)

---

## 1. Rendering Architecture (`800×480` Physical / `1280×768` Logical Canvas, `0% JUCE`, `PR-D2` Rigid System)

All screens render through a declarative `DrawList` (`src/gui/render/DrawList.h`) authored on a `1280×768` logical pixel (`lpx`) coordinate space under strict **`4 lpx` grid alignment** (`static_assert(layout::onGrid)` in `src/gui/core/Layout.h`) and uniformly scaled (`gui::CanvasTransform::fit()`, `src/gui/render/Renderer.h`) onto the `800×480 RGB565` `CWX4352` LVDS0 LCD (`0.625` / `1.6×` ratio).

- **Pioneer Industrial Rigid Design System (`PR-D2` `D-18` / `D-19`, `#49` @ `0d32dc06`):**
  - **Dark-Only `TORAIZ PRO STUDIO` Palette (`D-19`):** Light theme removed from `resources/design/tokens.json`, `tools/gen/gen_theme.py`, `src/gui/theme/Theme.h`, and `SettingsList.cpp`. Zero-allocation POD `ThemeStyle` (`cornerRadius <= 2 lpx`, `outlineWidth = 1.5 lpx`, `focusOutlineWidth = 2 lpx`, `tabAccentHeight = 3 lpx`) is passed via `UiContext` alongside `tk::Palette`.
  - **Container `FolderTabs` (`D-18`, `src/gui/widgets/FolderTabs.h/.cpp`):** Active folder tab merges into the body panel below without a bottom divider and carries a `3 lpx` top accent cap; used across `Mixer`, `BUSES`, `DeviceView`, and `Render Audio`.
  - **Compact `208 lpx` Chrome & Auto-Collapse `KnobStrip` (`D-01` / `D-02`):** `StatusRow` (`0..32`, `h=32`), `ContextBar` (`32..112`, `h=80`, unified `[PROJECT/↩] [BPM] [BAR:BEAT:STEP] | [MIXER] [BUSES (N)] [XY FX] (interactive, PR-HF4) [SONG] [UTILITY]`), `Body` (`112..672`, `528 lpx` usable), and `KnobStrip` (`672..768`, `h=96` with `20 lpx` owner bar). When the active screen/modal has zero bound encoders and no `STEP` key is held, `Shell` collapses `KnobStrip` to `0 lpx`, expanding `Body` to `624 lpx` usable (`+144 lpx` vs legacy). Standard `Left Rail` width is **`160 lpx`** (`D-09`).
- **Navigation & Shell (`src/gui/core/`):** `gui::Navigator` (`Navigator.h`) enforces a cycle-free parent breadcrumb chain (`kMaxDepth = 8`, root = `"home"`, `64` remembered focus slots), while `gui::Shell` (`Shell.h/.cpp`) owns `StatusRow`, `ContextBar`, `KnobStrip`, floating `ScreenSpec::modal` frames, and the modal popup stack with zero per-frame allocations after warm-up (`APP_RT_CHECKS`). Since PR `#170`, `Shell` also owns a global `gui::touch::TouchOverlayState` layer (`setTouchOverlay()` / `clearTouchOverlay()` / `buildTouchOverlay()`, drawn above popups and `KnobStrip`, below caution chips and toasts) and **Sticky Pointer Capture** (`TouchOwner::Frame` / `Strip` / `Body`) so drags keep following the finger outside the originating widget until `kUp`.

| Renderer / Surface | Implementation (`src/gui/render/` + `src/platform/`) | Target & VRAM / CPU Profile |
| :--- | :--- | :--- |
| **`GlesRenderer` (`gles2`)** | `src/gui/render/GlesRenderer.cpp` + `Imx6Display::createGles2()` (`src/platform/imx6/display/Imx6Display.cpp`) + `EglSurface` (`src/platform/shared/linux/display/EglSurface.cpp`) | **Primary i.MX6Q hardware backend (`render=gles2` default when `analogLoop == true`, `Bootstrap.cpp:329-330`).** Dynamically loads `libGAL-fb.so -> libEGL-fb.so -> libGLESv2-fb.so.2.0.0` via `base::os::DynLib::open()` (`0` X11/GL `DT_NEEDED`). Pre-allocates a **3-slot VBO ring** (`kVboSlots = 3`, `kInitialVboBytes = 64 KiB`, `kMaxVboBytesPerSlot = 256 KiB` -> **`768 KiB <= 1 MiB`** inside Vivante `GC2000` `SZ_16M` `16 MiB` pool; `<= 9.64 MiB` total budget) using `GL_STREAM_DRAW`, `" vbo=3"`/`" vbo=off"` in `describe()`, `deleteBuffers` in `~GlesRenderer()`, and dual fallback to client-side vertex arrays. Under **`D1.9`**, `Imx6Display::negotiateFbPages()` and `restore()` enforce zero `FBIOPUT_VSCREENINFO` virtual-height resizing, preserving boot-time `Xfbdev :0` DMA `smem_start` for clean `SHIFT+STOP → bootmenu → EP085_Main_R` display handoff (sets `FB_MULTI_BUFFER="1"` when single-buffered so Vivante `libEGL-fb` never triggers virtual resizing). `Imx6Display::restore()` (`RED-02`) clears `/dev/fb0`, runs `FBIOPAN_DISPLAY(0, 0)`, and waits for `FBIO_WAITFORVSYNC`. |
| **`SoftRasterizer` (`soft`)** | `src/gui/render/SoftRasterizer.cpp` + `Damage.h` + `GlyphAtlas` (`resources/atlas/*.bin`) + `FbSoftSurface` / `X11Window` / `WaylandWindow` | Default Linux desktop CPU renderer (`render=soft`) and automatic fallback when GLES2 cannot initialize (`Loop::Loop()`). Uses dirty-rect `Damage` tracking (`presentRects`) and pre-baked glyph atlases (`0.625` & `1.0`). |
| **`OffscreenRenderer`** | `src/gui/render/OffscreenRenderer.cpp` + `makeMemoryPresenter()` (`Renderer.h`) | Headless `APP_PLATFORM=headless` renderer for automated snapshot tests (`screenshot=<file>.ppm`) and CI `smoke-boot.sh`. |

---

## 2. Complete Screen Inventory (`61` Records / `53` Unique IDs + `utility` Hub)

> **Source Parity (`src/gui/screens/`):** `53` screen records across **`45` unique screen IDs** in `dist/livesp16-atlas/index/livesp16-ui-and-params-map.json` (plus the `utility` modal hub root `SettingsHub` registered in `SettingsBodyCore.cpp:270`, giving `46` total navigable UI screens; the `8` `utility.*` category descriptors in `src/gui/screens/utility/Categories.h` are registered alongside `SettingsBodyCore.cpp:270-287`), **`42` registered popups** (excl. `scene.bpmPrompt`), and **`95` catalogued parameters** (`src/params/catalogue.def`); includes the `device.fx` screen and `CommandIds.h` SSOT; split Home/Motion/Project/DeviceMatrix/Effect/Utility/Frame/Shell files; `tools/lint/lint-mvvm.py` enforces MVVM.

### 2.1 Root, Performance, Buses & Mixer Screens (`14` Records / `13` Screens + `mixer.busFx` Lazy)

| Screen ID | Title | Parent | Body Template | Body Component | Source File |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `home` | `HOME` | *(root)* | `Full` | `TrackTile` | `src/gui/screens/home/HomeScreen.cpp:142` |
| `track.menu` | `TRACK MENU` | `home` | `Full` | `TrackPanel` | `src/gui/screens/trackmenu/TrackMenuCore.cpp:374` |
| `trackSetting` | `TRACK SETTING` | `home` | `ContentMeter` | `TrackTile` | `src/gui/screens/tracksetting/TrackSettingScreen.cpp:20` |
| `mixer` | `MIXER` | `home` | `Full` | `ChannelStrip` | `src/gui/screens/mixer/MixerScreen.cpp:717` |
| `device.matrix` | `BUSES` | `home` | `Full` | `DeviceMatrix` | `src/gui/screens/effects/DeviceMatrixScreen.cpp:167` |
| `device.fx` | `DEVICE CHAIN FX` | `home` | `Full` | `EffectPanel` | `src/gui/screens/effects/EffectScreensRegistration.cpp:65` |
| `xyfx` | `XY FX` | `home` | `Full` | `XyFx` | `src/gui/screens/xyfx/XyFxScreen.cpp:720` |
| `mixer.afs` | `ANALOG FILTER` | `mixer` | `Full` | `AfsProcessorPage` | `src/gui/screens/mixer/AfsProcessorScreen.cpp:152` |
| `sceneManager` | `SCENE MANAGER` | `home` | `RailContent` | `SceneManager` | `src/gui/screens/scenemanager/SceneManagerScreen.cpp:393` |
| `arranger` | `ARRANGER` | `home` | `RailContentMeter` | `DataTable` | `src/gui/screens/arranger/ArrangerScreen.cpp:678` |
| `project` | `PROJECT` | `home` | `Full` | `ProjectList` | `src/gui/screens/project/ProjectScreen.cpp:143` |
| `project.renderAudio` | `RENDER AUDIO` | `project` | `Grid` | `RenderAudio` | `src/gui/screens/render/RenderScreen.cpp:631` |

### 2.2 Project Sub-Pages & Track Context Screens (`20` Screens)

| Screen ID | Title | Parent | Body Template | Body Component | Source File |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `project.open` | `OPEN PROJECT` | `project` | `Full` | `ProjectTable` | `src/gui/screens/project/ProjectScreen.cpp:152` |
| `project.delete` | `DELETE PROJECT` | `project` | `Full` | `ProjectTable` | `src/gui/screens/project/ProjectScreen.cpp:161` |
| `project.importScene` | `IMPORT SCENE` | `project` | `Full` | `ProjectTable` | `src/gui/screens/project/ProjectScreen.cpp:170` |
| `track.playback` | `PLAYBACK` | `track.menu` | `RailContent` | `WaveformEditor` | `src/gui/screens/playback/PlaybackScreen.cpp:367` |
| `track.playback.setSlice` | `SET SLICE` | `track.playback` | `RailContent` | `SliceEditor` | `src/gui/screens/setslice/SetSliceScreen.cpp:447` |
| `track.playback.setScale` | `SET SCALE` | `track.playback` | `RailContent` | `ScaleMap` | `src/gui/screens/setscale/SetScaleScreen.cpp:146` |
| `track.setScaleMidi` | `SET SCALE` | `track.menu` | `RailContent` | `ScaleMap` | `src/gui/screens/setscale/SetScaleScreen.cpp:155` |
| `track.ampEnvelope` | `AMP ENVELOPE` | `track.menu` | `RailContent` | `EnvelopeEditor` | `src/gui/screens/ampenvelope/AmpEnvelopeScreen.cpp:313` |
| `track.lfo` | `LFO` | `track.menu` | `RailContent` | `LfoGraph` | `src/gui/screens/lfo/LfoScreen.cpp:327` |

| `track.plugin` | `PLUGIN` | `track.menu` | `Full` | `PluginPage` | `src/gui/screens/plugin/PluginPageScreen.cpp:379` |
| `track.browse` | `BROWSE` | `track.menu` | `RailContent` | `ListTable` | `src/gui/screens/browse/BrowseScreen.cpp:511` |
| `track.sequence` | `SEQUENCE` | `track.menu` | `Grid` | `StepGrid` | `src/gui/screens/sequence/SequenceScreen.cpp:512` |
| `track.motion` | `MOTION` | `track.menu` | `Full` | `MotionEditor` | `src/gui/screens/motion/MotionScreen.cpp:179` |
| `track.note` | `MIDI NOTE` | `track.menu` | `Full` | `PianoKeyboard` | `src/gui/screens/miditrack/MidiTrackScreen.cpp:281` |
| `track.cc1` | `MIDI CC1` | `track.menu` | `Full` | `CcCards` | `src/gui/screens/miditrack/MidiTrackScreen.cpp:289` |
| `track.cc2` | `MIDI CC2` | `track.menu` | `Full` | `CcCards` | `src/gui/screens/miditrack/MidiTrackScreen.cpp:298` |
| `sampling.edit` | `SAMPLING/EDIT` | `track.menu` | `RailMeterContent` | `SamplingEditor` | `src/gui/screens/sampling/SamplingEditScreen.cpp:701` |
| `sampling.live` | `LIVE SAMPLING` | `track.menu` | `RailMeterContent` | `RingView` | `src/gui/screens/sampling/LiveSamplingScreen.cpp:443` |

### 2.3 `UTILITY` Categories & Sub-Pages (`19` Unique IDs / `27` Corpus Records + `utility` Hub)

| Screen ID | Title | Parent | Body Template | Body Component | Source File |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `utility.playback` | `PLAYBACK` *(2 entries)* | `utility` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsBodyCore.cpp:270,280` |
| `utility.sync` | `SYNC` *(2 entries)* | `utility` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsBodyCore.cpp:270,280` |
| `utility.midi` | `MIDI` *(2 entries)* | `utility` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsBodyCore.cpp:270,280` |
| `utility.pads` | `PADS` *(2 entries)* | `utility` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsBodyCore.cpp:270,280` |
| `utility.audio` | `AUDIO` *(2 entries)* | `utility` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsBodyCore.cpp:270,280` |
| `utility.display` | `DISPLAY` *(2 entries)* | `utility` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsBodyCore.cpp:270,280` |
| `utility.system` | `SYSTEM` *(2 entries)* | `utility` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsBodyCore.cpp:270,280` |
| `utility.info` | `INFO` *(2 entries)* | `utility` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsBodyCore.cpp:270,280` |
| `utility.channelMapIn` | `CHANNEL MAPPING (MIDI IN)` | `utility.midi` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsBodyCore.cpp:281` |
| `utility.channelMapOut` | `CHANNEL MAPPING (MIDI OUT)` | `utility.midi` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsBodyCore.cpp:282` |
| `utility.midiPorts` | `MIDI PORTS` | `utility.midi` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsBodyCore.cpp:283` |
| `utility.controllers` | `CONTROLLERS` | `utility.midi` | `Full` | `ControllersPage` | `src/gui/screens/controllers/ControllerPages.cpp:484` |
| `utility.library` | `LIBRARY LOCATIONS` | `utility.system` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsBodyCore.cpp:287` |
| `utility.keyboardMap` | `KEYBOARD MAP` | `utility.system` | `Full` | `KeyboardMapPage` | `src/gui/screens/controllers/ControllerPages.cpp:492` |
| `utility.touchCalibration` | `TOUCH PANEL CALIBRATION` | `utility.display` | `Full` | `TouchCalibration` | `src/gui/screens/touchcal/TouchCalibrationScreen.cpp:108` |
| `utility.touchStrip.user1` | `TOUCH STRIP SETTING (USER1)` | `utility.pads` | `RailContent` | `TouchStripSetting` | `src/gui/screens/touchstrip/TouchStripScreen.cpp:430` |
| `utility.touchStrip.user2` | `TOUCH STRIP SETTING (USER2)` | `utility.pads` | `RailContent` | `TouchStripSetting` | `src/gui/screens/touchstrip/TouchStripScreen.cpp:438` |

*(Plus `utility` hub root `SettingsHub` registered at `SettingsBodyCore.cpp:270`, `parent: "home"`, `modal: true`.)*

### LFO Auto-Discover & Two-Layer Modulation (`#169`)

- **LFO 4-Target Matrix:** Up to 4 simultaneous modulation targets per track with independent bipolar depth (-100%..+100%) and `SendAmountB` modulation. 2-panel `LfoScreen` redesign with draggable bipolar depth bars and `+MAP` Touch-to-Learn. Backward-compatible CBOR migration of legacy destination/depth into target 0.
- **XY FX Rack Routing:** Target MASTER or RACK 01..16 (`XyFxState::targetRack` tag 19, `XyField::TargetRack`, respecting BOMB #1 muted-rack authority) with interactive `TARGET` pill in `XyFxScreen`, plus P1 fix removing redundant `Structure::Project` bridge flood in `XyFxCommand`.
- **Touch Strip USER1/USER2 Two-Layer:** TRACK | RACK | SEND layer selectors exposing Rack (`rack.volume/pan/send/sendB/fx1..3`) and Send (`project.send*Volume, sendA/B.fx1..2`) targets in Ribbon, MotionPlayer, TouchStripScreen, and MotionScreen (preserving `sizeof(EngineMsg) <= 32`).
- **CLAP/SendB Modulation:** `StripPlugMod` handles 3-slot FX/CLAP parameter modulation, hiding empty slots and showing real CLAP parameter names.
- **LFO Auto-Discover (`#178`):** Adds `env.decay` / `env.sustain` under `AMP ENV` (6-slot amp-envelope modulation, `kParamCount = 197`) alongside `#175` `seq.stepProb` / `seq.stepMute`.

### PR-B4A Unified TouchGesture, TOUCH PICKUP & Universal TouchScroll (`#170`)

- **Zero-Alloc `gui::touch` Module (`src/gui/core/TouchGesture.h/.cpp`):** Canonical `0`-heap-allocation gesture primitives (`kDragThresholdLpx = 10`, `kScrollThresholdLpx = 12`, `kMinHitTargetLpx = 48`, `kTooltipOffsetYLpx = 44`) — `TouchPickup1D`, `TouchPickup2D`, `TouchScroll`, `TouchReorder`, `TouchOverlayState` (fixed `char[32]` label/value buffers), and `buildTouchOverlay()` (floating numeric tooltip, crosshair, Catch ghost clamped to the `1280×768 lpx` canvas). `Shell::handleTouch()` rejects NaN/Inf coordinates and clamps to canvas bounds; `ScreenHost.h` exposes `setTouchOverlay()` / `clearTouchOverlay()`; `ShellRender.cpp` draws the global overlay above popups/strip. `GesturePhase` is `Idle | Armed | Catching | Dragging | DirectSet`.
- **TOUCH PICKUP Preference (`UTILITY -> PADS / TOUCH`):** Persisted machine preference `SettingId::TouchPickupMode` (`touch.pickupMode`, label `TOUCH PICKUP`, enum `RELATIVE` default `0` | `CATCH` `1`, clamped `[0, 1]`, resolved via `SettingsValues::getTouchPickupMode()` / `Shell::touchPickupMode()`). **Tap selects only** (never jumps the value); **Drag** adjusts relative to the pickup origin (`RELATIVE`) or waits for the finger to cross the current value before taking over (`CATCH`); **`SHIFT + Tap/Drag`** is **Direct Set**. `MixerScreen` eliminates `ZERO-JUMP ON kDown` and double-tap volume reset; the same contract is migrated to `AmpEnvelope`, `XyFx` (HOLD/LATCH safe pickup), `Motion`, `LFO` (2D wave + 4 bipolar bars with double-tap safe reset to `0%`), `SetSlice`/`Playback`/`SamplingEdit` markers + overview pan, `Sequence` micro-timing lane + `BAR` tap, MIDI CC1/CC2 faders + `PianoKeyboard` glissando/octave bar, and `Utility` 1-tap boolean toggle / horizontal drag.
- **Universal `TouchScroll` (`13` Lists, Tables & Popups):** Vertical swipe `|dy| > 12 lpx` cancels item activation on `kUp` and drives row offset/selection; a clean tap (`|dy| <= 12 lpx`) preserves activation. `SHIFT + Swipe` scales scroll by `4x`; `TouchReorder` applies the same `12 lpx` threshold to horizontal slot reorder. Covers `Browse`, `Arranger`, `Controllers`, `DeviceMatrix`, `TouchStrip`, `Project`, `SettingsBody`, `CopyTarget`, `SourcePopup`, `GridPopup`, `ListPopup`, `PresetBrowser`, and `SettingPopup`.
- **Clickable `StatusRow` & `Toast`:** `StatusRow::hitBreadcrumb()` / `hitDsp()` turn visible ancestor breadcrumb segments into parent-screen navigation (`HOME` root calls `Shell::home()`) and the `DSP%` badge into an `utility.info` shortcut. `Toast::handle()` is tap-to-dismiss (with optional `onClick`); `Toast::tick()` receives dynamic `[breadcrumbEndX, rightIndicatorsLeftX]` bounds from `ShellRender.cpp` and sizes the `rt-toast-long` pill to the available slot with codepoint-safe ellipsis truncation, avoiding IEEE-754 spurious truncation.

### PR-B4D Before/After Visual Regression & Executable Toast/Workflow E2E (`#173`)

- **`tools/media/build-before-after-sheets.py` (pure stdlib, `0` third-party packages):** Builds side-by-side Before/After visual regression sheets from two PNG capture sets (`<dir>/screens` or a direct PNG directory). Every shot is classified deterministically as `modified` / `added` / `purged` / `unchanged` via SHA-256 equality plus per-pixel comparison (`changed_pixels`, `changed_pct`), native `800x480` panels are blitted `1:1` into paginated sheets (`--rows-per-sheet`, default `4`; configurable `--before-label` / `--after-label`), and `before-after-manifest.json` records per-shot hashes/status plus sheet membership.
- **Bloque 4 Visual Audit & Before/After Baseline:** Complete capture of `46/46` screens, `44/44` popups and `24/24` FX visuals (`155` shots, `11` sheets), plus `42` Before/After regression sheets against the immutable PR `#165` baseline: `145` modified (including all `24/24` FX visuals), `4` added RACK shots, `16` purged legacy shots and `8` unchanged.
- **Executable Toast & User-Workflow E2E (`tests/integration/`):** `test_b4d_toasts_exhaustive.cpp` drives all `13/13` Toast families (`203` assertions) through real `Shell`/`Toast`, `UiRouter` area handlers, `SurfaceHost`, `bootstrapUi` and concrete screen bodies; `test_b4d_user_workflow_matrix.cpp` executes the full matrix `18/18` `WF-D2-01..18` + `22/22` `WF-MR-01..22` = `40/40` workflows (`2267` assertions) against host-safe app/domain/engine/plugin/services APIs. `tests/ci/test_build_before_after_sheets.py` adds `24` pure-stdlib tests for the sheet builder. Certified `3293/3293` CTest PASS and `428/428` `tests/ci` PASS.

### Hardware Surface Status, Universal Pad Mute View & Encoder Reset (`#174`)

- **`HardwareSurfaceState` (`surface.state`, `src/viewmodel/FeedsView.h`):** Lock-free `16 B` POD published every frame before GUI render (`padMode`, `heldPadMode`, `modeHoldActive`, `modeHoldProgress`, `stripMode`, `stripTouched`, `stripPosition`, `padsCaptured`, `globalRackPads`), consumed by `StatusRow` and compared field-by-field in `Shell::dirty()` (G1, G9, G12, G15, G16).
- **`StatusRow` PAD/STRIP Badges & `Toast` Width:** Compact `PAD` badge (`PLAY` / `TRK` / `MUTE` / `SLICE` / `SCALE`, `CAP` when the screen captures pads, `R·…` in Global Rack view) with hold-progress bar, and `STRIP` badge (`PIT` / `RPT` / `U1` / `U2` / `SCR`) with live position tick while touched; `Toast::tick()` fits `rt-toast-long` to the remaining slot so it never overlaps the badges.
- **Universal `padMuteView` (G2):** `MUTE`/`SOLO` + tap now toggles mutes/solos on `Mixer`, `DeviceMatrix` (`TRACKS` and `RACKS 1-16`, with `M`/`S` row badges), `Sequence`, `SamplingEdit`, and `LiveSampling` (not only `Home`), with an accent/warn frame and immediate redraw.
- **Two-Layer Pad/LED Coherence (G3, G4, G6, G7, G8, G10, G11, G13):** `surface::isGlobalRackView()` also recognizes the Mixer Global Racks layer and Device Matrix Rack/Outputs tabs (G3, G6); `InputRouter` re-applies the Global Rack PLAY override (G4); muted/silenced pads suppress `Flash` (G11, G13); `SamplingEdit` `kCapturePads` lights the selected track/slices and clears misleading `SLICE`/`SCALE`/`MUTE` LEDs (G7, G8); `TRACK` `silentSelect` restores the previous mode on release (G10).
- **Sequence Timing (G5, G14):** `SequenceScreen` `stepHeld`/`stepHeldMask` no longer lag one frame, and `playStep` shares `app::heardPatternStep()` on `heardPpq` with `UiSync`/surface lamps; `StepGrid` draws the multi-step `heldMask` halo/bar.
- **Encoder Reset & Highlight (G17, G18):** Uniform `SHIFT + Encoder Push` reset to `ColumnSpec.defaultValue` on screens, modals, and multi-step P-locks with toast confirmation; `Encoder 1..6` active-column highlight reinforced.

### PR-B6B Polymeter StepKeys UI, Multi-Step P-Lock, Two-Layer Mute Latch, Global Undo/Redo & Movable Slice 1 START (`#176`)

- **`StepKeys::KeyMode::TrackLength` (`src/surface/StepKeys.cpp`):** `SHIFT + PATTERN` cycles `Off -> Length -> TrackLength -> Off`; single-tap `1..k` sets the track loop as `[0, absStep+1]`, hold step A + press step B sets the `[min, max]` window across bars and Racks via `Performer::setTrackLoop`; `BAR 1–4` selects the shown bar; `LampRules::trackLengthLamps` (`src/surface/LampRules.cpp`) draws white endpoints, track-colour interior and out-of-loop dimming, with per-track playhead in the UI.
- **`InputRouter` Global Undo/Redo SSOT (`src/surface/InputRouter.cpp`):** `SHIFT + BACK` triggers global Undo with toast (`Undo: <label>` / `Undo` / `Nothing to undo`); `SHIFT + HOME` short-tap `< 600 ms` triggers global Redo with toast (`Redo: <label>` / `Redo` / `Nothing to redo`); holding `SHIFT + HOME >= 600 ms` (`kShiftHomeUtilityHoldMs = 600.0`) opens `UTILITY` instead. `Performer::undo()` / `redo()` guard open live-take groups; history replays full 16×16 cross-rack engine resync.
- **Multi-Step P-Lock (`KnobStrip`, `ShellStrip`, `ModelParamSource`):** While multiple steps are held, `KnobStrip` (`src/gui/widgets/KnobStrip.cpp`) shows `STEPS xN` (from `model_.stepHeldCount`); `Shell::resolveStrip` / `turnEncoder` routes held-step writes through `ParamSource::setLockMulti`, opening one atomic `MULTI-STEP LOCK` undo group (and the same group for `SHIFT + Encoder Push` reset).
- **Two-Layer 16×16 Mute Latch (`PadModes`, `LampModel`, `MixerScreen`, `Performer`, `ScenePatternSwitcher`):** `SHIFT + MUTE` toggles `armMuteMode_`; `SHIFT + MUTE + pad` (or the `MixerScreen` `[ARM MUTE]` / `ARM MUTE (N)` pill) arms Racks/Tracks in `armedRackMuteMask_` (BOMB #1 authority) and `armedTrackMuteMask_[16]`; `LampModel` blinks armed pads `BlinkSlow`, switching to `BlinkFast` in the last 4 steps before the boundary; `ScenePatternSwitcher` commits armed mutes on the quantized wrap boundary, and `Performer::applyCommittedMuteLatch` writes all committed mutes as one atomic `MUTE LATCH` undo group while clearing the armed mask.
- **`SequenceScreen` `SHIFT` Layer & `RAND SLICES` (`src/gui/screens/sequence/SequenceShiftStrip.h`, `SequenceScreen.cpp`, `StepGrid.cpp`):** Holding `SHIFT` binds the `SEQ SHIFT` strip (`K1 OFFSET | K2 CONDITION | K3 PROBABILITY | K4 RESET | K5 RATE | K6 LENGTH`) to the held steps or whole track (`seq.offset`, `seq.stepCond`, `seq.stepProb`, `seq.phaseReset`, `seq.trackRate`, `seq.trackLoopLen`); `StepGrid` dims out-of-loop steps and draws condition/probability badges while `SHIFT` is held; bottom `RAND SLICES` runs `seq.randomizeSlices` (`Performer::randomizeSlices`, deterministic splitmix32 over active triggers, one atomic undo group).
- **Movable Slice 1 START (`SetSliceScreen`, `SliceEdits`):** In `SET SLICE`, Slice 1 `START` (`slice.start` / `grids[0]`) is unlocked for Knob 3 edit and touch drag (`slice.move` / `slice.moveFine`); `domain::slice::slicePoints()` (`src/domain/SliceEdits.cpp`) preserves the moved start across `GRID SLICE` count changes and `AUTO SLICE` instead of snapping back to the nominal grid.

### PR-B6C Lock End Modes, SELECT FX 3-Tab `FxSelectPopup` & Mixer SEND HINT (`#177`)

- **Step-held tap Lock Mode cycling (`ShellStrip`, `ParamSource::cycleLockMode`, `ParamColumn`):** While holding step(s), tapping a locked `KnobStrip` column cycles the end mode through `ParamSource::cycleLockMode`: `STEP -> LATCH` on Mixer parameters and `STEP -> LATCH -> RING` on Track Insert FX `1..3` (`allowRing` only there, via `isInsertFxLockKey`). The write is `1` atomic `LOCK MODE` undo group (via `Performer::cycleLockMode` over the held-step mask, including multi-step holds from PR-B6B), `ParamColumn` shows a `LATCH` / `RING` sub-readout badge on the locked column, and a brief toast confirms (`Lock mode: LATCH` / `Lock mode: RING` / `Lock mode: STEP`).
- **Backing engine contract (Atlas `02` §3.10):** `model::LockChange::Ring = 3` (`ModelCodec` validation `0..3`) holds FX tail parameters in `FxSlotBank` sparse Track chains (`0..127 x 3` units) until stereo output decays `<= -90 dBFS` for `128` frames without interrupting tails across Rack switches; `STEP` revert glides `485` frames (~`11 ms`) in `PlaybackParams` and `FxSlotBank`; `LATCH` holds until the next lock on that parameter.
- **`SELECT FX` 3-tab `FxSelectPopup` (`fx.select`, `src/gui/popups/FxSelect.cpp`):** The grid popup presents `3` tactile group tabs — `STOCK` / `STUDIO` / `PLUGIN` — driven by `fx::EffectGroup` classification (`effectGroupOf`) across all `5` scopes (Track, Rack, Send A, Send B, Master; device scopes `device.matrix` / `device.fx`, legacy `FxSlot` fallback otherwise), five cells per row / three rows per page, original list indices preserved for `fx.select` / `device.select`. The currently loaded effect's group is auto-selected on open; the always-visible `[OFF / NONE]` unload button is reachable by touch and by rotary (focus index `0`, `totalNav = 1 + filtered`), `SHIFT` + turn / Tab switches group tabs, one tap or turn + push selects and closes, BACK cancels.
- **Mixer `SEND HINT` caution toast (`MixerScreen`, `maybeShowSendHint`):** Raising Track Send A/B or Rack Send A/B evaluates inaudible-send reasons from `MixerView` state in strict priority — (1) Rack muted (BOMB #1, `Send muted: Rack Rxx is muted`), (2) Send Return `0` (`Send X return is 0`), (3) Empty Send FX chain (`No FX loaded on Send X`), (4) Post-fader with Channel Vol `0` (`Send X is Post-fader (Vol is 0)`; Rack layer reads `rackVolZero`, Track layer `trackVolZero`). The caution toast (`glyph::Kind::Caution`, `durationMs = 3000`) is throttled by `SendHintState` keyed on `(bus, reason, rack)` to max `1x` per screen open / reason change, and resets when the send value returns to `0`.

### PR-B6E ADSR Touchscreen UI (`#178`)

- **`EnvelopeEditor` / `AmpEnvelopeScreen` (`track.ampEnvelope`):** `4` interactive touch handles (`A` / `D` / `S` / `R`) with `44x44 lpx` non-overlapping touch targets on the `4-lpx` grid, obeying the `0`-heap-alloc `gui::touch` zero-jump `TOUCH PICKUP` contract (see PR-B4A above).
- **`6`-encoder strip & rail:** `{"env.attack", "env.decay", "env.sustain", "env.release", "env.velocity", "track.triggerMode"}` (`ATTACK | DECAY | SUSTAIN | RELEASE | VELOCITY | TRIGGER`), with **`HOLD`** preserved in the `env.setting` `SETTING` popup and `SYNC` on the rail.
- **`16x16` multi-rack refit & context badge:** `AmpEnvelopeBody::fitScene_` / `fitTrack_` re-fit the envelope window immediately when the active Rack or Track changes (animated auto-zoom via `ui.envAutoZoom` otherwise), while the header draws the `R%02d T%02d` context badge. Backing model/engine contract in Atlas `02` §3.11 and `.prj` degradation in Atlas `04` §2.

### PR-B7A 16×16 UI Parity, Ducker SOURCE & R%02d Context (`#179`)

- **Ducker all-scope SOURCE & SC identity:** Ducker `SOURCE` popup registered across all `24` slot prefixes with `R%02d T%02d` labels; `DuckEnvelope` visual keyed to universal Sidechain identity (`SC Rxx>Tyy` / `Rxx` / `SND A|B` / `MST`); Ducker enabled on all `5` scopes (Track Insert, Rack Bus, Send A, Send B, Master) with exclusive external Sidechain triggering.
- **Popup catalog:** `66` registered popup entries (`tests/snapshot/test_popup_catalog.cpp`).
- **R%02d context badges:** explicit `R%02d` context added to LFO, Mixer SND PRE/POST, XY FX TRACKS, Sequence MUTE/SOLO, MIDI BY TRACK, and FxSelect subtitles; `MotionScreen`/`LfoScreen` refreshes keyed by `(rack, track)`.
- **ShellPopups modal tap fix:** `dragStartX_`/`stripDragged_` reset on modal strip touch-down.
- **Engine-side parity (Atlas `02` §3.12):** per-rack `LfoStage`, `FxSlotBank` masks, `SidechainGraph trackWaves[16]`, `MidiStage::lastScene_[16]`, `EngineSync::syncGlobalFx`.
- **PR-B7A-R2 (`#180`):** `ModelParamSource` per-rack `PatternResolver`, `midi.noteOn`/`midi.noteOff` -> `EngineBridge::postNote`, `EffectPanel` `StripOwner::stripScope()` + `ShellStrip::activeStripScope()` (`R%02d T%02d.%d` caption), single-owner SSOT for `deviceMatrixRack`/`previewRack`/`mixerLayer`, purge of dead `UiState::deviceReturnScreen` and `ContextBar::{Quantize, PatternScope}`, `R%02d T%02d` titles on `SourcePopup`/`TrackPopups`, and `FxSelect::shownSlot()` context fix.
- **PR-B7A-R3 (`#181`):** single unconditional SSOT owner for `devices.open` in `EffectsDevice` (duplicate removed from `FrameSceneManager`), plus `model::normalizeMidiPortSettings()` and `model::normalizeLfo()` wired into `ModelCodec`.
- **PR-B7B (`#182`):** live `p.mod` modulation ticks driven by `viewmodel::FocusedModSnapshot` across `ParamColumn`, `ShellStrip` (Track/Rack/FX), `MixerScreen`/`ChannelStrip` (Layer 1 Racks & Layer 2 Tracks), and `EffectPanelPaint`; persisted `display.waveformStyle` (`TWO TONE` peak 45% + real O(1) RMS core 100% default vs `STANDARD`) in `WaveformEditor` and `RingView`; persisted `display.scrollNames` (`ON`/`OFF`) with deterministic zero-alloc `gui::marquee` (`800 ms` hold, `32 lpx/s`, `reduceMotion`-aware) + `DrawList::pushClip`/`popClip` in `HomeScreen`, `TrackMenu`, and `ParamColumn`; published musician-facing `docs/USER-MANUAL.md` with `24` embedded `800x480` screenshots (`docs/manual/images/`).

### 2.4 `PR-D2` (`#49`) Screen & Modal Architecture Overhaul

- **`SceneView` (`home`, Asymmetric Dual `4×4`):** Splits body into `RACKS` (`~44%`) and `TRACKS` (`~56%`) with zero blue `PAD FOCUS` banner, zero `"HOLD PAD"` hint, zero central `EDIT` rail, and zero bottom `1×16` strip (edit tools `COPY/PASTE/DUP/DEL/UNDO/REDO` appear in the transient `SHIFT` overlay). Active matrix carries a `2 lpx` rigid accent frame; inactive matrix dims via `theme::faded()`.
- **`MixerScreen` (`mixer`, `FolderTabs` + Over-VU Faders):** Container `FolderTabs` `[RACKS | TRACKS]` + `[FX MODE | AFS | BUS FX]`; zero `Left Rail` and zero touch `MUTE`/`SOLO` buttons (passive `M`/`S` badges). `16` channel strips (`68 lpx` pitch) + `12 lpx` divider + `3` widened (`48 lpx`) bus returns (`SND A`, `SND B`, `MST`) feature **`markerOver = true` direct-over-VU draggable faders**, `Peak dB` hold (`UiFeed::rackPeakHold`/`trackPeakHold`), frame-only `2 lpx` accent selection, and pure square bus footers (`SND A` / `SND B` / `MST`, zero FX chips). **PR-B3B (ADR-TWL-09):** Sends expose Pre/Post selection in Mixer — Track (`send.preFader` / `send.preFaderB`) and RackBus (`rack.sendAPreFader` / `rack.sendBPreFader`); pre-fader is post-FX/pre-fader and still gated by Rack Mute, post-fader is default.
- **New `DeviceMatrixScreen` (`device.matrix` `BUSES`) & `DeviceView` (`device.fx`):**
  - `BUSES` unifies project FX and outputs under `4` container `FolderTabs`: `[TRACKS]` (`16x6` vertical touch scroll, zero `T1-8`/`T9-16`), `[RACKS 1-16]` (`16x4` zero-scroll matrix), `[GLOBAL BUSES]` (`SEND A`, `SEND B`, `MASTER`, `Prophet-6 AFS` card), and `[OUTPUTS]` (4-col analog `RACKS | TRACKS | BUSES` routing matrix for `MST` / `OUT 3-4/5-6/7-8` / Send A/B output assignment via `project.sendAOutput` / `project.sendBOutput`, hiding dead USB columns on Linux 3.0.101; USB UAC2 6.12 remains DEV STAGE), with zero dev/debug subtitles and deterministic `EffectsPart::useDeviceTarget()` round-trips with `fx.select` and `device.fx`. Per-slot `SC` active badges surface assigned sidechain routing and the header exposes a `CHAINS X/128` budget readout.
  - `DeviceView` (`device.fx`) removes the `6` redundant circular knobs above `KnobStrip`, adds `[TRK | RCK | SND A | SND B | MST]` `FolderTabs`, and expands `deviceVisualZone` (`296-320 lpx`, full visual zone `1216x308` lpx in the PR-B4C FX visual pass). Sidechain authoring uses a Two-Layer Source picker (`OFF`, current-rack tracks, 2-step `OTHER RACK TRACK R01..R16 -> T01..T16`, `RACK 01..16`, `SEND A/B`, `MASTER`) plus an interactive `SC TAP` pill (`POST` / `PRE` / `POST-FX`) with an enriched `SC` badge and cycle-rejection toast. FX visuals are live 60 fps / RT-safe and 100% tactile (`TouchPickup1D`/`TouchPickup2D`, Zero-Jump, `RELATIVE`/`CATCH`, `SHIFT+Tap` Direct Set, `+44` lpx TouchOverlay, safe double-tap reset for EQ Gain `0.0 dB` and Utility Pan `C`) across 6 families (Dynamics 3-zone, EQ/Filters with live 32-band RTA + moving AutoFilter, Delays rhythmic beat grid + ping-pong taps, Distortion/Saturator waveshaper + dual pre/post oscilloscope & LoFi quantized staircase, Modulation real LFO phase + sweeping comb/notches, Reverb/Pitch/Utility correlometer/CLAP 6 macro touch faders). Horizontal 3-slot `TouchReorder` (`device.move`) reorders FX slots in `EffectPanel`.
- **Calm 3-Band `TrackMenu` (`track.menu`):** Band 1 identity (`[01] Track Name`, pencil rename icon, `Rxx-Pyy`, source actions); Band 2 connected Pioneer Signal Flow (`PLAYBACK + AMP ENV + LFO -> DEVICE CHAIN` as `3` large vertical Pro Groovebox FX cards for Sample, each with `EffectIcon`, `ON/BYP` toggle, `SC` badge, and live activity mini-meter; `MIDI NOTE + CC1 + CC2 + LFO` for MIDI/AS-1; `PLUGIN INSTRUMENT` for CLAP) with the redundant `BUSES MATRIX >` link removed; Band 3 balanced 2-block footer (`SEQUENCE - Pxx` `4+4+4+4` `16`-LED strip + passive `BAR x/y`, compact `MOTION` `REC`/`N PARAMS`/`[EDIT >]`). FX cards support horizontal 3-slot `TouchReorder` (`device.move`) and render 24 distinct hardware-grade pro-audio vector icons via `EffectIcon` (0 fallback to `ext` across all 24 FX descriptors).
- **Restored `Playback` (`track.playback`), Physical `Bar1..Bar4` & `SEQUENCE FOLLOW: OFF`:** `Playback` restores the inline `[TRIM | NORM | FADE IN | FADE OUT | REV]` stock edit bar (`playback.sampleEdit`) alongside `Left Rail 160`, right `ZoomGauge`, and compact `44 lpx` `OverviewStrip`. Physical `Bar1..Bar4` route contextually across `track.sequence`, `track.motion`, `track.menu`, and `home` (zero touch `BAR1..4` buttons); `playback.sequenceFollow` defaults to `OFF` in `UTILITY → PLAYBACK`.
- **Two-Layer `RenderAudio` (`project.renderAudio`):** `MASTER MIX` + `4×4` `16`-stem grid under container `FolderTabs` `[RACKS | TRACKS]` (`R01..R16` vs `T01..T16` of focused Rack).
- **`UTILITY` `2`-Pane Plug-and-Play Modal & `DEVELOPER MODE: OFF`:** Left category rail + right settings list (`UID-913` passthrough, collapsed `KnobStrip`). `AUDIO` exposes `4` Plug-and-Play hardware controls (`AUDIO INTERFACE`, `BUFFER SIZE`, `ANALOG LIMITER`, `STRETCH ENGINE`) while `system.developerMode` defaults to **`OFF`** (hiding desktop/dev sub-pages `audioDevice`, `outputMap`, `keyboardMap`). `utility.touchCalibration` remains Full Screen.
- **MIDI Channel Map Two-Layer (ADR-TWL-09 / PR #167):** MIDI IN/OUT mapping is scoped as BY RACK (16 Racks -> CH 1..16) and BY TRACK (Rack selector `R01..R16` -> Tracks `1..16`), with backward-compatible `channels[16]` mirror and integrated RESET for the active scope.
- **Floating `1:1` Hardware-Encoder Modals & `5` Lazy Legacy Screens:** Parameter modals (`track.ampEnvelope`, `track.lfo`, `track.playback.setScale`, `track.setScaleMidi`, `track.browse`, `track.cc1`, `track.cc2`, `bpmQuantize`) bind `Knob 1..6` `1:1`, show their real title in the `20 lpx` owner bar (`Shell::resolveStrip()`, `src/gui/core/ShellRender.cpp`), and honor `SHIFT = Fine Tune`; parameterless modals (`project*`, `utility*`) collapse `KnobStrip` with `UID-913` passthrough. `bpmQuantize` promotes `QUANTIZE`; Rename `Dialog` adds `8` quick-chips (`KICK`..`FX`). The `5` legacy screens (`trackSetting`, `sceneManager`, `track.fx1`, `track.fx2`, `mixer.busFx`) instantiate lazily in `Shell::enterScreen()` and destroy on exit (`body_.reset()` in `src/gui/core/ShellCore.cpp`, `0%` CPU / `0` Bytes RAM while closed). Note: `mixer.output` and `utility.*` entries (`audioDevice`, `outputMap`) have been purged in PR #171.

---

## 3. Complete Registered Popup Inventory (`43` Popups in `src/gui/`)

| # | Popup ID | Title | Source File |
| :---: | :--- | :--- | :--- |
| 1 | `as1.bankSelect` | `BANK SELECT` | `src/gui/popups/TrackPopups.cpp:267` |
| 2 | `as1.progChange` | `PROG CHANGE` | `src/gui/popups/TrackPopups.cpp:268` |
| 3 | `bpmQuantize` | `BPM/QUANTIZE` (`BpmQuantizePanel`) | `src/gui/screens/bpmquantize/BpmQuantizeScreen.cpp:423` |
| 4 | `browse.filterType` | `FILTER TYPE` | `src/gui/popups/TrackScreenPopups.cpp:454` |
| 5 | `browse.setting` | `SETTING` | `src/gui/popups/TrackScreenPopups.cpp:455` |
| 6 | `confirm.deleteScene` | `DELETE SCENE` | `src/gui/popups/CopyTargetPopup.cpp:690` |
| 7 | `confirm.deleteTrack` | `DELETE TRACK` | `src/gui/popups/CopyTargetPopup.cpp:686` |
| 8 | `env.setting` | `SETTING` | `src/gui/popups/TrackScreenPopups.cpp:449` |
| 9 | `fx.pluginSelect` | `SELECT EFFECT PLUGIN` | `src/gui/popups/FxSelect.cpp:292` |
| 10 | `fx.select` | `SELECT FX` | `src/gui/popups/FxSelect.cpp:291` |
| 11 | `lfo.destination` | `DESTINATION` | `src/gui/popups/TrackScreenPopups.cpp:452` |
| 12 | `lfo.setting` | `SETTING` | `src/gui/popups/TrackScreenPopups.cpp:450` |
| 13 | `lfo.shape` | `SHAPE` | `src/gui/popups/TrackScreenPopups.cpp:448` |
| 14 | `midi.bankSelect` | `BANK SELECT` | `src/gui/popups/TrackPopups.cpp:265` |
| 15 | `midi.progChange` | `PROG CHANGE` | `src/gui/popups/TrackPopups.cpp:266` |
| 16 | `midi.scale.type` | `SCALE` | `src/gui/popups/TrackScreenPopups.cpp:444` |
| 17 | `motion.addParameter` | `ADD PARAMETER` | `src/gui/popups/TrackScreenPopups.cpp:453` |
| 18 | `playback.sampleEdit` | `EDIT SAMPLE` | `src/gui/popups/TrackScreenPopups.cpp:459` |
| 19 | `plugin.presets` | `PRESETS` (`PresetBrowser`) | `src/gui/screens/plugin/PluginPresets.cpp:19` |
| 20 | `plugin.select` | `SELECT PLUGIN` | `src/gui/popups/TrackPopups.cpp:269` |
| 21 | `sampling.discard` | `Unsaved recording` | `src/gui/popups/TrackScreenPopups.cpp:456` |
| 22 | `sampling.editList` | `EDIT` | `src/gui/popups/TrackScreenPopups.cpp:457` |
| 23 | `sampling.saveSelection` | `SAVE SELECTION` | `src/gui/popups/TrackScreenPopups.cpp:458` |
| 24 | `sampling.source` | `SAMPLING SOURCE` | `src/gui/popups/SourcePopup.cpp:508` |
| 25 | `scale.type` | `SCALE` | `src/gui/popups/TrackScreenPopups.cpp:443` |
| 26 | `scene.copyToScene` | `COPY SCENE TO` | `src/gui/popups/CopyTargetPopup.cpp:682` |
| 28 | `slice.grid` | `GRID SLICE` | `src/gui/popups/TrackScreenPopups.cpp:451` |
| 29 | `track.copyToScene` | `COPY TRACK TO SCENES` | `src/gui/popups/CopyTargetPopup.cpp:678` |
| 30 | `track.copyToTrack` | `COPY TRACK TO` | `src/gui/popups/CopyTargetPopup.cpp:674` |
| 31 | `track.midiChannel` | `SELECT CH` | `src/gui/popups/TrackPopups.cpp:264` |
| 32 | `track.source` | `THRU SOURCE` | `src/gui/popups/SourcePopup.cpp:507` |
| 33 | `track.type` | `TRACK TYPE` | `src/gui/popups/TrackPopups.cpp:263` |
| 34 | `utility.channelMapReset.in` | `CHANNEL MAPPING RESET` | `src/gui/popups/UtilityPopups.cpp:211` |
| 35 | `utility.channelMapReset.out` | `CHANNEL MAPPING RESET` | `src/gui/popups/UtilityPopups.cpp:213` |
| 36 | `utility.confirm.massStorage` | `USB MASS STORAGE MODE` | `src/gui/popups/UtilityPopups.cpp:215` |
| 37 | `utility.controllers.learnControl` | `LOGICAL CONTROL` | `src/gui/popups/UtilityPopups.cpp:227` |
| 38 | `utility.controllers.profile` | `PROFILE` | `src/gui/popups/UtilityPopups.cpp:225` |
| 39 | `utility.library.add` | `ADD LOCATION` | `src/gui/popups/UtilityPopups.cpp:217` |
| 40 | `utility.library.remove` | `LIBRARY LOCATIONS` | `src/gui/popups/UtilityPopups.cpp:219` |
| 41 | `utility.touchStrip.delete` | `DELETE` | `src/gui/popups/UtilityPopups.cpp:223` |
| 42 | `utility.touchStrip.pitchRange` | `TOUCH STRIP SETTING (PITCH RANGE)` | `src/gui/popups/PitchRange.cpp:80` |
| 43 | `utility.touchStrip.select` | `SELECT PARAMETER` | `src/gui/popups/UtilityPopups.cpp:221` |

---

## 4. Signature Interactive Widgets, Surface Hardware & Telemetry

- **`SoftwareKeyboard` (`src/gui/widgets/SoftwareKeyboard.h/.cpp`):** `1280×256` on-screen keyboard docked at `y = 512` over the knob strip (`36` keys, `104×52` cells, QWERTY + `123` digit/symbol layer + Shift). Used by `Save As`, `Library Locations`, and `BrowseScreen` text filter (`browse.filterType`).
- **`SLICE` Mode Step Entry, Per-Slice RGB Lamps & `SET SLICE` `COLOUR`:**
  - `PadModes::Slice` (`src/surface/PadModes.h/.cpp`) tracks `selectedSlice_` / `heldSlicePad_`. `StepKeys::stepKey()` + `Performer::toggleSliceStep()` (`src/domain/Performer.cpp`) write `Trig::Full`/`Half` + `SetStepLock(LockSlot::Slice, ...)` under a single `"SLICE STEP"` undo group.
  - `LampRules::padLamp()` and `StepKeys::lamps()` light per-slice RGB pad/step colors (`BlinkSlow` on matching active slice). `SetSliceScreen` (`src/gui/screens/setslice/SetSliceScreen.cpp`) exposes the 6th strip column `"slice.colour"` (`1..16`, `domain::slice::setSliceColour()`).
- **`UTILITY -> PADS & STRIP` `REPEAT` Settings (`SettingsListSpecs.cpp` / `SettingsColumns.cpp` / `UtilitySync.cpp`):**
  - `ribbon.repeatZones`: `{"4 (1/4-1/32)", "6 (+TRIPLET)", "8 (1/2-1/64)"}`
  - `ribbon.repeatPriority`: `{"HELD PADS", "STRIP ACTS ON"}`
- **Status-Row Telemetry Selector (`OFF / DSP / CPU / BOTH`):**
  - `UTILITY -> DISPLAY` and `GuiHost::frame()` (`src/app/GuiHost.cpp`, `src/gui/widgets/StatusRow.cpp`) support the unified usage selector **`OFF / DSP / CPU / BOTH`** (combining real-time audio engine DSP load with `p.warn` highlight from `80%` / XRUNs and non-RT `/proc/stat` CPU utilization `base::os::readProcStat()` + `H-6` `/tmp/livesp16/telemetry.json`, plus DevConsole `"cpu"`).
- **Unified `PresetBrowser` (`src/gui/widgets/PresetBrowser.h`, `src/gui/core/Presets.h`):**
  - Shared `PRESET` context-bar card (`*` unsaved badge, `‹ ›` steppers) and modal `PresetBrowser` (`plugin.presets` / `fx.plugin` / built-in FX) backed by `src/presets/PresetFiles` (`SAVE PRESET`, `INIT`, factory FX presets, bundled CLAP presets, undoable load/init/save).
- **Adaptive `gui::Message` Word-Wrap & Dialog Formatting (`D1.4`):**
  - `gui::Message` (`src/gui/widgets/Message.h/.cpp`) accepts an optional `TextMeasure` functor (`wrap()`), dynamically breaking message lines across word boundaries without exceeding popup width (`layout::popupW - kTextX - tokens::space[5]`) and eliminating text truncation across warnings and modal errors.
- **`SAVE TO USB` Multi-USB Chooser & External Bundle Discovery (`D1.4`):**
  - `ProjectViews.cpp` and `ProjectScreen.cpp` integrate dynamic USB volume enumeration (`usbTargets()`, `chooseUsbTarget()`): discovers removable FAT32 drives, excludes system/boot stick (`BOOTMENU_STICK`) via `base::os::volumeId`, saves into `<stick>/livesp16-projects`, and indexes active `livesp16-projects` bundles plus legacy v1 USB project bundles with external volume badges.
- **`FolderTabs`, `Meter` (`markerOver = true`) & Rename Quick-Chips (`PR-D2` `D-17` / `D-18`):**
  - `gui::FolderTabs` (`src/gui/widgets/FolderTabs.h/.cpp`) renders unified container tabs (`3 lpx` top accent cap, seamless active body join). `Meter` supports `markerOver = true` direct-over-VU vertical fader drag with `Peak dB` hold (`[-96.0, +6.0] dB` / `-INF`). Rename `Dialog` adds `8` 1-tap quick-name chips (`KICK`..`FX`) above `SoftwareKeyboard`.

---

## 5. E2E Hardware & Application Workflows (`WF-01` .. `WF-16`)

| ID | Domain / Screen(s) | Verified Contract & Rejection Paths |
| :--- | :--- | :--- |
| **`WF-01`** | `mixer.afs` + Prophet-6 `DSF ASSY` (`RED-01`, `ERR-11`) | `GPIO5_IO05` (`133`) locked `0`; `CodecOptions` `sendGain = 0.5f` / `returnGain = 2.1672f`; `ExternalLoop` inverts return `180°`; `AnalogFilterSlot` runs `16`-block prime + `256`-sample crossfade; `DAC7811` `[4..3276]` with LUT `0x0085d450` + `50 ms` IIR slew. |
| **`WF-02`** | `Thru`, `sampling.live`, `bpmQuantize` (`RED-09`) | Unlinked `SSI2`/`SSI3` (`128x3` default `H-2`) + `return_ -> send_ -> lineIn_ -> phones_ -> main_` close prevents `imx-ssi.c:384` deadlock; `AudioBeatSync` tracks live input beat grid. |
| **`WF-03`** | `utility.display` -> `LCD BRIGHTNESS` (`INV-MS-BL`) | `Imx6Display::isUnsafeBacklightPath()` blocks `/sys/class/backlight/backlight*` (`do_DataAbort` Kernel Oops); canonical `/dev/backlight` (`156:0`) `ioctl(0x40047000)` `{0x13, 0x2c, 0x5b, 0x9e, 0xf8}` disambiguated from `/dev/din_midi` (`155:0`), with `pwm-backlight.1` fallback only on `ENOENT`. |
| **`WF-04`** | `Imx6Display` / `GlesRenderer` (`RED-02`, `ERR-12`, `D1.9`) | `3`-slot VBO ring (`<= 768 KiB` in `SZ_16M`); `MCL_CURRENT` / surgical `mlock` only; `Imx6Display::negotiateFbPages()` zero `FBIOPUT_VSCREENINFO` virtual resizing (preserves `Xfbdev :0` DMA `smem_start` for clean stock handoff, `FB_MULTI_BUFFER="1"` fallback); `restore()` `memset(0)` + `FBIOPAN_DISPLAY(0, 0)` + `FBIO_WAITFORVSYNC`. |
| **`WF-05`** | `USB STOP` (`PNL-06`) + Multi-USB (`H-1`, `H-9`, `D1.4`) | `Imx6Storage::eject()` blocks unmounting `BOOTMENU_STICK` (`hal::Volume::system`); `SAVE TO USB` writes to `<stick>/livesp16-projects` with volume chooser; `AtomicWriter` (`Mode::Fat`, `.tmp -> fsync -> rename -> fsync(dir)`, `B.commit`) handles `EROFS`/`EIO` safely (`H-1`); internal eMMC `< 256 MB` enforces read-only protection (`H-9`). |
| **`WF-06`** | `utility.touchCalibration` (`TOUCH-TS0`) | 4-corner `DSX1128` calibration persisted via `TouchCalibrationFile`; invalid/absent file falls back to `940/72/87/866`. |
| **`WF-07`** | `track.browse` + `SoftwareKeyboard` + `Decoder` | Bounds-checked WAV/AIFF/AIFC decode on `Role::Worker` (`0` audio XRUNs); `PreviewVoice` fades cleanly on stop. |
| **`WF-08`** | `utility.system` / `UsbGadget` (`USB MASS STORAGE MODE`) | `UsbGadget` switches `g_midi2` <-> `g_mass_storage2` only when `!hostConfigured()` (`/sys/class/udc/*/state != "configured"`) and transport is stopped (`PowerHost` standby inhibit), restoring `g_midi2` on exit. |
| **`WF-09`** | `utility.sync` + `ProDjLinkListener` (`UDP 50000-50002`) | Passive `SCHED_OTHER` listener on Core 2 (`eth0` IPv4-only); `kLossNs = 2 s` holds internal tempo cleanly on disconnect; Ableton Link = `future_roadmap`. |
| **`WF-10`** | `utility.display` / `StatusRow` (`OFF / DSP / CPU / BOTH`) (`H-6`) | Non-RT `500 ms` `StatusRow` usage selector (`OFF / DSP / CPU / BOTH`) + `/tmp/livesp16/telemetry.json` (`1 Hz` in `tmpfs`); zero `/dev/watchdog` opens (`INV-MS-WDG`). |
| **`WF-11`** | `track.menu` -> `track.playback` / `setSlice` / `setScale` | `22` SP-16 scales (`Scales.h`), `64`-slice table with per-slice `SliceSettings::colours` (`1..16`), `StepKeys` RGB blink feedback. |
| **`WF-12`** | `home`, `mixer`, `track.motion`, `sceneManager`, `arranger` | `16` scenes × `16` patterns, `MotionPlayer`, `ChainPlayer`, `Arranger`, `EngineBridge` SPSC `4096` lock-free updates. |
| **`WF-13`** | `sampling.live` & `sampling.edit` (`LiveSampler` + `StretcherBank`) | `QREC`, `LiveLength`, `LoopAfterRec`, `StretchMode` (`None`/`WSOLA`/`Grain`/`Pvoc` + `StretchGovernor`), `PFL` monitor isolation. |
| **`WF-14`** | `track.plugin`, `fx.pluginSelect`, `plugin.presets` (`sp16plugins` SPEC 0.2) | Out-of-process `Scanner`/`ElfCheck`/`Probe`, `DsoRegistry` `.clap` load (`FPSCR.FZ \| DN`), `org.sixteen.screen/1` & `/2`, `PluginTracks` `2 s` ring-out, `PresetFiles` (`Presets/Plugins/` & `Presets/FX/`). |
| **`WF-15`** | `POWER` (`RX[5] bit 4`) + `EXIT TO BOOTMENU` (`bootmenu 1.3.0`, `D1.6`, `D1.9`) | `RX[62]` ignored; checked save + `BOOTMENU_STANDBY_READY` receipt + `TX[102]` HardMute -> `CodecGroup::stop()` (`RED-09`) -> `Imx6Display::restore()` (zero virtual resize, `RED-02`) -> exit **`rc = 76`** (or `Trap C` `TX[103]` + `FAT32 remount-ro` standalone; failed save on RO stick triggers modal `[CANCEL] / [SWITCH OFF]`). |
| **`WF-16`** | `gui::touch` / `UTILITY -> PADS / TOUCH` / `StatusRow` / `Toast` (`#170`) | `TOUCH PICKUP` (`RELATIVE` default / `CATCH`), Tap-selects-only / Drag-adjusts / `SHIFT + Tap/Drag` Direct Set with `0` heap allocs, Sticky Pointer Capture and global TouchOverlay; universal `TouchScroll` (`|dy| > 12 lpx` cancels tap, `SHIFT + Swipe` `4x`) across all `13` lists/tables/popups; clickable `StatusRow` breadcrumbs + `DSP%` -> `utility.info`; tap-to-dismiss `Toast` with dynamic width and ellipsis truncation. |

### 5.1 `PR-D2` (`#49`) UI Overhaul & `BUSES` Matrix E2E Workflows (`WF-D2-01` .. `WF-D2-18`)

See [`USER-WORKFLOW-MATRIX-PR-D2.md`](../00-inception/USER-WORKFLOW-MATRIX-PR-D2.md) for the complete 5-phase Wire-to-Glass contracts:

| Workflow Range | Surface / Feature Scope | Verified Contract Highlights |
| :--- | :--- | :--- |
| **`WF-D2-01` .. `WF-D2-04`** | `ContextBar`, `SceneView`, `Mixer` (`16` + `3` Buses) | `208 lpx` chrome (`4 lpx` grid), non-interactive `[XY FX]` reserved slot, `SceneView` Dual `4×4` (`theme::faded()`, no blue bar / no `"HOLD PAD"`), `Mixer` `FolderTabs` + `markerOver = true` over-VU faders + frame-only `2 lpx` selection + pure square `SND A`/`SND B`/`MST` footers. |
| **`WF-D2-05` .. `WF-D2-08`** | `device.matrix` (`BUSES`) & `device.fx` (`DeviceView`) | `4`-Tab `FolderTabs` (`TRACKS`, `RACKS 1-16`, `GLOBAL BUSES`, `OUTPUTS`), zero dev/debug subtitles, `EffectsPart::useDeviceTarget()` round-trip with `fx.select`, `DeviceView` zero circular knobs (`296–320 lpx` visual zone). |
| **`WF-D2-09` .. `WF-D2-13`** | `TrackMenu`, `Playback`, `Sequence`/`Motion`, `Render` | Calm 3-band `TrackMenu` (`4+4+4+4` `16`-LED footer), restored `Playback` stock edit bar + `ZoomGauge` + `OverviewStrip 44`, physical `Bar1..Bar4` contextual focus (`SEQUENCE FOLLOW: OFF`), Two-Layer `RenderAudio` `FolderTabs`, `Project` `2`-column floating modals. |
| **`WF-D2-14` .. `WF-D2-18`** | `1:1` Modals, `UID-913`, `UTILITY`, `5` Lazy Legacy, `ThemeStyle` | `Shell::resolveStrip()` modal owner bar fix, `SHIFT = Fine Tune`, `UID-913` passthrough + `STEP` override, `UTILITY` `2`-Pane Plug-and-Play (`DEVELOPER MODE: OFF`) + Full-Screen `touchCalibration`, `5` lazy legacy screens (`0%` CPU / `0` RAM closed), `TORAIZ PRO STUDIO` dark-only `ThemeStyle` across `53/53` screens (`800×480`, `armel`).

---

## 6. Auditoria Code-First Pantalla-por-Pantalla (U1-U5, Historical Baseline `169656b1` -> Remediated in `#131`..`#162`)

> **Resolution Update (`dde77161cf19`):** This historical code-first audit against `169656b1` drove the remediation campaign closed across `PR-C0a`/`PR-C0b` (`#131–#132`, soft/master/HW limiter decoupling, `Arranger` strip & `OutputScreen` HP meter + `dirty()`), `Ola F` (`#144–#150`, wiring `stretchBackend`, `scene.switchMode`, `scene.bpmPolicy` + `scene.bpmPrompt`, `arrangement.loop`, `midi.outLatency`, `pdjl.allowAllPlayers`/`pdjl.latency`, `NudgeAmount`, `MidiCcResend`, `OutputTrim`, `PreRoll`, `LFO SyncTable::Musical`, `device.insert`/`device.matrix.move`, `XyFx`, `PluginHost::rescan`), and `PR-B1A`/`PR-B1B` (`#161–#162`, splitting `FrameArea` into `src/app/views/frame/Frame*.cpp`, `EffectScreens`/`Effects` into `src/gui/screens/effects/EffectScreens*.cpp` & `src/app/views/effects/*`, `SettingsList` into `src/gui/screens/utility/Settings*.cpp`, and `Shell` into `src/gui/core/ShellCore.cpp`/`ShellRender.cpp`).

Auditoria code-first de las pantallas U1-U5 (baseline historico `169656b1`): cada hallazgo siguiente fue verificado contra el codigo fuente (no contra fixtures de snapshot) y posteriormente remediado en `PR-C0a`/`C0b`, `Ola F` y `PR-B1A`/`B1B`. Regla de cierre: **no duplicar controles**; toda fila existente que era NO-OP o Solo-UI fue cableada o limpiada.

### 6.1 Mapa de los 3 limitadores (evitar confusion y doble estado)

Tres filas comparten la palabra "LIMITER" pero son tres conceptos distintos:

| Fila UI (`SettingsListSpecs.cpp`) | Clave | Naturaleza real | Ruta verificada | Estado |
| :--- | :--- | :--- | :--- | :--- |
| **ANALOG LIMITER** (luego **SOFT LIMITER**) | `project.softLimiter` | En realidad limitador **DIGITAL** | `ParamApply.cpp` -> `Mixer::GlobalParam::SoftLimiter` + `sampling().setLimiter()` | Remediado en `PR-C0b` (`#132`) para evitar duplicado con `Sampling`/`TrackMenu` |
| **MASTER LIMITER** | `audio.masterLimiter` | Limitador brickwall **digital** del bus `Master` | `FrameAfsAndRack.cpp` -> `ControlId::MasterLimiter` -> `Mixer.cpp` | Single-writer desde PR #128 |
| **HW LIMITER (IC5202)** | `audio.hwLimiter` | Limitador **analogico real** de hardware `DWX3865` / `GPIO 134` | `FrameAfsAndRack.cpp`, `Bootstrap.cpp` -> `analog->setLimiter()` | Oculto bajo `developerMode` y gated por `filter == ANALOG` (filter loop) |

Consecuencia: `ANALOG LIMITER` no controlaba hardware analogico; el unico limitador analogico es `HW LIMITER (IC5202)`. Decisión conservada: cero doble estado entre `project.softLimiter` y el `SOFT LIMITER` de `Sampling`/`TrackMenu`.

### 6.2 BUG-P1 originales en produccion (U1-U5, cerrados en `#131`/`#132`)

- **`UI-P1-01` - Knobs 1-4 del `Arranger` muertos en produccion** (`ArrangerScreen.cpp`, `ShellCore.cpp`):
  - `arrangement.row.*` (`scene`, `pattern`, `repeat`, `bpm`, `rackMask`) no lo servia ningun `ParamSource` de `src/app/`, y `ArrangerBody` no overrideaba `stripSpec()`.
  - Con `bound_[n] == nullptr`, `turnEncoder()` hacia early-return (`if (spec == nullptr || col.disabled || col.readOnly || detents == 0) return;`). Cerrado en `PR-C0b` (`#132`).
- **`UI-P1-02` - Medidor HP y `dirty()` del `OutputScreen`** (`OutputScreen.cpp`):
  - El medidor `HP` dibujaba `Meter::bus master` en ambos buses (`HP` y `MASTER`) y `OutputScreen::dirty()` ignoraba el canal `R` de `master`, los peaks y el clip hold. Cerrado en `PR-C0b` (`#132`).

### 6.3 Filas `UTILITY` auditadas en U1-U5 (cableadas/limpiadas en `Ola F` `#144–#150`)

Politica: **NO duplicar controles**. Cada fila se cableo o se limpio:

| Categoria | Fila | Clave | Fuente | Estado baseline (`169656b1`, luego cerrado en `Ola F` / `C0b`) |
| :--- | :--- | :--- | :--- | :--- |
| AUDIO | STRETCH ENGINE | `audio.stretchBackend` | `SettingsListSpecs.cpp` | `StretcherBank::select()` existia sin lector (cableado en `Ola F`) |
| AUDIO | DEV HYBRID | `audio.hybrid` | - | NO-OP / Solo-UI (limpiado/depurado) |
| AUDIO | DEV PARITY MODE | `audio.parityMode` | - | NO-OP / Solo-UI (limpiado/depurado) |
| AUDIO | OUTPUT CHANNEL MAP MAIN/3-4/5-6/7-8/HP | `audio.out.*` | - | Solo `afsSend`/`afsReturn` consumidos en `FrameAfsAndRack.cpp` |
| PLAYBACK | PATTERN SWITCH | `scene.switchMode` | `SettingsListSpecs.cpp` | `SwitchOp::Continue` sin mapear (cableado en `Ola F`) |
| PLAYBACK | SCENE BPM | `scene.bpmPolicy` | `SettingsListSpecs.cpp` | `setFollowSceneBpm` sin `ASK`/`IGNORE` (`#146` + `scene.bpmPrompt`) |
| PLAYBACK | SONG END | `arrangement.loop` | `SettingsListSpecs.cpp` | NO-OP (cableado en `Ola F`) |
| MIDI | OUTPUT LATENCY | `midi.outLatency` | `SettingsListSpecs.cpp`, `MidiHost.h` | No aplicado (cableado en `Ola F`) |
| PADS | SENSITIVITY | `pads.sensitivity` | `SettingsListSpecs.cpp` | NO-OP (remediado/depurado) |
| DISPLAY | THEME | `ui.theme` | `SettingsListSpecs.cpp` | Forzado a `0`/dark (`TORAIZ PRO STUDIO`) |
| DISPLAY | DEV UI SCALE | `ui.scale` | `SettingsListSpecs.cpp` | NO-OP / Solo-UI |
| SYSTEM | RESUME | `project.resume` | `SettingsListSpecs.cpp` | NO-OP (cableado en `Ola F`) |
| SYSTEM | AUTOSAVE | `settings.autosave` | `SettingsListSpecs.cpp` | NO-OP (cableado en `Ola F`) |
| SYNC | LINK SETTING | `settings.linkStartStop` | `SettingsListSpecs.cpp` | Siempre `disabled`; Ableton Link = `future_roadmap` |

### 6.4 Falsos negativos descartados (YA existen y funcionan en UI - NO reinventar)

- **Send B VU y fader:** `MixerScreen.cpp`.
- **Compressor telemetry IN/GR/OUT y curva:** `FxView.h`, `Adapters.cpp`, `DynamicsVisuals.cpp`, `fx.meter`.
- **Clear Tail / `kClearState` automatico en segundo STOP:** `Engine.cpp`, `FX-036`; tambien al cambiar o desactivar FX (`FxShell.cpp`).
- **Device chain > 2 slots:** `DeviceView` caps `3/3/2/2/3` en `EffectScreensRegistration.cpp` y matriz `16x3`/`16x2` en `DeviceMatrixScreen.cpp` (PR #166, Pro Groovebox sizing); dispatches `device.insert` y `device.matrix.move` completados en `Ola F` (`#149`).
- **Stretch Engine UI:** ya existe en `UTILITY->AUDIO` (cableado en `Ola F`).
- **Master Limiter UI:** ya existe en `UTILITY->PLAYBACK->OUTPUT`.
- **Input Latency UI:** ya existe en `UTILITY->AUDIO` (DEV) y esta cableada E2E (`live.inputLatency` -> `ControlId::SamplingLatency`).
- **Presets browser (`plugin.presets`), Browse settings (`browse.setting`), Slice/Sample edit (`SetSliceScreen`, `SamplingEditScreen`, `LiveSamplingScreen`) y Copy/Paste/Dup/Del/Undo/Redo** (`FrameSceneManager.cpp`, `CopyTargetPopup.cpp`): todos existen y estan cableados.

### 6.5 Backlog original depurado de capacidades backend sin UI (cerrado en `Ola F` `#144–#150`)

- `PluginHost::rescan()`, `device.insert` / `device.matrix.move` (`EffectsCommandOps.cpp`), `XyFx` avanzado, `LFO SyncTable::Musical`, `pdjl.allowAllPlayers` / `pdjl.latency`, `ControlId::NudgeAmount` / `ControlId::MidiCcResend`, `Output Trim` y `Sampling Pre-Roll`, `FxProcessor::setQuirkProfile`: verificados y cableados en `Ola F` (`#144–#150`).

### 6.6 Registro verificado de pantallas/popups

- `FxSelect.cpp:296` registra `fx1.ducker.type1` y `fx2.ducker.type1`: **no es duplicado** (son dos claves distintas para dos instancias FX).
- `bpmQuantize` es un **Modal Popup** registrado via `registerBpmQuantizePopup` (`BpmQuantizeScreen.cpp:421`).
- Hallazgos menores DEAD-UI (cerrados en Bloque C `#140–#143` / `PR-B1A` `#161`): `CopyTargetPopup`, `TrackGrid` (`sourceScene_`/`sourceTrack_`), `motion.addLane`, `XyFxScreen`, `AfsProcessorScreen`.
