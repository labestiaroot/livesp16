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
- **Navigation & Shell (`src/gui/core/`):** `gui::Navigator` (`Navigator.h`) enforces a cycle-free parent breadcrumb chain (`kMaxDepth = 8`, root = `"home"`, `64` remembered focus slots), while `gui::Shell` (`Shell.h/.cpp`) owns `StatusRow`, `ContextBar`, `KnobStrip`, floating `ScreenSpec::modal` frames, and the modal popup stack with zero per-frame allocations after warm-up (`APP_RT_CHECKS`).

| Renderer / Surface | Implementation (`src/gui/render/` + `src/platform/`) | Target & VRAM / CPU Profile |
| :--- | :--- | :--- |
| **`GlesRenderer` (`gles2`)** | `src/gui/render/GlesRenderer.cpp` + `Imx6Display::createGles2()` (`src/platform/imx6/display/Imx6Display.cpp`) + `EglSurface` (`src/platform/shared/linux/display/EglSurface.cpp`) | **Primary i.MX6Q hardware backend (`render=gles2` default when `analogLoop == true`, `Bootstrap.cpp:329-330`).** Dynamically loads `libGAL-fb.so -> libEGL-fb.so -> libGLESv2-fb.so.2.0.0` via `base::os::DynLib::open()` (`0` X11/GL `DT_NEEDED`). Pre-allocates a **3-slot VBO ring** (`kVboSlots = 3`, `kInitialVboBytes = 64 KiB`, `kMaxVboBytesPerSlot = 256 KiB` -> **`768 KiB <= 1 MiB`** inside Vivante `GC2000` `SZ_16M` `16 MiB` pool; `<= 9.64 MiB` total budget) using `GL_STREAM_DRAW`, `" vbo=3"`/`" vbo=off"` in `describe()`, `deleteBuffers` in `~GlesRenderer()`, and dual fallback to client-side vertex arrays. Under **`D1.9`**, `Imx6Display::negotiateFbPages()` and `restore()` enforce zero `FBIOPUT_VSCREENINFO` virtual-height resizing, preserving boot-time `Xfbdev :0` DMA `smem_start` for clean `SHIFT+STOP → bootmenu → EP085_Main_R` display handoff (sets `FB_MULTI_BUFFER="1"` when single-buffered so Vivante `libEGL-fb` never triggers virtual resizing). `Imx6Display::restore()` (`RED-02`) clears `/dev/fb0`, runs `FBIOPAN_DISPLAY(0, 0)`, and waits for `FBIO_WAITFORVSYNC`. |
| **`SoftRasterizer` (`soft`)** | `src/gui/render/SoftRasterizer.cpp` + `Damage.h` + `GlyphAtlas` (`resources/atlas/*.bin`) + `FbSoftSurface` / `X11Window` / `WaylandWindow` | Default Linux desktop CPU renderer (`render=soft`) and automatic fallback when GLES2 cannot initialize (`Loop::Loop()`). Uses dirty-rect `Damage` tracking (`presentRects`) and pre-baked glyph atlases (`0.625` & `1.0`). |
| **`OffscreenRenderer`** | `src/gui/render/OffscreenRenderer.cpp` + `makeMemoryPresenter()` (`Renderer.h`) | Headless `APP_PLATFORM=headless` renderer for automated snapshot tests (`screenshot=<file>.ppm`) and CI `smoke-boot.sh`. |

---

## 2. Complete Screen Inventory (`61` Records / `53` Unique IDs + `utility` Hub)

> **Source Parity (`src/gui/screens/`):** `61` screen records across **`53` unique screen IDs** in `dist/livesp16-atlas/index/livesp16-ui-and-params-map.json` (plus the `utility` modal hub root `SettingsHub` registered at `SettingsList.cpp:1529`, giving `54` total navigable UI screens; the `8` `utility.*` category descriptors in `src/gui/screens/utility/Categories.h` are registered alongside `SettingsList.cpp:1529-1545`), **`43` registered popups** (incl. `scene.bpmPrompt`), and **`95` catalogued parameters** (`src/params/catalogue.def`); includes the `xyfx` screen and `CommandIds.h` SSOT; split Home/Motion/Project/DeviceMatrix/SceneManager screens; `tools/lint/lint-mvvm.py` enforces MVVM.

### 2.1 Root, Performance, Buses & Mixer Screens (`13` Screens)

| Screen ID | Title | Parent | Body Template | Body Component | Source File |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `home` | `HOME` | *(root)* | `Full` | `TrackTile` | `src/gui/screens/home/HomeScreen.cpp:808` |
| `track.menu` | `TRACK MENU` | `home` | `Full` | `TrackPanel` | `src/gui/screens/trackmenu/TrackMenuScreen.cpp:1484` |
| `trackSetting` | `TRACK SETTING` | `home` | `ContentMeter` | `TrackTile` | `src/gui/screens/tracksetting/TrackSettingScreen.cpp:20` |
| `mixer` | `MIXER` | `home` | `Full` | `ChannelStrip` | `src/gui/screens/mixer/MixerScreen.cpp:664` |
| `device.matrix` | `BUSES` | `home` | `Full` | `DeviceMatrix` | `src/gui/screens/effects/DeviceMatrixScreen.cpp:1274` |
| `device.fx` | `DEVICE CHAIN FX` | `home` | `Full` | `EffectPanel` | `src/gui/screens/effects/EffectScreens.cpp:1823` |
| `xyfx` | `XY FX` | `home` | `Full` | `XyFx` | `src/gui/screens/xyfx/XyFxScreen.cpp:21` |
| `mixer.afs` | `ANALOG FILTER` | `mixer` | `Full` | `AfsProcessorPage` | `src/gui/screens/mixer/AfsProcessorScreen.cpp:152` |
| `mixer.busFx` | `MASTER/SEND FX` | `mixer` | `Full` | `EffectPanel` | `src/gui/screens/effects/EffectScreens.cpp:1815` |
| `mixer.output` | `OUTPUT SETTING` | `mixer` | `RailContentMeters2` | `OutputStrips` | `src/gui/screens/output/OutputScreen.cpp:352` |
| `sceneManager` | `SCENE MANAGER` | `home` | `RailContent` | `SceneManager` | `src/gui/screens/scenemanager/SceneManagerScreen.cpp:1227` |
| `arranger` | `ARRANGER` | `home` | `RailContentMeter` | `DataTable` | `src/gui/screens/arranger/ArrangerScreen.cpp:673` |
| `project` | `PROJECT` | `home` | `Full` | `ProjectList` | `src/gui/screens/project/ProjectScreen.cpp:783` |
| `project.renderAudio` | `RENDER AUDIO` | `project` | `Grid` | `RenderAudio` | `src/gui/screens/render/RenderScreen.cpp:639` |

### 2.2 Project Sub-Pages & Track Context Screens (`20` Screens)

| Screen ID | Title | Parent | Body Template | Body Component | Source File |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `project.open` | `OPEN PROJECT` | `project` | `Full` | `ProjectTable` | `src/gui/screens/project/ProjectScreen.cpp:792` |
| `project.delete` | `DELETE PROJECT` | `project` | `Full` | `ProjectTable` | `src/gui/screens/project/ProjectScreen.cpp:801` |
| `project.importScene` | `IMPORT SCENE` | `project` | `Full` | `ProjectTable` | `src/gui/screens/project/ProjectScreen.cpp:810` |
| `track.playback` | `PLAYBACK` | `track.menu` | `RailContent` | `WaveformEditor` | `src/gui/screens/playback/PlaybackScreen.cpp:367` |
| `track.playback.setSlice` | `SET SLICE` | `track.playback` | `RailContent` | `SliceEditor` | `src/gui/screens/setslice/SetSliceScreen.cpp:447` |
| `track.playback.setScale` | `SET SCALE` | `track.playback` | `RailContent` | `ScaleMap` | `src/gui/screens/setscale/SetScaleScreen.cpp:146` |
| `track.setScaleMidi` | `SET SCALE` | `track.menu` | `RailContent` | `ScaleMap` | `src/gui/screens/setscale/SetScaleScreen.cpp:155` |
| `track.ampEnvelope` | `AMP ENVELOPE` | `track.menu` | `RailContent` | `EnvelopeEditor` | `src/gui/screens/ampenvelope/AmpEnvelopeScreen.cpp:313` |
| `track.lfo` | `LFO` | `track.menu` | `RailContent` | `LfoGraph` | `src/gui/screens/lfo/LfoScreen.cpp:322` |
| `track.fx1` | `FX1` | `track.menu` | `Full` | `EffectPanel` | `src/gui/screens/effects/EffectScreens.cpp:1799` |
| `track.fx2` | `FX2` | `track.menu` | `Full` | `EffectPanel` | `src/gui/screens/effects/EffectScreens.cpp:1807` |
| `track.plugin` | `PLUGIN` | `track.menu` | `Full` | `PluginPage` | `src/gui/screens/plugin/PluginPageScreen.cpp:379` |
| `track.browse` | `BROWSE` | `track.menu` | `RailContent` | `ListTable` | `src/gui/screens/browse/BrowseScreen.cpp:502` |
| `track.sequence` | `SEQUENCE` | `track.menu` | `Grid` | `StepGrid` | `src/gui/screens/sequence/SequenceScreen.cpp:512` |
| `track.motion` | `MOTION` | `track.menu` | `Full` | `MotionEditor` | `src/gui/screens/motion/MotionScreen.cpp:834` |
| `track.note` | `MIDI NOTE` | `track.menu` | `Full` | `PianoKeyboard` | `src/gui/screens/miditrack/MidiTrackScreen.cpp:281` |
| `track.cc1` | `MIDI CC1` | `track.menu` | `Full` | `CcCards` | `src/gui/screens/miditrack/MidiTrackScreen.cpp:289` |
| `track.cc2` | `MIDI CC2` | `track.menu` | `Full` | `CcCards` | `src/gui/screens/miditrack/MidiTrackScreen.cpp:298` |
| `sampling.edit` | `SAMPLING/EDIT` | `track.menu` | `RailMeterContent` | `SamplingEditor` | `src/gui/screens/sampling/SamplingEditScreen.cpp:701` |
| `sampling.live` | `LIVE SAMPLING` | `track.menu` | `RailMeterContent` | `RingView` | `src/gui/screens/sampling/LiveSamplingScreen.cpp:443` |

### 2.3 `UTILITY` Categories & Sub-Pages (`19` Unique IDs / `27` Corpus Records + `utility` Hub)

| Screen ID | Title | Parent | Body Template | Body Component | Source File |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `utility.playback` | `PLAYBACK` *(2 entries)* | `utility` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsList.cpp:1529,1539` |
| `utility.sync` | `SYNC` *(2 entries)* | `utility` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsList.cpp:1529,1539` |
| `utility.midi` | `MIDI` *(2 entries)* | `utility` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsList.cpp:1529,1539` |
| `utility.pads` | `PADS` *(2 entries)* | `utility` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsList.cpp:1529,1539` |
| `utility.audio` | `AUDIO` *(2 entries)* | `utility` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsList.cpp:1529,1539` |
| `utility.display` | `DISPLAY` *(2 entries)* | `utility` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsList.cpp:1529,1539` |
| `utility.system` | `SYSTEM` *(2 entries)* | `utility` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsList.cpp:1529,1539` |
| `utility.info` | `INFO` *(2 entries)* | `utility` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsList.cpp:1529,1539` |
| `utility.channelMapIn` | `CHANNEL MAPPING (MIDI IN)` | `utility.midi` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsList.cpp:1540` |
| `utility.channelMapOut` | `CHANNEL MAPPING (MIDI OUT)` | `utility.midi` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsList.cpp:1541` |
| `utility.midiPorts` | `MIDI PORTS` | `utility.midi` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsList.cpp:1542` |
| `utility.controllers` | `CONTROLLERS` | `utility.midi` | `Full` | `ControllersPage` | `src/gui/screens/controllers/ControllerPages.cpp:477` |
| `utility.audioDevice` | `AUDIO DEVICE` | `utility.audio` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsList.cpp:1543` |
| `utility.outputMap` | `OUTPUT CHANNEL MAP` | `utility.audio` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsList.cpp:1544` |
| `utility.library` | `LIBRARY LOCATIONS` | `utility.system` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsList.cpp:1545` |
| `utility.keyboardMap` | `KEYBOARD MAP` | `utility.system` | `Full` | `KeyboardMapPage` | `src/gui/screens/controllers/ControllerPages.cpp:485` |
| `utility.touchCalibration` | `TOUCH PANEL CALIBRATION` | `utility.display` | `Full` | `TouchCalibration` | `src/gui/screens/touchcal/TouchCalibrationScreen.cpp:108` |
| `utility.touchStrip.user1` | `TOUCH STRIP SETTING (USER1)` | `utility.pads` | `RailContent` | `TouchStripSetting` | `src/gui/screens/touchstrip/TouchStripScreen.cpp:307` |
| `utility.touchStrip.user2` | `TOUCH STRIP SETTING (USER2)` | `utility.pads` | `RailContent` | `TouchStripSetting` | `src/gui/screens/touchstrip/TouchStripScreen.cpp:315` |

*(Plus `utility` hub root `SettingsHub` registered at `SettingsList.cpp:1529`, `parent: "home"`, `modal: true`.)*

### 2.4 `PR-D2` (`#49`) Screen & Modal Architecture Overhaul

- **`SceneView` (`home`, Asymmetric Dual `4×4`):** Splits body into `RACKS` (`~44%`) and `TRACKS` (`~56%`) with zero blue `PAD FOCUS` banner, zero `"HOLD PAD"` hint, zero central `EDIT` rail, and zero bottom `1×16` strip (edit tools `COPY/PASTE/DUP/DEL/UNDO/REDO` appear in the transient `SHIFT` overlay). Active matrix carries a `2 lpx` rigid accent frame; inactive matrix dims via `theme::faded()`.
- **`MixerScreen` (`mixer`, `FolderTabs` + Over-VU Faders):** Container `FolderTabs` `[RACKS | TRACKS]` + `[FX MODE | AFS | BUS FX]`; zero `Left Rail` and zero touch `MUTE`/`SOLO` buttons (passive `M`/`S` badges). `16` channel strips (`68 lpx` pitch) + `12 lpx` divider + `3` widened (`48 lpx`) bus returns (`SND A`, `SND B`, `MST`) feature **`markerOver = true` direct-over-VU draggable faders**, `Peak dB` hold (`UiFeed::rackPeakHold`/`trackPeakHold`), frame-only `2 lpx` accent selection, and pure square bus footers (`SND A` / `SND B` / `MST`, zero FX chips).
- **New `DeviceMatrixScreen` (`device.matrix` `BUSES`) & `DeviceView` (`device.fx`):**
  - `BUSES` unifies project FX and outputs under `4` container `FolderTabs`: `[TRACKS]` (`16×6` vertical touch scroll, zero `T1-8`/`T9-16`), `[RACKS 1-16]` (`16×4` zero-scroll matrix), `[GLOBAL BUSES]` (`SEND A`, `SEND B`, `MASTER`, `Prophet-6 AFS` card), and `[OUTPUTS]` (`O1` 1-tap routing matrix `[MST][3-4]..[M8]` + `THRU BYP`), with zero dev/debug subtitles and deterministic `EffectsPart::useDeviceTarget()` round-trips with `fx.select` and `device.fx`.
  - `DeviceView` (`device.fx`) removes the `6` redundant circular knobs above `KnobStrip`, adds `[TRK | RCK | SND A | SND B | MST]` `FolderTabs`, and expands `deviceVisualZone` (`296–320 lpx`).
- **Calm 3-Band `TrackMenu` (`track.menu`):** Band 1 identity (`[01] Track Name`, pencil rename icon, `Rxx·Pyy`, source actions); Band 2 connected Pioneer Signal Flow (`PLAYBACK + AMP ENV + LFO -> DEVICE CHAIN 2×3` for Sample; `MIDI NOTE + CC1 + CC2 + LFO` for MIDI/AS-1; `PLUGIN INSTRUMENT` for CLAP); Band 3 balanced 2-block footer (`SEQUENCE · Pxx` `4+4+4+4` `16`-LED strip + passive `BAR x/y`, compact `MOTION` `REC`/`N PARAMS`/`[EDIT ›]`).
- **Restored `Playback` (`track.playback`), Physical `Bar1..Bar4` & `SEQUENCE FOLLOW: OFF`:** `Playback` restores the inline `[TRIM | NORM | FADE IN | FADE OUT | REV]` stock edit bar (`playback.sampleEdit`) alongside `Left Rail 160`, right `ZoomGauge`, and compact `44 lpx` `OverviewStrip`. Physical `Bar1..Bar4` route contextually across `track.sequence`, `track.motion`, `track.menu`, and `home` (zero touch `BAR1..4` buttons); `playback.sequenceFollow` defaults to `OFF` in `UTILITY → PLAYBACK`.
- **Two-Layer `RenderAudio` (`project.renderAudio`):** `MASTER MIX` + `4×4` `16`-stem grid under container `FolderTabs` `[RACKS | TRACKS]` (`R01..R16` vs `T01..T16` of focused Rack).
- **`UTILITY` `2`-Pane Plug-and-Play Modal & `DEVELOPER MODE: OFF`:** Left category rail + right settings list (`UID-913` passthrough, collapsed `KnobStrip`). `AUDIO` exposes `4` Plug-and-Play hardware controls (`AUDIO INTERFACE`, `BUFFER SIZE`, `ANALOG LIMITER`, `STRETCH ENGINE`) while `system.developerMode` defaults to **`OFF`** (hiding desktop/dev sub-pages `audioDevice`, `outputMap`, `keyboardMap`). `utility.touchCalibration` remains Full Screen.
- **Floating `1:1` Hardware-Encoder Modals & `5` Lazy Legacy Screens:** Parameter modals (`track.ampEnvelope`, `track.lfo`, `track.playback.setScale`, `track.setScaleMidi`, `track.browse`, `track.cc1`, `track.cc2`, `bpmQuantize`) bind `Knob 1..6` `1:1`, show their real title in the `20 lpx` owner bar (`Shell::resolveStrip()`, `Shell.cpp:329-353`), and honor `SHIFT = Fine Tune`; parameterless modals (`project*`, `utility*`) collapse `KnobStrip` with `UID-913` passthrough. `bpmQuantize` promotes `QUANTIZE`; Rename `Dialog` adds `8` quick-chips (`KICK`..`FX`). The `5` legacy screens (`trackSetting`, `sceneManager`, `track.fx1`, `track.fx2`, `mixer.busFx`) instantiate lazily in `Shell::enterScreen()` and destroy on exit (`body_.reset()` in `Shell.cpp:201`, `0%` CPU / `0` Bytes RAM while closed).

---

## 3. Complete Registered Popup Inventory (`42` Popups in `src/gui/`)

| # | Popup ID | Title | Source File |
| :---: | :--- | :--- | :--- |
| 1 | `as1.bankSelect` | `BANK SELECT` | `src/gui/popups/TrackPopups.cpp:260` |
| 2 | `as1.progChange` | `PROG CHANGE` | `src/gui/popups/TrackPopups.cpp:261` |
| 3 | `bpmQuantize` | `BPM/QUANTIZE` (`BpmQuantizePanel`) | `src/gui/screens/bpmquantize/BpmQuantizeScreen.cpp:423` |
| 4 | `browse.filterType` | `FILTER TYPE` | `src/gui/popups/TrackScreenPopups.cpp:433` |
| 5 | `browse.setting` | `SETTING` | `src/gui/popups/TrackScreenPopups.cpp:434` |
| 6 | `confirm.deleteScene` | `DELETE SCENE` | `src/gui/popups/CopyTargetPopup.cpp:696` |
| 7 | `confirm.deleteTrack` | `DELETE TRACK` | `src/gui/popups/CopyTargetPopup.cpp:692` |
| 8 | `env.setting` | `SETTING` | `src/gui/popups/TrackScreenPopups.cpp:428` |
| 9 | `fx.pluginSelect` | `SELECT EFFECT PLUGIN` | `src/gui/popups/FxSelect.cpp:292` |
| 10 | `fx.select` | `SELECT FX` | `src/gui/popups/FxSelect.cpp:291` |
| 11 | `lfo.destination` | `DESTINATION` | `src/gui/popups/TrackScreenPopups.cpp:431` |
| 12 | `lfo.setting` | `SETTING` | `src/gui/popups/TrackScreenPopups.cpp:429` |
| 13 | `lfo.shape` | `SHAPE` | `src/gui/popups/TrackScreenPopups.cpp:427` |
| 14 | `midi.bankSelect` | `BANK SELECT` | `src/gui/popups/TrackPopups.cpp:258` |
| 15 | `midi.progChange` | `PROG CHANGE` | `src/gui/popups/TrackPopups.cpp:259` |
| 16 | `midi.scale.type` | `SCALE` | `src/gui/popups/TrackScreenPopups.cpp:426` |
| 17 | `motion.addParameter` | `ADD PARAMETER` | `src/gui/popups/TrackScreenPopups.cpp:432` |
| 18 | `playback.sampleEdit` | `EDIT SAMPLE` | `src/gui/popups/TrackScreenPopups.cpp:438` |
| 19 | `plugin.presets` | `PRESETS` (`PresetBrowser`) | `src/gui/screens/plugin/PluginPresets.cpp:19` |
| 20 | `plugin.select` | `SELECT PLUGIN` | `src/gui/popups/TrackPopups.cpp:262` |
| 21 | `sampling.discard` | `Unsaved recording` | `src/gui/popups/TrackScreenPopups.cpp:435` |
| 22 | `sampling.editList` | `EDIT` | `src/gui/popups/TrackScreenPopups.cpp:436` |
| 23 | `sampling.saveSelection` | `SAVE SELECTION` | `src/gui/popups/TrackScreenPopups.cpp:437` |
| 24 | `sampling.source` | `SAMPLING SOURCE` | `src/gui/popups/SourcePopup.cpp:508` |
| 25 | `scale.type` | `SCALE` | `src/gui/popups/TrackScreenPopups.cpp:425` |
| 26 | `scene.copyToScene` | `COPY SCENE TO` | `src/gui/popups/CopyTargetPopup.cpp:688` |
| 27 | `slice.grid` | `GRID SLICE` | `src/gui/popups/TrackScreenPopups.cpp:430` |
| 28 | `track.copyToScene` | `COPY TRACK TO SCENES` | `src/gui/popups/CopyTargetPopup.cpp:684` |
| 29 | `track.copyToTrack` | `COPY TRACK TO` | `src/gui/popups/CopyTargetPopup.cpp:680` |
| 30 | `track.midiChannel` | `SELECT CH` | `src/gui/popups/TrackPopups.cpp:257` |
| 31 | `track.source` | `THRU SOURCE` | `src/gui/popups/SourcePopup.cpp:507` |
| 32 | `track.type` | `TRACK TYPE` | `src/gui/popups/TrackPopups.cpp:256` |
| 33 | `utility.channelMapReset.in` | `CHANNEL MAPPING RESET` | `src/gui/popups/UtilityPopups.cpp:211` |
| 34 | `utility.channelMapReset.out` | `CHANNEL MAPPING RESET` | `src/gui/popups/UtilityPopups.cpp:213` |
| 35 | `utility.confirm.massStorage` | `USB MASS STORAGE MODE` | `src/gui/popups/UtilityPopups.cpp:215` |
| 36 | `utility.controllers.learnControl` | `LOGICAL CONTROL` | `src/gui/popups/UtilityPopups.cpp:227` |
| 37 | `utility.controllers.profile` | `PROFILE` | `src/gui/popups/UtilityPopups.cpp:225` |
| 38 | `utility.library.add` | `ADD LOCATION` | `src/gui/popups/UtilityPopups.cpp:217` |
| 39 | `utility.library.remove` | `LIBRARY LOCATIONS` | `src/gui/popups/UtilityPopups.cpp:219` |
| 40 | `utility.touchStrip.delete` | `DELETE` | `src/gui/popups/UtilityPopups.cpp:223` |
| 41 | `utility.touchStrip.pitchRange` | `TOUCH STRIP SETTING (PITCH RANGE)` | `src/gui/popups/PitchRange.cpp:80` |
| 42 | `utility.touchStrip.select` | `SELECT PARAMETER` | `src/gui/popups/UtilityPopups.cpp:221` |

---

## 4. Signature Interactive Widgets, Surface Hardware & Telemetry

- **`SoftwareKeyboard` (`src/gui/widgets/SoftwareKeyboard.h/.cpp`):** `1280×256` on-screen keyboard docked at `y = 512` over the knob strip (`36` keys, `104×52` cells, QWERTY + `123` digit/symbol layer + Shift). Used by `Save As`, `Library Locations`, and `BrowseScreen` text filter (`browse.filterType`).
- **`SLICE` Mode Step Entry, Per-Slice RGB Lamps & `SET SLICE` `COLOUR`:**
  - `PadModes::Slice` (`src/surface/PadModes.h/.cpp`) tracks `selectedSlice_` / `heldSlicePad_`. `StepKeys::stepKey()` + `Performer::toggleSliceStep()` (`src/domain/Performer.cpp`) write `Trig::Full`/`Half` + `SetStepLock(LockSlot::Slice, ...)` under a single `"SLICE STEP"` undo group.
  - `LampRules::padLamp()` and `StepKeys::lamps()` light per-slice RGB pad/step colors (`BlinkSlow` on matching active slice). `SetSliceScreen` (`src/gui/screens/setslice/SetSliceScreen.cpp`) exposes the 6th strip column `"slice.colour"` (`1..16`, `domain::slice::setSliceColour()`).
- **`UTILITY -> PADS & STRIP` `REPEAT` Settings (`SettingsList.cpp` / `SettingsColumns.cpp` / `UtilitySync.cpp`):**
  - `ribbon.repeatZones`: `{"4 (1/4-1/32)", "6 (+TRIPLET)", "8 (1/2-1/64)"}`
  - `ribbon.repeatPriority`: `{"HELD PADS", "STRIP ACTS ON"}`
- **Status-Row Telemetry Selector (`OFF / DSP / CPU / BOTH`):**
  - `UTILITY -> DISPLAY` and `GuiHost::frame()` (`src/app/GuiHost.cpp`, `src/gui/widgets/StatusRow.cpp`) support the unified usage selector **`OFF / DSP / CPU / BOTH`** (combining real-time audio engine DSP load with `p.warn` highlight from `80%` / XRUNs and non-RT `/proc/stat` CPU utilization `base::os::readProcStat()` + `H-6` `/tmp/livesp16/telemetry.json`, plus DevConsole `"cpu"`).
- **Unified `PresetBrowser` (`src/gui/widgets/PresetBrowser.h`, `src/gui/core/Presets.h`):**
  - Shared `PRESET` context-bar card (`*` unsaved badge, `‹ ›` steppers) and modal `PresetBrowser` (`plugin.presets` / `fx.plugin` / built-in FX) backed by `src/presets/PresetFiles` (`SAVE PRESET`, `INIT`, factory FX presets, bundled CLAP presets, undoable load/init/save).
- **Adaptive `gui::Message` Word-Wrap & Dialog Formatting (`D1.4`):**
  - `gui::Message` (`src/gui/widgets/Message.h/.cpp`) accepts an optional `TextMeasure` functor (`wrap()`), dynamically breaking message lines across word boundaries without exceeding popup width (`layout::popupW - kTextX - tokens::space[5]`) and eliminating text truncation across warnings and modal errors.
- **`SAVE TO USB` Multi-USB Chooser & External Bundle Discovery (`D1.4`):**
  - `ProjectViews.cpp` and `ProjectScreen.cpp` integrate dynamic USB volume enumeration (`usbTargets()`, `chooseUsbTarget()`): discovers removable FAT32 drives, excludes system/boot stick (`BOOTMENU_STICK`) via `base::os::volumeId`, saves into `<stick>/livesp16-projects`, and indexes both active and legacy `freesp16-projects` bundles with external volume badges.
- **`FolderTabs`, `Meter` (`markerOver = true`) & Rename Quick-Chips (`PR-D2` `D-17` / `D-18`):**
  - `gui::FolderTabs` (`src/gui/widgets/FolderTabs.h/.cpp`) renders unified container tabs (`3 lpx` top accent cap, seamless active body join). `Meter` supports `markerOver = true` direct-over-VU vertical fader drag with `Peak dB` hold (`[-96.0, +6.0] dB` / `-INF`). Rename `Dialog` adds `8` 1-tap quick-name chips (`KICK`..`FX`) above `SoftwareKeyboard`.

---

## 5. E2E Hardware & Application Workflows (`WF-01` .. `WF-15`)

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

### 5.1 `PR-D2` (`#49`) UI Overhaul & `BUSES` Matrix E2E Workflows (`WF-D2-01` .. `WF-D2-18`)

See [`USER-WORKFLOW-MATRIX-PR-D2.md`](../00-inception/USER-WORKFLOW-MATRIX-PR-D2.md) for the complete 5-phase Wire-to-Glass contracts:

| Workflow Range | Surface / Feature Scope | Verified Contract Highlights |
| :--- | :--- | :--- |
| **`WF-D2-01` .. `WF-D2-04`** | `ContextBar`, `SceneView`, `Mixer` (`16` + `3` Buses) | `208 lpx` chrome (`4 lpx` grid), non-interactive `[XY FX]` reserved slot, `SceneView` Dual `4×4` (`theme::faded()`, no blue bar / no `"HOLD PAD"`), `Mixer` `FolderTabs` + `markerOver = true` over-VU faders + frame-only `2 lpx` selection + pure square `SND A`/`SND B`/`MST` footers. |
| **`WF-D2-05` .. `WF-D2-08`** | `device.matrix` (`BUSES`) & `device.fx` (`DeviceView`) | `4`-Tab `FolderTabs` (`TRACKS`, `RACKS 1-16`, `GLOBAL BUSES`, `OUTPUTS`), zero dev/debug subtitles, `EffectsPart::useDeviceTarget()` round-trip with `fx.select`, `DeviceView` zero circular knobs (`296–320 lpx` visual zone). |
| **`WF-D2-09` .. `WF-D2-13`** | `TrackMenu`, `Playback`, `Sequence`/`Motion`, `Render` | Calm 3-band `TrackMenu` (`4+4+4+4` `16`-LED footer), restored `Playback` stock edit bar + `ZoomGauge` + `OverviewStrip 44`, physical `Bar1..Bar4` contextual focus (`SEQUENCE FOLLOW: OFF`), Two-Layer `RenderAudio` `FolderTabs`, `Project` `2`-column floating modals. |
| **`WF-D2-14` .. `WF-D2-18`** | `1:1` Modals, `UID-913`, `UTILITY`, `5` Lazy Legacy, `ThemeStyle` | `Shell::resolveStrip()` modal owner bar fix, `SHIFT = Fine Tune`, `UID-913` passthrough + `STEP` override, `UTILITY` `2`-Pane Plug-and-Play (`DEVELOPER MODE: OFF`) + Full-Screen `touchCalibration`, `5` lazy legacy screens (`0%` CPU / `0` RAM closed), `TORAIZ PRO STUDIO` dark-only `ThemeStyle` across `53/53` screens (`800×480`, `armel`).

---

## 6. Auditoria Code-First Pantalla-por-Pantalla (U1-U5, HEAD 169656b1)

Auditoria code-first de las pantallas U1-U5 contra `HEAD 169656b1`: cada hallazgo siguiente fue verificado contra el codigo fuente (no contra fixtures de snapshot). Regla de cierre: **no duplicar controles**; toda fila existente que hoy es NO-OP o Solo-UI se cablea o se limpia.

### 6.1 Mapa de los 3 limitadores (evitar confusion y doble estado)

Tres filas comparten la palabra "LIMITER" pero son tres conceptos distintos:

| Fila UI (`SettingsList.cpp`) | Clave | Naturaleza real | Ruta verificada | Estado |
| :--- | :--- | :--- | :--- | :--- |
| **ANALOG LIMITER** (`:241`) | `project.softLimiter` | En realidad limitador **DIGITAL** | `ParamApply.cpp L218..L221` -> `Mixer::GlobalParam::SoftLimiter` + `sampling().setLimiter()` | Duplicado con **SOFT LIMITER** de `Sampling`/`TrackMenu`; etiqueta enganosa pendiente de renombrar a `SOFT LIMITER` |
| **MASTER LIMITER** (`:120`) | `audio.masterLimiter` | Limitador brickwall **digital** del bus `Master` | `FrameArea.cpp L352..L358` -> `ControlId::MasterLimiter` -> `Mixer.cpp:1845` | Single-writer desde PR #128 |
| **HW LIMITER (IC5202)** (`:250`) | `audio.hwLimiter` | Limitador **analogico real** de hardware `DWX3865` / `GPIO 134` | `FrameArea.cpp L339..L345`, `Bootstrap.cpp:323,878` -> `analog->setLimiter()` | Oculto bajo `developerMode` y gated por `filter == ANALOG` (filter loop) |

Consecuencia: `ANALOG LIMITER` no controla hardware analogico; el unico limitador analogico es `HW LIMITER (IC5202)`. Evitar doble estado entre `project.softLimiter` y el `SOFT LIMITER` de `Sampling`/`TrackMenu`.

### 6.2 BUG-P1 reales en produccion (U1-U5)

- **`UI-P1-01` - Knobs 1-4 del `Arranger` muertos en produccion** (`ArrangerScreen.cpp L108..L112`, `Shell.cpp:415`):
  - `arrangement.row.*` (`scene`, `pattern`, `repeat`, `bpm`, `rackMask`) no lo sirve ningun `ParamSource` de `src/app/`, y `ArrangerBody` no overridea `stripSpec()`.
  - Con `bound_[n] == nullptr`, `turnEncoder()` hace early-return (`Shell.cpp:415`: `if (spec == nullptr || col.disabled || col.readOnly || detents == 0) return;`).
  - El fixture de snapshot `LocalColumns.h` enmascaraba el fallo.
- **`UI-P1-02` - Medidor HP y `dirty()` del `OutputScreen`** (`OutputScreen.cpp L237..L244`, `L80..L90`):
  - El medidor `HP` dibuja `Meter::bus master` en ambos buses (`HP` y `MASTER`).
  - `OutputScreen::dirty()` ignora el canal `R` de `master`, los peaks y el clip hold.

### 6.3 Filas `UTILITY` que hoy son NO-OP o Solo-UI

Politica: **NO duplicar controles**. Cada fila se cablea o se limpia.

| Categoria | Fila | Clave | Fuente | Estado verificado |
| :--- | :--- | :--- | :--- | :--- |
| AUDIO | STRETCH ENGINE | `audio.stretchBackend` | `SettingsList.cpp:242` | `StretcherBank::select()` existe pero nadie lee la clave |
| AUDIO | DEV HYBRID | `audio.hybrid` | - | NO-OP / Solo-UI |
| AUDIO | DEV PARITY MODE | `audio.parityMode` | - | NO-OP / Solo-UI |
| AUDIO | OUTPUT CHANNEL MAP MAIN/3-4/5-6/7-8/HP | `audio.out.*` | - | Solo `afsSend`/`afsReturn` se consumen en `FrameArea.cpp L350..L351` |
| PLAYBACK | PATTERN SWITCH | `scene.switchMode` | `SettingsList.cpp:114` | `SwitchOp::Continue` existe en `ScenePatternSwitcher.cpp:224` pero no se mapea |
| PLAYBACK | SCENE BPM | `scene.bpmPolicy` | `SettingsList.cpp:115` | `setFollowSceneBpm` existe pero `ASK`/`IGNORE` sin implementar |
| PLAYBACK | SONG END | `arrangement.loop` | `SettingsList.cpp:116` | NO-OP |
| MIDI | OUTPUT LATENCY | `midi.outLatency` | `SettingsList.cpp:227`, `MidiHost.h:20` | No aplicado |
| PADS | SENSITIVITY | `pads.sensitivity` | `SettingsList.cpp:178` | NO-OP |
| DISPLAY | THEME | `ui.theme` | `SettingsList.cpp:196` | Forzado a `0`/dark |
| DISPLAY | DEV UI SCALE | `ui.scale` | `SettingsList.cpp:200` | NO-OP / Solo-UI |
| SYSTEM | RESUME | `project.resume` | `SettingsList.cpp:206` | NO-OP |
| SYSTEM | AUTOSAVE | `settings.autosave` | `SettingsList.cpp:207` | NO-OP |
| SYNC | LINK SETTING | `settings.linkStartStop` | `SettingsList.cpp:142` | Siempre `disabled`; Ableton Link = `future_roadmap` |

### 6.4 Falsos negativos descartados (YA existen y funcionan en UI - NO reinventar)

- **Send B VU y fader:** `MixerScreen.cpp L251..L253`, `L260`, `L368`, `L655..L666`.
- **Compressor telemetry IN/GR/OUT y curva:** `FxView.h:138`, `Adapters.cpp:26`, `DynamicsVisuals.cpp L4..L6`, `L78..L80`, `fx.meter`.
- **Clear Tail / `kClearState` automatico en segundo STOP:** `Engine.cpp L1025..L1030`, `FX-036`; tambien al cambiar o desactivar FX (`FxShell.cpp:472,562`).
- **Device chain > 2 slots:** `DeviceView` caps `6/4/4/6` en `EffectScreens.cpp L104..L109` y matriz `16x6`/`16x4` en `DeviceMatrixScreen.cpp L41..L44`; solo faltan los dispatches `device.insert` y `device.matrix.move`.
- **Stretch Engine UI:** ya existe en `UTILITY->AUDIO` (solo falta cablear).
- **Master Limiter UI:** ya existe en `UTILITY->PLAYBACK->OUTPUT`.
- **Input Latency UI:** ya existe en `UTILITY->AUDIO` (DEV) y esta cableada E2E (`live.inputLatency` -> `ControlId::SamplingLatency`).
- **Presets browser (`plugin.presets`), Browse settings (`browse.setting`), Slice/Sample edit (`SetSliceScreen`, `SamplingEditScreen`, `LiveSamplingScreen`) y Copy/Paste/Dup/Del/Undo/Redo** (`FrameArea.cpp L700..L911`, `CopyTargetPopup.cpp`): todos existen y estan cableados.

### 6.5 Backlog real depurado de capacidades backend genuinamente sin UI (Ola F)

- `PluginHost::rescan()`: sin caller en `src/app` ni UI.
- `device.insert` (insert-shift) y `device.matrix.move`: handlers en `Effects.cpp:1308,1322`, `0` dispatches GUI.
- `XyFx` avanzado: `Option`, `Release`, `XParam`, `YParam`, `Tracks`, `Limiter`, `Reverse` y `Looper Speed` etiquetado.
- `LFO SyncTable::Musical`: hardcodeado a `Steps` en `LfoScreen.cpp:47` y `LfoStage.h:111`.
- `pdjl.allowAllPlayers`: backend real en `MidiHost.cpp:240,331`, sin fila en `UTILITY->SYNC`; `pdjl.latency` (`ProDjLink::setLatencyNs`) sin clave ni fila.
- `ControlId::NudgeAmount` (fijo `3%` en `TransportStage.h:30`) y `ControlId::MidiCcResend` (fijo `EveryTrigger` en `MidiStage.h:171`).
- `Output Trim` y `Sampling Pre-Roll`: sin control UI.
- `FxProcessor::setQuirkProfile`: solo tests/goldens.

### 6.6 Registro verificado de pantallas/popups

- `FxSelect.cpp:296` registra `fx1.ducker.type1` y `fx2.ducker.type1`: **no es duplicado** (son dos claves distintas para dos instancias FX).
- `bpmQuantize` es un **Modal Popup** registrado via `registerBpmQuantizePopup` (`BpmQuantizeScreen.cpp:421`).
- Hallazgos menores DEAD-UI:
  - `CopyTargetPopup`: `COPY` habilitado con destino == origen.
  - `TrackGrid`: `sourceScene_` / `sourceTrack_` residuales.
  - `motion.addLane`: ignora `c.a`.
  - `XyFxScreen`: el giro `EFFECT`/`OUTPUT` ignora la magnitud y `OUTPUT` muestra entero `0-15`.
  - `AfsProcessorScreen`: boton `EXTERNAL` informativo.
