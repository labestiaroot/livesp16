---
id: ADR-TWL-04
title: "ADR-TWL-04: UI ContextBar, Dual 4x4 SceneView, 2-Step Pad Flow, 3-Scope Pattern Switching, Ableton Device View & GPU Budget"
type: architecture-decision
status: accepted
date: 2026-12-04
target_profile: livesp16-twl-v4.2 / vivante-gc2000-fb
tags:
  - adr
  - adr-twl-04
  - gui
  - context-bar
  - scene-view
  - track-view
  - device-view
  - gles2
  - fb1
---

# ADR-TWL-04: UI ContextBar, Dual 4x4 SceneView, 2-Step Pad Flow, 3-Scope Pattern Switching, Ableton Device View & GPU Budget

> **Decision ID:** `ADR-TWL-04`  
> **Status:** `Accepted (Binding — Wave 0 Inception, PR-TWL-00)`  
> **Date:** `2026-12-04`  
> **Author:** `chief-architect` (Tier 1)  
> **Companions:** `ADR-TWL-01` (16×16 Model & 3-Scope Patterns) · `ADR-TWL-02` (DeviceChain & DSP) · `ADR-TWL-03` (Engine & Bitmasks)  
> **Hardware Gates:** `INV-MS-BL` (`/dev/backlight` `156:0`, NEVER `/sys/class/backlight/backlight*`) · `Vivante GC2000 -fb` (`800×480 RGB565`, `SZ_16M`) · **Core 0 `<= 25% @ 60 FPS`**

---

## 1. Context & Architectural Drivers

The baseline `gui` module (`src/gui/core/Layout.h`, `ScreenSpec.h`, `Shell.h`, `src/gui/render/GlesRenderer.cpp`) renders a `1280×768 lpx` canvas scaled onto the SP-16's `800×480` RGB565 panel (`/dev/fb0` + `/dev/fb1` overlay) under strict DAG isolation (`gui -> ["base", "viewmodel", "params", "hal"]`, zero direct `model/` or `engine/` includes).

Supporting the Two-Layer `16×16` architecture (`ADR-TWL-01`), `DeviceChain` (`ADR-TWL-02`), and 3-scope pattern switching (`Global`/`Scene`/`Track`) requires:
1. A streamlined `ContextBar` exposing transport, tempo/quantize, device count, song, and utility in one glance.
2. A Dual `4×4 | 4×4` `SceneView` unifying Layer 1 Tracks and Layer 2 Rack Buses without stealing hardware pads inside `TrackView`.
3. Replacing legacy `FX1/FX2/MIXER` buttons in `TrackView` with an Ableton-style Device Chain Preview Strip and horizontal `DeviceView`.
4. Keeping `Role::Ui` + `Role::Render` within `<= 25%` CPU on **Core 0 at `60 FPS`**.

---

## 2. Decision 1 — Redesigned `ContextBar` (`Layout.h` `1280×768 lpx`, `4 lpx` Grid)

Preserve `statusRow` (`y 0–40`), `contextBar` (`y 40–136`, `ctlY = 52`, `ctlH = 72`), `body` (`y 136–648`), and `knobStrip` (`y 648–768`), keeping all rects multiples of `4 lpx` (`onGrid()`, `>= 44 lpx` touch height):

| Slot | Control / Label | `Layout.h` Geometry (`1280×768 lpx`) | Interaction & Binding |
| :--- | :--- | :--- | :--- |
| **`slotA`** | `BACK` / `SCENE` | `x=16, w=96, y=52, h=72` | Returns up parent chain (`Navigator::back()`) or opens `SceneManager` on top-level |
| **`TEMPO·Q`** | `BPM · QUANTIZE` | `x=120, w=256, y=52, h=72` | Displays BPM (`120.0`) + Pattern/Pad Quantize (`1/16`); tap opens `BpmQuantize` popup |
| **`POS`** | `BAR:BEAT:STEP · SCN/PAT` | `x=384, w=416, y=52, h=72` | Live `001:01:01` readout + active `SCN nn · PAT nn` + `PatternScope` badge (`GLB`/`SCN`/`TRK`) |
| **`DEVICES (N)`** | `DEVICES (N)` Pill | `x=808, w=152, y=52, h=72` | Shows active non-bypassed device count `(N)` for selected Track/Rack/Send/Master; opens/toggles `DeviceView` |
| **`SONG`** | `SONG` Menu Button | `x=968, w=144, y=52, h=72` | Opens `ArrangerScreen` |
| **`UTILITY`** | `UTILITY` Menu Button | `x=1120, w=144, y=52, h=72` | Opens `SettingsHub` (`Utility`) |

*(When a screen/popup presents a `PresetOwner` slot or `TrackTypeBypass` context, `slotE` cleanly switches to the contextual preset card or `TrackType + Bypass` pair while preserving `slotA` and `TEMPO·Q`.)*

---

## 3. Decision 2 — `SceneView` Dual `4×4 | 4×4` & 2-Step Pad Flow

### 3.1 Dual `4×4 | 4×4` Body Layout (`BodyTemplate::Full`, `16..1264 × 152..632`)
`SceneView` replaces the single-grid `HomeScreen` as the primary performance workspace:
- **Left Half (`x=16, w=616` — `4×4` Track Grid `T1..T16`):**
  - Each tile (`148×108 lpx`, `8 lpx` gap, `4 lpx` aligned) displays track number/name, type badge (`SMPL`/`THRU`/`MIDI`/`AS-1`/`PLGN`), active pattern badge (`P01..P16`), routed `RackBus` tag (`R01..R16` or `MST`), mute/solo indicator, trigger flash, and post-fader mini-meter.
- **Right Half (`x=648, w=616` — `4×4` Rack Bus Grid `R1..R16`):**
  - Each tile (`148×108 lpx`, `8 lpx` gap, `4 lpx` aligned) displays `R1..R16` name, assigned track count, active `DeviceChain` badge (`0..4` devices), mute/solo indicator, and bus peak meter.

### 3.2 Two-Step Pad Navigation Flow & Pad Freedom Inside `TrackView`
1. **In `SceneView`:**
   - **Step 1 (`Pad Escena`):** Pressing `SCENE` + Pad `1..16` selects the target Scene `1..16`.
   - **Step 2 (`Pad Track -> TrackView`):** Tapping a Track/Rack tile on touch (or pressing Track-select pad gesture) focuses that Track/Rack; confirming entry opens `TrackView` (for Tracks) or `RackView` (for RackBuses).
2. **Inside `TrackView` (Pads 100% Free):**
   - Once inside `TrackView`, the `16` physical pads are **never hijacked for track/scene navigation** — they remain dedicated to live sample triggering, chromatic `PadScale`, `Slice`, or `16-Level` performance via `surface::PadModes` -> MPSC fast-path.
3. **`PADMODE MUTE`:**
   - Toggling hardware `MUTE` enters `UiState::PadMuteView::Mute` (`StatusRow` displays `MUTE`), letting pads `1..16` toggle `Track` mutes (or `RackBus` mutes when `Rack` layer is active). Holding `MUTE` enters `PadMuteView::Solo` for instant soloing.

---

## 4. Decision 3 — `HOME` Hardware Key → 2-Level Mixer (`Tracks` ↔ `Racks + Send/Master`)

Pressing the physical `HOME` key navigates to (or toggles levels inside) the **2-Level Mixer** (`BodyTemplate::RailContentMeters2`):
- **Level 1 (`TRACKS 1–16`):** 16 vertical channel strips (fader, pan, send level, mute/solo, `RackBus` destination selector, peak/clip meter).
- **Level 2 (`RACKS 1–16 + SEND + MASTER`):** 16 `RackBus` fader strips + Send Return strip + Master strip + dual bus meters (`meter` + `meter2`).
- The narrow left rail (`railNarrowW = 144 lpx`) provides 1-tap switching between `TRACKS` and `RACKS/BUS`, `OUTPUT SETTING`, and `AFS` routing.

---

## 5. Decision 4 — `PATTERN + STEP 1..16` 3-Scope Switching

Hardware chord `PATTERN` (held) + `STEP 1..16` (`surface::StepKeys` / `KeyChords`) dispatches a `UiCommand` whose target scope follows `PatternScope` (`ADR-TWL-01`):
- **`Global`:** Requests pattern `1..16` on `ProjectSettings::currentPattern` (all tracks switch quantized).
- **`Scene`:** Requests pattern `1..16` on `Scene::scenePattern` for the active scene.
- **`Track`:** Requests pattern `1..16` on `Scene::trackPatterns[selectedTrack - 1]` for the active track only.
- `SHIFT + PATTERN` (or tapping the scope pill in `POS`) cycles `Global -> Scene -> Track` and updates the `ContextBar` scope badge immediately.

---

## 6. Decision 5 — `TrackView` Chain Preview Strip & Ableton-Style `DeviceView`

- **`TrackView` Space Reclamation:** Legacy `TrackMenuScreen` dedicated 3 rail/grid tiles to `FX1`, `FX2`, and `MIXER`. `TrackView` reclaims that region into a horizontal **Device Chain Preview Strip** (`6` compact device cards for Tracks, `4` for Racks/Send, `6` for Master), showing each slot's device name, bypass dot, active/idle indicator, and `+` add button.
- **Ableton-Style Horizontal `DeviceView`:**
  - Selecting any card in the preview strip (or pressing `DEVICES (N)` in `ContextBar`) opens `DeviceView`.
  - **Top Horizontal Chain Breadboard:** Shows serial left-to-right signal flow (`Slot 1 -> Slot 2 -> ... -> Slot N`) with 1-tap slot selection, `Bypass` toggle, `◀/▶` reorder (`edit::Exchange`), `Delete`, and `+ Add` (`fx.select` popup).
  - **Expanded Device Card:** Displays the selected device's live visual (`ParametricEQ` SPSC FFT spectrum + SVF curve, `StudioComp` GR meter + knee curve, `AutoFilter` ZDF response, `MultiDelay`/`MultiReverb` 6-algorithm selector + decay/tap readout, `Saturator` curve, or CLAP `org.sixteen.screen/1` & `/2` page) mapped 1:1 to the `6` hardware encoders (`KnobStrip` `column(0..5)`).

```mermaid
stateDiagram-v2
    [*] --> SceneView: Boot / SCENE
    SceneView --> TrackView: 2-Step Pad / Touch Track Tile
    SceneView --> RackView: Touch Rack Tile R1..R16
    TrackView --> DeviceView: Tap Chain Preview / DEVICES(N)
    RackView --> DeviceView: Tap Chain Preview / DEVICES(N)
    DeviceView --> TrackView: BACK
    SceneView --> Mixer2Level: HOME
    Mixer2Level --> SceneView: HOME / BACK
```

---

## 7. Decision 6 — VBO 3-Slot Ring, `/dev/fb1` Overlay & Core 0 GPU Budget (`<= 25% @ 60 FPS`)

1. **VBO 3-Slot Ring (`src/gui/render/GlesRenderer.cpp`):**
   - `kVboSlots = 3`, `kMaxVboBytesPerSlot = 256 KiB` -> **`768 KiB <= 1 MiB`** total VBO footprint inside Vivante `GC2000` `SZ_16M` pool.
   - 4 branchless GLSL shaders (`Solid`, `Glyph`, `Image`, `Rounded` SDF) avoid GPU fragment branch stalls.
   - `Damage` tracking (`Shell::dirty(nowMs)`) skips VBO upload and `eglSwapBuffers` whenever UI state and meters are unchanged.
2. **`/dev/fb1` Hardware Overlay (`Imx6Overlay`, `DISP3 FG`):**
   - `/dev/fb1` handles high-frequency transparent overlays (60 FPS `ParametricEQ` FFT spectrum, waveform playhead cursor, transient toast/caution banners) using `IPUv3` hardware alpha/color-key compositing so static `/dev/fb0` chrome is not re-rasterized every frame.
   - Degrades cleanly (`available() == false`) on host X11/headless builds.
3. **Core 0 Performance & Hardware Safety Ceilings:**
   - Combined `Role::Ui` + `Role::Render` CPU usage on **Core 0 MUST remain `<= 25%` at `60 FPS`** (`16.67 ms` period).
   - Zero per-frame heap allocation after warm-up; all strings use `FixedText<N>` or static `std::string_view`.
   - Backlight uses `/dev/backlight` (`156:0`, `ioctl 0x40047000UL`, steps `{0x13, 0x2c, 0x5b, 0x9e, 0xf8}`), strictly forbidding `/sys/class/backlight/backlight*` (`INV-MS-BL`).

---

## 8. Verification & Acceptance Criteria (Wave 1+)

- `check-deps.py` = `0` (`gui -> [base, viewmodel, params, hal]`).
- `tests/unit/gui` verifies `Layout::onGrid()` and `insideTemplate()` for all `ContextBar`, `SceneView`, `TrackView`, `DeviceView`, and `Mixer2Level` rects, `2-step` pad flow, `PADMODE MUTE`, and 3-scope `PATTERN + STEP` command dispatch.
- Host `OffscreenRenderer` snapshots + `armel` `/dev/fb0` + `/dev/fb1` benchmarks verify `<= 768 KiB` VBO ring and Core 0 `<= 25% @ 60 FPS`.
