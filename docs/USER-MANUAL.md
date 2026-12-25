# SP16:LIVE Illustrated User Manual & Performer Guide

This manual is for musicians and live performers using **SP16:LIVE** on a Pioneer DJ TORAIZ SP-16. It explains the instrument in plain language and shows the real 800 x 480 screens you will see on the hardware. Keep it next to your instrument alongside the [performer workflow guide](WORKFLOW-GUIDE.md).

## Contents

1. [Welcome & Signal Flow](#1-welcome--signal-flow)
2. [Navigation & Two-Layer Architecture](#2-navigation--two-layer-architecture)
3. [Hardware Controls & Physical Shortcut Cheat Sheet](#3-hardware-controls--physical-shortcut-cheat-sheet)
4. [Pads, Velocity, Mute/Solo & Touch Strip](#4-pads-velocity-mutesolo--touch-strip)
5. [Sampling, Playback & Slicing](#5-sampling-playback--slicing)
6. [Real ADSR / AHDSR Amplitude Envelope](#6-real-adsr--ahdsr-amplitude-envelope)
7. [Polymetric Sequencer, Conditions & Parameter Locks](#7-polymetric-sequencer-conditions--parameter-locks)
8. [Live Modulation](#8-live-modulation)
9. [Effects Engine & XY FX](#9-effects-engine--xy-fx)
10. [Universal Sidechain & Ghost Kick](#10-universal-sidechain--ghost-kick)
11. [Two-Layer Mixer, Sends, Analog Outputs & Prophet-6 Filter](#11-two-layer-mixer-sends-analog-outputs--prophet-6-filter)
12. [Arranger, MIDI, External Plug-Ins & Utility Settings](#12-arranger-midi-external-plug-ins--utility-settings)
13. [Projects, USB Storage & Safe Shutdown](#13-projects-usb-storage--safe-shutdown)

---

## 1. Welcome & Signal Flow

**SP16:LIVE** turns your SP-16 into a live performance instrument with 16 concurrent Racks, each holding 16 Tracks (256 instruments total), all locked to one master clock. Instead of switching between exclusive scenes, every populated Rack keeps running in the background when you press PLAY. You bring Racks and Tracks in and out with mute, solo, and quantized launches while the groove never stops.

### Signal Flow

```text
Voices & Producers (Sample / Stream / Thru / Plug-in)
  -> Track FX chain (up to 3)
  -> Rack stereo bus (up to 3 Rack FX)
  -> Send A / Send B (up to 2 each)
  -> Master chain (up to 3 + Master Limiter)
  -> Outputs (MAIN 1-2, OUT 3-4, 5-6, 7-8, PHONES)
```

The onboard Prophet-6-derived analog filter can be inserted on the Master, a Rack, or a single Track, but only one target owns it at a time.

---

## 2. Navigation & Two-Layer Architecture

SP16:LIVE has three main navigation states. You move through them with the physical Selector, pads, SCENE, BACK, and HOME controls.

- **Global view** - the Selector moves the Rack cursor (R01-R16) without cutting audio. Push Selector or press a Rack pad to focus that Rack.
- **Rack focused view** - the Selector chooses a Track (T01-T16). Press a Track pad to open that Track. Press BACK or tap SCENE to return to Global.
- **Track view** - all 16 pads stay performance-free for playing, slicing, and scales. BACK returns to the focused Rack; a second BACK or SCENE returns to Global.

The top bar (Context Bar) always gives touch access to PROJECT/BACK, BPM, the transport position, MIXER, BUSES, XY FX, SONG, and UTILITY. The Status Row shows the current pad mode (PLAY, TRACK, MUTE, SLICE, SCALE, and others) and touch-strip mode, plus a live DSP load badge.

![Global Rack View](manual/images/core-home-global.png)

![Rack Focused View](manual/images/core-home-rack-focused.png)

---

## 3. Hardware Controls & Physical Shortcut Cheat Sheet

Every action uses the real SP-16 panel. Hold SHIFT to reach the secondary layer.

| Shortcut | Action |
| :--- | :--- |
| SHIFT + BACK | Global Undo (toast shows what was undone) |
| SHIFT + HOME (short tap, under 600 ms) | Global Redo |
| SHIFT + HOME (hold, 600 ms or more) | Open Utility |
| SHIFT + Encoder push | Reset that parameter to its default (or reset a P-lock when steps are held) |
| SHIFT + MUTE | Enter arm-mute mode; armed Racks or Tracks mute on the next pattern boundary |
| SHIFT + PATTERN | Cycle pattern-step key mode: Off -> Pattern Length -> Track Length -> Off |
| SHIFT + PATTERN + Pad | Clear triggers on that Track |
| SHIFT + Tap / Drag | Direct set: jump straight to the touched value |
| SHIFT + Swipe | Four-times faster scrolling |
| SHIFT + TRACK | Open live sampling |
| SHIFT + REC | Undo the last take |
| SHIFT + STRIP MODE | Open BPM and Quantize |
| SHIFT + USB STOP (hold 1.5 s) | Return to the boot menu |
| Selector push | Confirm / focus the selected Rack or Track |
| HOME | Open the two-level Mixer; press again to toggle layers |
| SCENE (clean tap) | Open Scene view or toggle Global / Focused |
| BACK | Step back one level |
| PLAY | Launch all unmuted Racks phase-locked |
| STOP (once) | Fade loops and let tails ring |
| STOP (twice) | Hard silence |

**Touch Pickup** (set in Utility) chooses how faders and knobs respond: **RELATIVE** (default) moves the value from where you touch; **CATCH** waits until your finger reaches the current value before it follows.

---

## 4. Pads, Velocity, Mute/Solo & Touch Strip

Pad modes are PLAY, TRACK, MUTE, SLICE, and SCALE. The Status Row always shows which mode is active. Velocity and aftertouch remain available in performance modes.

- **Mute / Solo** follows your current context: Racks in Global view and Mixer layer 1; Tracks in Rack-focused view, Track view, and Mixer layer 2. Tap MUTE + pad to toggle mute; hold MUTE + pad to solo.
- **Arm-mute latch** (SHIFT + MUTE) lets you arm Racks or Tracks to mute on the next pattern boundary, with blinking pads that speed up in the last four steps.
- **Touch Strip** modes include pitch, repeat, and user layers. USER1 and USER2 expose Rack and Send targets on a second layer. The strip badge shows the current mode and position.
- Configure muted pad brightness in Utility under Pads and Strip.

---

## 5. Sampling, Playback & Slicing

Open a Track menu to reach sampling and playback tools.

![Track Menu (Sample)](manual/images/track-menu-sample.png)

- **Live sampling** (SHIFT + TRACK): Retro Capture grabs audio you just played even if you forgot to press record; synced overdub layers takes in time; up to eight layers of recording undo; unsaved takes are protected.
- **Sample editor**: Auto-Trim, Auto-Normalize, Zero-Crossing snap, multi-take history, and native FLAC loading.
- **Waveform styles** (Utility -> Display): **TWO TONE** (default) shows a peak outline at 45% with a real RMS core at 100%; **STANDARD** shows the classic waveform. The setting persists with your project.
- **Slicing**: Grid Slice, Auto Slice by transients, and RAND SLICES assign slices across pads. Movable Slice 1 START lets you edit the first slice's start point by knob or touch drag; the moved start survives Grid and Auto Slice edits.

![Playback Editor](manual/images/mod-playback.png)

![Set Slice](manual/images/mod-set-slice.png)

---

## 6. Real ADSR / AHDSR Amplitude Envelope

Open AMP ENVELOPE from a Track menu. The graph shows the active Rack and Track (R01 T01 style badge) and auto-fits when you switch.

- **Four touch handles (A, D, S, R)**: drag Attack, Decay, Sustain, and Release directly on the graph with zero-jump pickup.
- **Six encoders**: ATTACK, DECAY, SUSTAIN, RELEASE, VELOCITY, TRIGGER. HOLD is preserved in the SETTING popup alongside SYNC.
- **Gate vs One-Shot**: in Gate mode the envelope sustains while the gate is held; in One-Shot mode it runs Attack, Hold, Decay, then releases automatically. Release is accepted from every stage.
- **LFO modulation**: six envelope slots (velocity, attack, hold, release, decay, sustain) run across all Racks. LFO Auto-Discover exposes decay and sustain under AMP ENV.
- When decay is zero and sustain is full, the envelope matches the classic behavior exactly, so older projects play unchanged.

![Amplitude Envelope](manual/images/mod-amp-envelope.png)

---

## 7. Polymetric Sequencer, Conditions & Parameter Locks

Each Track has its own loop start and length, so Racks can run different meters at once.

- **Rates**: 1/32, 1/16 triplet, 1/16, 1/16 triplet, 1/8 triplet, 1/8, and others, with phase reset options (Free, Pattern, Bar 1 to Bars 16).
- **Conditions**: 38 step conditions including Always, first-play, and probability ratios from 1:2 to 8:8. Add probability per step.
- **Parameter locks**: hold one or more steps and turn an encoder to write the same lock to all held steps; the strip shows STEPS xN. SHIFT + encoder push resets the held locks.
- **Lock end modes**: tap a locked knob column while holding steps to cycle STEP -> LATCH (Mixer) or STEP -> LATCH -> RING (Track FX). STEP reverts smoothly; LATCH holds until the next lock; RING lets the FX tail ring out until silence.
- **Quantized mute latch**: SHIFT + MUTE arms Racks or Tracks to mute on the next pattern boundary, with blinking pads and one undo step.
- **RAND SLICES** assigns random slices to active triggers as one undo step.

![Sequence Editor](manual/images/mod-sequence.png)

---

## 8. Live Modulation

You can see modulation as it happens: live ticks appear on knobs and faders while sound is playing, so you always know what is moving.

- **LFO matrix**: up to four modulation targets per Track with independent bipolar depth (-100% to +100%) and Send B amount. Two panels with draggable depth bars and +MAP touch-to-learn.
- **Auto-Discover**: step probability, step mute, envelope decay, and envelope sustain targets are available across all Racks and Tracks.
- **FX and plug-in modulation**: three-slot modulation for FX and plug-in parameters, showing real parameter names and hiding empty slots.
- **Concurrent motion**: recorded motion automation plays across all 16 Racks, including background Racks and polymetric loops, handing off smoothly when you switch Rack focus.
- **XY FX routing**: target Master or any Rack, with an interactive TARGET pill.

![LFO Editor](manual/images/mod-lfo.png)

---

## 9. Effects Engine & XY FX

Effects are organized as a Pro Groovebox chain: 3 Track slots, 3 Rack slots, 2 Send A slots, 2 Send B slots, and 3 Master slots, with a budget of 128 active chains. Open BUSES then tap a slot, or open a Track menu's device cards.

![Device View (Track)](manual/images/core-device-fx-trk.png)

![FX Select Popup](manual/images/pop-fx-select.png)

- **SELECT FX tabs**: STOCK, STUDIO, and PLUGIN. The tab of the currently loaded effect is selected on open; OFF / NONE is always available to unload a slot.
- **Reorder**: drag the three-slot touch strip or use the < and > buttons.
- **Sidechain**: assign a source and tap point (PRE, POST, POST-FX) with a two-layer source picker.
- **Analog filter (AFS)**: move the Prophet-6-derived filter to the current target.
- **Bypass** is click-free per device.

**Concise guide to all 24 effects**

- Utility: gain, width, channel mode, phase invert, DC filter, balance.
- Studio EQ / 2 Band EQ: multi-band EQ with live spectrum.
- Studio Comp: feed-forward stereo compressor with RMS/Peak, soft knee, look-ahead, external sidechain key.
- Ducker: external sidechain trigger with hysteresis; falls back to legacy source when no sidechain.
- Auto Filter: ZDF SVF / ladder filter with LFO, envelope follower, sidechain.
- Saturator: oversampled waveshaper with symmetric/asymmetric curves.
- Multi Delay: six stereo algorithms (Digital Stereo, Ping Pong, Tape Warm, BBD Analog, Dual Tap, Diffused).
- Multi Reverb: six algorithms (Hall, Room, Plate, Chamber, Shimmer, Spring NonLinear).
- Master Limiter: look-ahead brickwall limiter.
- Chorus, Flanger, Phaser, Lo-Fi, Distortion, Vintage Pitch, Reverb, Insert Delay, Send Delay, Multi-Mode Filter, Compressor, and None round out the set.

![Studio Comp](manual/images/fx-studioComp.png)

![Ducker](manual/images/fx-ducker.png)

![Studio EQ](manual/images/fx-studioEq.png)

![Multi Delay](manual/images/fx-multiDelay.png)

**XY FX** is a two-dimensional touch pad with 22 effects. Target Master or any Rack (R01-R16) from the TARGET pill. Hold, latch, mix, output, strip, and bypass controls are available.

![XY FX](manual/images/core-xyfx.png)

---

## 10. Universal Sidechain & Ghost Kick

Sidechaining works across Tracks, Racks, Send A, Send B, and Master, using the same three tap points everywhere.

- **Tap points**: PRE (pre-fader), POST-FX (post-insert), and POST (post-fader).
- **Compressor and Ducker** can use an external audio sidechain key (Peak or RMS detection), with self-fallback when no key is assigned. Metering stays on the main input.
- **Ghost kick**: muting a Rack still feeds PRE and POST-FX sidechain taps to downstream compressors and duckers; POST (post-fader) returns silence when muted. This keeps sidechain pumping even while a Rack is muted.
- Sidechaining from muted Tracks or Racks is supported. Cyclic routings are rejected automatically to protect stability.

Use the Device View SC control to pick a source (current Rack tracks, other Rack tracks, any Rack, Send A/B, or Master) and a tap point.

---

## 11. Two-Layer Mixer, Sends, Analog Outputs & Prophet-6 Filter

Press HOME to open the Mixer. Press HOME again, or tap the RACKS / TRACKS folder tabs, to toggle layers.

![Mixer Layer 1 (Racks)](manual/images/core-mixer-racks.png)

![Mixer Layer 2 (Tracks)](manual/images/core-mixer-tracks.png)

- **Layer 1 (Racks)**: 16 stereo Rack faders with live VU and gain-reduction meters, Pan, Send A/B, and Output Assign, plus fixed Send A, Send B, and Master strips.
- **Layer 2 (Tracks)**: 16 Track faders of the focused Rack with meters, output assignment, Pan, Send, Mute, and Solo. Hold SCENE + pad in the Mixer to swap Layer 2 to another Rack live.
- **Sends**: Track and Rack sends can be pre-fader (post-FX, pre-fader, still gated by Rack mute) or post-fader (default).
- **Send hint**: raising a send that cannot be heard shows a short caution toast (Rack muted, Send return at zero, empty Send FX chain, or post-fader with channel volume at zero).
- **Direct outputs**: Track direct out (OUT 3/4, 5/6, 7/8) is exclusive versus the parent Rack bus, so a Track goes to its direct output or the Rack bus, never both.
- **Prophet-6 analog filter (AFS)**: single owner only (Master, Rack, or Rack -> Track). Moving it fades the previous owner out and the new owner in without clicks. Cloning a Track or Rack that holds the filter bypasses it on the copy.

![Analog Filter Setting](manual/images/mixer-afs.png)

---

## 12. Arranger, MIDI, External Plug-Ins & Utility Settings

### Arranger (Song Mode)

![Arranger](manual/images/core-arranger.png)

Open SONG from the top bar. Each row defines a Rack mask (one or several Racks), a Pattern, a repeat count, and an optional BPM override. Toggle arrangement playback from the left rail or press SHIFT + Selector push on a row to start from there. Racks excluded from a row mute into zero-cost idle sleep while included Racks enter phase-locked.

### MIDI

MIDI channel mapping is two-layer and symmetric for input and output.

- **BY RACK**: 16 Racks map to MIDI channels 1-16.
- **BY TRACK**: choose a Rack, then map Tracks 1-16 within it.
- A RESET restores the default mapping for the active scope. Live touch piano audition plays notes immediately on MIDI Tracks.

### External Plug-Ins

External instrument and effect plug-ins are hosted in PLUGIN tracks and FX slots. Scan shared plug-ins from USB, browse presets from shared folders, and save plug-in state with your project. Plug-in screens can be controlled from the hardware encoders.

### Utility Settings

![Utility Display](manual/images/util-display.png)

- **TOUCH PICKUP**: RELATIVE (default) or CATCH.
- **WAVEFORM STYLE**: TWO TONE (default) or STANDARD.
- **SCROLL NAMES**: ON or OFF. When on, long names scroll with an 800 ms hold and a steady speed; motion-aware users can reduce motion.
- **System Info**: version, storage, memory, DSP load, active voices, active FX chains.
- **Channel Mapping**: two-layer IN and OUT, with reset.

![Channel Map (IN)](manual/images/util-chmap-in.png)

### Buses Matrix

The BUSES matrix shows Tracks, Racks 1-16, Global Buses, and Outputs. Tap any slot to jump into its FX chain. It shows sidechain badges and the active chain budget.

![Buses - Tracks](manual/images/core-buses-tracks.png)

![Buses - Racks](manual/images/core-buses-racks.png)

![Buses - Outputs](manual/images/core-buses-outputs.png)

---

## 13. Projects, USB Storage & Safe Shutdown

- **Saving**: projects save to USB with atomic write verification. Unsaved takes and edits are protected until you save or unload.
- **USB backup**: copy project folders and samples to a backup stick at any time. Projects, samples, and settings live in your data folder on the stick.
- **Mass Storage mode**: available in Utility -> System when stopped and not booted from the target stick. Eject secondary media with USB STOP held 2 s when safe.
- **Safe shutdown**: press the rear POWER button (or use Auto Standby). The instrument saves state, mutes outputs, drains audio, restores the display, and hands off cleanly. Next boot resumes where you left off.
- **Return to boot menu**: hold SHIFT + USB STOP for 1.5 s, or use Utility -> System -> Exit to Boot Menu.
- **Updating**: replace the binary on the USB root; your data folder stays intact.

---

*SP16:LIVE is an independent community project for the Pioneer DJ TORAIZ SP-16. It is not affiliated with or endorsed by Pioneer DJ or AlphaTheta.*
