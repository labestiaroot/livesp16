# SP16:LIVE Performer's Workflow Guide

Keep this guide next to your Pioneer DJ TORAIZ SP-16. Every gesture below uses **real physical SP-16 panel controls and touch targets**—no external keyboard required.

---

## 1. Core Concepts: `Project → 16 Racks → 16 Tracks`

**SP16:LIVE** (`livesp16`, `two-layer` track) organizes every project as three clean layers:

```text
Project (Global Master Clock BPM, Swing, Send A, Send B, Master Chain, Prophet-6 AFS)
 └── 16 Racks: R01..R16 (Each Rack IS its own Stereo Bus + up to 4 Rack FX)
      └── 16 Tracks per Rack: T01..T16 (256 Instruments total; Sample / Thru / MIDI / AS-1 / CLAP Plugin)
           └── 16 Patterns per Track (1..64 steps, P-locks, Motion lanes) + up to 6 Track FX
```

- **Always-Running Racks:** When you press **PLAY**, every populated Rack (`R01..R16`) runs continuously and **phase-locked** to the master clock. Focusing a different Rack or opening a Track never stops or cuts audio on other Racks.
- **Zero-Cost Mute & Phase-Locked Re-Entry:** When you mute a Rack (or its audio and effect tails decay below **`-90 dBFS`**), its voices and DSP chains drop to **0% CPU** automatically while its sequencer phase stays locked to the master transport. When you unmute it, it re-enters sample-accurately on the beat.
- **Per-Rack Choke Groups (`1..8`):** Choke groups are isolated inside each Rack—Track choke group `1` in `R01` never chokes a sound in `R02`.
- **Project-Global Resources:** Master `BPM`, `Send A` (up to 4 slots), `Send B` (up to 4 slots), `Master` chain (up to 6 slots), and the onboard **Prophet-6-derived analog filter** are shared project-wide.

---

## 2. Screen Layout & Navigation (`Global` ↔ `Rack Focused` ↔ `TrackView`)

### Top ContextBar

Across all main views, the top ContextBar gives direct touch access to:
1. **`PROJECT` / `BACK (↩)`** — Open Project browser on top-level screens, or step back one level.
2. **`BPM`** — Current project tempo; tap to open the **`BPM/QUANTIZE`** modal popup (or press **`SHIFT + STRIP MODE`** on the panel).
3. **`BAR:BEAT:STEP`** — Live transport playhead position readout.
4. **`MIXER`** — Opens the 2-level **Mixer** (`RACKS` / `TRACKS`).
5. **`BUSES (N)`** — Shows active non-bypassed devices on the project and opens the **`BUSES`** matrix (`TRACKS`, `RACKS 1-16`, `GLOBAL BUSES`, `OUTPUTS`), jumping directly into **`DeviceView`** FX chains.
6. **`XY FX`** — Interactive touch pad and FX controller screen (highlighted when active).
7. **`SONG`** — Opens the **Arranger**.
8. **`UTILITY`** — Opens **Utility** settings (also hold **`SHIFT + HOME`** for `>= 600 ms`; a short tap `< 600 ms` is global Redo). Note: `THEME` in DISPLAY and `SCENE BPM` in PLAYBACK rows are no longer present; `CHANNEL MAPPING RESET` rows in MIDI are stripped to the active scope only.

*(On Track sub-screens, the right ContextBar slot shows Track Context or the unified **`PRESET`** card with `‹`/`›` steppers and unsaved `*` indicator.)*

### SceneView (`SCENE` / `HOME`)

<p align="center">
  <img src="media/sceneview.png" alt="SceneView v2 layout" width="800">
</p>

- **Left `4×4` Grid (`RACKS`, `~44%`):** All `16` Racks (`R01..R16`) with `M`/`S`/`PLAY` badges, `FX` count, live mini-VU, and active accent outline when in Global view.
- **Right `4×4` Grid (`TRACKS`, `~56%`):** Tracks `T01..T16` of the currently previewed or focused Rack (`SMPL`, `THRU`, `MIDI`, `AS-1`, `PLUG`, pattern `P01..P16`, mute/solo badges, device count, mini-VU, and passive `BAR x/y` header readout).
- **Transient `SHIFT` Edit Overlay:** Holding **`SHIFT`** reveals contextual **`COPY` · `PASTE` · `DUP` · `DEL` · `UNDO` · `REDO`** actions targeting the selected Track (`T01..T16`) or Rack (`R01..R16`), backed by single-step Undo/Redo and unsaved-take protection.

### The Three Navigation States

| State | What **Selector** Does | What **Pads `1–16`** Do | How to Move |
| :--- | :--- | :--- | :--- |
| **1. Global `SceneView`** | Moves the **Rack cursor (`R01..R16`)** only—**zero audio interruption** | Focuses **Rack `r`** (moves to Rack Focused) | Turn **Selector**, push **Selector**, or press **Pad `r`** |
| **2. Rack Focused `SceneView`** | Selects Track `T01..T16` (`SHIFT + Selector` switches Rack) | Opens **`TrackView`** (`TRACK MENU`) for **Track `t`** | Press **Pad `t`**, or **BACK** / **Clean Tap SCENE** to return to Global |
| **3. `TrackView` (`R_r › T_t`)** | Walks track parameters, modules, and action cards | **100% Performance-Free** (`TRACK`, `SLICE`, `SCALE`, aftertouch) | **BACK** returns to Focused Rack; **Double BACK** / **SCENE** returns to Global |

### Fast Silent Jumps (`SCENE` & `TRACK` Modifiers)

- **Hold `SCENE` + `Pad S` → release:** Silently jumps to Rack `S` (pad LEDs flip from 16 Racks to 16 Tracks while held, and pads are muted so no sound triggers).
- **Hold `SCENE` + `Pad S` → `Pad T`:** Silently jumps straight into `TrackView (R_S › T_T)`.
- **Hold `TRACK` + `Pad M`:** Silently selects Track `M` without triggering audio.
- **Clean Tap `SCENE`:** From anywhere, opens `SceneView` (or toggles Focused → Global when already in `SceneView`).

---

## 3. Rack & Track Mute / Solo

**MUTE** follows your current navigation context automatically:

| Context | `MUTE` Mode + `Pad n` | Hold `MUTE` + `Pad n` (Solo) | `SHIFT + Pad n` (in `MUTE` mode) |
| :--- | :--- | :--- | :--- |
| **Global `SceneView` / Mixer Layer 1 (Racks)** | Toggles **Rack `n`** Mute | Toggles **Rack `n`** Solo | Mutes all other Racks (press again to unmute all) |
| **Rack Focused / `TrackView` / Mixer Layer 2 (Tracks)** | Toggles **Track `n`** Mute | Toggles **Track `n`** Solo | Mutes all other Tracks in the Rack |

- You can choose whether a Track mute stops sound immediately (**`STOP SOUND`**) or stops triggering new steps while letting tails ring (**`STOP STEPS`**) via the `MUTE` toggle inside `TrackView`.
- **Two-Layer 16×16 Mute Latch (`SHIFT + MUTE`):** `SHIFT + MUTE` enters arm-mute mode (and exits back to your previous pad mode). While arm-mute is active, **`SHIFT + MUTE + Pad n`** — or the **`[ARM MUTE]`** pill in the Mixer header (showing the armed count as `ARM MUTE (N)`) — arms Rack or Track `n` on the next pattern boundary instead of immediately muting: armed pads blink `BlinkSlow`, switching to `BlinkFast` in the last 4 steps before the boundary. The latch commits on the quantized wrap boundary as one atomic **`MUTE LATCH`** undo step (Rack mutes obey BOMB #1, and per-Rack Track masks cover all 16×16 cells); once committed the armed mask clears.
- Configure muted pad LED brightness (`OFF`, `FAINT`, `LOW`, `MEDIUM`, `HIGH`) in **`UTILITY › PADS & STRIP › MUTE LED BRIGHTNESS`**.

---

## 4. 3-Scope Pattern Launch & `PATTERN` Cascade

Pattern switching supports three scopes (**`GLB`**, **`SCN`**, **`TRK`**):
- **`GLB` (Global):** Switching to Pattern `k` switches **all 16 Racks × 16 Tracks** together on the quantize boundary.
- **`SCN` (Rack / Scene):** Switching to Pattern `k` switches **all 16 Tracks of the focused Rack** only, leaving other Racks undisturbed.
- **`TRK` (Track):** Switching to Pattern `k` switches **only the selected Track** `(R_r, T_t)`.

### Pattern Gestures (`PATTERN` Key)

- **Hold `PATTERN` + `STEP 1–16`:** Quantized pattern launch in the active scope (`GLB`, `SCN`, or `TRK`). Held `STEP` LEDs show active, populated, empty, and queued-blinking patterns.
- **Hold `SCENE` + `STEP 1–16`:** Quantized Rack/Scene pattern launch.
- **3-Step Silent Cascade (`Hold PATTERN` + `Pad S` → `Pad T` → `Pad P`):**
  - Hold `PATTERN` + press `Pad S` (Rack `S`), then release → opens `SEQUENCE` for Rack `S`.
  - Hold `PATTERN` + press `Pad S` → `Pad T` (Track `T`), then release → opens the Track Pattern Editor for `(R_S › T_T)`.
  - Hold `PATTERN` + press `Pad S` → `Pad T` → `Pad P` (without releasing) → **3D teleport** straight to `(Rack S › Track T › Pattern P)`.
- **`SHIFT + PATTERN`:** Cycles the pattern-step-key mode `Off -> Pattern Length -> TrackLength -> Off`:
  - **Pattern Length:** `STEP 1–16` + `BAR 1–4` set the pattern length (`4–64` steps).
  - **TrackLength:** single-tap `STEP 1..k` sets this track's loop from step `1`; hold step `A` + press step `B` sets the `[min, max]` loop window across bars and Racks. `BAR 1–4` selects the shown bar; lamps draw white loop endpoints, the track colour inside the loop, and dim out-of-loop steps. The UI shows the track's loop playhead.
- **`SHIFT + PATTERN + Pad M`:** Clears triggers on Track `M` (moved behind `SHIFT` so bare `PATTERN + Pad` never wipes patterns accidentally).

---

## 5. `BUSES` Matrix, `DeviceView` & Studio DSP

<p align="center">
  <img src="media/deviceview.png" alt="DeviceView 5-scope FX chain strip" width="800">
</p>

Tap **`BUSES (N)`** in the ContextBar to open the **`BUSES`** matrix (`TRACKS`, `RACKS 1-16`, `GLOBAL BUSES`, `OUTPUTS`), and tap any slot to jump directly into **DeviceView** (or open FX chains from `TrackMenu`). `BUSES` shows per-slot `SC` active badges and a `CHAINS X/128` budget readout; `TrackMenu` exposes 3 large vertical Pro Groovebox FX cards (`EffectIcon`, `ON/BYP` toggle, `SC` badge, live activity mini-meter) with no redundant `BUSES MATRIX >` link. The `[OUTPUTS]` tab uses a 4-col analog layout (`RACKS | TRACKS | BUSES`) for `MST` / `OUT 3-4/5-6/7-8` / Send A/B output assignment (`project.sendAOutput` / `project.sendBOutput`), hiding dead USB columns on Linux 3.0.101 (USB UAC2 6.12 remains DEV STAGE). Track Direct Out (`OUT 3/4`, `5/6`, `7/8`) is exclusive vs the parent rack bus (no double-output to `MAIN + OUT 3/4`) and applies across all 16 active racks independent of UI focus (see [`ADR-TWL-09`](00-inception/ADR-TWL-09-authority-organigram.md)).

### Chain Slot Limits (5 Scopes)

| Scope Tab | Target | Max Slots per Chain | Notes |
| :--- | :--- | :---: | :--- |
| **`TRK`** | Selected Track (`T01..T16`) | **3** | Up to **128 active Track FX chains** project-wide across 256 tracks |
| **`RCK`** | Focused Rack Bus (`R01..R16`) | **3** | Processes the summed stereo bus of that Rack (`16 × 3 = 48` slots) |
| **`SND A`** | Global Send A Bus | **2** | Shared Send A return processing |
| **`SND B`** | Global Send B Bus | **2** | Shared Send B return processing |
| **`MST`** | Global Master Bus | **3** | Final stereo bus before hardware outputs |

### DeviceView Controls

- **`<` / `>` / Touch Reorder:** Reorder the selected device earlier or later in the serial chain (buttons or horizontal 3-slot `TouchReorder` drag in `DeviceView` and `TrackMenu` FX cards, `device.move`).
- **`+ FX` / `DEL`:** Insert a built-in effect or external CLAP plug-in (`sp16plugins` SPEC 0.2), or remove the selected device cleanly (`RetireQueue` reclaims it off-thread with zero audio clicks).
- **`SELECT FX` group tabs:** Opening `SELECT FX` shows `3` tactile group tabs — **`STOCK`** / **`STUDIO`** / **`PLUGIN`** (`fx::EffectGroup`) — across all `5` scopes (Track, Rack, Send A, Send B, Master). The popup auto-selects the current effect's group on open, and the always-accessible **`[OFF / NONE]`** control (touch, or rotary focus index `0`) unloads the slot without hunting through a long list.
- **SC (Sidechain):** Two-Layer Source picker (OFF, current-rack tracks, 2-step OTHER RACK TRACK R01..R16 -> T01..T16, RACK 01..16, SEND A/B, MASTER) plus an interactive SC TAP pill (POST / PRE / POST-FX) with an enriched SC badge. Cyclic routings are automatically rejected with a cycle-rejection toast to protect audio stability.
- **`AFS`:** Assign or move the onboard **Prophet-6-derived analog filter** directly to this scope (strict single-owner: `MASTER`, `RACK 01..16`, or `RACK XX -> TRACK 01..16`; direct two-layer selector in `AfsProcessorScreen`).
- **`BYPASS` & `ON/BYP`:** Click-free bypass per device (`~10 ms` smooth transition).
- **Animated Tactile FX Visuals:** Each of the 24 built-in FX renders a live 60 fps RT-safe visual across the full `kDevVisualZone` (`1216x308` lpx) driven by focused-slot `FxTelemetrySnapshot` (zero RT heap allocs; pre/post spectrum/RTA, phase correlation, GR/In history, oscilloscopes). All visuals are 100% tactile (`TouchPickup1D`/`TouchPickup2D`, Zero-Jump, `RELATIVE`/`CATCH`, `SHIFT+Tap` Direct Set, `+44` lpx TouchOverlay, safe double-tap reset for EQ Gain `0.0 dB` and Utility Pan `C`) and every FX shows a distinct hardware-grade pro-audio vector `EffectIcon` (0 fallback to `ext`).
- **DSP Budget Governor:** Monitors engine load on a real wall-time budget; engages at **85%** DSP and releases at **75%**, guarding heavy additions above the engage threshold to prevent audio dropouts (`0 XRUNs`).

### Built-in Studio DSP Devices

Alongside classic SP-16 insert/bus effects (`Chorus`, `Flanger`, `Phaser`, `Lo-Fi`, `Distortion`, `Compressor`, `Ducker`, `Insert Delay`, `Send Delay`, `Reverb`, `Vintage Pitch`, `Multi-Mode Filter`) and external **CLAP** effects, SP16:LIVE includes the Studio DSP suite:

- **`UTILITY`:** Gain (`-inf..+36 dB`), stereo Width (`0..200%`), channel mode (`Stereo/Mono/L/R/Swap`), L/R phase invert, DC filter, Balance.
- **`STUDIO EQ` / `2 BAND EQ`:** Multi-band TPT/SVF equalizer with live spectrum (`FFT`) visualization.
- **`STUDIO COMP`:** Feed-forward stereo compressor with RMS/Peak detection, soft knee, optional `2 ms` look-ahead, sidechain HPF, external stereo sidechain key (Peak/RMS detection with self-fallback when unassigned, main-input metering preserved), and live Gain Reduction metering.
- **`DUCKER`:** External-sidechain rising-edge audio trigger at `-24 dBFS` with `-30 dBFS` hysteresis re-arm, while preserving legacy `triggerMask` behavior when unassigned. Available as a Stock FX on all `5` scopes (Track Insert, Rack Bus, Send A, Send B, Master); when an external Sidechain is connected it triggers exclusively from that Sidechain audio (no double-trigger with the legacy `SOURCE`), and falls back to the legacy `SOURCE` trigger when SC is OFF.
- **`AUTO FILTER`:** Zero-Delay Feedback (ZDF) SVF / 4-pole ladder filter (`LP`, `BP`, `HP`, `Notch`) with LFO, envelope follower, and external sidechain modulation.
- **`SATURATOR`:** 2× oversampled waveshaper with symmetric/asymmetric `tanh`, soft-clip, and wavefold curves, drive, tone, and DC blocker.
- **`MULTI DELAY`:** 6 stereo algorithms (**`DigitalStereo`**, **`PingPong`**, **`TapeWarm`**, **`BbdAnalog`**, **`DualTap`**, **`Diffused`**) with click-free `~10 ms` (`448`-frame) crossfades when switching algorithms live.
- **`MULTI REVERB`:** 6 stereo reverb algorithms (**`Hall`**, **`Room`**, **`Plate`**, **`Chamber`**, **`Shimmer`**, **`SpringNonLinear`**) with click-free `~10 ms` (`448`-frame) algorithm crossfades and automatic `-120 dBFS` tail sleep.
- **`MASTER LIMITER`:** Look-ahead brickwall limiter (`-6.0..-0.1 dBFS` ceiling) with live Gain Reduction readout.

---

## 6. 2-Level Mixer (`HOME`)

Press **`HOME`** from anywhere to open the **2-Level Mixer** (`MixerScreen`), and press **`HOME`** again (or tap the **`RACKS`** / **`TRACKS`** `FolderTabs` at the top of the mixer) to toggle between its two layers:

<table>
  <tr>
    <td width="50%" align="center">
      <img src="media/mixer-racks.png" alt="Mixer Layer 1 — 16 Racks" width="100%"><br>
      <sub><b>Layer 1 (`RACKS`):</b> 16 stereo Rack faders with live peak &amp; gain-reduction bars, Pan, Send A/B, Output Assign, plus fixed <code>SEND A</code>, <code>SEND B</code>, and <code>MASTER</code> strips.</sub>
    </td>
    <td width="50%" align="center">
      <img src="media/mixer-tracks.png" alt="Mixer Layer 2 — 16 Tracks" width="100%"><br>
      <sub><b>Layer 2 (`TRACKS`):</b> 16 Track faders of the focused Rack with live track meters, <code>R01..R16</code> / output assignment, Pan, Send, Mute, and Solo.</sub>
    </td>
  </tr>
</table>

- **Live Rack Swap in Mixer:** While in Mixer, hold **`SCENE + Pad r`** to switch Layer 2 immediately to Rack `r`'s 16 tracks without leaving Mixer.
- **Touch Faders & Encoders:** Drag directly over any strip meter (`markerOver`) to move its fader with **zero-jump pickup** (PR `#170`: a tap only selects the strip, never jumps the level; double-tapping no longer resets volume). Knobs `1-3` control the selected strip's `VOLUME`, `PAN`, and `SEND A`; Knobs `4-6` control `SEND B`, global `SEND A RETURN`, and `SEND B RETURN` (in Track layer) or Rack/Master returns.
- **Pre/Post Sends (ADR-TWL-09):** Track (`send.preFader` / `send.preFaderB`) and RackBus (`rack.sendAPreFader` / `rack.sendBPreFader`) can select **pre-fader** (post-FX/pre-fader, still gated by Rack Mute) or **post-fader** (default).
- **`SEND HINT` caution toast:** When you raise a send that cannot be heard, Mixer shows a smart throttled caution toast (`3000 ms`, max `1x` per screen open / reason change) for both Track Send A/B and Rack Send A/B, in priority order: (1) Rack muted (BOMB #1), (2) Send Return `0`, (3) Empty Send FX chain, (4) Post-fader with Channel Vol `0`. Fix the reported cause — unmute the Rack, raise the return, load a Send FX, or raise the channel volume / switch the send pre-fader — and no further hint fires for that reason.
- **Top-Right Header Controls:** `[ARM MUTE]` (toggles arm-mute mode; shows `ARM MUTE (N)` with the armed Rack/Track count and a warn outline while active), `[SND A/B PRE/POST]` (Track pre/post-fader send selection), `AFS` (Prophet-6 analog filter owner, two-layer direct selector), `[CLR M:x S:y]` (undoable clear mute/solo backed by `mixer.clearMuteSolo`), and `OUTPUTS` (`OUTPUT SETTING`).

---

## 7. Onboard Prophet-6-Derived Analog Filter: Single-Owner Rule

The Pioneer SP-16 has an onboard analog filter derived from the Dave Smith **Prophet-6** in hardware. In SP16:LIVE, **only one target can own the analog filter at a time** (strict single-owner invariant, ADR-TWL-09):
- **`MASTER`**
- **`RACK 01..16`** (Pre or Post Rack FX)
- **`RACK XX -> TRACK 01..16`** (Pre or Post Track FX)

If the analog filter is already active elsewhere and you enable `AFS` in `DeviceView` or `ANALOG FILTER SETTING` on a new target, SP16:LIVE prompts:
> **`Prophet-6 in use by <Owner> — move to <Target>?` — `[Cancel]` / `[Move Here]`**

Choosing **`Move Here`** performs a clickless `256`-sample fade-out on the previous owner and fades in smoothly on the new owner without interrupting audio. Cloning a track or rack that holds AFS automatically bypasses AFS on the copy so hardware ownership never collides.

---

## 8. Arranger (`SONG`) & Stock `.prj` Compatibility

### Arranger (`SONG`)

Open **`SONG`** from the top ContextBar:
- Each Arranger row defines a **`RACKS`** bitmask (`rackMask`) so you can activate a single Rack (`01`) or multiple concurrent Racks (`R01+R03+R07`), a **`PATTERN`** (`01..16`), **`REPEAT`** count (`1..99`), and an optional **`BPM`** override (`--` keeps project tempo).
- Toggle **`ARRANGEMENT`** on the left rail (or press **`SHIFT + SelectorPush`** on a row to start playback from that row). Racks excluded from a row's `rackMask` mute cleanly into zero-CPU idle sleep while included Racks enter phase-locked.

### Stock `.prj` Import (`Exclusive` Mode)

When you open an official Pioneer SP-16 **`.prj`** project (or `.tpkg` / `.scn`), SP16:LIVE maps its 16 scenes into `R01..R16` and automatically marks those Racks as **`Exclusive`** launch mode:
- Launching an `Exclusive` Rack auto-mutes peer `Exclusive` Racks so your imported Pioneer set behaves identically to the stock firmware.
- You can switch any Rack between **`Exclusive`** and **`Layered` (Concurrent)** at any time without losing your patterns or sounds.

---

## 9. Pro Sampler & Waveform Editor

<p align="center">
  <img src="media/sampler-editor.png" alt="Sampler and Waveform Editor" width="800">
</p>

- **Live Sampling (`SHIFT + TRACK`):**
  - **Retro Capture:** Grab audio you just played or auditioned from the continuous ring buffer even if you forgot to press `REC` first.
  - **Synced Overdub & 8-Layer Undo:** Layer takes in sync with the master transport, nudge take alignment (`NUDGE` in ms), and step back through up to **8 layers** of recording undo.
  - **`UNSAVED TAKE` Protection:** Unsaved live takes are protected against accidental track swaps, copies, or deletes until you save or unload them.
- **Sampling / Edit & Playback Editor:**
  - **Smart Sample Prep:** One-tap **Auto-Trim**, **Auto-Normalize**, **Zero-Crossing** snap, Multi-Take history, and native **`.flac`** sample loading.
  - **Transient Auto-Slice (`SLICE`):** Automatically detects transients and maps slices across pads `1–16` with per-step RGB LED slice colors.
  - **Movable Slice 1 START:** In `SET SLICE`, Slice 1's `START` is unlocked and editable from the strip (Knob 3) or by touch drag; the moved start is preserved across `GRID SLICE` and `AUTO SLICE` edits.
  - **Offline WAV Editor (`PLAYBACK › EDIT`):** Destructive **Trim**, **Normalize**, **Fade In**, **Fade Out**, and **Reverse** directly on the instrument.
  - **Hybrid Disk Streaming:** Long stems and backing tracks stream from USB (`Role::Stream`) without filling the unit's 1 GiB DDR3 RAM.

---

## LFO Auto-Discover & Two-Layer Modulation (`#169`)

- **LFO 4-Target Matrix:** Up to 4 simultaneous modulation targets per track with independent bipolar depth (-100%..+100%) and `SendAmountB` modulation. 2-panel `LfoScreen` redesign with draggable bipolar depth bars and `+MAP` Touch-to-Learn. Full 3-slot FX/CLAP parameter modulation via `StripPlugMod` (hiding empty slots and showing real CLAP parameter names). Backward-compatible CBOR migration of legacy destination/depth into target 0.
- **LFO Auto-Discover (`#175`, `#178`):** `seq.stepProb` and `seq.stepMute` targets active across all 16x16 concurrent cells on Sample and MIDI tracks (`kParamCount = 195` at `#175`); PR `#178` adds `env.decay` and `env.sustain` under `AMP ENV` (6-slot amp-envelope modulation across all 16x16 Racks) with `kParamCount = 197`.
- **XY FX Rack Routing:** Target MASTER or RACK 01..16 (`XyFxState::targetRack` tag 19, `XyField::TargetRack`, respecting BOMB #1 muted-rack authority) with interactive `TARGET` pill in `XyFxScreen`, plus P1 fix removing redundant `Structure::Project` bridge flood in `XyFxCommand`.
- **Touch Strip USER1/USER2 Two-Layer:** TRACK | RACK | SEND layer selectors exposing Rack (`rack.volume/pan/send/sendB/fx1..3`) and Send (`project.send*Volume, sendA/B.fx1..2`) targets in Ribbon, MotionPlayer, TouchStripScreen, and MotionScreen (preserving `sizeof(EngineMsg) <= 32`).
- **CLAP/SendB Modulation:** `StripPlugMod` handles 3-slot FX/CLAP parameter modulation, hiding empty slots and showing real CLAP parameter names.

---

## 9.1 Touch Gestures, `TOUCH PICKUP` & Universal TouchScroll (`#170`)

Every touch target now follows one **zero-jump** gesture contract, implemented in the `0`-heap-allocation `gui::touch` module with Sticky Pointer Capture and a global floating TouchOverlay (numeric tooltip, crosshair, Catch ghost):

| Gesture | Result |
| :--- | :--- |
| **Tap** | Selects the control / item only — **never jumps** its value. |
| **Drag** | Adjusts relative to where you touched (or waits for your finger to catch the current value in `CATCH` mode). |
| **`SHIFT + Tap / Drag`** | **Direct Set** — jumps straight to the touched position. |
| **Vertical Swipe** | Scrolls lists/tables/popups when `|dy| > 12 lpx` and cancels item activation; a clean tap (`|dy| <= 12 lpx`) activates normally. |
| **`SHIFT + Swipe`** | `4x` faster scrolling; horizontal drag reorders slots where supported. |

- **`TOUCH PICKUP` Preference:** Set **`UTILITY › PADS / TOUCH › TOUCH PICKUP`** (`touch.pickupMode`, persisted machine preference) to **`RELATIVE`** (default — finger offset moves the value from its starting point) or **`CATCH`** (value only follows once your finger crosses it, like a hardware fader cap). The same preference drives `Mixer` faders, `AmpEnvelope`, `XyFx` (HOLD/LATCH safe), `Motion`, `LFO` (2D wave + 4 bipolar depth bars; double-tap a bar to safely reset depth to `0%`), `SetSlice` / `Playback` / `SamplingEdit` markers + overview pan, `Sequence` micro-timing lane + `BAR` tap, MIDI `CC1`/`CC2` faders + `PianoKeyboard` glissando/octave bar, and `Utility` 1-tap boolean toggles / horizontal drags.
- **Universal TouchScroll:** All `13` lists, tables and popups (including `Browse`, `Arranger`, `Controllers`, `DeviceMatrix`, `TouchStrip`, `Project`, `Utility`, `CopyTarget`, `SourcePopup`, `GridPopup`, `ListPopup`, `PresetBrowser`, `SettingPopup`) share the same `12 lpx` tap-vs-scroll threshold.
- **StatusRow & Toast Feedback:** Tap any ancestor segment in the **StatusRow breadcrumb** to jump straight back to that parent screen (`HOME` returns home), or tap the **`DSP%`** badge to open **`UTILITY › INFO`**. Tap a **Toast** notification to dismiss it immediately; long messages automatically fit the available status-row slot with clean `...` truncation.

---

## 9.2 Hardware Status Badges, Universal MUTE/SOLO View & Encoder Reset (`#174`)

- **StatusRow hardware badges:** The top bar shows a compact `PAD` badge with the current pad mode (`PLAY`, `TRK`, `MUTE`, `SLICE`, `SCALE`, `CAP` while the screen captures the pads, `R·…` in Global Rack view) plus a hold-progress bar while a mode key is held, and a `STRIP` badge (`PIT`, `RPT`, `U1`, `U2`, `SCR`) with a live position tick while the touch strip is touched. Long toasts now shrink to the remaining space so they never overlap the badges.
- **Universal MUTE/SOLO view:** While `MUTE` is active (hold `MUTE` for `SOLO`), pad/row taps toggle mutes or solos on `Mixer`, `DeviceMatrix` (`TRACKS` and `RACKS 1-16`), `Sequence`, `SamplingEdit`, and `LiveSampling` too, not only on `HOME`; the affected area is framed in accent (mute) or warn (solo).
- **`SHIFT + Encoder Push` = Reset:** Push an encoder while holding `SHIFT` to reset that parameter to its default value (a toast confirms it); with `STEP` held, the same gesture resets the P-lock on every held step.
- **Encoder highlight:** The active `Encoder 1..6` column is clearly highlighted, so you always see which parameter each knob controls.
- **Two-Layer pad/LED coherence:** Pads and LEDs stay 1:1 with what you are editing: Global Rack vs Track across `Mixer` layers and `DeviceMatrix` tabs, the Global Rack override, no `Flash` on muted/silenced pads, `SamplingEdit` captured-pad lighting without misleading `SLICE`/`SCALE`/`MUTE` LEDs, and `TRACK` silent selection that restores your previous mode on release.

---

## 9.3 Sequence Editor SHIFT Layer, Multi-Step P-Lock, Global Undo/Redo & Slice 1 START (`#176`)

- **`SEQUENCE` `SHIFT` knob layer (`SEQ SHIFT`):** Hold **`SHIFT`** on the Sequence screen to switch the knob strip from the normal step columns to the 6-column `SEQ SHIFT` layer: **`K1 OFFSET | K2 CONDITION | K3 PROBABILITY | K4 RESET | K5 RATE | K6 LENGTH`** (targeting the held steps, or the whole track when none are held). `StepGrid` dims out-of-loop steps and shows condition/probability badges while `SHIFT` is held.
- **`RAND SLICES`:** The Sequence screen's bottom `RAND SLICES` button (`seq.randomizeSlices`) assigns random slices to all active triggers using a deterministic splitmix32 sequence, as **one atomic undo step**.
- **Multi-Step P-Lock:** Hold one or more `STEP` keys and turn an encoder to write the same P-lock to every held step; the knob strip shows **`STEPS xN`** and the write is recorded as one atomic **`MULTI-STEP LOCK`** undo group. **`SHIFT + Encoder Push`** resets all held steps in the same group.
- **Global Physical Undo/Redo (Option 1, `InputRouter` SSOT):**
  - **`SHIFT + BACK`:** Global Undo on every screen with a toast (`Undo: <label>`, `Undo`, or `Nothing to undo`).
  - **`SHIFT + HOME` short tap `< 600 ms`:** Global Redo with a toast (`Redo: <label>`, `Redo`, or `Nothing to redo`).
  - **`SHIFT + HOME` hold `>= 600 ms`:** Opens `UTILITY` instead of Redo.
  - Undo/Redo resyncs the full 16×16 cross-rack engine state, and is ignored while a live-take undo group is open.
- **Movable Slice 1 START:** In `SET SLICE`, Slice 1's `START` (`grids[0]`) is unlocked and editable via Knob 3 or touch drag; the moved start is preserved when changing `GRID SLICE` count or running `AUTO SLICE`.

---

## 9.4 Lock End Modes (STEP / LATCH / RING), SELECT FX Groups & SEND HINT (`#177`)

- **Step-held tap cycles the Lock End Mode:** Hold one or more `STEP` keys, then **tap a locked `KnobStrip` column** to cycle how that P-lock ends — **`STEP -> LATCH`** in Mixer, or **`STEP -> LATCH -> RING`** on Track Insert FX `1..3`. The cycle goes through `ParamSource::cycleLockMode` as `1` atomic **`LOCK MODE`** undo group; `ParamColumn` shows a **`LATCH`** / **`RING`** badge and a brief toast confirms the new mode (`Lock mode: LATCH` / `Lock mode: RING` / `Lock mode: STEP`).
  - **`STEP`:** the locked value applies only to that step, then reverts to the base value with a `485`-frame (~`11 ms`) anti-click glide (no click or zipper noise).
  - **`LATCH`:** the locked value holds from its step until the next lock on that parameter (or STOP / pattern switch).
  - **`RING`:** the FX insert tail keeps its locked parameters ringing after the step ends — the tail is held in the sparse Track FX chain (`0..127 x 3` units) until the stereo output decays to `<= -90 dBFS` for `128` frames, and tails are **not** interrupted by switching Racks, so reverb/delay rings out naturally under your next Rack.
- **`SELECT FX` 3-group tabs:** `SELECT FX` now opens on `3` tactile tabs — **`STOCK`** / **`STUDIO`** / **`PLUGIN`** (`fx::EffectGroup`) — in all `5` scopes (Track, Rack, Send A, Send B, Master). The tab of the currently loaded effect is auto-selected on open; tap another tab (or `SHIFT` + turn) to browse a different group. **`[OFF / NONE]`** is always visible (touch, or rotary focus index `0`) to unload the slot.
- **Mixer `SEND HINT` cautions:** Raising a Track or Rack Send A/B that would be inaudible triggers a throttled caution toast (`3000 ms`, at most `1x` per screen open / reason change) in priority order: Rack muted (BOMB #1), Send Return `0`, Empty Send FX chain, then Post-fader with Channel Vol `0`. See §6.

---

## 9.5 Real ADSR / AHDSR Amp Envelope (`#178`)

Open **`AMP ENVELOPE`** from `TrackMenu` (or turn the rotary on the envelope graph to move the active handle; **`SHIFT + Encoder Push`** focuses the rail, and turning past `SYNC` returns to the handles). The header shows the live **`R%02d T%02d`** context badge, and the graph auto-refits for the active Rack/Track (`16x16` multi-rack) so switching Racks or Tracks immediately shows that voice's own envelope.

- **4 interactive touch handles (`A` / `D` / `S` / `R`):** Drag the **Attack**, **Decay**, **Sustain** and **Release** handles directly on the graph with `44x44 lpx` non-overlapping touch targets on the `4-lpx` grid, following the universal zero-jump `TOUCH PICKUP` contract (`RELATIVE` / `CATCH`, `SHIFT + Tap/Drag` Direct Set; see §9.1).
- **6-encoder strip:** **`K1 ATTACK | K2 DECAY | K3 SUSTAIN | K4 RELEASE | K5 VELOCITY | K6 TRIGGER`**, with **`HOLD`** preserved in the **`SETTING`** popup alongside `SYNC` on the rail. `env.decay` and `env.sustain` are `0..127` display indices (sustain `127 = 100%`).
- **Gate vs One-Shot behavior:** The real ADSR/AHDSR state machine runs **Attack -> optional finite Hold -> linear/geometric Decay -> Sustain while the Gate is held** (Gate / `TRIGGER` gated mode), and **Attack -> Hold -> Decay -> automatic Release** in **One-Shot** mode; `EvRelease` is accepted from all `4` stages, and bypass edits take effect live (`bypassChanged`).
- **LFO modulation:** `6`-slot amplitude-envelope modulation (`env.velocity`, `env.attack`, `env.hold`, `env.release`, `env.decay`, `env.sustain`) runs across all `16x16` concurrent Racks & `GlobalVoicePool`, with LFO Auto-Discover exposing **`env.decay`** and **`env.sustain`** under **`AMP ENV`** (`kParamCount = 197`).
- **100% `.prj` AHR compatibility:** When `decay == 0` and `sustain == 100%` (default `127`), the envelope is **100% bit-exact** to the legacy AHR bypass path, so all existing CBOR projects and stock `.prj` imports play unchanged. Exporting a `.prj` with active ADSR parameters emits a clean, non-fatal degradation warning (stock `.prj` cannot store `env.decay` / `env.sustain`).

---

## 9.6 16×16 Full-Platform Parity (PR-B7A, `#179`)

- **Background-rack LFO isolation:** LFO modulation for pitch, AmpEnv (incl. Decay/Sustain), FX, and rack mix/sends is routed to its owning rack `0..15` only; no LFO target leaks into the focused rack.
- **Per-rack FX masks & Ducker:** `Ducker` triggers exclusively from an external Sidechain when connected (no double-trigger with legacy `SOURCE`; legacy trigger preserved when SC is OFF) and is available on all `5` scopes (Track Insert, Rack Bus, Send A, Send B, Master).
- **Sidechain graph & ghost taps:** muted-rack PreFader/PostInsert ghost Track taps stay alive across BOMB #1 (PreFader ghost sidechain), while PostFader muted taps return silence; the 16×16 `SidechainGraph` sorts every rack's own `trackWaves` in block N regardless of focus.
- **Global FX sync & per-rack MIDI Out:** `EngineSync::syncGlobalFx()` runs on global slot mutations/undo-redo (Send A/B/Master); `MidiStage::lastScene_` keeps `16` independent racks.
- **`R%02d T%02d` multi-rack indicators:** LFO, Mixer SND PRE/POST, XY FX TRACKS, Sequence MUTE/SOLO, MIDI BY TRACK, FxSelect subtitles and Ducker SOURCE popups carry explicit `R%02d` / `R%02d T%02d` context badges; `MotionScreen`/`LfoScreen` refreshes are keyed by `(rack, track)`. Modal strip touch-down in `ShellPopups` resets `dragStartX_`/`stripDragged_`.

## 9.7 16x16 Swiss-Watch Consistency & Live MIDI Audition (`#180`)
- **Live Touch Piano Audition on MIDI Tracks:** tapping or dragging keys on the MIDI Track touchscreen keyboard plays live notes immediately through the active Rack/Track context.
- **Muted Rack Bus Ghost Sidechain:** muting a Rack still feeds `PRE` (Pre-Fader) and `POST-FX` (Post-Insert) sidechain triggers to downstream Compressors and Duckers on other Racks, while muting `POST` (Post-Fader) output cleanly.
- **Viewed Device Encoder Targeting:** turning the 6 hardware encoders, resetting with `SHIFT + Push`, or cycling lock modes while viewing any Effect Panel always edits that displayed Rack/Track/Send/Master device slot (`R01 T01.1` header badge).
- **16x16 Concurrent Motion Sequences (`#181`):** recorded Motion automation now plays continuously across all 16 concurrent Racks (including background Racks and polymetric track loops), handing off seamlessly whenever you switch Rack focus.

## 9.8 Live Modulation Ticks, TWO TONE Waveform, SCROLL NAMES Marquee & Illustrated User Manual (`#182`)

- **Live Modulation Ticks (See What You Hear):** compact lock-free `viewmodel::FocusedModSnapshot` (`124 B` POD) drives live `p.mod` ticks across `ParamColumn`, `ShellStrip` (Track/Rack/FX), `MixerScreen`/`ChannelStrip` (Layer 1 Racks & Layer 2 Tracks), and `EffectPanelPaint`.
- **TWO TONE Waveform & SCROLL NAMES Marquee (`UTILITY -> DISPLAY`):** persisted `display.waveformStyle` (`TWO TONE` peak 45% + real O(1) RMS core 100% default vs `STANDARD`) in `WaveformEditor` and `RingView`; persisted `display.scrollNames` (`ON`/`OFF`) with deterministic zero-alloc `gui::marquee` (`800 ms` hold, `32 lpx/s`, `reduceMotion`-aware) + `DrawList::pushClip`/`popClip` in `HomeScreen`, `TrackMenu`, and `ParamColumn`.
- **Illustrated User Manual:** musician-facing `docs/USER-MANUAL.md` with `24` embedded `800x480` screenshots (`docs/manual/images/`).

---

## 10. MIDI Channel Map (IN & OUT) — Two-Layer

MIDI channel mapping is two-layer and symmetric for IN/OUT (ADR-TWL-09):
- **BY RACK:** 16 Racks map to MIDI channels `CH 1..16`.
- **BY TRACK:** select a Rack (`R01..R16`), then map Tracks `1..16` within that Rack.
- **Compatibility & reset:** legacy `channels[16]` mirror is preserved for backward-compatible behavior, and an integrated **RESET** restores the default mapping for the active scope.

---

## 11. Safe Power-Off, Exit & USB Storage

- **Power Off (`POWER` button or `AUTO STANDBY`):** Requires **`bootmenu 1.3.0+`**. SP16:LIVE saves your project, preferences, and unsaved resume state with atomic FAT32 verification, mutes hardware outputs, drains all audio streams, clears the display, and hands off to `bootmenu` (`rc=76`) to unmount your USB stick cleanly before cutting power. Next boot resumes right where you left off.
- **Return to Boot Menu (`SHIFT + USB STOP` held `1.5 s`):** Or open **`UTILITY › SYSTEM › EXIT TO BOOTMENU`** to switch back to Classic Base or Official SP-16 software without power-cycling.
- **USB Mass Storage Mode:** Available in **`UTILITY › SYSTEM › USB MASS STORAGE MODE`** when stopped and not booted from the target USB stick (or eject secondary media with **`USB STOP`** held `2 s` when safe).
