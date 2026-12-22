# Product Requirements Document (PRD): `SP16:LIVE` `PR-D2` — UI Overhaul, Pioneer Industrial Rigid Grammar & `Devices Matrix` (`BUSES`)

> **Document ID:** `PRD-PR-D2-UI-OVERHAUL` · **Product:** `SP16:LIVE` (`projects/livesp16/`, App ID `org.livesp16.app`, `AGPL-3.0-only`, Pure C++20, **`0% JUCE`**)  
> **Branch / PR Target:** `feat/d2-ui-overhaul-matrix` (base `two-layer @ ce740378`) → **`PR #49`** · **Wave:** `Wave 0 (Inception & Spec-First)`  
> **Display Surface & Grid:** Native hardware `800×480 px` LCD mapped `1:1.6` from **`1280×768 lpx`** logical canvas under strict **`4 lpx` grid alignment** (`static_assert(layout::onGrid)` `100%` across all `54` screens)  
> **Hardware Target:** Pioneer DJ TORAIZ SP-16 (`NXP i.MX6Quad`, `4× Cortex-A9 @ 996 MHz`, `Vivante GC2000` OpenGL ES 2.0 `fbdev`, `1 GiB DDR3` / `1,016,612 KiB`, `armel softfp <= GLIBC_2.13`)  
> **Screen Scope:** `52` existing registered `ScreenSpec` IDs + `1` new screen (`device.matrix` / `BUSES`) + `xyfx` (`PR #99`) = **`54` total screens** (`45` registered `PopupSpec` popups, `24` FX descriptors, `5` lazy-instantiated legacy screens, certified dynamically via `catalog.json`)  
> **Parent Specification:** [`PRD-SP16-LIVE-V5-MULTIRACK.md`](./PRD-SP16-LIVE-V5-MULTIRACK.md) · **Workflow Companion:** [`USER-WORKFLOW-MATRIX-PR-D2.md`](./USER-WORKFLOW-MATRIX-PR-D2.md)  
> **Clean-Room & Safety Policy:** `INV-FW-03` (zero dm-crypt key names/bytes, zero RFC 1918 LAN IPs, zero absolute host paths — repo-relative or `${WORKSPACE_ROOT}` only) · `sp16_safety_preflight` mandatory gate

---

## 1. Executive Summary & Measurable Objectives (`800×480 px` / `1280×768 lpx`)

`PR-D2` (`UI Overhaul & Devices Matrix`) overhauls the entire `SP16:LIVE` presentation, layout, modal architecture, and live performance ergonomics across all **`53` screens**, global bars, and popups. It replaces soft web-derived styling (`6–12 lpx` corner radii, wide static chrome, duplicated digital knobs, debug helper subtitles, and fragmented FX management) with a unified **Pioneer DJ / TORAIZ Industrial Rigid Grammar (`D-18`)**, a single canonical dark studio palette **`TORAIZ PRO STUDIO` (`D-19`)** backed by a zero-allocation `ThemeStyle` contract, a **`208 lpx` compact global chrome (`D-01`)** with automatic `KnobStrip` collapse (`D-02`), an asymmetric Dual `4×4` `SceneView` (`D-04`), a direct-over-VU `Mixer` (`D-07`), and the new **`device.matrix` (`BUSES`)** 4-tab unified FX & Output patchbay screen (`D-06`).

### 1.1 Measurable Product Objectives & Hardware SLAs

| Dimension | Baseline (`two-layer @ ce740378`) | `PR-D2` Target (`PR #49`) | Verification Method |
| :--- | :--- | :--- | :--- |
| **Global Chrome Footprint** | `256 lpx` (`Status 40 + Context 96 + Strip 120`) | **`208 lpx`** (`Status 32 + Context 80 + Strip 96`), **`+48 lpx`** body (`528 lpx` usable) | `static_assert` in `src/gui/core/Layout.h` + `test_layout` |
| **Parameterless Body Gain** | `480 lpx` usable even with empty `KnobStrip` | **`624 lpx`** usable (`+144 lpx` total) via automatic `KnobStrip` collapse (`D-02`) | `Shell` collapse unit test + modal snapshot verification |
| **Logical Grid Discipline** | `52/52` screens on `4 lpx` | **`53/53`** screens + all modals/bars `100%` on `4 lpx` (`onGrid`) | `static_assert(layout::onGrid)` + `test_layout` |
| **Standard `Left Rail` Width** | `192 lpx` (`144` narrow mixer) | **`160 lpx`** (`+32 lpx` content width; `0` rail on `Mixer`) | `Layout.h` constants + screen geometry tests |
| **Registered Screen Coverage** | `52` screens (`0` unified FX matrix) | **`54` screens** (`52` + `device.matrix` + `xyfx`), `45/45` popups, `24/24` FX captured at `800×480` | `sp16live-media-capture` `catalog` + `build-ui-audit-sheets.py --catalog` (`missing_screens: []`) |
| **Unused Legacy Footprint** | `5` screens always pre-registered/eager | **`0%` CPU / `0` Bytes heap RAM** while closed (lazy in `Shell::enterScreen`) | Runtime allocation audit (`APP_RT_CHECKS`) + `Shell` unit test |
| **Modal `KnobStrip` Ownership** | `Shell.cpp:275` clears owner tab (`{}`) | **1:1 Modal Title** in `20 lpx` owner bar + `SHIFT` Fine Tune + `UID-913` passthrough | `Shell` binding tests + `WF-D2-14` / `WF-D2-15` |
| **Visual Grammar & Themes** | Soft `6–12 lpx` radii + Dark/Light duality | **Rigid `0–2 lpx` radii**, `1.5–2 lpx` outlines, **`FolderTabs`**, Dark-only **`TORAIZ PRO STUDIO`** + decoupled `ThemeStyle` | `tokens.json` schema check + `Theme.h` compile-time check |
| **RT / Frame Heap Allocations** | `0` allocs in audio/render | **`0` allocs** in audio RT thread and GUI `build()`/`draw()` frame path (`APP_RT_CHECKS`) | `wsl-headless` ASan/UBSan + `APP_RT_CHECKS` |
| **Hardware GPU & CPU Budget** | VBO `<= 768 KiB`, Core 0 `<= 25% @ 60 FPS` | **VBO ring `<= 768 KiB`**, **Core 0 `<= 25% @ 60 FPS`**, `S0` idle `C0 <= 5.0%` | `wsl-linux-release` benchmark + `armel <= GLIBC_2.13` check |

### 1.2 Platform Agnosticism & Global Config vs Project Data Partitioning (Rule #7)

`PR-D2` strictly preserves the architectural separation between **Global Platform Configuration** and **Partitioned Project Data**:
1. **Global Platform Config (`configDir/`, hardware/unit-wide, persisted across projects):**
   - `UTILITY → PLAYBACK → SEQUENCE FOLLOW` (`bool`, default **`OFF`**).
   - `UTILITY → SYSTEM → DEVELOPER MODE` (`bool`, default **`OFF`**; gates desktop/diagnostic sub-pages and flags without altering audio state).
   - `UTILITY → DISPLAY`: hardware brightness steps (`{0x13, 0x2c, 0x5b, 0x9e, 0xf8}` via `/dev/backlight` `156:0` `ioctl 0x40047000`), `StatusRow` telemetry mode, reduce motion, and future custom theme `.json` slot (`ThemeStyle` contract, `Light` theme removed).
   - `UTILITY → AUDIO` Plug-and-Play (`AUDIO INTERFACE`, `BUFFER SIZE`, `ANALOG LIMITER`, `STRETCH ENGINE`), `TouchCalibrationFile`, MIDI port/channel mappings, and library mount points.
2. **Partitioned Project Data (`projects/{name}.sixteen/`):**
   - All `16` Racks, `256` Tracks, `DeviceChain` slots, `Output` routing (`O1`), `Mixer` levels/pans/sends, `Render Audio` bounce selections, and pattern/motion sequences remain isolated per `.sixteen` bundle.
   - Zero hardcoded client names, brands outside Pioneer/TORAIZ hardware descriptors, RFC 1918 LAN IPs, dm-crypt keys, or host filesystem paths exist anywhere in `src/` or `resources/`.

---

## 2. Complete Functional Specification (`D-01` .. `D-19` & `Lote 4+`)

### 2.1 Global Chrome, `KnobStrip` Collapse & `ContextBar` (`D-01`, `D-02`, `D-03`)

#### `D-01` — Compact Global Chrome (`256 → 208 lpx`, `+48 lpx` Usable Body)
Every screen on the `1280×768 lpx` canvas uses the compacted 4-region geometry (all coordinates exact multiples of `4 lpx`):
- **`StatusRow` (`32 lpx`):** `y = 0..32`, `h = 32`. Breadcrumb (`x = 16`, max `560 lpx`), transient notification/toast slot (`x = 320..880`, `h = 28`), right-aligned status indicators (`MUTE`/`SOLO`/`DSP`/`CPU` telemetry badges).
- **`ContextBar` (`80 lpx`):** `y = 32..112`, `h = 80`. Interactive slot controls at `y = 40..104` (`h = 64 lpx`, `8 lpx` top/bottom margin, `>= 48 lpx` touch target).
- **`Body` (`560 lpx` region / `528 lpx` usable content):** `y = 112..672`, content area `y = 128..656` (`16 lpx` top/bottom pad, `x = 16..1264`, `w = 1248 lpx`). Gain vs baseline (`480 lpx`): **`+48 lpx`**.
- **`KnobStrip` (`96 lpx`):** `y = 672..768`, `h = 96`.
  - **Owner Bar (`20 lpx`):** `y = 672..692`, displays the active parameter owner (Screen title, active Modal title per `D-13`, or `STEP n` during p-lock hold) with accent indicator.
  - **6 Parameter Columns (`76 lpx`):** `y = 692..768`, `6 × 208 lpx` (`x = 16..1264`), displaying caption, value, underline/track, and lock indicator (`mod` tint) without overlap.

#### `D-02` — Automatic Collapse of `KnobStrip` Without Bound Encoders
- When the active screen or topmost modal has **zero bound encoder columns** (all `6` columns unbound, e.g., `utility*`, `project`, `project.open`, `project.delete`, `project.importScene`) AND no `STEP 1..16` key is held for parameter locking:
  - `Shell` collapses `KnobStrip` height from `96 lpx` to **`0 lpx`** (`stripY = 768`).
  - Effective `Body` region expands to `y = 112..768` (`656 lpx` region / **`624 lpx` usable content**, `y = 128..752`), yielding **`+96 lpx` extra (`+144 lpx` total over baseline)**.
- **Immediate Restore Trigger:** Pressing and holding any `STEP 1..16` button (p-lock inspection/edit) or navigating to any screen/modal with `>= 1` bound encoder column immediately restores `KnobStrip` to `96 lpx` (`y = 672..768`) on the next frame with zero allocation.

#### `D-03` — Unified `ContextBar` (`TopBar`) & Reserved `[XY FX]` Slot
In global/menu mode (`ContextBarKind::Menu`), `ContextBar` (`y = 32..112`) is strictly partitioned left-to-right with zero clutter:
- **Left Cluster (Transport & Project):**
  1. **`[PROJECT / ↩]`** (`Slot A`): Opens `project` modal from `home`; acts as **`↩ BACK`** on child screens (preserving hierarchical navigation).
  2. **`[BPM]`** (`Slot B`): Displays BPM value only (`XXX.X BPM`) and opens `bpmQuantize` modal on tap. **`QUANTIZE` is permanently removed from `ContextBar`** and promoted inside `bpmQuantize` (`D-17`).
  3. **`[BAR:BEAT:STEP]`** (`Slot D`): Crisp transport clock readout (`BBB:B:SS`). **`SCOPE` pill and global `SCN·PAT` are permanently removed from `ContextBar`**; active `Rxx·Pyy` lives inside `TrackBox` / breadcrumbs of track sub-screens.
- **Right Cluster (Primary Performance Destinations):**
  1. **`[MIXER]`**: Direct jump to `mixer` (`MixerScreen`).
  2. **`[BUSES (N)]`**: Direct jump to `device.matrix` (`BUSES`), displaying active project-wide FX/device count `(N)`.
  3. **Reserved Slot `[XY FX]`**: Fixed `4 lpx`-aligned geometry gap/slot reserved for `PR-D3c` (`XY FX` Touch Strip / Kaoss controller) so `PR-D3c` slots in with zero re-layout of adjacent buttons. In `PR-D2`, this slot renders no ghost/dead interactive control (`ADR-011` Zero-Ghost compliance).
  4. **`[SONG]`**: Direct jump to `arranger`.
  5. **`[UTILITY]`**: Opens `utility` `2`-Panes modal.

---

### 2.2 Core Performance Surfaces: `SceneView`, `DeviceView`, `BUSES` & `Mixer` (`D-04` .. `D-07`)

#### `D-04` — `SceneView` (`home`): Asymmetric Dual `4×4` + Visual Fade-Out (Zero Blue `PAD FOCUS` Bar, Zero `"HOLD PAD"`)
- **Geometry (`BodyTemplate::Full`, `1248×528 lpx`):**
  - **Left Matrix — `4×4 RACKS` (`~44%` width, `544 lpx`):** `16` Rack tiles (`R01..R16`) arranged in hardware pad order (bottom-left `R01` to top-right `R16`), showing Rack index, name, colour bar, active/muted state, live `rackPeak[r]` mini-VU, and active pattern badge.
  - **Right Matrix — `4×4 TRACKS` (`~56%` width, `688 lpx`):** `16` Track tiles (`T01..T16`) of `focusedRack`, showing Track index, name, track type/colour, mute/solo badge, live `trackPeak[t]` mini-VU, and active `DeviceChain` count.
  - **Removed Elements:** Central vertical `EDIT` rail and bottom `1×16` scene strip are permanently removed. All edit actions (`COPY`, `PASTE`, `DUP`, `DEL`, `UNDO`, `REDO`) appear cleanly in the **`SHIFT` overlay bar** while `SHIFT` is held.
- **Anti-Hallucination & Clean Focus Indication:**
  - **PROHIBITED:** The blue `PAD FOCUS` banner bar above the matrices is **eliminated**.
  - **PROHIBITED:** Any `"HOLD PAD"` text or hint is **eliminated** (verified in `src/surface/InputRouter.cpp:240-315`: holding a Pad alone does not act on Racks).
  - **Clean Header:** Left header reads strictly **`RACKS (N ACTIVE)`** (where `N` is count of unmuted/populated active Racks); right header reads **`TRACKS · Rxx <RackName>`**.
  - **Unambiguous Active Block Differentiation:**
    - When focus is **`RACKS` (`focusedScene < 0`)**: `RACKS` block renders at `100%` opacity with a **rigid `2 lpx` accent outer frame**; `TRACKS` block renders attenuated via `theme::faded()` (`~35%` opacity) with neutral `1 lpx` border.
    - When focus is **`TRACKS` (`focusedScene >= 0`)**: `TRACKS` block renders at `100%` opacity with a **rigid `2 lpx` accent outer frame**; `RACKS` block renders softly attenuated via `theme::faded()` (`~60%` opacity) so active Rack VUs remain legible during live mixing.

#### `D-05` — `DeviceView` (`device.fx`): Zero Redundant Knobs + Container `FolderTabs`
- **Elimination of `6` Redundant Circular Digital Knobs:** Removes the `6` rotary circles previously drawn immediately above `KnobStrip` (`fxvis::kKnobY`), which duplicated the `6` hardware-bound `KnobStrip` columns.
- **Container `FolderTabs` (`D-18`):** Top scope selector **`[TRK | RCK | SND A | SND B | MST]`** renders as real container folder tabs connected seamlessly to the device chain frame below. Right-aligned chain actions (`<`, `>`, `+ ADD`, `DEL`, `SC`, `AFS`) retain rigid square geometry.
- **Expanded Visual Zone (`296–320 lpx` height):** Reclaimed height expands `deviceVisualZone` from `152 lpx` to **`296–320 lpx`** (`4 lpx`-aligned) for high-legibility `StudioEq` frequency response + `32`-bin FFT, `StudioComp` transfer/GR curves, `MultiDelay`/`MultiReverb` displays, and `Prophet-6 AFS` filter curve. Active `Rxx·Pyy` appears in `TrackContext` (`D-03`).

#### `D-06` — New Screen: `device.matrix` (`BUSES`) — Unified 4-Tab FX & Output Patchbay
A new registered screen (`ScreenSpec::id = "device.matrix"`, `parent = "home"`, `title = "BUSES"`) consolidating all project-wide FX chains and audio output routing under **`4` real container `FolderTabs` (`D-18`)**:
1. **Tab 1 — `[TRACKS]` (`Tracks of focusedRack`):**
   - Displays all `16` Tracks (`T01..T16`) × `6` FX slots (`DeviceChain` capacity `6`) with smooth **touch vertical scroll + vertical `Scrollbar`**, plus instant jump via `Selector` rotation or pressing hardware `Pad 1..16`.
   - **Eliminated:** No `T1-8` / `T9-16` bank toggle buttons.
2. **Tab 2 — `[RACKS 1-16]` (`16×4` Rack FX Matrix):**
   - Displays all **`16` Racks × `4` FX slots** simultaneously in a single `0`-scroll dense industrial matrix (`4 lpx`-aligned cells showing FX short name, active/bypass LED bar, and `+` empty slot target).
3. **Tab 3 — `[GLOBAL BUSES]` (`Send A / Send B / Master / Prophet-6 AFS`):**
   - Displays `SEND A` (`4` slots) + `SEND B` (`4` slots) + `MASTER` (`6` slots) + dedicated **`Prophet-6 Analog Filter (AFS)`** card (showing current exclusive owner `NONE | MASTER | Rxx | Rxx·Tyy`, cutoff/resonance summary, and 1-tap inspect/reassign) + live stereo return/master meters.
4. **Tab 4 — `[OUTPUTS]` (`O1` 1-Tap Output Patchbay Matrix):**
   - Integrates `mixer.output` as the 4th tab of `BUSES` (also directly reachable from `Mixer`).
   - Top sub-bar provides rigid selectors: `ASSIGN MODE`, `HP CUE`, and `LAYER` (`RACKS` / `TRACKS`).
   - Matrix grid: `16` rows (`R01..R16` or `T01..T16`) × direct 1-tap routing columns **`[MST] [3-4] [5-6] [7-8] [M3] [M4] [M5] [M6] [M7] [M8]`** plus **`THRU BYP`** indicator.
- **Anti-Debug UI Hygiene (`D-18`):** Zero developer/debug helper banners or subtitles (`"TOUCH SCROLL · PAD 1-16"`, `"16 RACKS × 4 FX SLOTS · ZERO SCROLL"`, `"1-TAP PATCHBAY MATRIX"` strictly prohibited). Breadcrumb (`HOME › BUSES › <TAB>`) provides canonical location context.
- **Target Binding & Clean Return (`fx.select`):** Tapping an empty slot opens `fx.select` bound to the exact `(scope, rack, track, slot)` via `EffectsPart::useDeviceTarget()`; confirming or cancelling returns directly to `device.matrix` preserving the active tab and scroll offset. Tapping an occupied slot opens `device.fx` focused on that exact slot (or toggles bypass on secondary action).

#### `D-07` — `Mixer` (`mixer`): Container `FolderTabs`, Direct-Over-VU Faders (`16` + `3` Buses), Frame-Only Selection & `Peak dB`
- **Container `FolderTabs` & Top Action Bar (`44 lpx`):**
  - Left: **`[RACKS | TRACKS]`** implemented as real **`FolderTabs` (`D-18`)** whose channel strip deck hangs seamlessly below the active tab.
  - Right: rigid square action buttons **`[FX MODE]`** · **`[AFS]`** · **`[BUS FX]`** (plus direct access to `OUTPUTS`).
- **Eliminated Chrome:** Zero `Left Rail` (`+160 lpx` horizontal width) and zero `32` touch `MUTE`/`SOLO` buttons (`+92 lpx` vertical fader throw). Mute and Solo states render as crisp **passive micro-badges `M` / `S`** (toggled via physical `MUTE + Pad` / `Hold MUTE + Pad`).
- **Direct-Over-VU Vertical Fader Drag (`markerOver = true`) Across All `19` Strips:**
  - **16 Channel Strips (`R01..R16` or `T01..T16`):** Each channel draws its stereo VU meter (`rackPeak[r][0..1]` / `trackPeak[t][0..1]`), **`Peak dB`** numeric hold readout (`rackPeakHold` / `trackPeakHold`), mini-GR indicator, Rack/Track name, and **horizontal fader cap superimposed directly OVER the stereo VU bars (`markerOver = true`)** with no side rail. Touch-dragging anywhere along the column smoothly drags channel volume (`[0..127]`).
  - **3 Widened Bus Return Strips (`SND A`, `SND B`, `MST`):** Each bus strip is **`48 lpx` wide** (`3 × 48 = 144 lpx`), featuring stereo VU bars, numeric `Peak dB`, and the exact same **superimposed draggable horizontal fader cap (`markerOver = true`)** controlling Send A Return, Send B Return, and Master Volume.
  - **Pure Square Bus Footers:** At the bottom of `SND A`, `SND B`, and `MST`, render **pure square labels (`SND A` / `SND B` / `MST`)** flush-aligned with channel footers `1..16` — **zero FX shortcut chips/buttons** inside the bus footers.
- **Frame-Only Channel Selection:**
  - The currently selected channel strip keeps the **exact same neutral interior background** (`surface-2`) as all unselected strips and is distinguished **solely by a crisp `2 lpx` rigid accent border** around the strip.
- **Legacy Sub-Routes:**
  - `mixer.afs`: Retained strictly as a legacy/desktop diagnostic screen (`0%` CPU / `0` RAM when closed).
  - `mixer.output`: Surfaces as Tab 4 `[OUTPUTS]` in `device.matrix` while keeping its `ScreenSpec` ID (`mixer.output`) reachable for direct Mixer access and snapshot tests.

---

### 2.3 Legacy Footprint, Standard Rail, `TrackMenu`, `Playback` & Physical `Bar1..4` (`D-08` .. `D-11`, `Lote 4+`)

#### `D-08` — `5` Unused / Legacy Screens: `0%` CPU & `0` Bytes Heap RAM When Closed
The `5` legacy screens — **`trackSetting`** (`SHIFT+UTILITY`), **`sceneManager`** (`3` tabs: `PATTERN`, `SEQ.`, `TRACK`), **`track.fx1`**, **`track.fx2`**, and **`mixer.busFx`** (`SEND`/`MASTER`) — remain registered in `ScreenRegistry` for backward compatibility and `tests/snapshot/v1/*`, but MUST be **lazily instantiated exclusively inside `Shell::enterScreen()`** and destroyed on exit (`0%` CPU, `0` Bytes body RAM when not active). When entered, they automatically inherit the compact `208 lpx` chrome (`D-01`) and `TORAIZ PRO STUDIO` rigid theme (`D-18`/`D-19`).

#### `D-09` — Standard `Left Rail` (`192 → 160 lpx`)
`tokens::sizeRail` and `layout::railW` decrease from `192 lpx` to **`160 lpx`**, freeing **`+32 lpx`** of usable horizontal content width (`1040 → 1072 lpx` in `RailContent`, `936 → 968 lpx` in `RailContentMeter` / `RailMeterContent`) for `track.playback`, `track.playback.setSlice`, `sampling.edit`, `sampling.live`, `arranger`, and `utility.touchStrip.user1/2`.

#### `D-10` — `TrackMenu` (`track.menu`): Calm Pioneer Signal-Flow Rework
Replaces the visually dense stacked histogram/dual-curve footer with a calm, scannable 3-band Pioneer Signal-Flow layout (`1248×528 lpx`):
- **Band 1 — Identity & Source Actions (`~60 lpx`):**
  - Left: `[01] Track Name` + crisp **vector pencil rename icon** (opens Rename `Dialog` with `8` quick-chips, `D-17`), active `Rxx·Pyy` badge, `MUTE: SOUND / STEPS` indicator.
  - Right: clean action buttons (`BROWSE`, `SAMPLING/EDIT`, `LIVE SAMPLING` for Sample/Thru; source/plugin actions for MIDI/AS-1/Plugin). Zero redundant `MOTION REC` toggle in Band 1.
- **Band 2 — Protagonist Pioneer Signal Flow (`~320 lpx`):**
  - **`SAMPLE` Track:** Rigid square connected modules with explicit directional flow arrows: **`PLAYBACK`** + **`AMP ENV`** + **`LFO`** → **`DEVICE CHAIN (2×3)`** (`6` live FX slot cards opening `device.fx` on tap, displaying FX name and bypass LED).
  - **`MIDI` / `TORAIZ AS-1` Track:** Zero dead space — wide **`MIDI NOTE`** module + **`CC 1`** + **`CC 2`** + **`LFO`**.
  - **`THRU` Track:** `THRU SOURCE` routing card + `AMP ENV` / `LFO` (when applicable) → **`DEVICE CHAIN (2×3)`**.
  - **`PLUGIN` (CLAP) Track:** Wide **`PLUGIN INSTRUMENT`** card (name, preset, status/quarantine badge) + `AMP ENV` + `LFO` → **`DEVICE CHAIN (2×3)`**.
- **Band 3 — Balanced 2-Block Footer (`~96 lpx`):**
  - **Left Block (`SEQUENCE · Pxx`):** Clean single strip of **`16` square step LEDs grouped `4+4+4+4`** (showing triggers + `lockedTint` for p-locks + live playhead step) + passive **`BAR 1/4`** readout. Single tap opens `track.sequence`.
  - **Right Block (`MOTION`):** Compact control block with **`● REC`** toggle, **`N PARAMS`** active lane counter, and **`[EDIT ›]`** button opening `track.motion`. Zero duplicated heavy histograms or motion curves.

#### `Lote 4+` — `Playback` (`track.playback`): Restored Stock FW Sample-Edit Controls
Restores the Pioneer stock sample-editing ergonomics (`src/gui/screens/playback/PlaybackScreen.cpp:42` & `src/gui/widgets/WaveformEditor.h:71`) within the `PR-D2` `4 lpx` rigid layout:
- **`Left Rail 160 lpx` (`D-09`):** Rigid square cards (`SET SLICE`, `SET SCALE`, `REVERSE`, `GRID SNAP`).
- **Top Stock Edit Bar (`40 lpx`):** Rigid inline action strip **`[TRIM | NORM | FADE IN | FADE OUT | REV]`** mapped 1:1 to `sample.trim`, `sample.normalize`, `sample.fadeIn`, `sample.fadeOut`, `sample.reverse` (disabled cleanly when track has no sample loaded).
- **Main `WaveformEditor` + Right `ZoomGauge` (`44 lpx` column):** Full-width waveform plot flanked on the right by the vertical `ZoomGauge` (H/V zoom level indicator, `Selector` zooms H, `SHIFT + Selector` zooms V).
- **Compact `OverviewStrip` (`44 lpx` height):** Permanently rendered and cleanly proportioned directly below the main waveform editor, supporting 1-tap viewport jump and `S`/`L`/`E` boundary visibility.

#### `D-11` — Physical `Bar1..Bar4` Buttons Wired to Contextual Focus (Zero Touch `BAR1..4`)
- Verified in `src/hal/Controls.h:72-75` and `src/gui/screens/sequence/SequenceScreen.cpp:118-120`: hardware buttons `hal::Control::Bar1..Bar4` already drive `selectBar(1..4)` inside `Sequence`.
- `PR-D2` extends physical `Bar1..Bar4` routing across **`track.sequence`**, **`track.motion`**, **`track.menu`**, and **`home` (`SceneView`)** so pressing `Bar1..Bar4` selects the viewed bar (`1..patternBars`, clamped to active pattern length; out-of-range bars ignored cleanly with subtle visual feedback).
- **Zero Touch `BAR1..4` Buttons:** All on-screen touch `BAR 1..4` segmented buttons are removed and replaced by a crisp passive **`BAR x/y`** indicator, freeing horizontal space for tools and step lanes.

---

### 2.4 Modals vs Full-Screen Map, `1:1` Encoders, `SHIFT = Fine Tune` & `UID-913` (`D-12` .. `D-17`)

#### `D-12` — Canonical Full-Screen vs Floating Modal Classification
Every floating modal renders centered over the live dimmed performance surface (`overlay` scrim), adopting rigid square corners (`radius 0–2 lpx`) and strong `2 lpx` outlines (`D-18`):
- **Floating Modals (Over Live Performance):**
  - Track Parameter Modals (`KnobStrip 1:1` bound): `track.ampEnvelope` (`AMP ENV`), `track.lfo` (`LFO`), `track.playback.setScale` & `track.setScaleMidi` (`SET SCALE`, hardware shortcut `SHIFT + SCALE`), `track.browse` (`BROWSE`, `1104×540 lpx`), `track.cc1` (`MIDI CC1`), `track.cc2` (`MIDI CC2`), `bpmQuantize` (`BPM / QUANTIZE`).
  - System / Management Modals (`KnobStrip` collapsed + `UID-913` passthrough): `project`, `project.open`, `project.delete`, `project.importScene`, `utility` & all `8` categories + sub-pages (`2`-Panes modal) **except** `utility.touchCalibration`.
  - Input / Confirmation Popups: Rename `Dialog` (+ `SoftwareKeyboard`), `fx.select`, `CopyTargetPopup`, `Message`, `Progress`.
- **Full-Screen Views:**
  - `home`, `mixer`, `device.matrix`, `device.fx`, `arranger`, `track.menu`, `track.playback`, `track.playback.setSlice`, `track.sequence`, `track.motion`, `track.note`, `track.plugin`, `sampling.edit`, `sampling.live`, `project.renderAudio`, **`utility.touchCalibration`** (hardware 5-point resistive calibration requires unobstructed screen corners), plus legacy routes (`mixer.output`, `mixer.afs`, `trackSetting`, `sceneManager`, `track.fx1`, `track.fx2`, `mixer.busFx`).

#### `D-13` — Modal Encoder Rule (`1:1` Binding + Owner Bar Fix + `SHIFT = Fine Tune` + `UID-913`)
1. **Owner Bar Fix (`src/gui/core/Shell.cpp:275`):** Previously, `Shell::resolveStrip()` executed `tab_.set({})` whenever a popup/modal owned the strip, blanking the owner bar. `PR-D2` fixes this so the `20 lpx` owner bar (`D-01`) **always displays the active Modal's canonical title** (e.g., `AMP ENVELOPE`, `LFO`, `SET SCALE`, `BROWSE`, `MIDI CC1`, `MIDI CC2`, `BPM / QUANTIZE`).
2. **`1:1` Encoder Re-Binding:** Opening a parameter modal binds physical `Knob 1..6` `1:1` to the modal's columns while open, and atomically restores the underlying screen's strip bindings on close.
3. **`SHIFT = Fine Tune`:** Holding `SHIFT` while turning any modal-bound encoder divides step resolution to fine-tune precision (`ColumnSpec::fineStep`) consistently across every modal.
4. **`UID-913` Live Performance Passthrough:** When a **parameterless modal** (`project*`, `utility*`, etc.) is open, `KnobStrip` collapses (`D-02`) and hardware performance controls (pads, transport, background screen encoders where non-conflicting) pass straight through to the underlying live performance engine so performers can adjust settings or save projects mid-set without dropping groove control.

#### `D-14` — `Lote 5` (`Sequence`, `Motion`, `MIDI Note`, `CC1/CC2`, `Plugin` & `SEQUENCE FOLLOW`)
- **`track.sequence`:** Full Screen. Removes touch `BAR1..4` (`D-11`); displays passive `BAR x/y` + tall `4+4+4+4` step velocity/gate bars with `PARAM` p-lock markers + **single compact bottom tool row** (`TRIGGER TYPE: FULL / HALF / PARAM · CLEAR · QUANTIZE`).
- **`SEQUENCE FOLLOW` Setting:** New global preference in **`Utility → Playback`**, default **`OFF`**.
  - When **`OFF`** (default): `track.sequence`, `track.motion`, and `TrackMenu` footer remain locked on the bar selected via physical `Bar1..Bar4` so editing Bar 3 does not jump away when playback wraps to Bar 1.
  - When **`ON`**: The displayed bar automatically follows the live transport playhead bar (`1..patternBars`).
- **`track.motion`:** Full Screen. Moves editing tools (`ADD PARAM`, `CLEAR`, `REC`, lane selector) into a compact **`40 lpx` top toolbar**, maximizing vertical automation lane drawing height; responds to physical `Bar1..Bar4` and `SEQUENCE FOLLOW`.
- **`track.note`:** Full Screen piano keyboard + octave/velocity/gate editing.
- **`track.cc1` / `track.cc2`:** Floating Modals (`D-12`) with `1:1` `KnobStrip` binding (`D-13`).
- **`track.plugin`:** Full Screen adhering to the `HDSLAVE` CLAP parameter/preset page standard.

#### `D-15` — `Lote 6` (`Sampling`, `Project` & `Render Audio Two-Layer`)
- **`sampling.edit` & `sampling.live`:** Full Screen with `Left Rail 160 lpx` (`D-09`), input meter column, and compact `44 lpx` overview strip.
- **`project`, `project.open`, `project.delete`, `project.importScene`:** Floating Modals (`D-12`) with collapsed `KnobStrip` (`D-02`) and `UID-913` passthrough (`D-13`). Root `project` modal uses a clean **2-column touch layout**:
  - Left column (Save / Export): `SAVE`, `SAVE AS`, `SAVE TO USB`, `RENDER AUDIO`.
  - Right column (Manage / Library): `OPEN`, `NEW`, `PACKAGE`, `IMPORT / EXPORT`, `DELETE`.
- **`project.renderAudio` (Two-Layer Full Screen):**
  - Displays **`MASTER MIX`** toggle + **`16` stem checkboxes in a `4×4` grid** under real container **`FolderTabs` `[RACKS | TRACKS]` (`D-18`)**:
    - `RACKS` tab: `MASTER MIX` + `16 RACKS STEMS (R01..R16)`.
    - `TRACKS` tab: `16 TRACKS OF Rxx` (`T01..T16` of focused Rack).
  - Bounce options (`FORMAT`, `TAIL`, `NORMALIZE`, `DESTINATION`) + `KnobStrip` bindings.

#### `D-16` — `Lote 7` (`UTILITY` Modal `2`-Panes + Plug-and-Play `AUDIO` + `DEVELOPER MODE: OFF`)
- **`UTILITY` `2`-Panes Floating Modal:** Left category rail (`PLAYBACK`, `SYNC`, `MIDI`, `PADS & STRIP`, `AUDIO`, `DISPLAY`, `SYSTEM`, `INFORMATION`) + right settings list pane over dimmed live screen (`UID-913` passthrough + collapsed `KnobStrip`).
- **Plug-and-Play `AUDIO` Page (Default `DEVELOPER MODE: OFF`):** Exposes strictly the **`4` essential hardware SP-16 settings**:
  1. `AUDIO INTERFACE` (status / hardware profile)
  2. `BUFFER SIZE` (`[32..2048]`, `128×3` factory default)
  3. `ANALOG LIMITER`
  4. `STRETCH ENGINE`
- **`DEVELOPER MODE: OFF` Gate (`Utility → System`):**
  - Default value on boot and factory reset: **`OFF`**.
  - When **`OFF`**: Hides desktop/developer-only sub-pages and diagnostics (`utility.audioDevice`, `utility.outputMap`, `utility.keyboardMap`, `PARITY MODE`, internal diagnostic toggles) so hardware users see a clean, focused Plug-and-Play instrument UI.
  - When toggled **`ON`**: Immediately reveals developer/desktop sub-pages and diagnostic toggles without rebooting or interrupting RT audio.
- **`utility.touchCalibration`:** Remains **Full Screen** (`D-12`) so 5-point resistive calibration targets sit cleanly at physical LCD corners.

#### `D-17` — `Lote 8` (Popups & `5` Legacy Screens)
- **`bpmQuantize` Modal:** Elevates **`QUANTIZE`** to a full-width primary row (compensating for its removal from `ContextBar` in `D-03`), fixes bottom hint text padding strictly inside the modal frame on the `4 lpx` grid, and displays `BPM / QUANTIZE` in the `KnobStrip` owner bar (`D-13`).
- **Rename `Dialog` (`SoftwareKeyboard`):** Adds a single horizontal row of **`8` 1-tap quick-name chips** (**`KICK` · `SNARE` · `HAT` · `BASS` · `LEAD` · `PAD` · `VOX` · `FX`**) cleanly positioned between the text input field and the QWERTY keyboard, replacing/appending text in 1 tap without typing.
- **`5` Legacy Screens:** Covered by `D-08` (`0%` CPU / `0` Bytes RAM while closed, theme/chrome parity when opened).

---

### 2.5 Pioneer Industrial Rigid Visual Grammar & `ThemeStyle` Architecture (`D-18`, `D-19`)

#### `D-18` — Pioneer Industrial Rigid Visual Grammar
Replaces soft web-style rounding (`freesp16` heritage) across all widgets and screens:
1. **Rigid Corner Geometry (`radius 0–2 lpx`):**
   - `radiusNone = 0`, `radiusSharp = 2` (max `2 lpx` on buttons, cards, tiles, modals, popups, inputs, and track boxes). Previous `6–12 lpx` radii are eliminated.
2. **Strong Tactile Outlines (`1.5–2 lpx`):**
   - Inactive controls/cards use crisp `1 lpx` (`border`) or `1.5 lpx` (`border-strong`) outlines; active/focused/selected containers (`SceneView` active matrix, `Mixer` selected channel, active modal frames, pressed buttons) use **`2 lpx` solid outlines**.
3. **Real Container `FolderTabs` Widget (`src/gui/widgets/FolderTabs.h/.cpp`):**
   - Active tab shares continuous background fill (`surface-2` or content surface) with the body container immediately below, omitting the bottom divider line directly beneath the active tab while drawing a `2 lpx` top accent cap and `1.5–2 lpx` side walls.
   - Inactive tabs sit recessed (`surface-1`) with a continuous `1.5–2 lpx` bottom baseline separating them from the active container.
   - Mandatory on: `Mixer` (`[RACKS | TRACKS]`), `BUSES` (`[TRACKS | RACKS 1-16 | GLOBAL BUSES | OUTPUTS]`), `DeviceView` (`[TRK | RCK | SND A | SND B | MST]`), and `Render Audio` (`[RACKS | TRACKS]`).
4. **Anti-Debug UI Hygiene:**
   - Zero instructional/developer filler banners inside production screens (`"TOUCH SCROLL..."`, `"1-TAP PATCHBAY..."`, `"16 RACKS × 4 FX SLOTS · ZERO SCROLL"` prohibited).

#### `D-19` — Removal of `Light` Theme & Decoupled `ThemeStyle` for Future Custom Themes
1. **Removal of `Light` Theme:**
   - Delete `color.light` from `resources/design/tokens.json`, remove `tk::light` and dark/light boolean switching from `tools/gen/gen_theme.py` and `src/gui/theme/Theme.h`, and remove the `THEME: DARK/LIGHT` toggle from `Utility → Display`.
   - Adopt **`TORAIZ PRO STUDIO` (Dark)** as the single canonical production palette (high-contrast studio dark surfaces, Pioneer industrial borders, calibrated amber/cyan/red/green metering and accent semantics).
2. **Decoupled `ThemeStyle` Contract (Zero RT Allocations):**
   - `UiContext` passes `const tk::Palette& palette` (`21` semantic color tokens + `16` track colors) and `const ThemeStyle& style` (POD struct: corner radii `0–2 lpx`, border thicknesses `1.0f / 1.5f / 2.0f`, folder-tab accent cap height, focus outline width) by `const` reference with **zero dynamic allocations**.
   - Every screen and widget reads exclusively from `ctx.palette` and `ctx.style` (zero hardcoded hex literals or corner radii in `src/gui/screens/**` or `src/gui/widgets/**`).
   - Enables a future PR to load additional Dark/Pro presets or user custom themes (`.json` on SD/USB) by swapping `Palette` + `ThemeStyle` at load time without modifying any of the `53` screens.

---

## 3. Domain Invariants (`INV-D2-01` .. `INV-D2-16`)

| ID | Invariant Name | Formal Rule & Deterministic Enforcement |
| :--- | :--- | :--- |
| **`INV-D2-01`** | **Strict `4 lpx` Logical Grid (`53/53`)** | Every chrome region, modal frame, tab rect, channel strip, rail item, and widget bound across all `53` screens satisfies `layout::onGrid(rect)` (`x, y, w, h` exact multiples of `4 lpx` inside `1280×768`). |
| **`INV-D2-02`** | **Compact `208 lpx` Chrome & Exact Collapse Math** | `statusH == 32`, `contextH == 80`, `stripH == 96` (`sum = 208`, `contentH = 528`). When collapsed (`D-02`), `effectiveStripH == 0` (`contentH = 624`). `STEP n` hold overrides collapse immediately back to `96 lpx`. |
| **`INV-D2-03`** | **`ContextBar` Purity & Reserved `[XY FX]` Zero-Ghost** | `ContextBar` contains zero `QUANTIZE`, zero `SCOPE` pill, and zero global `SCN·PAT`. Reserved `[XY FX]` slot occupies `4 lpx`-aligned space with zero hit-target or dead callback (`ADR-011`). |
| **`INV-D2-04`** | **`SceneView` Anti-Hallucination & Focus Clarity** | `SceneView` renders zero blue `PAD FOCUS` bar, zero `"HOLD PAD"` string, zero central `EDIT` rail, and zero `1×16` bottom strip. Header displays `RACKS (N ACTIVE)`; inactive matrix fades via `theme::faded()`; active matrix holds `2 lpx` rigid accent frame. |
| **`INV-D2-05`** | **`DeviceView` Zero Redundant Knobs** | `device.fx` draws `0` circular digital knobs above `KnobStrip`; `deviceVisualZone.h >= 296 lpx`; `[TRK \| RCK \| SND A \| SND B \| MST]` rendered via `FolderTabs`. |
| **`INV-D2-06`** | **`BUSES` (`device.matrix`) 4-Tab & Zero Dev Text** | `device.matrix` exposes exactly `4` `FolderTabs` (`TRACKS`, `RACKS 1-16`, `GLOBAL BUSES`, `OUTPUTS`), zero `T1-8`/`T9-16` buttons, zero dev/debug subtitle strings, and deterministic `EffectsPart::useDeviceTarget()` round-trip with `fx.select`. |
| **`INV-D2-07`** | **`Mixer` Direct-Over-VU Drag (`19` Strips) & Frame-Only Selection** | All `16` channels + `3` widened (`48 lpx`) bus returns (`SND A`, `SND B`, `MST`) render `markerOver = true` draggable horizontal faders over VU bars; bus footers contain pure labels only (zero FX chips); selected channel interior fill equals unselected fill (accent `2 lpx` border only); `Peak dB` clamps to `[-96.0, +6.0] dB` or `-INF`. |
| **`INV-D2-08`** | **`5` Legacy Screens Zero Idle Cost** | `trackSetting`, `sceneManager`, `track.fx1`, `track.fx2`, and `mixer.busFx` consume **`0%` CPU** and **`0` Bytes body RAM** until explicitly entered via `Shell::enterScreen()`, and release body allocations upon exit. |
| **`INV-D2-09`** | **Modal `KnobStrip` Owner Bar & `UID-913` Determinism** | Parameter modals display their own title in the `20 lpx` owner bar (fixing `Shell.cpp:275`), bind `Knob 1..6` `1:1`, honor `SHIFT` Fine Tune, and restore prior bindings on close. Parameterless modals collapse `KnobStrip` and forward performance pads/transport (`UID-913`). |
| **`INV-D2-10`** | **Physical `Bar1..Bar4` Exclusivity & `SEQUENCE FOLLOW`** | Zero touch `BAR1..4` buttons exist on any screen. Physical `Bar1..Bar4` clamp to `[1, patternBars]` across `Sequence`, `Motion`, `TrackMenu`, and `SceneView`. `SEQUENCE FOLLOW` defaults to `OFF` in `Utility → Playback`. |
| **`INV-D2-11`** | **`Playback` Stock Edit Parity** | `track.playback` exposes `[TRIM \| NORM \| FADE IN \| FADE OUT \| REV]`, `Left Rail 160`, right `ZoomGauge`, and `OverviewStrip 44 lpx`; edit commands reject safely (no-op / disabled) when track sample is empty (`frames == 0`). |
| **`INV-D2-12`** | **`Utility` Plug-and-Play & `DEVELOPER MODE: OFF` Default** | `DEVELOPER MODE` defaults to `OFF` at startup/reset. While `OFF`, `AUDIO` displays only `4` hardware controls and desktop/dev sub-pages (`audioDevice`, `outputMap`, `keyboardMap`) are hidden. `utility.touchCalibration` always opens Full Screen. |
| **`INV-D2-13`** | **Pioneer Rigid Geometry & Zero Hardcoded Theme Values** | All widget corner radii satisfy `0 <= r <= 2 lpx`. Zero `light` palette tokens remain in `tokens.json` or `Theme.h`. All screens/widgets consume `ctx.palette` and `ctx.style` with `0` hardcoded hex colors. |
| **`INV-D2-14`** | **Zero RT / GUI Frame Heap Allocations (`APP_RT_CHECKS`)** | `Engine` RT callbacks, `UiFeed` peak-hold publication (`rackPeakHold`/`trackPeakHold`), `FolderTabs`, `DeviceMatrixView`, and all `53` `build()`/`draw()` paths execute with `0` heap allocations per frame. |
| **`INV-D2-15`** | **Hardware Budget & `armel <= GLIBC_2.13` Compliance** | `Vivante GC2000` VBO ring `<= 768 KiB`, Core 0 `<= 25% @ 60 FPS` active (`<= 5.0%` `S0` idle), `armel softfp <= GLIBC_2.13` verified via `toolchain/check-glibc.sh`, and `sp16_safety_preflight` reports `0` `BLOCK` findings. |
| **`INV-D2-16`** | **Clean-Room & Zero-Mock Discipline (`INV-FW-03`, `ADR-011`)** | Zero mocks, fake VU generators, or stub buttons in `src/`; zero dm-crypt keys, RFC 1918 IPs, or absolute host paths in code, docs, or tokens. |

---

## 4. Formal State Machines

### 4.1 `KnobStrip` & Modal Ownership FSM (`D-02`, `D-13`)

```text
[S0: SCREEN_BOUND (96 lpx)]
  │  (Enter parameterless screen/modal && stepHeldMask == 0)
  ▼
[S1: COLLAPSED (0 lpx, Body = 624 lpx)]
  ├── (Press & Hold STEP n) ──────────────────────────► [S2: STEP_PLOCK_OVERRIDE (96 lpx, Owner = "STEP n")]
  │                                                          │ (Release all STEP keys)
  │                                                          └─► returns to prior state (S0 / S1 / S3)
  ├── (Open Parameter Modal: AMP ENV/LFO/SCALE/etc.) ─► [S3: MODAL_BOUND_1TO1 (96 lpx, Owner = Modal.title)]
  │                                                          │ (SHIFT held -> Fine Tune step resolution)
  │                                                          │ (Close Modal -> restore prior screen/modal)
  └── (Open Parameterless Modal: UTILITY/PROJECT) ────► [S4: MODAL_PASSTHROUGH (0 lpx, UID-913 active)]
```

### 4.2 `SceneView` Dual `4×4` Focus & `SHIFT` Overlay FSM (`D-04`, `D-11`)

```text
[F0: FOCUS_RACKS (focusedScene < 0)]
  - RACKS 4×4: 100% opacity + 2 lpx accent outline
  - TRACKS 4×4: theme::faded(~35%) + 1 lpx neutral border
  - Selector: UI-only focusedRack cursor (0..15), 0 audio commands
  - Pad r / SelectorPush: transitions -> [F1: FOCUS_TRACKS (focusedScene = r)]

[F1: FOCUS_TRACKS (focusedScene >= 0)]
  - RACKS 4×4: theme::faded(~60%, live VUs legible) + 1 lpx neutral border
  - TRACKS 4×4: 100% opacity + 2 lpx accent outline
  - Tap RACKS header / SCENE + Pad / BACK: returns -> [F0: FOCUS_RACKS]
  - Hold SHIFT (in F0 or F1): opens transient SHIFT EDIT overlay (COPY/PASTE/DUP/DEL/UNDO/REDO)
```

### 4.3 `BUSES` (`device.matrix`) Tab & `fx.select` Round-Trip FSM (`D-06`)

```text
[TAB_TRACKS (scrollY)] ◄──FolderTabs──► [TAB_RACKS_16x4] ◄──FolderTabs──► [TAB_GLOBAL_BUSES] ◄──FolderTabs──► [TAB_OUTPUTS (O1)]
        │                                       │                                  │
        └───────────────────┬───────────────────┴──────────────────────────────────┘
                            │ (Tap empty FX slot -> EffectsPart::useDeviceTarget(scope, r, t, slot))
                            ▼
                     [POPUP: fx.select]
                            ├── (Select FX -> commit slot) ──► restores exact [TAB_* + scrollY]
                            └── (Cancel / BACK) ─────────────► restores exact [TAB_* + scrollY] (0 state mutation)
```

### 4.4 `Mixer` Direct-Over-VU Touch Drag FSM (`D-07`)

```text
[IDLE]
  │ (TouchDown inside strip column k in {0..15, SND_A, SND_B, MST})
  ▼
[STRIP_CAPTURED (selected = k if 0..15; frame-only 2 lpx accent)]
  │ (TouchMove y -> normalized fader [0.0..1.0] clamped -> volume [0..127] via SPSC GainRamp)
  ▼
[DRAGGING_OVER_VU (markerOver = true, 0 audio clicks, 0 vertical scroll conflict)]
  │ (TouchUp / TouchCancel)
  ▼
[IDLE (value committed, Peak dB hold continues decay smoothly)]
```

---

## 5. Epics & Wave Breakdown (Traceable to `SPEC-TO-TEST-MATRIX.md`)

| Epic | Scope & Deliverables | Target Wave | Primary Verification Gates |
| :--- | :--- | :---: | :--- |
| **`E1`** | **Backend, Views & Surface Contracts:** `DeviceMatrixView`, `EffectsPart::useDeviceTarget()`, `device.matrix.*` commands, `UiFeed::rackPeakHold` / `trackPeakHold`, `SEQUENCE FOLLOW` setting (`OFF` default), `DEVELOPER MODE` setting (`OFF` default), physical `Bar1..Bar4` contextual routing across `Sequence`/`Motion`/`TrackMenu`/`SceneView`. | **Wave 1A** | `ctest -L "unit:(app\|domain\|surface\|model)"` (`100%` Green) |
| **`E2`** | **Design System (`D-18`/`D-19`), Chrome & Modal Engine (`D-01..D-03`, `D-08`, `D-09`, `D-12`, `D-13`):** Remove `Light` theme in `tokens.json`/`gen_theme.py`/`Theme.h`, introduce zero-alloc `ThemeStyle`, compact `208 lpx` `Layout.h` (`4 lpx` `static_assert`), `Left Rail 160`, `FolderTabs` widget, `Shell` `KnobStrip` collapse + `Shell.cpp:275` modal owner bar fix + `SHIFT` Fine Tune + `UID-913` + lazy `5` legacy screens. | **Wave 1B** | `static_assert(onGrid)` + `ctest -L "unit:gui"` (`100%` Green) |
| **`E3`** | **Core Performance, `Mixer` & `BUSES` (`D-04..D-07`):** `SceneView` Asymmetric Dual `4×4` + fade-out (no blue bar / no `"HOLD PAD"`), `Mixer` `FolderTabs` + direct-over-VU faders (`16` + `3` widened `48 lpx` buses) + frame-only selection + `Peak dB`, new `device.matrix` (`4` `FolderTabs` + `O1` Outputs + zero dev text), `DeviceView` without `6` circular knobs (`296–320 lpx` visual zone). | **Wave 1C** | `ctest -L "unit:gui"` (`100%` Green) |
| **`E4`** | **Editors, Modals, `TrackMenu`, `Playback`, `Render` & `Utility` (`D-10`, `D-14..D-17`, `Lote 4+`):** Calm `TrackMenu` Signal-Flow + `16`-LED `4+4+4+4` footer, `Playback` restored stock edit bar + `ZoomGauge` + `OverviewStrip 44`, `Sequence`/`Motion`/`MIDI`/`Plugin`/`Sampling` updates, `Render Audio` Two-Layer `FolderTabs`, `UTILITY` `2`-Panes Plug-and-Play (`DEVELOPER MODE: OFF`) + Full-Screen `touchCalibration`, `bpmQuantize` + Rename `8` quick-chips. | **Wave 1D** | `ctest -L "unit:gui"` (`100%` Green) |
| **`E5`** | **Black-Box QA, Snapshots `53/53`, Hardening & Hardware Parity:** Re-baseline `.dl` snapshots, `800×480` capture across `53/53` screens (`missing_screens: []`), ASan/UBSan/RT alloc audit, `craftsman_scan_mocks`, `armel <= GLIBC_2.13`, `Vivante GC2000` VBO/Core 0 budget, L0–L4 forensic mutation (`100%` Killed). | **Waves 2–5** | Full `wsl-headless` `ctest` + `wsl-unit-armel` + `N/N Mutants Killed` |
| **`E6`** | **PR #49 Certification, CI `7/7`, `ATLAS-SYNC` & Documentation:** Green CI `7/7`, `build-livesp16-corpus.py --check` (`FRESH`), `npm.cmd test` (`100%`), Keep a Changelog `1.1.0`, and Knowledge Vault harvest. | **Wave 6** | CI `7/7` + `ATLAS-SYNC FRESH` + `npm.cmd test` |

---

## 6. Measurable Acceptance Criteria (`AC-D2-01` .. `AC-D2-20`)

| AC ID | Requirement | Quantitative Acceptance Criterion | Linked Decision(s) |
| :---: | :--- | :--- | :---: |
| **`AC-D2-01`** | **Compact Chrome `208 lpx`** | `layout::statusH == 32`, `layout::contextH == 80`, `layout::stripH == 96`, `layout::contentH == 528`, `layout::onGrid` true for all chrome rects at compile time. | `D-01` |
| **`AC-D2-02`** | **Auto-Collapse `KnobStrip`** | Screens/modals with `0` bound encoder columns render with `stripH == 0` (`contentH == 624`, `+144 lpx` vs baseline); holding any `STEP 1..16` restores `96 lpx` immediately and re-collapses on release. | `D-02` |
| **`AC-D2-03`** | **`ContextBar` Layout & `[XY FX]` Slot** | Left shows `[PROJECT/↩] [BPM] [BAR:BEAT:STEP]` with `0` `QUANTIZE`, `0` `SCOPE` pill, `0` global `SCN·PAT`; right shows `[MIXER] [BUSES (N)]` + reserved `[XY FX]` gap (`0` ghost hit target) + `[SONG] [UTILITY]`. | `D-03` |
| **`AC-D2-04`** | **`SceneView` Dual `4×4` & Hygiene** | `RACKS` (`~44%`) \| `TRACKS` (`~56%`) dual `4×4`; `0` central `EDIT` rail; `0` bottom `1×16` strip; `0` blue `PAD FOCUS` bar; `0` occurrences of `"HOLD PAD"` in draw list; header reads `RACKS (N ACTIVE)`; inactive matrix dimmed via `theme::faded()`; active matrix framed `2 lpx`; `SHIFT` opens edit overlay. | `D-04` |
| **`AC-D2-05`** | **`DeviceView` Expanded Visuals** | `device.fx` emits `0` circular digital knob draw commands above `KnobStrip`; `[TRK \| RCK \| SND A \| SND B \| MST]` rendered with `FolderTabs`; `deviceVisualZone.h >= 296 lpx` and `<= 320 lpx`. | `D-05`, `D-18` |
| **`AC-D2-06`** | **`BUSES` (`device.matrix`) 4-Tab Matrix** | `device.matrix` registered (`53rd` screen) with `4` `FolderTabs` (`TRACKS`, `RACKS 1-16`, `GLOBAL BUSES`, `OUTPUTS`); `TRACKS` scrolls `T01..T16` with `0` `T1-8`/`T9-16` buttons; `RACKS 1-16` fits `16×4` with `0` scroll; `0` dev/debug subtitles in draw list; `fx.select` round-trip commits to exact target slot and restores tab+scroll. | `D-06`, `D-18` |
| **`AC-D2-07`** | **`Mixer` Container Tabs & Direct-Over-VU Faders** | `[RACKS \| TRACKS]` uses `FolderTabs`; actions `[FX MODE] [AFS] [BUS FX]` on right; `0` Left Rail; `0` `32` touch `MUTE`/`SOLO` buttons; all `16` channels AND `3` widened (`48 lpx`) bus strips (`SND A`, `SND B`, `MST`) have `markerOver = true` vertical drag over VU; bus footers show pure labels (`0` FX chips); selected strip fill == unselected fill (`2 lpx` accent border only); numeric `Peak dB` updates live. | `D-07`, `D-18` |
| **`AC-D2-08`** | **`5` Legacy Screens Zero Idle Cost** | `trackSetting`, `sceneManager`, `track.fx1`, `track.fx2`, `mixer.busFx` allocate `0` body bytes and execute `0` `build()`/`dirty()` cycles until entered; `SHIFT+UTILITY` still opens `trackSetting`; all `5` inherit `D-01`/`D-18`/`D-19` on entry. | `D-08`, `D-17` |
| **`AC-D2-09`** | **`Left Rail 160 lpx`** | `layout::railW == 160` (`4 lpx`-aligned); `Playback`, `SetSlice`, `Sampling/Edit`, `Live Sampling`, `Arranger`, `TouchStripSetting` pass `insideTemplate()` with `+32 lpx` content width. | `D-09` |
| **`AC-D2-10`** | **`TrackMenu` Calm Signal Flow** | `track.menu` renders 3 bands (`~60 / ~320 / ~96 lpx`): pencil rename icon + `Rxx·Pyy` in Band 1 (no `MOTION REC`); Signal-Flow arrows across `SAMPLE`/`MIDI`/`THRU`/`AS-1`/`PLUGIN` in Band 2; footer with `16` square LEDs `4+4+4+4` + `BAR x/y` (left) and compact `MOTION` `● REC` / `N PARAMS` / `[EDIT ›]` (right). | `D-10` |
| **`AC-D2-11`** | **`Playback` Stock Controls Restored** | `track.playback` displays top edit bar `[TRIM \| NORM \| FADE IN \| FADE OUT \| REV]` wired to `sample.*` commands, right `ZoomGauge`, and `OverviewStrip 44 lpx`, all `onGrid` with `Left Rail 160`. | `Lote 4+` |
| **`AC-D2-12`** | **Physical `Bar1..Bar4` & `SEQUENCE FOLLOW`** | `0` touch `BAR1..4` buttons in `Sequence`/`Motion`/`TrackMenu`; physical `Bar1..Bar4` switch visible bar clamped to `[1, patternBars]` in `Sequence`, `Motion`, `TrackMenu`, and `SceneView`; `SEQUENCE FOLLOW` defaults `OFF` in `Utility → Playback` and auto-tracks playhead bar when `ON`. | `D-11`, `D-14` |
| **`AC-D2-13`** | **Modal Map & `utility.touchCalibration` Full Screen** | `AMP ENV`, `LFO`, `SET SCALE` (`SHIFT+SCALE`), `BROWSE`, `MIDI CC1/CC2`, `PROJECT*`, `UTILITY` `2`-Panes, `bpmQuantize` open as centered rigid modals over live view; `utility.touchCalibration` opens unobstructed Full Screen. | `D-12`, `D-16` |
| **`AC-D2-14`** | **Modal `KnobStrip 1:1`, Owner Bar Fix & `UID-913`** | Parameter modals display their own title in the `20 lpx` owner bar (`Shell.cpp:275` fixed), bind `Knob 1..6` `1:1`, apply `SHIFT` Fine Tune, and restore prior bindings on close. Parameterless modals keep live pads/transport functional (`UID-913`). | `D-13` |
| **`AC-D2-15`** | **`Render Audio` Two-Layer & `Project` Modals** | `project.renderAudio` renders Full Screen with `FolderTabs` `[RACKS \| TRACKS]` (`MASTER + 16 RACKS` vs `16 TRACKS` of `focusedRack`); `project*` modals use 2-column touch layout with `KnobStrip` collapsed. | `D-15`, `D-18` |
| **`AC-D2-16`** | **`UTILITY` `2`-Panes & `DEVELOPER MODE: OFF`** | `utility` opens as `2`-Panes modal; default `DEVELOPER MODE == OFF` limits `AUDIO` to `4` hardware controls and hides `audioDevice`/`outputMap`/`keyboardMap`/`PARITY MODE`; toggling `ON` reveals them immediately without audio glitch. | `D-16` |
| **`AC-D2-17`** | **`bpmQuantize` & Rename `8` Quick-Chips** | `bpmQuantize` renders `QUANTIZE` as primary row with `onGrid` hint margin and owner bar `"BPM / QUANTIZE"`; Rename `Dialog` renders `8` 1-tap quick-chips (`KICK`, `SNARE`, `HAT`, `BASS`, `LEAD`, `PAD`, `VOX`, `FX`) above `SoftwareKeyboard`. | `D-17` |
| **`AC-D2-18`** | **Pioneer Rigid Grammar & `FolderTabs`** | Every widget radius `<= 2 lpx` (`0–2 lpx`), borders `1.5–2 lpx`; `FolderTabs` active tab seamlessly merges into lower frame (`0` bottom divider under active tab) on `Mixer`, `BUSES`, `DeviceView`, `Render Audio`. | `D-18` |
| **`AC-D2-19`** | **`Light` Theme Removed & `ThemeStyle` Ready** | `0` references to `light` palette in `tokens.json`, `Theme.h`, or `Utility → Display`; `UiContext` exposes POD `ThemeStyle` + `Palette` (`TORAIZ PRO STUDIO`) with `0` hardcoded colors in `src/gui/screens/**` and `0` heap allocs. | `D-19` |
| **`AC-D2-20`** | **`54/54` Capture, RT/GPU Budget & `armel` ABI** | `sp16live-media-capture` (`catalog`) + `sp16live-ui-sheet` + `build-ui-audit-sheets.py --catalog` certify `54/54` `800×480` screens (`missing_screens: []`), `45/45` popups, `24/24` FX visuals across `12` PNG sheets; `0` RT/GUI frame allocs (`APP_RT_CHECKS`); `0` mocks; VBO `<= 768 KiB`; Core 0 `<= 25% @ 60 FPS`; `wsl-unit-armel` + `check-glibc.sh <= 2.13` `PASS`; `sp16_safety_preflight` `0` `BLOCK`. | All |

---

## 7. Master Matrix of All `53` Screens (`52` Existing + `1` New `device.matrix`)

| # | `ScreenSpec::id` | Title | Lote | Presentation | `KnobStrip` Behavior | Rail / Tabs | Runtime Lifecycle / Notes |
| :---: | :--- | :--- | :---: | :--- | :--- | :--- | :--- |
| `01` | `home` | `HOME` (`SceneView`) | `1` | Full Screen | Active (`96 lpx`) | Dual `4×4` (`44%/56%`) | Active; `D-04` fade-out, `SHIFT` edit, no blue bar |
| `02` | `mixer` | `MIXER` | `1` | Full Screen | Active (`96 lpx`) | `FolderTabs` `[RACKS \| TRACKS]` (`0` rail) | Active; `D-07` `markerOver=true` `16` + `3` (`48 lpx`) buses |
| `03` | `device.matrix` | **`BUSES`** *(NEW)* | `2` | Full Screen | Active (`96 lpx`) | `FolderTabs` `4` tabs (`TRACKS/RACKS/GLOBAL/OUTPUTS`) | **NEW (`D-06`)**; touch scroll, `O1` Outputs, `0` dev text |
| `04` | `device.fx` | `DEVICES` (`DeviceView`) | `1` | Full Screen | Active (`96 lpx`) | `FolderTabs` `[TRK \| RCK \| SND A \| SND B \| MST]` | Active; `D-05` `0` circular knobs, `296–320 lpx` visual |
| `05` | `arranger` | `ARRANGER` (`SONG`) | `1` | Full Screen | Active (`96 lpx`) | `Left Rail 160` (`D-09`) | Active; multi-rack scene rows |
| `06` | `mixer.output` | `OUTPUT SETTING` | `2` | Full Screen | Active (`96 lpx`) | `O1` Patchbay Matrix | Integrated as Tab 4 of `BUSES`; direct route preserved |
| `07` | `mixer.afs` | `ANALOG FILTER` | `2` | Full Screen | Active (`96 lpx`) | Full | Legacy/desktop diagnostic; `0%` CPU / `0` RAM closed |
| `08` | `track.menu` | `TRACK MENU` | `3` | Full Screen | Active (`96 lpx`) | Signal-Flow `3`-band | Active; `D-10` calm rework + `16` LEDs + `MOTION` footer |
| `09` | `track.playback` | `PLAYBACK` | `4+` | Full Screen | Active (`96 lpx`) | `Left Rail 160` + `ZoomGauge` + `Overview 44` | Active; `Lote 4+` stock `[TRIM\|NORM\|FADE IN\|FADE OUT\|REV]` |
| `10` | `track.playback.setSlice` | `SET SLICE` | `4` | Full Screen | Active (`96 lpx`) | `Left Rail 160` + `Overview 44` | Active; `D-09` wider slice editor |
| `11` | `track.playback.setScale` | `SET SCALE` | `4` | **Floating Modal** | **`1:1` (`96 lpx`, Owner)** | Piano + `4×4` pads | Active; `D-12`/`D-13` (`SHIFT+SCALE`) |
| `12` | `track.setScaleMidi` | `SET SCALE` (MIDI) | `4` | **Floating Modal** | **`1:1` (`96 lpx`, Owner)** | Piano + `4×4` pads | Active; `D-12`/`D-13` (`SHIFT+SCALE`) |
| `13` | `track.browse` | `BROWSE` | `4` | **Floating Modal** | **`1:1` (`96 lpx`, Owner)** | `1104×540` list | Active; `D-12`/`D-13` over live view |
| `14` | `track.ampEnvelope` | `AMP ENVELOPE` | `4` | **Floating Modal** | **`1:1` (`96 lpx`, Owner)** | Full-width curve | Active; `D-12`/`D-13` `SHIFT` Fine Tune |
| `15` | `track.lfo` | `LFO` | `4` | **Floating Modal** | **`1:1` (`96 lpx`, Owner)** | LFO graph | Active; `D-12`/`D-13` `SHIFT` Fine Tune |
| `16` | `track.sequence` | `SEQUENCE` | `5` | Full Screen | Active (`96 lpx`) | Grid + `1` bottom row | Active; `D-11`/`D-14` physical `Bar1..4`, `SEQUENCE FOLLOW` |
| `17` | `track.motion` | `MOTION` | `5` | Full Screen | Active (`96 lpx`) | `40 lpx` top toolbar | Active; `D-11`/`D-14` physical `Bar1..4`, touch lanes |
| `18` | `track.note` | `MIDI NOTE` | `5` | Full Screen | Active (`96 lpx`) | Full piano | Active; `D-14` |
| `19` | `track.cc1` | `MIDI CC1` | `5` | **Floating Modal** | **`1:1` (`96 lpx`, Owner)** | `6` CC cards | Active; `D-12`/`D-13`/`D-14` |
| `20` | `track.cc2` | `MIDI CC2` | `5` | **Floating Modal** | **`1:1` (`96 lpx`, Owner)** | `6` CC cards | Active; `D-12`/`D-13`/`D-14` |
| `21` | `track.plugin` | `PLUGIN` | `5` | Full Screen | Active (`96 lpx`) | `HDSLAVE` Full | Active; `D-14` CLAP instrument host |
| `22` | `sampling.edit` | `SAMPLING/EDIT` | `6` | Full Screen | Active (`96 lpx`) | `Left Rail 160` + meter + `Overview 44` | Active; `D-09`/`D-15` |
| `23` | `sampling.live` | `LIVE SAMPLING` | `6` | Full Screen | Active (`96 lpx`) | `Left Rail 160` + meter | Active; `D-09`/`D-15` |
| `24` | `project` | `PROJECT` | `6` | **Floating Modal** | **Collapsed (`0 lpx`)** | `2`-column touch grid | Active; `D-02`/`D-12`/`D-15` + `UID-913` |
| `25` | `project.open` | `OPEN PROJECT` | `6` | **Floating Modal** | **Collapsed (`0 lpx`)** | Table | Active; `D-02`/`D-15` + `UID-913` |
| `26` | `project.delete` | `DELETE PROJECT` | `6` | **Floating Modal** | **Collapsed (`0 lpx`)** | Table | Active; `D-02`/`D-15` + `UID-913` |
| `27` | `project.importScene` | `IMPORT SCENE` | `6` | **Floating Modal** | **Collapsed (`0 lpx`)** | Table | Active; `D-02`/`D-15` + `UID-913` |
| `28` | `project.renderAudio` | `RENDER AUDIO` | `6` | Full Screen | Active (`96 lpx`) | `FolderTabs` `[RACKS \| TRACKS]` | Active; `D-15` Two-Layer `MASTER + 16 RACKS` |
| `29` | `utility` | `UTILITY` | `7` | **Floating Modal** | **Collapsed (`0 lpx`)** | `2`-Panes Hub | Active; `D-16` + `UID-913` |
| `30` | `utility.playback` | `PLAYBACK` | `7` | **Floating Modal** | **Collapsed (`0 lpx`)** | `2`-Panes right list | Active; hosts **`SEQUENCE FOLLOW`** (`OFF` default) |
| `31` | `utility.sync` | `SYNC` | `7` | **Floating Modal** | **Collapsed (`0 lpx`)** | `2`-Panes right list | Active; clock/sync |
| `32` | `utility.midi` | `MIDI` | `7` | **Floating Modal** | **Collapsed (`0 lpx`)** | `2`-Panes right list | Active; MIDI settings |
| `33` | `utility.pads` | `PADS & STRIP` | `7` | **Floating Modal** | **Collapsed (`0 lpx`)** | `2`-Panes right list | Active; pads/touch strip |
| `34` | `utility.audio` | `AUDIO` | `7` | **Floating Modal** | **Collapsed (`0 lpx`)** | `2`-Panes right list | Active; `D-16` `4` Plug-and-Play controls (`DEV=OFF`) |
| `35` | `utility.display` | `DISPLAY` | `7` | **Floating Modal** | **Collapsed (`0 lpx`)** | `2`-Panes right list | Active; `D-19` `Light` toggle removed; brightness/telemetry |
| `36` | `utility.system` | `SYSTEM` | `7` | **Floating Modal** | **Collapsed (`0 lpx`)** | `2`-Panes right list | Active; hosts **`DEVELOPER MODE`** (`OFF` default) |
| `37` | `utility.info` | `INFORMATION` | `7` | **Floating Modal** | **Collapsed (`0 lpx`)** | `2`-Panes right list | Active; version/hardware info |
| `38` | `utility.channelMapIn` | `CHANNEL MAPPING (IN)` | `7` | **Floating Modal** | **Collapsed (`0 lpx`)** | `2`-Panes sub-page | Active; MIDI sub-page |
| `39` | `utility.channelMapOut` | `CHANNEL MAPPING (OUT)` | `7` | **Floating Modal** | **Collapsed (`0 lpx`)** | `2`-Panes sub-page | Active; MIDI sub-page |
| `40` | `utility.midiPorts` | `MIDI PORTS` | `7` | **Floating Modal** | **Collapsed (`0 lpx`)** | `2`-Panes sub-page | Active; MIDI sub-page |
| `41` | `utility.controllers` | `CONTROLLERS` | `7` | **Floating Modal** | **Collapsed (`0 lpx`)** | `2`-Panes sub-page | Active; MIDI sub-page |
| `42` | `utility.touchStrip.user1` | `TOUCH STRIP (USER1)` | `7` | **Floating Modal** | Active (`96 lpx`) | `Left Rail 160` | Active; Pads sub-page |
| `43` | `utility.touchStrip.user2` | `TOUCH STRIP (USER2)` | `7` | **Floating Modal** | Active (`96 lpx`) | `Left Rail 160` | Active; Pads sub-page |
| `44` | `utility.library` | `LIBRARY LOCATIONS` | `7` | **Floating Modal** | **Collapsed (`0 lpx`)** | `2`-Panes sub-page | Active; System sub-page |
| `45` | `utility.touchCalibration` | `TOUCH PANEL CALIBRATION` | `7` | **Full Screen** | **Collapsed (`0 lpx`)** | Full (`5` crosshairs) | Active; **Full Screen mandatory (`D-16`, `ERR-01`)** |
| `46` | `utility.audioDevice` | `AUDIO DEVICE` | `7` | **Floating Modal** | **Collapsed (`0 lpx`)** | `2`-Panes sub-page | **Gated (`DEVELOPER MODE: ON` / Desktop)** (`D-16`) |
| `47` | `utility.outputMap` | `OUTPUT CHANNEL MAP` | `7` | **Floating Modal** | **Collapsed (`0 lpx`)** | `2`-Panes sub-page | **Gated (`DEVELOPER MODE: ON` / Desktop)** (`D-16`) |
| `48` | `utility.keyboardMap` | `KEYBOARD MAP` | `7` | **Floating Modal** | **Collapsed (`0 lpx`)** | `2`-Panes sub-page | **Gated (`DEVELOPER MODE: ON` / Desktop)** (`D-16`) |
| `49` | `trackSetting` | `TRACK SETTING` | `8` | Full Screen | Active (`96 lpx`) | Legacy | **Legacy #1 (`D-08`):** Lazy `0%` CPU / `0` RAM; `SHIFT+UTILITY` |
| `50` | `sceneManager` | `SCENE MANAGER` | `8` | Full Screen | Active (`96 lpx`) | Legacy (`3` tabs) | **Legacy #2 (`D-08`):** Lazy `0%` CPU / `0` RAM |
| `51` | `track.fx1` | `FX1` | `8` | Full Screen | Active (`96 lpx`) | Legacy | **Legacy #3 (`D-08`):** Lazy `0%` CPU / `0` RAM |
| `52` | `track.fx2` | `FX2` | `8` | Full Screen | Active (`96 lpx`) | Legacy | **Legacy #4 (`D-08`):** Lazy `0%` CPU / `0` RAM |
| `53` | `mixer.busFx` | `MASTER/SEND FX` | `8` | Full Screen | Active (`96 lpx`) | Legacy | **Legacy #5 (`D-08`):** Lazy `0%` CPU / `0` RAM |
| `54` | `xyfx` | `XY FX` | `PR #99` | Full Screen | Active (`96 lpx`) | `XY` Pad + Adv | Active; `22` XY FX + Touch Strip binding (covered in `catalog.json`) |

> **Popups Covered in `PR-D2` (non-`ScreenSpec` overlays):** `bpmQuantize` (`D-17`), Rename `Dialog` + `8` quick-chips (`D-17`), `fx.select` (`D-06`), `CopyTargetPopup`, `track.type`, `sampling.source`, `confirm.*`, `Message`, `Progress` — all inherit rigid `0–2 lpx` corners, `2 lpx` outlines, `TORAIZ PRO STUDIO` palette, and `D-13` owner bar / `UID-913` rules.
