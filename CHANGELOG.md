# Changelog

All notable changes to `livesp16` (Live Sixteen, downstream fork of [`freesp16/freesp16`](https://github.com/freesp16/freesp16)),
newest first. Upstream `freesp16` release notes (`0.1.0`–`0.2.3`) are preserved below for lineage.

## [Unreleased]

### Added
- **Multi-bus stem export, full `.prj` interop & Touch Strip `SCRATCH / SCRUB`:**
  - Added per-output stereo stem rendering (`MASTER`, `OUT 3-4`, `OUT 5-6`, `OUT 7-8`) in `RENDER AUDIO`.
  - Added real-time Touch Strip **Scratch / Scrub** mode (`SHIFT + MODE`) for expressive vinyl-style scrubbing.
  - Completed full round-trip `.prj` project interoperability for Arranger sections, slice grids, Touch Strip user
    mappings, and MIDI scale settings.
  - Added the **`SHIFT + USB STOP`** (`1.5 s` hold) hardware shortcut to return cleanly to the boot menu.
- **Pro Sampler, Auto-Slice, `.flac` loading & offline WAV editor:**
  - Added **Retro** audio capture (grab audio after you hear it), beat-synced **Overdub**, and 8-layer recording Undo.
  - Added Auto-Trim, Auto-Normalize, Zero-Crossing snap, Multi-Take history, and native `.flac` sample loading.
  - Added transient **Auto-Slice** and an offline WAV Trim / Normalize / Fade / Reverse audio editor.
- **Expressive pads & multi-step P-lock editing:**
  - Enabled multi-step parameter-lock editing across all 16 step keys (including Slice and Sequence modes).
  - Added per-pad boot calibration saved to the USB stick, smart peak-hold velocity response, and polyphonic pad
    pressure (aftertouch).
- **Hardware protection, MIDI sync & USB storage guard:**
  - Added a toggleable hardware output limiter, passive USB-A overcurrent alerts, and high-temperature thermal warnings.
  - Unlocked MIDI `NUDGE` and `RESET` under external clock sync and added a confirmation dialog before entering
    `USB MASS STORAGE MODE`.
- **Smooth display flipping & hardware overlay:**
  - Enabled tear-free double-buffered page flipping on the main screen and a dedicated hardware overlay plane for live
    meters, toasts, and status badges.
- **Ultra-low-latency `64×3` audio & hybrid disk streaming:**
  - Added hybrid pre-roll disk streaming so long samples and stems stream smoothly from USB without filling RAM.
  - Added the `64×3` (~`4.35 ms` round-trip) ultra-low-latency SP-16 audio profile.

### Improved
- **Direct-DMA audio, ARM SIMD & hardware LTO builds:**
  - Switched SP-16 audio output to a zero-copy memory-mapped direct-DMA path for lower latency and cleaner timing.
  - Accelerated sample conversion, codec mixing, time-stretching, and RGB565 screen rendering with ARM SIMD tuning and
    link-time optimization for SP-16 release builds.
- **On-Demand FX, multi-core DSP & silent-tail power saving:**
  - Balanced DSP workloads dynamically across CPU cores and moved effects to on-demand instantiation.
  - Added automatic silent-tail idle sleep across effect slots, unused audio inputs, muted outputs, mixer channels, and
    the analog filter path, plus adaptive UI refresh ticks when idle.
- **Graphics pipeline & responsive controls:**
  - Split the hardware OpenGL ES2 renderer into streamlined shaders with dirty-region scissor tracking.
  - Added spike filtering and deadband smoothing to the touchscreen, release debounce to the Touch Strip, and smooth
    acceleration to the main selector knob.
- **Memory & storage tuning:**
  - Replaced coarse full-process memory locking with targeted real-time locks and kept disk streaming and recording
    threads off the primary DSP core for glitch-free playback.

### Fixed
- **Direct-DMA playback startup & clean shutdown:**
  - Fixed a bug where memory-mapped ALSA playback streams could remain silent after prefill instead of starting audio
    output.
  - Replaced an unbounded audio wait during teardown with a bounded timeout that checks for exit immediately, preventing
    hangs when powering off or returning to the boot menu.
- **MIDI Song Position Pointer & device separation:**
  - Fixed pending MIDI Song Position Pointer (`SPP`) handling before the first clock tick, hardened `PRO DJ LINK` sync
    detection, and strictly isolated DIN MIDI and display backlight controls.

## [0.0.1] - 2026-12-02

Consolidation release for **Live Sixteen (`livesp16`) `v0.0.1`** (`AGPL-3.0-only`, pure C++20, zero JUCE): merges
upstream `freesp16` (`0.2.1`–`0.2.3`) plug-in and workflow updates while preserving the classic SP-16 channel strip
mixer layout, combined with bare-metal SP-16 stability, crash-safe USB saves, and safe `bootmenu 1.3.0+` standby
handoff.

### Added
- **CLAP plug-in host (`sp16plugins` SPEC 0.2) & shared presets:**
  - Added `PLUGIN` tracks, CLAP effect plug-ins in `FX1`, `FX2`, `SEND`, and `MASTER`, embedded plug-in GUI screens, and
    shared USB `Plugins/`, `Presets/Plugins/`, and `Presets/FX/` folders with factory presets, `INIT`, `SAVE PRESET`,
    and undo support.
- **Crash-safe USB storage & status-row telemetry:**
  - Added atomic write-and-verify persistence for FAT32 USB sticks with graceful read-only recovery, automatic read-only
    protection when internal storage runs low, and a selectable status-row usage meter (**`OFF / DSP / CPU / BOTH`**)
    backed by non-blocking memory telemetry.
- **`USB MASS STORAGE MODE`:**
  - Added safe USB-B mass storage switching gated behind stopped transport and no active USB-MIDI host connection.

### Improved
- **Selective upstream workflow merge:**
  - Adopted two-stage `STOP` (fade loops and let tails ring on first press, hard silence on second), per-step RGB
    colours in `SLICE`, improved `REPEAT` zones and priority, and tuned `128×3` default SP-16 audio buffering while
    keeping the classic SP-16 mixer strip layout.
- **Multi-core DSP, GPU rendering & build verification:**
  - Added dedicated real-time audio worker scheduling, accelerated codec mixing and OpenGL ES2 rendering on SP-16
    hardware, and automated release optimization, sanitizer, and parity checks in CI.

### Fixed
- **Prophet-6 analog filter calibration:**
  - Fixed analog filter routing and calibrated send/return gain, phase polarity, clickless engagement crossfade, and smooth
    cutoff slewing so the hardware filter matches the instrument's natural headroom and punch.
- **Safe power-off, display & audio teardown:**
  - Added verified project saving and safe `bootmenu 1.3.0+` handoff on **POWER** / `AUTO STANDBY`, clean display
    position restore on exit, safe hardware backlight control, slave-first multi-codec audio teardown, and denormal-safe
    DSP math so long synth and effect tails never spike CPU.

---

## [0.2.3] - 2026-11-30 (Upstream `freesp16`)

CLAP plug-ins on the unit: instruments on PLUGIN tracks and effects in the FX slots, with presets for both and for the
built-in effects. Open projects that use plug-ins in 0.2.3 or later only: older versions don't know PLUGIN tracks or
plug-in effects.

### Added
- **CLAP plug-ins.** Put `.clap` files built for the unit in `Plugins/` at the root of the stick. The folder is
  shared with every app on the stick that hosts plug-ins. freesp16 follows the
  [sp16plugins](https://github.com/hdslave/sp16plugins) standard (SPEC 0.2).
- **PLUGIN tracks:** choose PLUGIN in TRACK TYPE, then the instrument in the TRACK MENU's SELECT PLUGIN. Its page
  shows the plug-in's own screen, or six of its parameters on the encoders when it has none. The pads, the sequencer
  and MIDI play it, and HOME shows its VOLUME, PAN and TRANSPOSE.
- **Plug-in effects** in FX1, FX2, SEND and MASTER (SELECT EFFECT PLUGIN). The effect page's EDITOR shows the
  plug-in's screen at its own aspect ratio.
- **Plug-in presets:** SAVE PRESET, your presets, the plug-in's bundled presets, or INIT. Your presets go to
  `Presets/Plugins/` at the root of the stick, where every app on the stick finds them.
- **Presets for the built-in effects:** a few factory presets per effect, INIT, and your own, saved in `Presets/FX/`.
  The PRESET card in the context bar names the current preset, adds a `*` once you change it, steps through the list
  with ‹ › and opens the PRESETS browser. LOAD PRESET, INIT and SAVE PRESET can be undone.
- **Plug-in sounds are saved with the project,** and SAVE AS takes them along. RENDER AUDIO renders plug-in tracks
  and effects as you hear them.

### Changed
- **STOP** fades looping samples out on the first press and lets one-shot envelopes and effect tails ring out. A
  second STOP silences everything: voices, auditions, repeats and plug-in tails.
- **DSP USAGE replaces CPU USAGE** (UTILITY › DISPLAY), which showed nothing in the status row. "DSP 37%" is the time
  the audio engine needs against the real time, averaged over a second. It turns the warning colour from 80 %, or
  when the audio dropped out (an xrun) in that second.

## [0.2.2] - 2026-11-30

Projects saved by 0.2.2 open read-only in 0.2.1 and older, because SWING is now stored on its new scale.

### Changed
- **Louder like the stock unit, no more.** The amp envelope's VELOCITY follows the stock law: 127 is unity, lower
  values only attenuate. 0.2.1 used the fader law, so the default 127 added 6 dB to every hit. A default project now
  keeps the stock 6 dB of headroom, and two loud tracks no longer clip the main output.
- **SWING runs from 0 to 75 %**, one per detent, as on the stock BPM/QUANTIZE screen. It was 0–50 in steps of 2.
  The value is the delay of the odd steps in % of a step, so 50 sounds as before. Projects from older versions open
  with their swing converted; stock projects keep swings above 50.
- **Step keys enter a trigger on the press**, so a step set while the sequencer plays sounds in the same pass. A set
  step is still cleared on the release, unless you held it and turned a knob to lock it. SEQUENCE's TRIGGER TYPE
  (FULL, HALF, PARAM) now sets what the step keys enter, on every screen; it did nothing before. Holding an empty step
  and turning a knob now sets a trigger too: choose PARAM for a step that carries only locks.
- **Bigger text in the browsers, lists and menus:** body text is 20 px instead of 17 (12.5 px on the unit's panel).
  The rows keep their height, so every list shows as many rows as before.

### Fixed
- **Analog filter:** ACTIVE switches the filter in and out again. The filter select line was inverted, so the filter
  sat in the MAIN output while ACTIVE was off, which dulled the master, and dropped out when ACTIVE was turned on. In
  MASTER mode, the unit now uses the board's own filter after the MAIN output, as the stock software does, instead of
  the send/return loop. The send to the filter has the stock 6 dB pad back, so DRIVE no longer overdrives at every
  setting.
- **Scene BPM:** choosing any pattern of a scene that has a BPM sets the tempo to it, as the 1.6 addendum describes.
  The tempo shows in BPM/QUANTIZE and is saved with the project. Before, it changed only on a scene change and a knob
  turn threw it away.
- **Pads that looked stuck after changing MUTE LED BRIGHTNESS:** at FAINT, a muted pad lit like a pad that another
  track's solo silences. With a solo on (MUTE held + a pad), muting or unmuting the other pads then changed neither
  their light nor their sound. Under a solo, a muted pad is now dark at every setting.

## [0.2.1] - 2026-11-29

Needs [boot menu 1.3.0](https://github.com/freesp16/bootmenu/releases/tag/v1.3.0) or later for the POWER key and
AUTO STANDBY.

### Added
- **TAPE delay:** a new MODE option, DIGITAL or TAPE, on every delay slot (the Insert Delay and the SEND / MASTER
  Delay). With TAPE, a TIME change glides the read head to the new time, so the echo bends in pitch, and every repeat
  gets darker. It is kept in the slot's memory and saved with the project.
- **MUTE LED BRIGHTNESS** in UTILITY › PADS & STRIP: how bright a muted pad stays, from OFF (the default) through
  FAINT, LOW and MEDIUM to HIGH, in its track colour.

### Changed
- **POWER and AUTO STANDBY save first, and only then switch the unit off.** freesp16 writes the project, the
  preferences and the resume state and checks each write. The boot menu then unmounts the stick before it cuts the
  power. If a write fails, the project stays open and unsaved, the screen says why and the unit stays on. With a boot
  menu older than 1.3.0, POWER shows "Update Boot menu to enable safe power-off" and the unit stays on.
- **DIGITAL delay:** turning TIME crossfades to the new time over 16 ms instead of fading the echo out and back in, so
  a live TIME sweep no longer goes quiet.
- **Pads:** every track's pad lights, empty or not, and a muted track's pad is off in every pad mode, soloed or not. A
  pad that a solo elsewhere silences keeps a faint light, so a solo reads differently from a mute. The pads now flash
  as the sequencer plays them: the track's pad in PLAY / TRACK / MUTE, the pad of the step's note in SCALE and of its
  slice in SLICE.
- **TRACK pad mode** plays the pad's track as PLAY does, so a fill across several tracks with the strip's REPEAT works
  there too.
- **TRACKS** goes to HOME from every screen. On HOME it still opens TRACK SETTING.
- **HOME on a MIDI or AS-1 track** shows the MIDI NOTE row (NOTE, VELOCITY, LENGTH, NOTE2–4; the AS-1 plays one note,
  so it shows the first three). MOTION no longer lists NOTE2–4 lanes on AS-1 tracks.
- **Step and BAR keys:** the bar the step keys show is the same on every screen. SCENE, PATTERN and length modes take
  the step and BAR keys on SEQUENCE too. The BAR keys show the length and the playing bar in every key mode. In step
  entry, a step with locks breathes in the track colour and locks without a trigger show dim white.
- **SET SCALE AREA** moves one degree at a time, from −24 to +12, as the stock software stores it, instead of pages
  of 16. SET SCALE draws the whole map of 52 degrees with the 16 pads outlined; touch or drag it to move AREA. An AREA
  saved by 0.2.0 opens as no area.
- **Amp envelope:** ATTACK, HOLD and RELEASE follow the stock software's time table (HOLD 18 is 112.5 ms, ATTACK 127 is
  8 s). With sync on they count 1/16 notes ("2 ST"). The same knob positions give other times than in 0.2.0.
- **Screens:** the knob strip is 120 lpx tall and the content above it 24 lpx taller. The MIXER strips have compact
  OUT ASSIGN, SEND, PAN, MUTE and SOLO controls, so their meters are 336 lpx tall (204 before), for a finer fader.
  OUTPUT SETTING draws the same strip.

### Fixed
- **Live sampling takes are protected.** Swapping, pasting, deleting or importing a track or scene, or undoing and
  redoing one of these, can no longer replace a track that holds an unsaved take or a take still being recorded; a
  toast says why. OPEN and CREATE NEW wait until the live take is saved or discarded. UNLOAD takes the take off its own
  track and puts back the sample from before it. The UNSAVED TAKE badge and HOME's swap guard now work.
- SCALE pads recorded on a MIDI or AS-1 track replay the notes played, not NOTE 1.
- Holding a step key and turning a knob outside SEQUENCE, with bar 2 shown, locked a step of bar 1.
- Imported stock projects:
  - a hand-sliced sample keeps its manual slice points;
  - a MIDI step's VELOCITY is a lock (0 = OFF): a step with velocity 0 played at 100;
  - OFFSET counts 1/48 steps: a stock 1 was a whole 1/24 step late;
  - RETRIGGER SPEED uses the stock's nine speeds: 1/8 step played 1/4 (the three speeds freesp16 lacks go to the
    nearest one);
  - step locks 8 and 9 are LFO SPEED and LFO DEPTH, and the LFO, OFFSET and RETRIGGER locks also apply to MIDI and
    AS-1 tracks;
  - LFO destinations on track parameters (PLAYBACK, AMP, MIXER, MIDI NOTE / CC1 / CC2) are kept;
  - SCALE AREA and the amp envelope times are read as the stock stores them.

## [0.2.0] - 2026-11-29

The rewritten app. To update, copy the new `freesp16` over the old one: `freesp16-data/` stays, and OPEN imports
0.1.0 projects.

### Added
- **Projects:** OPEN lists and imports stock projects from the internal disk, a stock USB stick and 0.1.0 folders.
  SAVE AS PACKAGE writes a stock `.tpkg`, OPEN imports packages, and EXPORT SCENE / IMPORT SCENE copy a scene through
  stock `.scn` files.
- **AUDIO INPUT BPM:** BPM/QUANTIZE detects the tempo of the audio input. In UTILITY › SYNC, AUDIO IN SOURCE lets the
  transport follow the beat of the input.
- **PRO DJ LINK sync** and MIDI ports in UTILITY, as in the stock software.
- **SOURCE picker:** THRU and LIVE SAMPLING choose their input from a popup. A chip shows the source, and a ⚠ marks a
  source that is missing.
- **UTILITY pages:** TOUCH PANEL CALIBRATION and KEYBOARD MAP (desktop).
- **Patterns** can be 4 steps long. RENDER TO TRACK puts the rendered files on the free tracks.
- **External USB audio interface (experimental):** chosen by hand; the app always starts on the INTERNAL audio.
- **Linux desktop:** Wayland and X11 windows, touch screens (XInput2), JACK audio and MIDI, real-time through rtkit,
  and the window sized to the screen. A logind delay saves the project before the computer shuts down.

### Changed
- **A new core:** the engine, screens and hardware layer are rewritten.
- **Bigger text:** bigger, bolder text on every screen.
- **UTILITY:** a panel of category tiles, each opening its own settings page.
- **Mixer:** the touch fader reaches volume 127. FX SETTING › TYPE opens the MASTER/SEND FX page.
- **REPEAT:** a pad press plays on the pattern's grid. REC records pad hits on the step you heard.
- **Licence:** AGPL-3.0-only, or a commercial licence for those who cannot meet the AGPL's terms (see `LICENSING.md`).
  The CLAP SDK in `sdk/sp16-clap` is MIT. 0.1.0 stays GPL-3.0-or-later.

### Fixed
- **Analog filter:** the analog filter works, through its send/return loop.

### Not available yet
- PLUGIN tracks (CLAP plug-ins): built, but switched off until they are ready.
- A ready-made Linux build: build it from source.

## [0.1.0] - 2026-11-24

First release: a free replacement app for the TORAIZ SP-16, started from a USB stick through the boot menu, with
nothing written to the instrument's firmware. It follows the SP-16's workflow as described in the operating
instructions and the firmware 1.60 addendum: tracks, SLICE / SCALE pads, the step sequencer, scenes and patterns, the
ARRANGER, LIVE SAMPLING, RENDER AUDIO, the LFO, the touch strip, the effects (FX1 / FX2, SEND, MASTER), MIDI IN / OUT
and TORAIZ AS-1 tracks. It also opens SP-16 projects.

### Added (compared with the stock software)
- **The screen:** redrawn at 60 fps on the graphics chip, with live meters and playheads. The pads flash with every
  hit, sequencer hits included, and there is an optional CPU meter.
- **Motion:** with MOTION RECORD on, knob and touch strip moves are recorded into the pattern step by step. The MOTION
  page shows one lane per parameter: push the selector on a lane to zoom it, then redraw it with a finger or edit it
  step by step.
- **BYPASS:** in BYPASS mode, a tap on playback, the amp envelope or an effect switches it off and on, and the module
  keeps its BYPASS mark.
- **Mixer:** wider strips, with a live meter under every fader and a compact SEND / MASTER pair.
- **Mute and solo:** solo from the pads (hold MUTE and hit a pad). MUTE MODE is set per track: a mute stops either the
  sound or the steps. Every pattern keeps its own mutes, and a MUTE / SOLO badge shows in the status row.
- **Touch strip:** with REC armed, REPEAT hits are recorded onto the steps, at the pad's pitch for a SCALE pad. Strip
  moves are recorded as motion.
- **REC QUANTIZE (SAMPLING / EDIT):** a pad hit starts recording on the next beat or bar, and the same pad again drops
  the take.
- **Effects:** VINTAGE PITCH, a late-1970s harmonizer, works in every FX slot. A new, denser reverb works on the track
  inserts too.
- **Encoders:** a fast turn moves in bigger steps, a slow turn stays exact, and values never drift.
- **POWER button:** saves your work (unsaved changes too), mutes and switches the unit off. The next start reopens the
  project.
- **Projects:** saved without risk of a half-written file, autosaved in the background, and reopened at start.
- **Performance:** audio, MIDI and the pads run on their own CPU cores, ahead of the display.
- **Linux desktop:** the same app runs in an 800 × 480 window, built from source.

### Not available yet
- PRO DJ LINK sync, SAVE AS PACKAGE, EXPORT / IMPORT SCENE, AUDIO INPUT BPM, and a ready-made Linux build.

[0.0.1]: https://github.com/labestiaroot/livesp16/releases/tag/v0.0.1
[0.2.3]: https://github.com/freesp16/freesp16/releases/tag/v0.2.3
[0.2.2]: https://github.com/freesp16/freesp16/releases/tag/v0.2.2
[0.2.1]: https://github.com/freesp16/freesp16/releases/tag/v0.2.1
[0.2.0]: https://github.com/freesp16/freesp16/releases/tag/v0.2.0
[0.1.0]: https://github.com/freesp16/freesp16/releases/tag/v0.1.0
