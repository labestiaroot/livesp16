---
id: livesp16-atlas-03-ui-screens-workflows
title: "LiveSP16 Atlas 03 — UI Screens, Rendering Backends, Widgets & E2E Workflows"
version: "0.0.1"
parent: "./INDEX.md"
status: active
date: "2026-12-02"
clean_room_policy: "INV-FW-03"
---

# 03 — UI Screens, Rendering Pipeline & E2E Workflows

> **Parent Atlas:** [`INDEX.md`](./INDEX.md) · **Previous:** [`02-audio-dsp-and-plugins.md`](./02-audio-dsp-and-plugins.md) · **Next:** [`04-hal-storage-network-and-formats.md`](./04-hal-storage-network-and-formats.md)

---

## 1. Rendering Architecture (`800×480` Physical / `1280×768` Logical Canvas, `0% JUCE`)

All screens render through a declarative `DrawList` (`src/gui/render/DrawList.h`) authored on a `1280×768` logical pixel (`lpx`) coordinate space and uniformly scaled (`gui::CanvasTransform::fit()`, `src/gui/render/Renderer.h`) onto the `800×480 RGB565` `CWX4352` LVDS0 LCD (`0.625` / `1.6×` ratio). `gui::Navigator` (`src/gui/core/Navigator.h`) enforces a cycle-free parent breadcrumb chain (`kMaxDepth = 8`, root = `"home"`, `64` remembered focus slots), while `gui::Shell` (`src/gui/core/Shell.h/.cpp`) owns `StatusRow`, `ContextBar`, `KnobStrip`, and the modal popup stack with zero per-frame allocations after warm-up.

| Renderer / Surface | Implementation (`src/gui/render/` + `src/platform/`) | Target & VRAM / CPU Profile |
| :--- | :--- | :--- |
| **`GlesRenderer` (`gles2`)** | `src/gui/render/GlesRenderer.cpp` + `Imx6Display::createGles2()` (`src/platform/imx6/display/Imx6Display.cpp`) + `EglSurface` (`src/platform/shared/linux/display/EglSurface.cpp`) | **Primary i.MX6Q hardware backend (`render=gles2` default when `analogLoop == true`, `Bootstrap.cpp:329-330`).** Dynamically loads `libGAL-fb.so -> libEGL-fb.so -> libGLESv2-fb.so.2.0.0` via `base::os::DynLib::open()` (`0` X11/GL `DT_NEEDED`). Pre-allocates a **3-slot VBO ring** (`kVboSlots = 3`, `kInitialVboBytes = 64 KiB`, `kMaxVboBytesPerSlot = 256 KiB` -> **`768 KiB <= 1 MiB`** inside Vivante `GC2000` `SZ_16M` `16 MiB` pool; `<= 9.64 MiB` total budget) using `GL_STREAM_DRAW`, `" vbo=3"`/`" vbo=off"` in `describe()`, `deleteBuffers` in `~GlesRenderer()`, and dual fallback to client-side vertex arrays. Under **`D1.9`**, `Imx6Display::negotiateFbPages()` and `restore()` enforce zero `FBIOPUT_VSCREENINFO` virtual-height resizing, preserving boot-time `Xfbdev :0` DMA `smem_start` for clean `SHIFT+STOP → bootmenu → EP085_Main_R` display handoff (sets `FB_MULTI_BUFFER="1"` when single-buffered so Vivante `libEGL-fb` never triggers virtual resizing). `Imx6Display::restore()` (`RED-02`) clears `/dev/fb0`, runs `FBIOPAN_DISPLAY(0, 0)`, and waits for `FBIO_WAITFORVSYNC`. |
| **`SoftRasterizer` (`soft`)** | `src/gui/render/SoftRasterizer.cpp` + `Damage.h` + `GlyphAtlas` (`resources/atlas/*.bin`) + `FbSoftSurface` / `X11Window` / `WaylandWindow` | Default Linux desktop CPU renderer (`render=soft`) and automatic fallback when GLES2 cannot initialize (`Loop::Loop()`). Uses dirty-rect `Damage` tracking (`presentRects`) and pre-baked glyph atlases (`0.625` & `1.0`). |
| **`OffscreenRenderer`** | `src/gui/render/OffscreenRenderer.cpp` + `makeMemoryPresenter()` (`Renderer.h`) | Headless `APP_PLATFORM=headless` renderer for automated snapshot tests (`screenshot=<file>.ppm`) and CI `smoke-boot.sh`. |

---

## 2. Complete Screen Inventory (`58` Records / `50` Unique IDs)

> **Source Parity (`src/gui/screens/`):** `58` screen registrations across **`50` unique screen IDs** (the `8` `utility.*` category descriptors in `src/gui/screens/utility/Categories.h` are registered alongside the `utility` root in `SettingsList.cpp:1418-1434`), **`35` registered popups**, and **`91` catalogued parameters** (`src/params/catalogue.def`). Mixer `ChannelStrip` preserves stock proportions (selective sync excludes upstream `ea2a485`).

### 2.1 Root, Performance & Mixer Screens (`11` Screens)

| Screen ID | Title | Parent | Body Template | Body Component | Source File |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `home` | `HOME` | *(root)* | `ContentMeter` | `TrackTile` | `src/gui/screens/home/HomeScreen.cpp:189` |
| `track.menu` | `TRACK MENU` | `home` | `Full` | `ModuleCard` | `src/gui/screens/trackmenu/TrackMenuScreen.cpp:920` |
| `trackSetting` | `TRACK SETTING` | `home` | `ContentMeter` | `TrackTile` | `src/gui/screens/tracksetting/TrackSettingScreen.cpp:20` |
| `mixer` | `MIXER` | `home` | `RailContentMeters2` | `ChannelStrip` | `src/gui/screens/mixer/MixerScreen.cpp:476` |
| `mixer.afs` | `ANALOG FILTER` | `mixer` | `Full` | `AfsProcessorPage` | `src/gui/screens/mixer/AfsProcessorScreen.cpp:118` |
| `mixer.busFx` | `MASTER/SEND FX` | `mixer` | `Full` | `EffectPanel` | `src/gui/screens/effects/EffectScreens.cpp:876` |
| `mixer.output` | `OUTPUT SETTING` | `mixer` | `RailContentMeters2` | `OutputStrips` | `src/gui/screens/output/OutputScreen.cpp:352` |
| `sceneManager` | `SCENE MANAGER` | `home` | `RailContent` | `SceneManager` | `src/gui/screens/scenemanager/SceneManagerScreen.cpp:1226` |
| `arranger` | `ARRANGER` | `home` | `RailContentMeter` | `DataTable` | `src/gui/screens/arranger/ArrangerScreen.cpp:563` |
| `project` | `PROJECT` | `home` | `Full` | `ProjectList` | `src/gui/screens/project/ProjectScreen.cpp:711` |
| `project.renderAudio` | `RENDER AUDIO` | `project` | `Grid` | `RenderAudio` | `src/gui/screens/render/RenderScreen.cpp:455` |

### 2.2 Project Sub-Pages & Track Context Screens (`20` Screens)

| Screen ID | Title | Parent | Body Template | Body Component | Source File |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `project.open` | `OPEN PROJECT` | `project` | `Full` | `ProjectTable` | `src/gui/screens/project/ProjectScreen.cpp:719` |
| `project.delete` | `DELETE PROJECT` | `project` | `Full` | `ProjectTable` | `src/gui/screens/project/ProjectScreen.cpp:727` |
| `project.importScene` | `IMPORT SCENE` | `project` | `Full` | `ProjectTable` | `src/gui/screens/project/ProjectScreen.cpp:735` |
| `track.playback` | `PLAYBACK` | `track.menu` | `RailContent` | `WaveformEditor` | `src/gui/screens/playback/PlaybackScreen.cpp:295` |
| `track.playback.setSlice` | `SET SLICE` | `track.playback` | `RailContent` | `SliceEditor` | `src/gui/screens/setslice/SetSliceScreen.cpp:439` |
| `track.playback.setScale` | `SET SCALE` | `track.playback` | `RailContent` | `ScaleMap` | `src/gui/screens/setscale/SetScaleScreen.cpp:127` |
| `track.setScaleMidi` | `SET SCALE` | `track.menu` | `RailContent` | `ScaleMap` | `src/gui/screens/setscale/SetScaleScreen.cpp:135` |
| `track.ampEnvelope` | `AMP ENVELOPE` | `track.menu` | `RailContent` | `EnvelopeEditor` | `src/gui/screens/ampenvelope/AmpEnvelopeScreen.cpp:286` |
| `track.lfo` | `LFO` | `track.menu` | `RailContent` | `LfoGraph` | `src/gui/screens/lfo/LfoScreen.cpp:291` |
| `track.fx1` | `FX1` | `track.menu` | `Full` | `EffectPanel` | `src/gui/screens/effects/EffectScreens.cpp:860` |
| `track.fx2` | `FX2` | `track.menu` | `Full` | `EffectPanel` | `src/gui/screens/effects/EffectScreens.cpp:868` |
| `track.plugin` | `PLUGIN` | `track.menu` | `Full` | `PluginPage` | `src/gui/screens/plugin/PluginPageScreen.cpp:370` |
| `track.browse` | `BROWSE` | `track.menu` | `RailContent` | `ListTable` | `src/gui/screens/browse/BrowseScreen.cpp:418` |
| `track.sequence` | `SEQUENCE` | `track.menu` | `Grid` | `StepGrid` | `src/gui/screens/sequence/SequenceScreen.cpp:458` |
| `track.motion` | `MOTION` | `track.menu` | `Full` | `MotionEditor` | `src/gui/screens/motion/MotionScreen.cpp:764` |
| `track.note` | `MIDI NOTE` | `track.menu` | `Full` | `PianoKeyboard` | `src/gui/screens/miditrack/MidiTrackScreen.cpp:277` |
| `track.cc1` | `MIDI CC1` | `track.menu` | `Full` | `CcCards` | `src/gui/screens/miditrack/MidiTrackScreen.cpp:285` |
| `track.cc2` | `MIDI CC2` | `track.menu` | `Full` | `CcCards` | `src/gui/screens/miditrack/MidiTrackScreen.cpp:293` |
| `sampling.edit` | `SAMPLING/EDIT` | `track.menu` | `RailMeterContent` | `SamplingEditor` | `src/gui/screens/sampling/SamplingEditScreen.cpp:626` |
| `sampling.live` | `LIVE SAMPLING` | `track.menu` | `RailMeterContent` | `RingView` | `src/gui/screens/sampling/LiveSamplingScreen.cpp:317` |

### 2.3 `UTILITY` Categories & Sub-Pages (`19` Unique IDs / `27` Records)

| Screen ID | Title | Parent | Body Template | Body Component | Source File |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `utility.playback` | `PLAYBACK` *(2 entries)* | `utility` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsList.cpp:1419,1428` |
| `utility.sync` | `SYNC` *(2 entries)* | `utility` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsList.cpp:1419,1428` |
| `utility.midi` | `MIDI` *(2 entries)* | `utility` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsList.cpp:1419,1428` |
| `utility.pads` | `PADS & STRIP` *(2 entries)* | `utility` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsList.cpp:1419,1428` |
| `utility.audio` | `AUDIO` *(2 entries)* | `utility` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsList.cpp:1419,1428` |
| `utility.display` | `DISPLAY` *(2 entries)* | `utility` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsList.cpp:1419,1428` |
| `utility.system` | `SYSTEM` *(2 entries)* | `utility` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsList.cpp:1419,1428` |
| `utility.info` | `INFORMATION` *(2 entries)* | `utility` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsList.cpp:1419,1428` |
| `utility.channelMapIn` | `CHANNEL MAPPING (MIDI IN)` | `utility.midi` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsList.cpp:1429` |
| `utility.channelMapOut` | `CHANNEL MAPPING (MIDI OUT)` | `utility.midi` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsList.cpp:1430` |
| `utility.midiPorts` | `MIDI PORTS` | `utility.midi` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsList.cpp:1431` |
| `utility.controllers` | `CONTROLLERS` | `utility.midi` | `Full` | `ControllersPage` | `src/gui/screens/controllers/ControllerPages.cpp:476` |
| `utility.audioDevice` | `AUDIO DEVICE` | `utility.audio` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsList.cpp:1432` |
| `utility.outputMap` | `OUTPUT CHANNEL MAP` | `utility.audio` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsList.cpp:1433` |
| `utility.library` | `LIBRARY LOCATIONS` | `utility.system` | `Full` | `SettingsList` | `src/gui/screens/utility/SettingsList.cpp:1434` |
| `utility.keyboardMap` | `KEYBOARD MAP` | `utility.system` | `Full` | `KeyboardMapPage` | `src/gui/screens/controllers/ControllerPages.cpp:484` |
| `utility.touchCalibration` | `TOUCH PANEL CALIBRATION` | `utility.display` | `Full` | `TouchCalibration` | `src/gui/screens/touchcal/TouchCalibrationScreen.cpp:108` |
| `utility.touchStrip.user1` | `TOUCH STRIP SETTING (USER1)` | `utility.pads` | `RailContent` | `TouchStripSetting` | `src/gui/screens/touchstrip/TouchStripScreen.cpp:296` |
| `utility.touchStrip.user2` | `TOUCH STRIP SETTING (USER2)` | `utility.pads` | `RailContent` | `TouchStripSetting` | `src/gui/screens/touchstrip/TouchStripScreen.cpp:304` |

*(Plus `utility` hub root `SettingsHub` registered at `SettingsList.cpp:1419`, `parent: "home"`.)*

---

## 3. Complete Registered Popup Inventory (`35` Popups in `src/gui/`)

| # | Popup ID | Title | Source File |
| :---: | :--- | :--- | :--- |
| 1 | `bpmQuantize` | `BPM/QUANTIZE` (`BpmQuantizePanel`) | `src/gui/screens/bpmquantize/BpmQuantizeScreen.cpp:351` |
| 2 | `fx.select` | `SELECT FX` | `src/gui/popups/FxSelect.cpp:179` |
| 3 | `fx.pluginSelect` | `SELECT EFFECT PLUGIN` | `src/gui/popups/FxSelect.cpp:181` |
| 4 | `plugin.presets` | `PRESETS` (`PresetBrowser`) | `src/gui/screens/plugin/PluginPresets.cpp:19` |
| 5 | `track.type` | `TRACK TYPE` | `src/gui/popups/TrackPopups.cpp:248` |
| 6 | `track.midiChannel` | `SELECT CH` | `src/gui/popups/TrackPopups.cpp:249` |
| 7 | `midi.bankSelect` | `BANK SELECT` | `src/gui/popups/TrackPopups.cpp:250` |
| 8 | `midi.progChange` | `PROG CHANGE` | `src/gui/popups/TrackPopups.cpp:251` |
| 9 | `as1.bankSelect` | `BANK SELECT` | `src/gui/popups/TrackPopups.cpp:252` |
| 10 | `as1.progChange` | `PROG CHANGE` | `src/gui/popups/TrackPopups.cpp:253` |
| 11 | `plugin.select` | `SELECT PLUGIN` | `src/gui/popups/TrackPopups.cpp:254` |
| 12 | `track.source` | `THRU SOURCE` | `src/gui/popups/SourcePopup.cpp:507` |
| 13 | `sampling.source` | `SAMPLING SOURCE` | `src/gui/popups/SourcePopup.cpp:508` |
| 14 | `scale.type` | `SCALE` | `src/gui/popups/TrackScreenPopups.cpp:374` |
| 15 | `midi.scale.type` | `SCALE` | `src/gui/popups/TrackScreenPopups.cpp:375` |
| 16 | `lfo.shape` | `SHAPE` | `src/gui/popups/TrackScreenPopups.cpp:376` |
| 17 | `env.setting` | `SETTING` | `src/gui/popups/TrackScreenPopups.cpp:377` |
| 18 | `lfo.setting` | `SETTING` | `src/gui/popups/TrackScreenPopups.cpp:378` |
| 19 | `slice.grid` | `GRID SLICE` | `src/gui/popups/TrackScreenPopups.cpp:379` |
| 20 | `lfo.destination` | `DESTINATION` | `src/gui/popups/TrackScreenPopups.cpp:380` |
| 21 | `motion.addParameter` | `ADD PARAMETER` | `src/gui/popups/TrackScreenPopups.cpp:381` |
| 22 | `browse.filterType` | `FILTER TYPE` | `src/gui/popups/TrackScreenPopups.cpp:382` |
| 23 | `browse.setting` | `SETTING` | `src/gui/popups/TrackScreenPopups.cpp:383` |
| 24 | `sampling.discard` | `Unsaved recording` | `src/gui/popups/TrackScreenPopups.cpp:384` |
| 25 | `sampling.editList` | `EDIT` | `src/gui/popups/TrackScreenPopups.cpp:385` |
| 26 | `sampling.saveSelection` | `SAVE SELECTION` | `src/gui/popups/TrackScreenPopups.cpp:386` |
| 27 | `utility.channelMapReset.in` | `CHANNEL MAPPING RESET` | `src/gui/popups/UtilityPopups.cpp:193` |
| 28 | `utility.channelMapReset.out` | `CHANNEL MAPPING RESET` | `src/gui/popups/UtilityPopups.cpp:195` |
| 29 | `utility.library.add` | `ADD LOCATION` | `src/gui/popups/UtilityPopups.cpp:197` |
| 30 | `utility.library.remove` | `LIBRARY LOCATIONS` | `src/gui/popups/UtilityPopups.cpp:199` |
| 31 | `utility.touchStrip.select` | `SELECT PARAMETER` | `src/gui/popups/UtilityPopups.cpp:201` |
| 32 | `utility.touchStrip.delete` | `DELETE` | `src/gui/popups/UtilityPopups.cpp:203` |
| 33 | `utility.controllers.profile` | `PROFILE` | `src/gui/popups/UtilityPopups.cpp:205` |
| 34 | `utility.controllers.learnControl` | `LOGICAL CONTROL` | `src/gui/popups/UtilityPopups.cpp:207` |
| 35 | `utility.touchStrip.pitchRange` | `TOUCH STRIP SETTING (PITCH RANGE)` | `src/gui/popups/PitchRange.cpp:80` |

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
