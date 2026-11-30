---
id: livesp16-atlas-03-ui-screens-workflows
title: "LiveSP16 Atlas 03 — UI Screens, Rendering Backends, Widgets & E2E Workflows"
version: "0.2.0"
parent: "./INDEX.md"
status: active
date: "2026-11-29"
clean_room_policy: "INV-FW-03"
---

# 03 — UI Screens, Rendering Pipeline & E2E Workflows

> **Parent Atlas:** [`INDEX.md`](./INDEX.md) · **Previous:** [`02-audio-dsp-and-plugins.md`](./02-audio-dsp-and-plugins.md) · **Next:** [`04-hal-storage-network-and-formats.md`](./04-hal-storage-network-and-formats.md)

---

## 1. Rendering Architecture (`800×480` Physical / `1280×768` Logical Canvas)

All screens render through a declarative `DrawList` (`src/ui/render/DrawList.h`) authored on a `1280×768` logical pixel (`lpx`) coordinate space (`1.6×` scale onto the `800×480 RGB565` `CWX4352` LVDS0 LCD; minimum touch hit target `44 lpx` on a `4 lpx` grid). `Router` (`src/ui/shell/Router.h`) enforces a cycle-free parent breadcrumb chain (`kMaxDepth = 8`, root = `"home"`), remembers per-screen focus (`64` slots), and validates every screen/popup at startup and in `tests/unit/ui/test_screen_registry.cpp` (`UID-207`, `UID-225`).

| Renderer ID | Implementation | Target & VRAM / CPU Profile |
| :--- | :--- | :--- |
| **`gl-fb`** | `GlesRenderer` (`src/gui/render/GlesRenderer.cpp:26-28, 72-145, 204-245, 384-387`) + `Imx6Display` (`src/platform/imx6/display/Imx6Display.cpp`) | **Primary i.MX6Q hardware backend (`60 FPS`).** Dynamically loads `libGAL-fb -> libEGL-fb -> libGLESv2-fb` via `GlDispatch` (`0` `DT_NEEDED` of X11 when `APP_LINK_X11=OFF`). Fixed boot-time VRAM reservation **`<= 9.64 MiB <= SZ_16M` (`16 MiB`)**. Uses a **3-slot pre-allocated VBO ring** (`kVboSlots = 3`, `kInitialVboBytes = 64 KiB`, `kMaxVboBytesPerSlot = 256 KiB` -> **`768 KiB <= 1 MiB`** inside Vivante `GC2000` `SZ_16M`), `glBufferData(..., GL_STREAM_DRAW)` + `glBufferSubData`, `" vbo=3"` / `" vbo=off"` in `describe()`, clean `deleteBuffers` in `~GlesRenderer()`, and **dual fallback** (missing VBO entrypoints/`vbos_[i] == 0` or frame `vertsBytes > 256 KiB` unbinds `kArrayBuffer` to `0` and uses client vertex arrays). `~GlesRenderer()` + `Imx6Display::restore()` (`RED-02`) cleanly `eglTerminate()`, `memset(0)` `/dev/fb0`, `FBIOPAN_DISPLAY(0, 0)`, and `FBIO_WAITFORVSYNC`. |
| **`gl-x11`** | `GlesRenderer` + `X11Presenter` | Linux desktop & device X11 OpenGL ES 2 fallback (`LIVESP16_RENDER=gl-x11`). |
| **`juce-gl`** | `JuceGlRenderer` (`src/ui/render/jucegl/JuceGlRenderer.cpp`) | Device-only JUCE 9 `OpenGLContext` fallback (when `APP_LINK_X11=ON`). |
| **`soft`** | `SoftRasterizer` (`src/ui/render/SoftRasterizer.cpp`) + NEON/SIMD `Blend.cpp` | Default Linux desktop CPU renderer with dirty-rect `Damage` tracking and `GlyphAtlas`. |
| **`offscreen`** | `OffscreenRenderer` (`src/ui/render/OffscreenRenderer.cpp`) | Headless `platform=host` renderer for automated PNG snapshot tests (`LIVESP16_SCREENSHOT`) and L3 Wire-to-Glass CI verification. |

---

## 2. Complete Registered Screen Inventory (`46` Screens via `APP_REGISTER_SCREEN`)

> **Live Parity Note:** Waves 5–7 expanded `ScreenRegistry::builtin()` from the earlier `41`-screen baseline to **`46` registered screens** (and from `13` to **`14` registered popups**). Every screen below is verified 1:1 against `src/ui/screens/**/*.cpp`.

### 2.1 Root & Top-Level Performance Screens (`8` Screens)

| Screen ID | Title | Parent | Body Template | Body Component | Hardware Strip / Navigation | Source File |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `home` | `HOME` | *(root)* | `ContentMeter` | `TrackTile` | 4×4 Track grid or **Split 8+8** (`88×44` toggle); 6-encoder track strip (`VOLUME`, `PAN`, `PITCH`, `TIME STRETCH`, `LOOP`, `TRIGGER MODE`), master meter. | `src/ui/screens/home/HomeScreen.cpp` |
| `track.menu` | `TRACK MENU` | `home` | `Full` | `ModuleCard` | Per-mode module chain (`Sample`, `Thru`, `Midi`, `Instrument`, `NestedRack`, `WarpedStem`); Context bar `TrackTypeBypass`. | `src/ui/screens/trackmenu/TrackMenuScreen.cpp` |
| `trackSetting` | `TRACK SETTING` | `home` | `ContentMeter` | `TrackTile` | Track-wide setting grid + master meter (`kTrackSettingStrip`). | `src/ui/screens/tracksetting/TrackSettingScreen.cpp` |
| `mixer` | `MIXER` | `home` | `RailContentMeters2` | `ChannelStrip` | Multi-channel fader/pan/send strip with `MagneticDragLock` + dual master/send meters + rail to `mixer.output`, `mixer.busFx`, `mixer.afs`. | `src/ui/screens/mixer/MixerScreen.cpp` |
| `sceneManager` | `SCENE MANAGER` | `home` | `RailContent` | `SceneManager` | 16 scenes × 16 patterns matrix, copy/clear/chain tabs (`kTabs`). | `src/ui/screens/scenemanager/SceneManagerScreen.cpp` |
| `arranger` | `ARRANGER` | `home` | `RailContentMeter` | `DataTable` | Song arrangement rows (`scene`, `pattern`, `repeat`, `bpm`, `headphoneVolume`, `masterVolume`) + master meter. | `src/ui/screens/arranger/ArrangerScreen.cpp` |
| `scatter` | `SCATTER` | `home` | `Full` | `ScatterPanel` | 16 phase-locked Scatter patterns mapped across pads + depth/hold control (`WF-12`). | `src/ui/screens/scatter/ScatterScreen.cpp` |
| `project` | `PROJECT` | `home` | `Full` | `ProjectList` | Project actions: New, Save, Save As (`SoftwareKeyboard`), Collect & Save, Open, Delete, Render Audio. | `src/ui/screens/project/ProjectScreen.cpp` |

### 2.2 Track-Context & Sampling Screens (`18` Screens)

| Screen ID | Title | Parent | Body Template | Body Component | Key Hardware Controls / Tabs | Source File |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `track.playback` | `PLAYBACK` | `track.menu` | `RailContent` | `WaveformEditor` | 6 encoders: `pitch`, `start`, `loopStart`, `length`, `loop`, `triggerMode`; rail opens `setSlice` / `setScale`. | `src/ui/screens/playback/PlaybackScreen.cpp` |
| `track.playback.setSlice` | `SET SLICE` | `track.playback` | `RailContent` | `SliceEditor` | Transient/grid slicing + per-slice colour (`selected`, `position`, `start`, `end`, `area`, `colour`). | `src/gui/screens/setslice/SetSliceScreen.cpp` |
| `track.playback.setScale` | `SET SCALE` | `track.playback` | `RailContent` | `ScaleMap` | 22 SP-16 scales (`scale.area`, `playback.timeStretch`, `scale.keyShift`). | `src/ui/screens/setscale/SetScaleScreen.cpp` |
| `track.setScaleMidi` | `SET SCALE` | `track.menu` | `RailContent` | `ScaleMap` | MIDI track scale mapping (`scaleMidi.area`, `scaleMidi.root` `C0..B9`). | `src/ui/screens/setscale/SetScaleScreen.cpp` |
| `track.ampEnvelope` | `AMP ENVELOPE` | `track.menu` | `RailContent` | `EnvelopeEditor` | `velocity`, `attack`, `hold`, `release`, `triggerMode`. | `src/ui/screens/ampenvelope/AmpEnvelopeScreen.cpp` |
| `track.lfo` | `LFO` | `track.menu` | `RailContent` | `LfoGraph` | `speed`, `depth`, `phase`, `destination`, `shape`. | `src/ui/screens/lfo/LfoScreen.cpp` |
| `track.fx1` | `FX1` | `track.menu` | `Full` | `EffectPanel` | Insert FX slot 1 (opens `fx.select` GridPopup + 6 dynamic FX knobs). | `src/ui/screens/effects/EffectScreens.cpp` |
| `track.fx2` | `FX2` | `track.menu` | `Full` | `EffectPanel` | Insert FX slot 2 (opens `fx.select` GridPopup + 6 dynamic FX knobs). | `src/ui/screens/effects/EffectScreens.cpp` |
| `track.browse` | `BROWSE` | `track.menu` | `RailContent` | `ListTable` | `filterType` (**`TEXT` opens `SoftwareKeyboard` OSK**), `sort`, `preview` (`PFL`), `previewVolume`, `loadTo`, `info`. | `src/ui/screens/browse/BrowseScreen.cpp` |
| `track.sequence` | `SEQUENCE` | `track.menu` | `Grid` | `StepGrid` | 16–128 step grid (`BAR 1..4` pagination), `offset`, `retrigCount`, `retrigSpeed`, `shift`, `shiftArea`, `transpose`. | `src/ui/screens/sequence/SequenceScreen.cpp` |
| `track.motion` | `MOTION` | `track.menu` | `Full` | `MotionEditor` | `8×` Motion Designer automation lanes (`motion.step`, snap/slide). | `src/ui/screens/motion/MotionScreen.cpp` |
| `track.nestedRack` | `L2 RACK` | `track.menu` | `Full` | `NestedRackGrid` | 5-axis L1/L2 disambiguation, `16×4` / `4×4` cell views, **`SHIFT + BAR 1..4`** banks `A..D`, 1-tap Panic Exit (`WF-11`). | `src/ui/screens/rack/NestedRackScreen.cpp` |
| `track.plugin` | `PLUGIN` | `track.menu` | `Full` | `PluginPanel` | Unified CLAP/LV2/Tier-S host UI, 6 encoders + **`BAR 1..4`** page banks, custom CLAP bitmap, 5 plugin popups (`WF-14`). | `src/ui/screens/plugin/PluginScreen.cpp` |
| `track.note` | `MIDI NOTE` | `track.menu` | `Full` | `PianoKeyboard` | 4-note chord / AS-1 mono note editor (`NOTE1..4`, velocity, length). | `src/ui/screens/miditrack/MidiTrackScreen.cpp` |
| `track.cc1` | `MIDI CC1` | `track.menu` | `Full` | `CcCards` | Pitch Bend, Aftertouch, and MIDI CC1 slots 3–6. | `src/ui/screens/miditrack/MidiTrackScreen.cpp` |
| `track.cc2` | `MIDI CC2` | `track.menu` | `Full` | `CcCards` | MIDI CC2 slots 1–6 (assignable CC numbers, values, active switches). | `src/ui/screens/miditrack/MidiTrackScreen.cpp` |
| `sampling.edit` | `SAMPLING/EDIT` | `track.menu` | `RailMeterContent` | `SamplingEditor` | Threshold/quantized recorder & trim editor (`source`, `threshold`, `length`, `quantize`, `selStart`, `selEnd`). | `src/ui/screens/sampling/SamplingScreen.cpp` |
| `sampling.live` | `LIVE SAMPLING` | `track.menu` | `RailMeterContent` | `RingView` | Live Looper (`QREC`, `BAR 1..4` length, `loopAfterRec`, `nudge`, `saveTo`, `monitorLevel`, 8-layer undo) (`WF-13`). | `src/ui/screens/livesampling/LiveSamplingScreen.cpp` |

### 2.3 Mixer, Project & Utility Sub-Pages (`20` Screens)

| Screen ID | Title | Parent | Body Template | Body Component | Purpose | Source File |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `mixer.busFx` | `MASTER/SEND FX` | `mixer` | `Full` | `EffectPanel` | Send FX & Master FX slots (including `AirwindowsCoreFx` & hosted bus plugins). | `src/ui/screens/effects/EffectScreens.cpp` |
| `mixer.afs` | `ANALOG FILTER` | `mixer` | `Full` | `AfsProcessorPage` | Prophet-6 DSF routing, Model/External switch, `RED-01` polarity/latency readout, `PING LOOP` button (`WF-01`). | `src/ui/screens/mixer/afs/AfsProcessorScreen.cpp` |
| `mixer.output` | `OUTPUT SETTING` | `mixer` | `RailContentMeters2` | `OutputStrips` | Per-track physical output routing (`MAIN 12/14`, `OUT 3/4..7/8`, `PHONES` cue). | `src/ui/screens/output/OutputScreen.cpp` |
| `project.open` | `OPEN PROJECT` | `project` | `Full` | `ProjectTable` | Browse & open `.sixteen` bundles or import SP-16 `.prj` projects. | `src/ui/screens/project/ProjectScreen.cpp` |
| `project.delete` | `DELETE PROJECT` | `project` | `Full` | `ProjectTable` | Confirmed deletion of saved projects on storage. | `src/ui/screens/project/ProjectScreen.cpp` |
| `project.renderAudio` | `RENDER AUDIO` | `project` | `Grid` | `RenderAudio` | Offline WAV render (`repeats`, `bitDepth`, `normalize`) via `OfflineEngine`. | `src/ui/screens/render/RenderScreen.cpp` |
| `utility` | `UTILITY` | `home` | `Full` | `SettingsList` | Master settings tree: Project Common, MIDI IN/OUT, Machine Setting (`LCD BRIGHTNESS`, `USB MASS STORAGE`), Information. | `src/ui/screens/utility/Utility.cpp` |
| `utility.status` | `SYSTEM STATUS` | `utility` | `Full` | `SystemStatusView` | **3-tab hardware & audio diagnostics** (`BAR 1..3`) (`WF-10`). | `src/ui/screens/diag/SystemStatusScreen.cpp` |
| `utility.controllers` | `CONTROLLERS` | `utility` | `Full` | `ControllersPage` | Connected MIDI/HID controller profiles (`ControllerHub`). | `src/ui/screens/controllers/ControllerPages.cpp` |
| `utility.keyboardMap` | `KEYBOARD MAP` | `utility` | `Full` | `KeyboardMapPage` | Desktop host keyboard-to-control mapping view. | `src/ui/screens/controllers/ControllerPages.cpp` |
| `utility.touchStrip.user1` | `TOUCH STRIP SETTING (USER1)` | `utility` | `RailContent` | `TouchStripSetting` | Touch Strip `USER1` target & `bottom`/`top` range mapping. | `src/ui/screens/touchstrip/TouchStripScreen.cpp` |
| `utility.touchStrip.user2` | `TOUCH STRIP SETTING (USER2)` | `utility` | `RailContent` | `TouchStripSetting` | Touch Strip `USER2` target & `bottom`/`top` range mapping. | `src/ui/screens/touchstrip/TouchStripScreen.cpp` |
| `utility.channelMapIn` | `CHANNEL MAPPING (MIDI IN)` | `utility` | `Full` | `SettingsList` | Per-track MIDI IN receive channel (`OFF`, `CH 1..16`). | `src/ui/screens/utility/SubPages.cpp` |
| `utility.channelMapOut` | `CHANNEL MAPPING (MIDI OUT)` | `utility` | `Full` | `SettingsList` | Per-track MIDI OUT transmit channel (`OFF`, `CH 1..16`). | `src/ui/screens/utility/SubPages.cpp` |
| `utility.midiPorts` | `MIDI PORTS` | `utility` | `Full` | `SettingsList` | Global clock-loss/latency + per-port IN/OUT/THRU/offset configuration. | `src/ui/screens/utility/SubPages.cpp` |
| `utility.audioDevice` | `AUDIO DEVICE` | `utility` | `Full` | `SettingsList` | Device info, SR, buffer size, parity mode, input latency, stretch engine. | `src/ui/screens/utility/SubPages.cpp` |
| `utility.outputMap` | `OUTPUT CHANNEL MAP` | `utility` | `Full` | `SettingsList` | Physical codec slot mapping (`MAIN`, `3/4`, `5/6`, `7/8`, `PHONES`, `AFS`). | `src/ui/screens/utility/SubPages.cpp` |
| `utility.library` | `LIBRARY LOCATIONS` | `utility` | `Full` | `SettingsList` | Sample library roots & USB mount locations. | `src/ui/screens/utility/SubPages.cpp` |
| `utility.touchCalibration` | `TOUCH CALIBRATION` | `utility` | `Full` | `TouchCalibrationView` | 4-corner resistive `DSX1128` touch calibration wizard (`WF-06`). | `src/ui/screens/utility/SubPages.cpp` |
| `utility.proDjLink` | `PRO DJ LINK / ABLETON LINK` | `utility` | `Full` | `SettingsList` | `eth0` IPv4 sync status (`LS_L_250_1`), `SYNC_GUARD`, `STAGE_LOCK`, Ableton Link (`WF-09`). | `src/ui/screens/utility/SubPages.cpp` |

---

## 3. Complete Registered Popup Inventory (`14` Popups via `APP_REGISTER_POPUP`)

| # | Popup ID | Kind | Title | Factory / Component | Source File |
| :---: | :--- | :--- | :--- | :--- | :--- |
| 1 | `bpmQuantize` | `Modal` | `BPM/QUANTIZE` | `BpmQuantizePanel` (includes live `LINE IN` `AudioInputBpmDetector` readout) | `src/ui/screens/bpmquantize/BpmQuantizeScreen.cpp` |
| 2 | `fx.select` | `Grid` | `SELECT FX` | `makeSelectFx` (insert & bus FX picker including `Plugin` & `Airwindows`) | `src/ui/screens/effects/EffectScreens.cpp` |
| 3 | `track.type` | `List` | `TRACK TYPE` | `kTrackTypeList` (`Sample`, `Thru`, `Midi`, `AS-1`, `Plugin`, `NestedRack`, `WarpedStem`, `LiveLooper`) | `src/ui/screens/trackmenu/TrackMenuScreen.cpp` |
| 4 | `track.midiChannel` | `List` | `SELECT CH` | `makeSelectCh` | `src/ui/screens/miditrack/MidiTrackScreen.cpp` |
| 5 | `midi.bankSelect` | `Setting` | `BANK SELECT` | `makeBankSelect` | `src/ui/screens/miditrack/MidiTrackScreen.cpp` |
| 6 | `midi.progChange` | `Setting` | `PROG CHANGE` | `makeProgChange` | `src/ui/screens/miditrack/MidiTrackScreen.cpp` |
| 7 | `as1.bankSelect` | `List` | `BANK SELECT` | `makeAs1Bank` | `src/ui/screens/miditrack/As1Popups.cpp` |
| 8 | `as1.progChange` | `List` | `PROG CHANGE` | `makeAs1Program` | `src/ui/screens/miditrack/As1Popups.cpp` |
| 9 | `plugin.select` | `List` | `SELECT PLUGIN` | `makeSelectPlugin` (unified CLAP + LV2 + Tier-S catalog) | `src/ui/screens/plugin/PluginScreen.cpp` |
| 10 | `plugin.presets` | `List` | `PRESETS` | `makePluginPresets` (bundled & user presets) | `src/ui/screens/plugin/PluginScreen.cpp` |
| 11 | `plugin.zss` | `List` | `IMPORT .ZSS` | `makeImportZss` (Zynthian snapshot import) | `src/ui/screens/plugin/PluginScreen.cpp` |
| 12 | `plugin.midifx` | `List` | `MIDI FX CHAIN` | `makeMidiFxMenu` (`MidiFxSlot[0..2]`) | `src/ui/screens/plugin/PluginScreen.cpp` |
| 13 | `plugin.sidechain` | `List` | `SIDECHAIN` | `makeSidechainMenu` (`SidechainRoute` picker) | `src/ui/screens/plugin/PluginScreen.cpp` |
| 14 | `utility.touchStrip.pitchRange` | `List` | `TOUCH STRIP SETTING (PITCH RANGE)` | `makePitchRange` (`1..12, 24` bipolar semitones) | `src/ui/screens/touchstrip/PitchRange.cpp` |

---

## 4. Signature Interactive Widgets & Diagnostic Views

- **`MagneticDragLock` (`src/ui/widgets/MagneticDragLock.h/.cpp`):** Single-touch resistive drag stabilizer for narrow mixer/fader lanes. Enforces `kMinHitLpx = 44.0f`, engages **`0.25×` Fine-Scrub** (`kFineScrubMultiplier = 0.25f`) when `SHIFT` is held or lateral finger drift exceeds **`64 lpx`** (`40 px` physical), applies `1.6 lpx` release deadband, and filters raw `3 ms` SPI contact jitter with **`4`-frame (`12 ms`) anti-bounce hysteresis**.
- **`SoftwareKeyboard` (`src/ui/widgets/SoftwareKeyboard.h/.cpp`):** `1280×256` on-screen keyboard docked at `y = 512` over the knob strip (`36` keys, `104×52` key cells, QWERTY + `123` symbol/digit layers + Shift). Wired to `Save As`, `Library Locations`, and **`BrowseScreen` (`FILTER TYPE = TEXT`)** (`WF-07`).
- **`SystemStatusScreen` (`utility.status`, `src/ui/screens/diag/SystemStatusScreen.cpp`):** 3 sub-views selectable via **`BAR 1..3`**, touch segmented tabs, or `Selector` (`SHIFT + Selector` on Tab 3):
  1. **`1: SYSTEM & AUDIO`:** OS/DSP CPU (activates UI-aware `LoadMeter` per-block sampling while visible, `RED-08`), overruns, DDR RSS/Peak, SoC thermal °C, audio SR/period/xruns, AFS `loopLive` / send+return peaks / polarity+latency + interactive `PING` trigger, CLAP/LV2/Tier-S counts, `NestedRack64` active voices & cell mask, and Pro DJ Link + Ableton Link peers.
  2. **`2: PAD, TOUCH & HAL` (`H-05` RO):** 16 raw pad ADCs (`GGF1685` valid range `48..504`), raw touch `RX[0x2c..0x2f]`, pots (`MASTER`/`DRIVE`/`HPF`) + TouchStrip, **`GPIO134` (`LMT`) & `GPIO133` (`SEL`) `[RAM SHADOW RO]`**, and `PanelStats` (`frames`, `badCrc`, `dropped`).
  3. **`3: LED & ENCODER`:** Live `P1..P6` + `Selector` turn deltas, last received control/source, and safe **`LED SWEEP` (`0..74` clamped)** via `LampBus` (auto-restored on destructor).
- **`NestedRackScreen` (`track.nestedRack`, `src/ui/screens/rack/NestedRackScreen.cpp`):** Implements 5-axis L1/L2 disambiguation (Bank accent banner + perimeter frame + Pad LED badge `A=Amber`, `B=Cyan`, `C=Magenta`, `D=Emerald` + breadcrumb + `>= 44 lpx` 1-tap Panic Exit button alongside `HOME`/`SCENE`/double-tap `TRACK`).

### 4.1 `SLICE` Mode Step Entry, Per-Slice RGB Lamps, `SET SLICE` Colour & `TOUCH STRIP` `REPEAT` Settings

- **`PadModes::Slice` Slice Selection & Held Override (`src/surface/PadModes.h:52-53, 73-82`, `src/surface/PadModes.cpp:50-81, 201-202, 220-231`):**
  - `PadModes::selectedSlice()` returns `-1` for note tracks or empty slice tables (`sliceCount <= 0`), otherwise clamps `selectedSlice_` to `[0, n - 1]`. Pressing a pad in `PadMode::Slice` resolves `sl = perf_.sliceForPad(scene, track, pad)` and sets `selectedSlice_ = sl`, `heldSlicePad_ = pad`; releasing clears `heldSlicePad_ = -1`.
  - `PadModes::activeSlice()` returns `perf_.sliceForPad(...)` for `heldSlicePad_` when a slice pad is actively held (or falls back to `selectedSlice()`), and `sync()` / `onModeKey()` clear `heldSlicePad_ = -1` and re-clamp `selectedSlice_` on track or mode changes.
- **Slice Step Entry & 1-Group Undo (`StepKeys::stepKey()` -> `Performer::toggleSliceStep()`):**
  - `InputRouter::route()` (`src/surface/InputRouter.cpp:208-209`) forwards `pads_.mode() == domain::PadMode::Slice` and `pads_.activeSlice()` into `StepKeys::stepKey(key, pressed, sliceMode, activeSlice)` (`src/surface/StepKeys.h:45`, `src/surface/StepKeys.cpp:53-80`).
  - When `sliceMode && activeSlice >= 0`, releasing a step key (without an encoder parameter-lock hold) calls `Performer::toggleSliceStep(scene, pattern, track, step, activeSlice)` (`src/domain/Performer.h:148`, `src/domain/Performer.cpp:442-480`), wrapping all edits in a single `edit::CommandGroup("SLICE STEP")`:
    - **Empty step (`Trig::Off`):** writes `Trig::Full` (or `Trig::Half` when `stepTrig_ == 2`, `velocity = 127`) + `SetStepLock(at, LockSlot::Slice, double(activeSlice))`.
    - **Existing step with a different slice (or no slice lock):** preserves the trig and overwrites `LockSlot::Slice` to `activeSlice`.
    - **Existing step matching `activeSlice` (`std::lround(existing->value) == activeSlice`):** sets `Trig::Off` and clears `LockSlot::Slice` (`std::nullopt`) in the same undo step.
- **Per-Slice RGB Pad & Step Lamps (`src/surface/LampModel.cpp:68-80`, `src/surface/LampRules.h:125, 129-130`, `src/surface/LampRules.cpp:146-200`, `src/surface/StepKeys.h:58-59`, `src/surface/StepKeys.cpp:113-185`):**
  - **Pads (`LampPadMode::Slice`):** `InputRouter::lamps()` sets `p.inSlices = (sl >= 0)`, `p.rgb = sl >= 0 ? ledColour(perf_.sliceColour(scene, selected, sl)) : 0`, and `p.selected = (sl >= 0 && sl == pads_.selectedSlice())`. `LampRules::padLamp()` returns `{}` (**off**) when `! p.inSlices`, and otherwise renders `on(p.rgb)` for the selected slice or `dim(p.rgb)` for unselected slices.
  - **Step Keys (`StepKeys::lamps()` -> 5-arg `sequenceStepLamps()`):** Each step `0..15` in `shownBar_` resolves `sl = perf_.stepSlice(curScene, curPattern, track, step)` and uses `ledColour(perf_.sliceColour(curScene, track, sl))` (`sl >= 0`) or `trackRgb` (`sl < 0`). Any lit step (`trig == 1 || trig == 2`) matching `activeSlice` while `sliceMode && activeSlice >= 0` is masked into `blinkMask` (`LampMode::BlinkSlow`), while `playStep` (`1..16`) still overrides to `on(lampcolour::white)`.
- **`SET SLICE` 6th Strip Column `COLOUR` (`src/gui/screens/setslice/SetSliceScreen.cpp:66-72, 208-215, 260-267, 446-448`, `src/gui/screens/setslice/SliceView.h:24`, `src/app/views/track/Slices.cpp:53-54, 100-102`, `src/domain/SliceEdits.h:106`, `src/domain/SliceEdits.cpp:293-308`):**
  - `SetSliceScreen` extends `kKeys[]` / `kColumns[]` with a 6th strip column `"slice.colour"` (`"COLOUR"`, `1..16` displayed as `col + 1` for palette `0..15`, default `1`), fed via `SliceView::colours[64]` from `SlicesPart` (`domain::slice::sliceColour()`).
  - Turning encoder 6 (`case 5`) dispatches `UiCommand{"slice.setColour", v.track, v.selected, ((cur + detents) % 16 + 16) % 16}` -> `domain::slice::setSliceColour()` (`Command` `"SLICE COLOUR"`, `Coalesce::No`).
- **`UTILITY -> PADS -> TOUCH STRIP` `REPEAT` Rows (`src/gui/screens/utility/SettingsList.cpp:170-177`, `src/gui/screens/utility/SettingsColumns.cpp:98-99, 235-236`, `src/app/SurfaceHost.cpp:200-201`, `src/app/UtilitySync.h:45`, `src/app/UtilitySync.cpp:32-33, 65-68`):**
  - **`REPEAT ZONES`** (`"ribbon.repeatZones"`): `kRepeatZones` = `{"4 (1/4-1/32)", "6 (+TRIPLET)", "8 (1/2-1/64)"}` (default `0`).
  - **`REPEAT PRIORITY`** (`"ribbon.repeatPriority"`): `kRepeatPriority` = `{"HELD PADS", "STRIP ACTS ON"}` (default `0`).
  - Both settings flow from `SurfaceHost::readSettings()` -> `SurfaceOptions` (`stripRepeatZones`, `stripRepeatPriority`, `src/surface/InputRouter.h:51-52`, `InputRouter.cpp:48-49`) -> `Performer` and from `UtilitySync::frame()` -> `ControlId::RibbonRepeatZones` / `ControlId::RibbonRepeatPriority` -> `engine::mod::Ribbon`.

### 4.2 Real `CPU USAGE` Status-Row Badge (`ui.showCpu`) & Per-Core `/proc/stat` Telemetry

- **Status-Row `CPU USAGE` Pipeline (`src/gui/screens/utility/SettingsList.cpp:184`, `SettingsColumns.cpp:231`, `src/app/UiRouter.h:75`, `src/app/Bootstrap.cpp:420`, `src/app/GuiHost.h:87-89`, `src/app/GuiHost.cpp:229-270, 281`):**
  - `Bootstrap.cpp:420` populates `AppContext::audio` (`const hal::AudioDevice*`) alongside `settings`.
  - `GuiHost::frame()` monitors `"ui.showCpu"` via `context_.settings->revision()` (`cpuSettingsRev_`). When enabled (`>= 0.5f`), it throttles sampling to **`>= 500.0 ms`** (`cpuAtMs_`), reads `context_.audio->stats().load`, clamps `std::lround(load * 100.0f)` to `[0, 100]`, formats `state.cpu` (`FixedText<16>`, `"%d%%"` or `"--"` if no audio device), sets `state.cpuHigh = (pct >= 75)`, and forces frame redraw via `cpuChanged` (`GuiHost.cpp:281`). When disabled, it clears `state.cpu` and `state.cpuHigh = false`.
  - `Shell::updateFrameModels()` (`src/gui/core/Shell.cpp:380-382`) forwards `state_.cpu.view()` and `state_.cpuHigh` (`src/gui/core/UiState.h:74-75`) into `StatusRow::set()`. `StatusRow::build()` (`src/gui/widgets/StatusRow.cpp:112-118`) renders `"CPU"` right-aligned to a fixed `"100%"` field width and colors the percentage with `p.warn` when `cpuHigh == true` (`>= 75%`).
- **Non-RT Per-Core `/proc/stat` Telemetry (`src/base/os/Cpu.h:18-44`, `src/base/os/linux/Cpu.cpp:18-54, 121-228`, `src/app/Bootstrap.cpp:474-509`):**
  - `base::os::ProcStatSample`, `CoreLoads`, `parseProcStat()`, `computeCoreLoads()`, and `readProcStat()` (`kMaxStatCores = 8`) compute overall and per-core utilization (`C0..C3`) strictly on non-RT threads (**NEVER called on the audio thread**), exposed through the DevConsole `"cpu"` command (`audio load ... dsp=%d, total %d%% C0:%d%% ...`).

---

## 5. E2E Wire-to-Glass User-Workflow Matrix (`WF-01` .. `WF-15`)

All 15 stage workflows verified under ADR-011 5-phase Wire-to-Glass rules (`Gesture -> State -> Lock-Free Wire -> Real HW/Persistence -> 800×480 Glass & 0..74 LEDs`):

| ID | Domain / Screen(s) | Deterministic Rejection Codes (`Bad Paths`) |
| :--- | :--- | :--- |
| **`WF-01`** | `mixer.afs` + Prophet-6 `DSF ASSY` (`RED-01`, `DSF-03`) | Silent return auto-falls back to `ModelProcessor`; HPF clamped `[4..3276]`; `GPIO133/134` strictly write-only (`H-05`). |
| **`WF-02`** | `Thru`, `sampling.live`, `BpmQuantizeScreen` (`RED-03`, `RED-09`) | Signal `< -45 dBFS` -> `NO SIGNAL`; unlinked `SSI2`/`SSI3` + `SSI3->SSI2->SSI1` stop avoids `imx-ssi.c:384` deadlock. |
| **`WF-03`** | `utility` -> `LCD BRIGHTNESS` (`RED-07`) | Range clamped `[1..5]` (`{0x13, 0x2c, 0x5b, 0x9e, 0xf8}`); `0` calls to `/sys/class/backlight/*` (`INV-MS-BL`). |
| **`WF-04`** | `Imx6Display` / `GlesRenderer` (`RED-02`, `SZ_16M`) | `ERR_VRAM_BUDGET_EXCEEDED` before `GL_OUT_OF_MEMORY`; clean `SIGTERM`/`SIGINT` -> `FBIOPAN_DISPLAY(0, 0)`. |
| **`WF-05`** | `USB STOP` (`RX[5] bit 6`, `PNL-06`) + Hot-Unplug | `ERR_USB_BUSY_RECORDING` while recording; audio in `mlock`ed DDR3 continues with `0` XRUNs on pull. |
| **`WF-06`** | `utility.touchCalibration` (`TCH-03`) | `ERR_INVALID_CALIBRATION` on collapsed corners; corrupt/absent file falls back to `940/72/87/866`. |
| **`WF-07`** | `track.browse` + `SoftwareKeyboard` + `dr_flac` (`DSP-03`) | `ERR_DECODE_FAILED` on corrupt/truncated `.flac` in `Core 1` (`0` XRUNs); `PFL` isolated from `MAIN 12/14`. |
| **`WF-08`** | `utility` -> `USB MASS STORAGE MODE` (`MID-02`) | `ERR_USB_HOST_MOUNTED` if `hostConfigured()` or playing; cleanly restores `g_midi2` on exit. |
| **`WF-09`** | `utility.proDjLink` (`LS_L_250_1`, `NET-01`) | Cable pull -> internal clock hold (`0` phase jump); anti-flood `<= 200 pkt/5 ms`; `SYNC_GUARD ±15%`; IPv4-only. |
| **`WF-10`** | `utility.status` (3 tabs, `RED-08`, `H-05`) | Destructive NAND/eMMC Service pages excluded; `LoadMeter` decimates when screen closed; LED sweep restored on exit. |
| **`WF-11`** | `track.nestedRack` (`#0 Nested Rack 64`, `INV-LTG-09`) | `ERR_CELL_MACHINE_EXCEEDS_DSP_BUDGET` on `#0/#3/#4/#5-poly`; `VoicePool48` protects `KickSub`; 1-tap Panic `< 1 frame`. |
| **`WF-12`** | `home` (`Split 8+8`), `mixer` (`MagneticDragLock`), `scatter`, `track.motion` | `ERR_RAM_BUDGET_EXCEEDED` (`> 720 MiB`); `NaN`/out-of-range P-Locks rejected (`INV-LTG-03`); `0` external mixer bindings. |
| **`WF-13`** | `sampling.live` (`#4 LiveLooper`) & `#3 WarpedStem` | Looper ceiling `64 MiB` auto-loops cleanly; corrupt stem yields silence + toast without XRUNs. |
| **`WF-14`** | `track.plugin` (CLAP/LV2/Tier-S + `.zss` + `.midnam`) | `ERR_INVALID_ZSS_SNAPSHOT`, `ERR_PLUGIN_ABI_INCOMPATIBLE`, `ERR_DSP_BUDGET_EXCEEDED` (`> 80%` DSP). |
| **`WF-15`** | `POWER` (`RX[5] bit 4`) + Standby / Recovery | `RX[62]` echo ignored; `0` `/dev/watchdog` opens; `TX[102]` HardMute -> `AlsaOutput::stop()` -> `fb0(0,0)` -> `TX[103]` Standby ACK. |
