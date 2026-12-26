# Changelog

All notable changes to **SP16:LIVE (`livesp16`)**, built on the upstream v1/v2 open-source baseline,
newest first. Format follows [Keep a Changelog 1.1.0](https://keepachangelog.com/en/1.1.0/). Historical upstream
release notes (`0.1.0`–`0.2.3`) are preserved below for lineage.

## [Unreleased]

### Changed
- Post-v1.0.0 development (Mainline Linux 6.12 LTS drivers, USB Audio UAC2 Multitrack, and Ableton Link remain in DEV STAGE).

## [1.0.0] - 2026-12-25

### Added
- **PR-B7B — Live Modulation Ticks, TWO TONE Waveform, SCROLL NAMES Marquee, Bloque 7 800x480 Visual Audit & Illustrated User Manual (`#182`):**
  - **Live Modulation Ticks (See What You Hear):** compact lock-free `viewmodel::FocusedModSnapshot` (`124 B` POD, `kFocusedModView`) populated with O(1) idle skip in `ModMatrix::fillFocusedSnapshot` / `LfoStage::TrackModSink::liveValue01` / `Engine::publishFeed` without inflating `EngineMsg <= 32`, driving live `p.mod` ticks across `ParamColumn`, `ShellStrip` (Track/Rack/FX), `MixerScreen`/`ChannelStrip` (Layer 1 Racks & Layer 2 Tracks), and `EffectPanelPaint`.
  - **TWO TONE Waveform & SCROLL NAMES Marquee (`UTILITY -> DISPLAY`):** persisted `SettingId::WaveformStyle` (`display.waveformStyle`: `TWO TONE` peak 45% + real O(1) RMS core 100% default vs `STANDARD`) in `WaveformEditor` and `RingView`; persisted `SettingId::ScrollNames` (`display.scrollNames`: `ON`/`OFF`) with deterministic zero-alloc `gui::marquee` (`800 ms` hold, `32 lpx/s`, `reduceMotion`-aware) + `DrawList::pushClip`/`popClip` in `HomeScreen`, `TrackMenu`, and `ParamColumn`.
  - **Bloque 7 Visual Audit & Illustrated User Manual:** expanded `tools/media/all-screens-and-bars.capture` to `66/66` PopupSpec parity (`46/46` screens, `66/66` popups, `24/24` FX visuals, `177` `800x480` PNGs, `11` audit sheets + `45` Before/After sheets vs Bloque 4), and published the musician-facing illustrated `docs/USER-MANUAL.md` with `24` embedded `800x480` screenshots (`docs/manual/images/`).
- **PR-B6E Real ADSR / AHDSR Amp Envelope (`#178`):**
  - Real backward-compatible ADSR / AHDSR envelope model: `model::AmpEnvelope` adds decay (CBOR tag `11`, `env.decay` `0..127`) and sustain (CBOR tag `12`, `env.sustain` `0..127`, default `127 = 100%`) with `kParamCount = 197`, clean `.prj` export degradation warning when ADSR is active, and `100%` bit-exact AHR bypass when decay `== 0` and sustain `== 100%` (preserving all existing CBOR projects and stock `.prj` imports).
  - `AmpEnvelopeBank` real ADSR / AHDSR state machine (Attack -> optional finite Hold -> linear/geometric Decay -> Sustain in Gate mode / Release in One-Shot mode, `EvRelease` from all `4` stages, live `bypassChanged` support, exact scalar vs NEON SIMD parity), `6`-slot LFO modulation across all `16x16` Racks & `GlobalVoicePool`, and LFO Auto-Discover for `env.decay` / `env.sustain` under `AMP ENV`.
  - ADSR Touchscreen UI (`EnvelopeEditor` + `AmpEnvelopeScreen`): `4` interactive handles (`A` / `D` / `S` / `R`) with `44x44 lpx` non-overlapping touch targets on the `4-lpx` grid, `6`-encoder strip (`ATTACK | DECAY | SUSTAIN | RELEASE | VELOCITY | TRIGGER`) with `HOLD` preserved in the `SETTING` popup, and `16x16` multi-rack refit (`fitScene_`, `fitTrack_`) + `R%02d T%02d` header badge.
- **PR-B6C Lock End Modes (STEP / LATCH / RING), SELECT FX 3-Group Tabs & Smart SEND HINT (`#177`):**
  - Lock End Modes `STEP` / `LATCH` / `RING`: `LockChange::Ring = 3` with CBOR `ModelCodec` validation (`0..3`), a `485`-frame (~`11 ms`) anti-click glide on `STEP` revert in `PlaybackParams` and `FxSlotBank`, and `RING` tail state indexed by sparse Track FX chain (`0..127 x 3` units) in `FxSlotBank` holding FX tail parameters until stereo output decays `<= -90 dBFS` (`128` frames) without interrupting tails across Rack switches.
  - Lock Mode cycling UI: tapping a locked `KnobStrip` column while holding step(s) cycles `STEP -> LATCH` (Mixer) or `STEP -> LATCH -> RING` (Track Insert FX `1..3`) via `ParamSource::cycleLockMode` in `1` atomic `LOCK MODE` undo group, displaying the `LATCH`/`RING` badge in `ParamColumn` and brief toast feedback.
  - `SELECT FX` `3` tactile group tabs (`STOCK` / `STUDIO` / `PLUGIN`): `fx::EffectGroup` classification across all `5` scopes (Track, Rack, Send A, Send B, Master) with always-accessible `[OFF / NONE]` control (touch + rotary focus index `0`) and auto-selected current effect group on open.
  - Smart throttled `SEND HINT` caution toast (`3000 ms`, max `1x` per screen open / reason change) in `MixerScreen` covering Track Send A/B and Rack Send A/B in priority order: Rack muted (BOMB #1), Send Return `0`, Empty Send FX chain, Post-fader with Channel Vol `0`.
- **PR-B6B Polymeter StepKeys UI, Multi-Step P-Lock, Two-Layer Mute Latch, Global Undo/Redo & Movable Slice 1 START (`#176`):**
  - `StepKeys` `KeyMode::TrackLength` (`SHIFT+PATTERN` cycles `Off -> Length -> TrackLength -> Off`): single-tap `1..k` sets the track loop from step 1; hold step A + press step B sets the `[min, max]` window across bars and Racks; `LampRules::trackLengthLamps` draws white endpoints, `trackRgb` interior and out-of-loop dimming, with a per-track playhead in the UI.
  - `SequenceScreen` `SHIFT` knob-strip layer (`SEQ SHIFT`: `K1 OFFSET | K2 CONDITION | K3 PROBABILITY | K4 RESET | K5 RATE | K6 LENGTH`), `StepGrid` out-of-loop dimming and condition/probability badges, and `RAND SLICES` (`seq.randomizeSlices` deterministic splitmix32, 1 atomic undo step).
  - Multi-Step P-Lock: `KnobStrip` shows `STEPS xN` while multiple steps are held; `ParamSource::setLockMulti` writes all held steps in one atomic `MULTI-STEP LOCK` undo group (including `SHIFT + Encoder Push` reset).
  - Two-Layer 16x16 Mute Latch: `SHIFT+MUTE` toggles arm-mute mode; `SHIFT+MUTE + pad` and the MixerScreen `[ARM MUTE]` pill arm Racks/Tracks (`armedRackMuteMask_` with BOMB #1 and `armedTrackMuteMask_[16]`); `BlinkSlow`/`BlinkFast` LEDs and a quantized wrap-boundary commit in `ScenePatternSwitcher` as one atomic `MUTE LATCH` undo group.
  - Global Physical Undo/Redo Option 1: `InputRouter` SSOT maps `SHIFT+BACK` to global Undo with toast and `SHIFT+HOME` short-tap `<600 ms` to global Redo with toast; holding `SHIFT+HOME >=600 ms` opens `UTILITY`, with full 16x16 cross-rack engine resync.
  - Movable Slice 1 START: `SetSliceScreen` unlocks `grids[0]` on `START` (Knob 3 and touch drag) and preserves the moved start across `GRID SLICE` / `AUTO SLICE` via the `slicePoints()` fix.
- **Hardware Surface Status Badges, Universal Pad Mute View & Two-Layer Pad/LED Coherence (`#174`):**
  - Exposed lock-free `viewmodel::HardwareSurfaceState` (`surface.state`, `16 B` POD) published every frame before GUI render: `padMode`, `heldPadMode`, `modeHoldActive`, `modeHoldProgress`, `stripMode`, `stripTouched`, `stripPosition`, `padsCaptured`, `globalRackPads`.
  - Added compact `PAD` and `STRIP` hardware status badges to `StatusRow` (pad-mode hold progress bar, live strip position tick, `CAP`/`R·…` states), dynamic `Toast` width so `rt-toast-long` never overlaps the badges, and immediate `Shell::dirty()` redraws (G1, G9, G12, G15, G16).
  - Extended universal `padMuteView` (`MUTE`/`SOLO` + tap) beyond `Home` to `Mixer`, `DeviceMatrix` (`TRACKS` & `RACKS 1-16` + `M`/`S` badges), `Sequence`, `SamplingEdit`, and `LiveSampling` (G2).
  - Fixed Two-Layer Global Rack vs Track coherence across Mixer layers (G3), `DeviceMatrix` tabs (G6), `InputRouter` Global Rack override (G4), muted/silenced pad `Flash` suppression (G11, G13), `SamplingEdit` `kCapturePads` LED lighting that turned off misleading `SLICE`/`SCALE`/`MUTE` LEDs (G7, G8), and `TRACK` `silentSelect` release behavior (G10).
  - Eliminated 1-frame lag on `SequenceScreen` `stepHeld`/`stepHeldMask` and shared `heardPpq` `playStep` with `StepGrid` multi-step `heldMask` halo/bar (G5, G14).
  - Added uniform `SHIFT + Encoder Push` parameter reset to `ColumnSpec.defaultValue` across screens, modals, and multi-step P-locks with toast confirmation (G17) and reinforced `Encoder 1..6` active-column highlight (G18).
  - Certified Pass 2 QA with `22` new Catch2 suites (`2679` lines): `3314/3314` CTest PASS and `428/428` `tests/ci` PASS.
- **PR-B4D Before/After Visual Regression Sheets, Toast & User-Workflow Matrix E2E (`#173`):**
  - Added pure-stdlib `tools/media/build-before-after-sheets.py` (`0` third-party packages): `1:1` `800x480` side-by-side PNG blits, SHA-256 equality plus pixel-diff (`changed_pixels` / `changed_pct`), deterministic `modified`/`added`/`purged`/`unchanged` classification, paginated sheets (`--rows-per-sheet`, default `4`), and machine-readable `before-after-manifest.json`.
  - Generated the complete Bloque 4 visual audit (`46/46` screens, `44/44` popups, `24/24` FX visuals, `155` shots, `11` sheets) and `42` side-by-side Before/After regression sheets against the immutable PR `#165` baseline (`145` modified including `24/24` FX visuals, `4` added RACK shots, `16` purged legacy shots, `8` unchanged).
  - Aligned the `tools/demo/make-demo-project.cpp` ACID showcase chain to the Pro Groovebox `base::kTrackChainMax = 3`.
  - Added `77` executable forensic tests: `tests/ci/test_build_before_after_sheets.py` (`24` pure-stdlib tests), `tests/integration/test_b4d_toasts_exhaustive.cpp` (`13/13` Toast families, `203` assertions) and `tests/integration/test_b4d_user_workflow_matrix.cpp` (`18/18` `WF-D2-01..18` + `22/22` `WF-MR-01..22` = `40/40` workflows, `2267` assertions); certified `3293/3293` CTest PASS and `428/428` `tests/ci` PASS.
- **PR-B4C Animated Tactile FX Visuals, FxTelemetry & 24 FX Icons (`#172`):**
  - Added lock-free `viewmodel::FxTelemetrySnapshot` (`fx.telemetry`) computed exclusively for the focused FX slot (`p == metered_`), with zero RT heap allocations and a lightweight `UiFeed`: 11 instrumented DSPs (Compressor, StudioComp, MasterLimiter, Ducker, AutoFilter, Chorus, Flanger, Phaser, InsertDelay, SendDelay, MultiDelay), wait-free pre/post `SpectrumTap`, stereo phase correlation, 32-band RTA, 96-sample GR/In history rings, and 48-sample pre/post oscilloscopes.
  - Redesigned all 6 FX visual families across the full `kDevVisualZone` (`1216x308` lpx) with live 60 fps RT-safe animation and 100% `TouchPickup1D`/`TouchPickup2D` tactile manipulation (Zero-Jump, `RELATIVE`/`CATCH`, `SHIFT+Tap` Direct Set, `+44` lpx TouchOverlay, safe double-tap reset for EQ Gain `0.0 dB` and Utility Pan `C`): Dynamics 3-zone, EQ/Filters with live 32-band RTA and moving AutoFilter, Delays rhythmic beat grid + ping-pong taps, Distortion/Saturator waveshaper + dual pre/post oscilloscope and LoFi quantized staircase (zero empty visuals), Modulation real LFO phase + sweeping comb/notches, Reverb/Pitch/Utility correlometer/CLAP 6 macro touch faders.
  - Added horizontal 3-slot `TouchReorder` in both `EffectPanel` and `TrackMenu` (`device.move`), and 24 distinct hardware-grade pro-audio vector icons in `EffectIcon` (0 fallback to `ext` across all 24 FX descriptors).
  - Certified Pass 2 QA: `3239/3239` CTest PASS (0 FAIL), `404/404` `tests/ci` PASS, `77659` new assertions.
- **PR-B4B Pass 3 — Screen purge, telemetry enrichment and RACK UI unification (`#171`):**
  - Purged 8 legacy/duplicate screens (`track.fx1`, `track.fx2`, `mixer.busFx`, `mixer.output`, `utility.audioDevice`, `utility.outputMap`, `trackSetting`, `sceneManager`) and dead popup `scene.bpmPrompt`, unifying all FX slots to `device.fx` and Outputs to `device.matrix` (46 screens / 44 popups / 11 UI audit sheets).
  - Removed dead controls: `[FX MODE]`/`[BUS FX]`/`[OUTPUTS]` from MixerScreen (replaced by `[SND A/B PRE/POST]`, `[AFS]`, and undoable `[CLR M:x S:y]` backed by `mixer.clearMuteSolo`), 5 permanently disabled AUDIO -> ROUTING rows, `THEME` in DISPLAY, `SCENE BPM` in PLAYBACK, loose `CHANNEL MAPPING RESET` rows in MIDI, and disabled triggers for the 3 Not available here dead modals (`utility.library.remove`, `utility.touchStrip.delete`, `utility.controllers.profile`).
  - Enriched `UTILITY -> INFO` with 7 live telemetry rows via lock-free viewmodel::SystemInfoTelemetry (`system.info`): `VERSION`, `INTERNAL STORAGE`, `USB STORAGE` (statvfs / NOT MOUNTED), `MEMORY` (RAM via `/proc/meminfo`), wall-time `DSP LOAD %`, `ACTIVE VOICES` (X/64), `ACTIVE FX CHAINS` (X/128).
  - Unified 100% user-visible UI labels from `SCENE`/`SCN` to `RACK`/`R01..R16` while keeping `.prj`/.sixteen file codecs and internal command/param IDs 100% backward-compatible.
  - Decoupled `tools/media/` (46 screens, 44 popups, 11 sheets) and certified **3224/3224 CTest PASS** + **404/404 tests/ci PASS**.
- **PR-B4A Unified Touch Gesture, TOUCH PICKUP & Universal TouchScroll (`#170`):**
  - Introduced `src/gui/core/TouchGesture.{h,cpp}` (`gui::touch`: `TouchPickup1D`, `TouchPickup2D`, `TouchScroll`, `TouchReorder`, `TouchOverlayState`, `buildTouchOverlay`) with `0` heap allocations, Sticky Pointer Capture and a global TouchOverlay layer in `Shell` (floating numeric tooltip, crosshair, Catch ghost).
  - Added persisted machine preference `SettingId::TouchPickupMode` (`touch.pickupMode`, `RELATIVE` default | `CATCH`) in `UTILITY -> PADS / TOUCH`, governing zero-jump pickup on `MixerScreen` (Tap selects only, Drag adjusts, `SHIFT + Tap/Drag` Direct Set, zero double-tap volume reset), `AmpEnvelope`, `XyFx` (HOLD/LATCH safe pickup), `Motion`, `LFO` (2D wave + 4 bipolar bars, double-tap safe reset to `0%`), `SetSlice`/`Playback`/`SamplingEdit` markers + overview pan, `Sequence` micro-timing lane + `BAR` tap, MIDI CC1/CC2 faders + `PianoKeyboard` glissando/octave bar, and `Utility` 1-tap boolean toggle / horizontal drag.
  - Applied universal `TouchScroll` (`|dy| > 12 lpx` cancels tap, `SHIFT + Swipe` `4x`) across all `13` lists/tables/popups, plus clickable `StatusRow` breadcrumbs (navigate to parent) and `DSP%` (opens `utility.info`).
  - Certified with the forensic Pass 2 QA suite (`tests/unit/gui/test_touch_gesture.cpp`, `test_touch_scroll_screens.cpp`, `tests/unit/app/test_touch_pickup_pref.cpp`): `3,238/3,238` CTest PASS + `404/404` `tests/ci` PASS.
- **LFO Auto-Discover Modulation Matrix (`#169`):** Up to 4 simultaneous modulation targets per track with independent bipolar depth (-100%..+100%), `SendAmountB` modulation, full 3-slot FX/CLAP parameter modulation via `StripPlugMod` (hiding empty slots and showing real CLAP parameter names), 2-panel `LfoScreen` redesign with draggable bipolar depth bars and `+MAP` Touch-to-Learn, and backward-compatible CBOR migration of legacy destination/depth into target 0.
- **XY FX Rack Routing (`#169`):** Target MASTER or RACK 01..16 (`XyFxState::targetRack` tag 19, `XyField::TargetRack`, respecting BOMB #1 muted-rack authority) with interactive `TARGET` pill in `XyFxScreen`, plus P1 fix removing redundant `Structure::Project` bridge flood in `XyFxCommand`.
- **PR-B6A Pass 3 — 16x16 Polymeter, Cond/Prob, LFO StepProb/Mute & CBOR/PRJ Compat (`#175`):**
  - Pure-C++20 `src/model/TrackLoop.h`: zero `libm`/`clock_gettime` in RT hot-path (Linux 3.0.101); TrackRate (1/32, 1/16T, 1/16, 1/16T, 1/8T, 1/8 — triplets straight), PhaseReset (Free, Pattern, Bar1..Bars16), StepCondition (38 values: Always, 1ST, !1ST, 1:2..8:8), effectiveLoop, Grid, stepAt
  - Backward-compatible CBOR persistence: Pattern tags 6 (`trackLoops`) and 7 (`stepExtras` sparse overrides) + SequencerSettings tags 6/7 (`stepProb`, `stepMute`), keeping `sizeof(model::StepCell) == 4` and `base::kStepsPerPattern == 64`; clean `.prj` stock degradation with non-fatal MigrationReport warnings
  - Full 16x16 Multi-Rack RT engine (`SequencerOwnGrid.cpp`): precomputed `PatternData::ownGridMask` + `grids[16]` in message thread, analytic `emitOwnTrack(r, t)` from `trackOriginPpq[16][16]` preserving 0% CPU on Muted-Rack Zero-Cost Gate (BOMB #1) and exact phase re-entry upon unmute, deterministic splitmix32 PRNG for OfflineRender, 4-entry recordOwn timestamp ring, polymetric MotionPlayer, and 8-byte `UiFeed::focusedTrackOriginPpq`
  - LFO Auto-Discover targets `seq.stepProb` and `seq.stepMute` active across all 16x16 concurrent cells on Sample and MIDI tracks (`kParamCount = 195`)
  - 7 undoable cross-rack Performer mutators + EngineSync atomic rebuild; 3343/3343 CTest PASS, 428/428 tests/ci PASS
- **Touch Strip USER1/USER2 and Motion Two-Layer (`#169`):** TRACK | RACK | SEND layer selectors exposing Rack (`rack.volume/pan/send/sendB/fx1..3`) and Send (`project.send*Volume, sendA/B.fx1..2`) targets in Ribbon, MotionPlayer, TouchStripScreen, and MotionScreen (preserving `sizeof(EngineMsg) <= 32`).
- **Certification:** `3,201/3,201` CTest PASS + `404/404` tests/ci PASS across 5 new forensic suites.
- **PR-B3C Sidechain DSP, Two-Layer Picker & Track Menu polish (`#168`):** Closed the sidechain authoring loop across DSP, UI, and certification.
  - **Compressor / Ducker external audio sidechain:** `Compressor` consumes an external stereo key (Peak & RMS detection) with self-fallback when unassigned while preserving main-input metering; `Ducker` adds an external-sidechain rising-edge audio trigger at `-24 dBFS` with `-30 dBFS` hysteresis re-arm, preserving legacy `triggerMask` behavior when unassigned.
  - **Two-Layer Sidechain Source & Tap picker (`DeviceView`):** `OFF`, current-rack tracks, 2-step `OTHER RACK TRACK R01..R16 -> T01..T16`, `RACK 01..16`, `SEND A/B`, `MASTER`, plus an interactive `SC TAP` pill (`POST` / `PRE` / `POST-FX`) with enriched `SC` badge and cycle-rejection toast.
  - **Track Menu / DeviceMatrix polish:** `Track Menu` redesigned to 3 large vertical Pro Groovebox FX cards (`EffectIcon`, `ON/BYP` toggle, `SC` badge, live activity mini-meter), removing the redundant `BUSES MATRIX >` link; `DeviceMatrix` adds per-slot `SC` active badges and a `CHAINS X/128` budget readout.
  - **Certification:** `3,178/3,178` CTest PASS + `404/404` `tests/ci` PASS, including dedicated Compressor/Ducker DSP and UI suites.
- **PR-B3B Authority Organigram (`#167`):** Sealed the SP16:LIVE Two-Layer Authority hierarchy (`Master > Global Buses (Send A, Send B, AFS) > Racks 1..16 > Tracks 1..16 > Devices 3/3/2/2/3 > Modulators`) and recorded it in [`ADR-TWL-09`](docs/00-inception/ADR-TWL-09-authority-organigram.md).
  - **BOMB #1 (mute/solo gate):** Rack Mute/Solo gates child Track contribution to `rackBus`, Track Send A/B taps, Track Direct Out, and Sidechain PostFader, while preserving Sidechain PreFader Ghost Key subscription and the real Zero-Cost Gate when settled closed with no ghost key or FX tails.
  - **BOMB #2 (direct-out exclusivity):** Track Direct Out (`OUT 3/4`, `5/6`, `7/8`) is strictly exclusive vs parent `rackBus` (no double-output to `MAIN + OUT 3/4`) and runs across all 16 active racks via zero-alloc `BlockBuffers::rackTrack`/`rackStripOut` independent of UI screen focus; Send A/B gain dedicated 8CH analog output assignment (`project.sendAOutput` / `project.sendBOutput`, 4-col `RACKS | TRACKS | BUSES` OUTPUTS; USB UAC2 6.12 remains DEV STAGE on Linux 3.0.101).
  - **Sends Pre/Post-Fader:** Track (`send.preFader` / `send.preFaderB`) and RackBus (`rack.sendAPreFader` / `rack.sendBPreFader`) selectable pre-fader (post-FX/pre-fader, still gated by Rack Mute) vs post-fader (default), exposed in Mixer.
  - **Prophet-6 AFS Two-Layer:** strict single-owner invariant across `MASTER`, `RACK 01..16`, and `RACK XX -> TRACK 01..16` with `ModelCodec` clamping and direct `AfsProcessorScreen` selector.
  - **MIDI Channel Map IN/OUT Two-Layer:** BY RACK (`16 Racks -> CH 1..16`) and BY TRACK (Rack selector `R01..R16` -> Tracks `1..16`) with backward-compatible `channels[16]` mirror and integrated RESET.
  - **QA / safety:** P0 `SettingsBody::write` ASan UAF fix after `rebuildRows` on MIDI `mapMode` (`c904d383`); 5 new forensic test suites; `3,168/3,168` CTest PASS; `88.56%` diff-line coverage.
- **PR-B3A (`#166`):** Pro Groovebox device-chain sizing (`3 Track / 3 Rack / 2 Send A / 2 Send B / 3 Master`; `128` sparse active Track FX chains, `103` logical / `439` sparse FX slots, `147` sidechain bus sources).
  - Engine capacity unlock: `64` polyphonic voices (`48` soft cap under real load), `32` time-stretch lanes (full 32-bit lease mask), `64 MiB` shared OnDemand FX cap (up from `4 MiB` on `1,016 MiB` DDR3).
  - Real monotonic wall-time `DspBudgetGovernor` (`BudgetSample::measuredWallRatio` primary over synthetic estimates, `1,445,442`-cycle `996 MHz` Cortex-A9 64-frame budget, `85%` engage / `75%` release hysteresis, deterministic offline-render gating) and `StretchGovernor` calibrated to `1,445,442` cycles.
  - Backward-compatible `ModelCodec` deserialization clamps legacy `6/4/4/6` FX chains and out-of-range `ribbon.user` FX slots with non-fatal truncation warnings; `128`-bit `validateFxMap`.
- **PR-B2 (`#165`):** Full `800×480` UI screenshot harness (`sp16live-media-capture` verbs `catalog`, `effect`, `expect popup`, `toast`, `presetbrowser`, `dialog`/`message`/`progress` variants), standalone icon/glyph sheet renderer `sp16live-ui-sheet` (`tools/media/ui-sheets.cpp`), pure stdlib Python 3 PNG encoder + `5×7` bitmap font fallback in `tools/media/build-ui-audit-sheets.py`, dynamic `catalog.json` parity gate (`54/54` screens, `45/45` popups, `24/24` FX visuals), and `12` audit contact sheets + `audit-manifest.json` wired via `scripts/capture-docs-media.sh --audit-sheets`.
- **PR-B1C (`#163`):** Full CHANGELOG Keep a Changelog 1.1.0 sync (`#105`–`#162` + post-`v0.0.1` backfill), Atlas/guides parity, and the blocking `tools/lint/check-docs-sync.py` CI gate with `75` unit tests.
- **`#164`:** Added the `--pr-number <N>` pre-merge check flag to `tools/lint/check-docs-sync.py` to prevent post-merge PR token drift on `two-layer`, and synced Atlas metrics to `c8ac228ec77b`.
- **Bloque 1 — Wave F, Coverage & Hardening Tooling (`#146`–`#153`):**
  - **Ola F2/F3/F5 (`#146`, `#147`, `#149`):** Exposed 8 advanced `XyFx` fields (`Option`, `Release`, `XParam`, `YParam`, `Tracks`, `Limiter`, `Reverse`, `LooperSpeed`), readable `OUTPUT`, encoder polish, and `LFO` `SyncTable::Musical` in `lfo.setting` (`#146`); wired `PluginHost::rescan()`, `Utility` backend settings, `midi.outLatency`, and `DEV STAGE` policy (`#147`); added the permanent MVVM & god-file CI lint gate `tools/lint/lint-mvvm.py` into `scripts/ci-audit.sh --lint` (`#149`).
  - **Tooling, LibFuzzer & RT Chaos (`#151`–`#153`):** Added `tools/lint/check-include-cycles.py`, `shellcheck`, `ruff`, changed-hunk `git-clang-format` CI gates, and RT `-Wstack-usage=16384` (`#151`); added `APP_FUZZERS` / `fuzz-clang` preset, `4` Clang libFuzzer targets (`fuzz_audio_file`, `fuzz_cbor_and_model`, `fuzz_midi_parser`, `fuzz_pdjl_packet`) with seed corpora, Catch2 fuzz regressions, and `fuzz-nightly` (`#152`); added the RT chaos and ARMv7 weak-memory litmus suite `tests_chaos` (`#153`).
- **UX Navigation & Mixer Surface (`PR-UX-MIXER-NAV`, `#124`, `d3d88e86`):**
  - Added screen-by-screen `Navigator` `BACK` history, `MixerScreen` `SelectorPush` → `TrackMenu` navigation, `Send B` VU/dirty tracking, `audio.masterLimiter` setting, and `StatusRow` `idle-sleep` badge.
- **SSOT Campaign Closure — P0 Gaps SSOT-01..SSOT-10 Remediated (`#116`–`#123`, `5c42f84d..ee72557d`):**
  - **5th Pillar SSOT Atlas (`#116`, `5c42f84d`):** Added `docs/atlas/05-ssot-state-machines-and-anti-patch-contract.md` codifying the 4 canonical owners, 19-module state inventory (`W1..W9`), and 5 anti-patch rules (`SOR`/`COCM`/`APR`/`TPR`/`ISS`).
  - **`PR-SSOT-AUDIO` (`#117`, `5c6dca44`):** `CodecMap.cpp` 32-bit hi/lo TDM packing + NEON parity, `PhonesOutput` 64-frame `S24_LE` PHONES delay ring, and the C1-transparent `softClipDacUnit` DAC shaper (`>0.95f` DAC → `tanh` asymptote `0.999f`, NaN → `0`); `CodecGroup` `-mainGain`/`-phonesGain` phase-inverting stock DAC law plus `auxDrops`/`captureGaps` telemetry into `Audio.h`, `Telemetry.h`, and `Bootstrap.cpp` (closes **SSOT-10**).
  - **`PR-SSOT-POOLS` (`#118`, `a6e58fbb`):** `AmpEnvelopeBank.h` `MovableAtomicU64` + `GlobalVoicePool::envelopes().droppedEvents()` export and `device_pool_*`/`bridge_*_dropped`/`voice_dropped_events`/`stretch_lane_fallbacks` counters in `Bootstrap.cpp`/`Telemetry.h`; `DevicePool::residentBytes()` + `FxSlotBank::onDemandBytes()` + `xyFx_.onDemandBytes()` in `Engine::governorInput`; `Mixer.h/cpp` `kMeterSendB` + `UiSync.cpp` `sendBPeak`; `DeviceManager.cpp::poll()` draining `SecondaryBridge::collectRetired()` (closes **SSOT-01**, **SSOT-02**, **SSOT-05**).
  - **`PR-SSOT-SLEEP-RT` (`#119`, `afca7dd8`):** `Mixer::Hooks::xyFxAwake` from `!xyFx_.sleeping() || xyFx_.running() || xyFx_.engaged()`; `OutputRouterStage` unified onto `HeadphoneRouter::sleeping()` (duplicate `phonesIdleBlocks_` removed); `HostedEffect::pendingWake()` waking `tailSleeping_` CLAP slots in `FxProcessor`; lock-free immutable `ParamSnapshot` (`std::make_unique<std::atomic<double>[]>`) in `clap/Instance`; atomic `bus_`/`busSlot_` & `busSceneMask_` ordering in `PluginEffect`; atomic counters in `ForkJoin` and `Log` (closes **SSOT-03**, **SSOT-04**, **SSOT-06**, **SSOT-07**).
  - **`PR-SSOT-PREVIEW` (`#120`, `22fd5fd7`):** `PreviewVoice` one-shot re-trigger (`installed_ = nullptr` in `render()`) + `forcedSteals_ = 0` in `prepare()`; `Browse.cpp` `syncPreviewState()` in `open()` and `resume()`; `PreviewService` bounded retry (`kMaxPublishRetries = 4`) with `playing_ = file` set before `clearPendingPlay()` (closes **SSOT-09**).
  - **`PR-SSOT-RACK` (`#121`, `3ac61d38`):** `ShellPort::isGlobalRackView()`; `LampModel`/`PadModes` Global Rack `(pad,pad)` diagonal & focused `lampScene = edit` MUTE/SOLO parity; `SurfaceHost` single-owner `sequenceFollow`/`developerMode`/`dark` writes (`GuiHost`/`UiSync` single owner); `HomeScreen` `globalSceneCursor_` synced to `previewRack`; `Shell` fallback clearing `previewRack = -1`; `Engine::setFocusedRack()` parity (`outputs_`, `slots_`, `slicePads_`); `ScenePatternSwitcher` `patternVersion_` bump; `FrameOps::afsOf` global-AFS alignment (closes **SSOT-08**).
  - **`PR-SSOT-LOOP-1` (`#122`, `ee33cb0a`, W1..W9 Convergence):** `PadModes.cpp` all 8 bare `focusedScene() < 0` sites unified onto `isGlobalRackView(shell_)`; `SurfaceHost.cpp` `mixerLayer` delegated to `mixer.toggleLayer`; `Effects.cpp` stale `matrixRack` shadow removed (reads `UiState::deviceMatrixRack` directly); `Browse.cpp` `bus.generation()` guard on async load completions; `Document.cpp` `APP_LOG_WARN` on periodic autosave failure; `Bootstrap.cpp` refuses USB mass storage if `document->save()` fails.
  - **SSOT Campaign Closure & Developer SSOT Guide (`#123`, `ee72557d`, `docs/DEVELOPER-SSOT-GUIDE.md`):** Sealed post-campaign ECO-Go W1..W9 re-audit (`0` P0 SSOT gaps remaining; lateral bugs logged as `BL-01..BL-11` in Atlas `05` §7) and published the practical anti-patch handbook covering the 4 canonical owners, six recipes, Pre-PR checklist, and WSL2 (`D:\`, `ulimit -c 0`) verification workflow.
- **Wave E — MIDI, PRO DJ LINK & Sequencer Timing Certification (`PR-E1`–`PR-E-QA`, `#115`):**
  - **`PR-E1` (`#111`):** Separated MIDI `Writer` lost-port drops vs backpressure retries (`lostPortDrops()` / `backpressureRetries()`) and clarified `PortManager::attach()` two-phase SPSC ownership.
  - **`PR-E2` (`#112`):** Added `ProDjLink` `ignoredDevices()` 9th-device telemetry and `kMaxPacketsPerWake = 64` / `burstTruncations()` UDP storm starvation guard (passive IPv4-only, `ERR-05`).
  - **`PR-E-QA` (`#115`, `e3bbd3a9`):** Certified Wave E with `10/10` (`100%`) L4 Mutation Testing (`M-E1-03` closed) and de-flaked `tests/unit/midi/test_ports.cpp` wall-clock jitter under sanitizers/CI.
- **Block 2 (`Ola SSOT-Deep P1`, `PR-SSOT-1`–`PR-SSOT-QA`, `#108`):**
  - **`PR-SSOT-1` (`#105`):** Monotonic `UiFeed::transportSeq`, effective-BPM `heardPpq` (`ppqPerFrame()`), shared `UiSync::heardPatternStep()` helper, and ARMv7 `FPSCR.FZ | FPSCR.DN` regression guard.
  - **`PR-SSOT-2` (`#106`):** Unified `dsp::GainLaw` semantic helpers (`masterGain`, `headphoneGain`, `sendGain`) and RED-01 signed ping correlation guard.
  - **`PR-SSOT-3` (`#107`):** Unified `domain::effectiveTrackMuted()` and `Performer::resetStripState()` on project load (preserving PR `#99` `xyFxStripActive_` routing).
  - **`PR-SSOT-QA` (`#108`, `15e3ece6`):** `10/10` (`100%`) L4 Mutation Testing certification across Block 2 (`M-S1-01`..`M-S3-02`) with forensic killer tests in `test_engine.cpp`, `test_gui_glue.cpp`, and `test_surface_host.cpp`.
- **CI Upgrade (`PR-CI-1`–`PR-CI-3`, `#101`–`#104`):**
  - **Stage 1 Clang Fast-Fail Gate (`PR-CI-1`, `#101`):** Added `clang-compile-gate` (`linux-clang`, `APP_BUILD_TESTS=OFF`) blocking heavy downstream CI jobs on Clang/Werror regressions and parallelized `armel` QEMU execution.
  - **GHCR CI Containers & Sharding (`PR-CI-2a` / `PR-CI-2b`, `#102`, `#103`):** Added `toolchain/ci-host.Dockerfile` (`ubuntu:24.04` + LLVM/Clang/GCC/dev deps) and `.github/workflows/ci-images.yml` publishing `livesp16-toolchain:v2-gcc13` and `livesp16-ci-host:ubuntu-24.04` to GHCR (`#102`), plus sharded `relsan` and `armel-qemu` (`#103`).
  - **PR Diff Coverage & Nightly Hardening (`PR-CI-3`, `#104`):** Added `scripts/ci-diff-coverage.py` (`llvm-cov` + `llvm-profdata` `diff-coverage` job) and `.github/workflows/nightly-hardening.yml` (`0 5 * * *` + `workflow_dispatch`) executing `fuzz-sweep` and `hardening-and-chaos` on `headless` with `ulimit -c 0`.
- **Block 1 Hotfix (`PR #96`–`#100`, `37e704b5..866f5979`):**
  - **PR #96 (`PR-HF1`):** `FxProcessor::refreshIdle()` + `FxSlotBank`/`StretchGovernor` idle-sleep SSOT, `DspBudgetGovernor` finite measured-cycles SSOT, single `UiSync` 80% badge owner, `ControlId::ResetDspGovernor` on `installProject()`, and Wave B2 drop counters (`amp_envelope_dropped`, `cmd_dropped`, `install_dropped`, `note_dropped`) in Telemetry JSON and shutdown log.
  - **PR #97 (`PR-HF2`):** Preview Monitor & Metronome Monitor SSOT (stock SP-16 parity: Master + Headphones vs Headphones) wiring `transport.metronomeMonitor` in `UtilitySync` and `browse.previewMonitor` in `Browse`.
  - **PR #98 (`PR-HF3`):** Unified `app::SystemMonitor` -> `SystemSnapshot` SSOT consolidating `/proc/stat` CPU, `SysfsSensors` thermal, RSS, `sample_pool_bytes`, and `on_demand_fx_bytes` for `Bootstrap`, `PowerHost`, and `Telemetry`.
  - **PR #99 (`PR-HF4`):** XY FX end-to-end wiring (interactive `ContextBar::Item::XyFx`, pure GUI 2D `XyFxScreen` with 22 effects, Hold/Latch/Mix/Output/Strip/Bypass, Touch Strip binding, and `model::Project` tag 16 persistence with silent-restore).
  - **Block 1 Hotfix QA (`#100`):** Certified HF1..HF4 with `10/10` (`100%`) L4 mutation-killer tests, Keep a Changelog 1.1.0 sync, and `ATLAS-SYNC`.
- **Wave A DSP Stability, Pre-Listening Isolation & DriftOS XY FX (`PR #73`–`#78`):**
  - **PR-0 (#73):** `ADR-DSP-LIFECYCLE.md` & `SPEC-TO-TEST-MATRIX-DSP-STABILITY.md` — 5-state DSP lifecycle (`OFF`/`SLEEPING`/`ACTIVE`/`DRAINING`/`MUTED-BYPASSED`), `S16 -90 dBFS` / `S24 -120 dBFS` silence SSOT, isolated `phonesAux` pre-listening, and hybrid XY FX contract (`0 B` stateless / `705,600 B` 2 s stereo history).
  - **PR-1 (#74):** Unified NaN-safe SIMD silence SSOT (`dsp::isSilentBelow`/`isBlockSilentBelow`/`isPairSilentBelow` in `src/dsp/BlockOps.h` over `src/base/simd/F32x4.h`, thresholds in `src/base/Limits.h`), `FxProcessor` unified onto `kIdleSleepThreshold`, `OutputRouterStage`/`CodecGroup` `nullptr` channel contract (`-90 dBFS` S16 Main/Send/Master vs `-120 dBFS` S24 Phones), atomic sleep-edge meter/tap/ramp coherence (`Engine`/`Mixer`/`FxSlotBank`/`AFS` ordering), stock `clearNow()` vs CLAP `clearOnNextActivation()`, branchless sanitize + `FPSCR.FZ|DN` / `MXCSR` entry asserts.
  - **PR-2 (#75) + Hotfix (#77):** Isolated `BlockBuffers::phonesAux` + `previewPhonesOnly_` zero-leak routing (`Engine::stepMaster`), 4-source aux arbitration (Cue + `phonesAux` unity + `aux` metronome gated + InputMonitor), S24 `-120 dBFS` `HeadphoneRouter` idle-sleep (`F209` `quirk_` locked `false`; `F210` `gatePendingQuirk_` decoupled in `#77`), `PreviewVoice` `kMaxFadingHeads=4` fade pool, and FAT32 `O_NOATIME` → `EPERM` fallback.
  - **PR-3 (#76):** Clean-room DriftOS XY FX port — `22`-effect `XyFx` + `XyOwnFx` with `-0.3 dBFS` NEON `xy_limiter_kernels`, hybrid on-demand ring (`0 B` stateless / `705,600 B` 2 s stereo history via `RetireQueue`, paused in `SLEEPING`), `Mixer::Hooks::xyFx` pre-`masterRamp_` and pre-`AFS`, and `DspBudgetGovernor` shared cycle/byte accounting.
  - **PR-4 (`#78`):** `11` executable L4 mutant-killer & chaos tests (`16/16` logic mutants killed, `24`-FX stock zero-alloc reset sweep, `53/53` Wave A tests green across GCC/Clang/TSan/RelSan/ARMv7 NEON QEMU).
- **Touch Strip → CLAP & MIDI CC modulation (`#68`, `ae6906d4`):**
  - **`Mode::Pitch` `NoteKind::Bend`:** ±2.0 st clamped (`0 -> -2.0 st`, `64 -> 0.0 st`, `127 -> +2.0 st`) with spring-back to `0.0` across `HeldPads`/`SelectedTrack`/`AllTracks` on `focusedRack_` (`Ribbon::collectExpression` in `stepProducers`).
  - **`Mode::User1`/`User2` `ClapTrack`, `ClapFx`, `MidiCc`:** `ClapTrack`/`ClapFx` Track/Rack/Send/Master via `StripPlugModSpsc`/`StripPlugModBus` (`Ribbon::collectStripMods` in `stepModulation`) and `MidiCc` `0..119`; `CLAP_EVENT_PARAM_MOD` with automatic `CLAP_EVENT_PARAM_VALUE` fallback and `baseVal` spring-back.
  - **Persistence, bridge & UI:** CBOR tags `4..9` in `RibbonItem`, `RibbonTargetMsg` sync via `UtilitySync` -> `EngineBridge`, `TouchStripView::extraTargets` and live value formatting, with `engine/test_ribbon_bend.cpp` / `engine/test_strip_mods.cpp` / `plugin/test_strip_mods.cpp` coverage.
- **DSP Dedup Hardening (`PR #60` / PR-E1D-1 → PR-E1D-3):**
  - **PR-E1D-1 (`#60`):** `SidechainGraph` double-buffer + dirty coalescing, 2-phase `ForkJoin` cost-floor fast-skip (Core 1+3, Core 2 untouched), and `AnalogFilterSlot` Minimal-Delay contract.
  - **PR-E1D-2 (`#61`):** Shared `dsp::halfband` 2x oversampling kernel, `Distortion` optional 2x oversampling (`fx.distortion.type2`) + `F32x4` `autoGainStage` peak envelope, `MultiDelay` SIMD/denormal cleanup, and `StretchGovernor::postE1DCalibrated()`.
  - **PR-E1D-3 (`#62`):** `reverb_kernels` shared sleep/peak SSOT, `dsp::peakAbs` SSOT delegation to `dsp::vec::peakAbs`, 48 kHz deterministic regressions, and 10,000-block sleep/wake soak coverage.
- **Multi-Rack SMP Coupling, Soak & Cachegrind Hardening (`PR #56` / PR-E1C-1 → PR-E1C-4):**
  - **PR-E1C-1 (`#56`):** WSOLA `1.0x` fast-path, `DspBudgetGovernor` real `monotonicNs()` cycle measurement + `holdNewStretch()`, `vol==0` settled track culling with sidechain/AFS/send/FX exemptions, and `GlobalVoicePool` `2 ms` StealTail de-click with cross-rack bus isolation.
  - **PR-E1C-2 (`#57`):** `MultiDelay`/`AutoFilter`/`StudioComp` zero-double-`libm` hot-path optimization, `FxShell`/`FxProcessor` fused non-finite+peak scan & data-driven `EffectDescriptor::tailSeconds`, and `Mixer.h` PR-MR-05 Send-return pre-Master FX contract alignment.
  - **PR-E1C-3 (`#58`):** Layered rack BPM hijack guard in `SceneOps::SetCurrent`, `pasteScene`/`copySceneTo` sidechain cycle sanitization & AFS ownership cleanup, and `Packages::importScene` `launchMode` preservation + 64-track FX chain budget + sidechain sanitization.
  - **PR-E1C-4 (`#59`):** Flattened (`rack`, `track`) LPT `ForkJoin` partitioning on Core 1 + Core 3 (`ADR-TWL-03`), lock-free 256-event `RtFlightRecorder`, `FxSlotBank::commitParallelSlotUpdates` `O(active)` bitmask, `SecondaryBridge::AtomicRatio` 32-bit `armel` lock-free seqlock, and `16x16` stress soak suite.
- **Clang-Tidy Wave 2 Delta Filtering & Audit Regression Tests (`PR #55` / PR-E1B-3, `ca520d67`):**
  - **`scripts/ci-audit.sh` `--changed-only <base-ref>`:** Added delta PR filtering that restricts `clang-tidy` to files touched against a given base git ref, with automatic full-sweep fallback whenever `.clang-tidy` configuration, `src/` sources, or base headers change.
  - **`tests/unit/tools/test_ci_audit.py`:** Expanded the audit suite to `22` tests covering `--changed-only` delta selection, full-sweep fallback, and `9/9` blocking CI/release gate invariants.
- **Clang-Tidy Wave 1 Filtering, Audit Tests & C++ Regression Coverage (`PR #52` / PR-E1B-2, `7c0cd0b4`):**
  - **`scripts/ci-audit.sh` & `.github/clang-tidy-wave2-excludes.txt`:** Added composable `clang-tidy` filtering via `--exclude-from` and `--exclude-db` along with the Wave 2 exclusion manifest (`.github/clang-tidy-wave2-excludes.txt`).
  - **Audit & C++ Regression Tests:** Added Wave 1 CLI and PyYAML schema tests in `tests/unit/tools/test_ci_audit.py` plus `7` C++ regression tests across `model`, `engine`, `plugin`, and `platform_shared`.
- **RT Lock-Free Specs & Regression Tests (`PR #51` / PR-E1B-1, `7bb8858d`):**
  - **`ADR-TWL-08` & `SPEC-TO-TEST-MATRIX-PR-E1B.md`:** Sealed formal RT lock-free, atomic seqlock, thread-publication, and 3-sub-PR blocking CI/release gate promotion specifications (`AC-E1B-01..15`) under `docs/00-inception/`.
  - **RT, Seqlock & MIDI Synchronization Regression Suites:** Added bit-exact `.rodata` parity and `APP_RT_CHECKS=ON` zero-alloc tests (`tests/unit/dsp/test_gain_law.cpp`, `tests/unit/engine/test_bridge.cpp`), concurrent `CaptureRing` seqlock TSan/RelSan stress tests (`tests/unit/base/test_capture_ring.cpp`), `PortManager` attach/detach/routing stress tests (`tests/unit/midi/test_ports.cpp`), and blocking-gate schema checks in `tests/unit/tools/test_ci_audit.py`.
- **CI Diagnostics, Sanitizers, Clang-Tidy & RT Audit Suite (`PR #50` / PR-E1A, `27a6f02e`):**
  - **`APP_TSAN` CMake Option & Isolation Guards:** Added `APP_TSAN` CMake option with `4` configure-time `FATAL_ERROR` guards enforcing isolation from `APP_SANITIZERS`, `APP_RT_CHECKS`, and `APP_PLATFORM=imx6`.
  - **Sanitizer Presets, 2-Tier `.clang-tidy` & `scripts/ci-audit.sh`:** Added `headless-tsan` and `headless-relsan` presets (`CMakePresets.json`), 2-tier `.clang-tidy` (root bug-only + strict `src/{dsp,engine,fx,midi}/.clang-tidy`), and native `scripts/ci-audit.sh` (`--lint`, `--armel-opt`, Slim-LTO/ARM `--rt-audit`, `--clang-tidy --keep-going`, `--all`).
  - **Diagnostic Baseline CI Jobs & Audit Unit Tests:** Added `4` diagnostic baseline jobs (`tsan`, `rt-audit`, `clang-tidy`, `relsan`) plus `armel --rt-audit`, and `tests/unit/tools/test_ci_audit.py` (`14/14` unit tests verifying `ci-audit.sh`, `APP_TSAN` guards, `.clang-tidy`, and CI/release YAML invariants).
- **Pioneer Rigid UI Overhaul, Buses Matrix & Zero-Alloc Hardening (`PR #49` / PR-D2, `0d32dc06`):**
  - **`DeviceMatrixScreen` (`device.matrix`):** 4-tab `BUSES` matrix for **`RACK -> BUS`**, **`BUS -> OUT`**, **`SIDECHAIN`**, **`MONITOR`**, and **`O1` Outputs** routing.
  - **`FolderTabs` & Pioneer Rigid `ThemeStyle`:** Updated `tokens.json` v2 to the dark-only **`TORAIZ PRO STUDIO`** palette on a **`4 lpx`** logical grid with crisp `1.5–2 lpx` sharp outlines.
  - **Physical Navigation & Fail-Closed Settings:** Contextual physical **`Bar1..4`** focus, **`playback.sequenceFollow`** (`OFF` default), and **`system.developerMode`** (`OFF` default, fail-closed).
  - **Floating `1:1` Encoder Modal Engine:** Unified encoder overlays for **`AMP ENV`**, **`LFO`**, **`SET SCALE`**, **`BROWSE`**, **`MIDI CC1/2`**, and **`PROJECT`**, plus **`SHIFT + Encoder`** fine-tune precision.
  - **Engine Peak Telemetry & Visual Capture Suite:** Added Engine UI **`rackPeakHold[16]`** numeric peak dB readouts and a **`53/53`** compiled UI capture suite under `tools/media/`.
- **Persistent Dual-Sink Logging, Async-Signal-Safe Crash Reporting & Anomaly Monitoring (`feat/persistent-logger-crash-reporter`):**
  - **Always-on dual-sink logging (`base::Log`):** Primary logging to `<paths.logs>/livesp16.log` (e.g. `livesp16-data/livesp16/logs/livesp16.log`) with automatic mirror to USB stick root `$BOOTMENU_STICK/livesp16.log`, configurable via CLI/environment flags `log_file=0|1|<path>` and `log_mirror=0|1`.
  - **Session & runtime rotation:** Non-empty logs rotate to `.prev.log` on startup and at runtime upon reaching the `2 MiB` file limit (`kDefaultMaxFileBytes`), with periodic `2 s` dirty flushes (`syncIfDirty()`) and immediate debounced (`250 ms`) disk flushes on `WARN`/`ERROR`.
  - **Async-signal-safe crash reporter:** Installs `base::os::CrashReporterConfig` on a dedicated `32 KiB` `sigaltstack` via `SA_SIGINFO | SA_ONSTACK | SA_RESETHAND` for `SIGSEGV`, `SIGBUS`, `SIGILL`, `SIGFPE`, and `SIGABRT`. Emits ARMv7 silicon registers (`pc`, `lr`, `sp`, `fp`, `cpsr`, `r0..r3`) / x86_64 registers, application phase, double-buffered active screen ID, and a 64×256 B recent log ring buffer dump without dynamic allocations or `backtrace()`, writing concurrently to stderr, open log descriptors, and dedicated `livesp16-crash.log` files on primary storage and USB stick root.
  - **C++ `std::set_terminate` handler:** Catches unhandled exceptions, logs the error reason, writes terminate reports, and closes file descriptors before `std::abort()`.
  - **1 Hz playback anomaly alerts:** Main message loop tracks windowed ALSA XRUN bursts, audio stream loss (`audio->lost()`), `EngineBridge` sync drops, RT log queue overflow (`droppedRealtime()`), and ALSA recover/write failures via real-time driver error macros (`APP_RTLOG_WARN`/`APP_RTLOG_ERROR`).
  - **Clean standby & USB gadget teardown:** All exit paths (`rc = 0`, `rc = 76` standby handoff, and CLI probe exits) cleanly flush and close file descriptors via `log.closeFiles()` and `log.closeMirrorFile()` before `bootmenu 1.3.0` standby or `USB MASS STORAGE MODE` gadget switches.
- **SP16:LIVE 16×16 Concurrent Multi-Rack Engine (`PR #20`, `#22`, `#33`, `#34`, `#35`, `#38`):**
  - Unified **16 Racks × 16 Instruments (256 tracks)** architecture where every populated Rack (`R01..R16`) runs
    phase-locked to the master transport on `PLAY` and acts as its own stereo bus (`volume`, `pan`, `mute`, `solo`,
    `sendA`, `sendB`, `outAssign`, and 4-slot Rack FX chain).
  - Shared **48-voice `GlobalVoicePool`** with 4-tier priority voice stealing, per-Rack isolated choke groups (`1..8`),
    and a **2-stage concurrent Mixer** with dual global **Send A / Send B** pre-master return buses and **Master** chain.
  - Muted-Rack and silent-tail **`-90 dBFS` 2D idle sleep**: muted Racks and silent tracks/effects drop to 0% DSP cost
    while keeping their sequencer phase locked for sample-accurate re-entry on unmute.
  - Multi-Rack Arranger (`rackMask` bitmask per row) and backward-compatible `.sixteen` CBOR v5 migration, plus
    automatic `Exclusive` launch-mode preservation when importing stock Pioneer `.prj` projects.
  - Concurrent **CLAP** plug-in tracks (`sp16plugins` SPEC 0.2) across all 16 Racks with out-of-process ABI scanning.
- **SceneView v2, 2-Level Mixer, 3-Scope Patterns & Physical Panel Workflows (`PR #23`, `#24`, `#28`, `#32`, `#36`):**
  - **SceneView v2:** Dual-matrix performance workspace featuring a `4×4` Track grid, contextual **`EDIT`** rail
    (`COPY`, `PAST`, `DUP`, `DEL`, `UNDO`, `REDO`), 6-slot live **Device Inspector** (`MST`/`SCN`/`TRK` with `P1/P2`),
    and a `1×16` always-running Rack strip with live `rackPeak` VU meters and pad breath animations.
  - **2-Level Mixer (`HOME`):** Toggle between **Layer 1 (`16` Racks + `SEND A/B` + `MASTER`)** with live stereo Rack VU
    and gain-reduction meters, and **Layer 2 (`16` Tracks of the focused Rack)**—plus live Rack swap via
    `Hold SCENE + Pad r`.
  - **3-Scope Quantized Pattern Switching & Cascades:** Switch patterns across **Global (`GLB`)**, **Rack (`SCN`)**, or
    **Track (`TRK`)** scopes via `Hold PATTERN + STEP 1..16`, or use the silent `Hold PATTERN + Pad S → T → P` cascade
    and `Hold SCENE + Pad S → T` quick jumps while keeping all 16 pads 100% performance-free inside `TrackView`.
  - **Contextual Copy, Paste & Delete (`CopyTargetPopup`):** Single-step undoable copying of Tracks and Racks across a
    `4×4` / `ALL` target matrix with atomic CLAP state snapshots, Prophet-6 exclusivity sanitization, and `unsavedTake`
    protection.
  - **Decoupled Selector & Contextual `MUTE + Pad`:** Turning **Selector** in Global `SceneView` browses Racks without
    interrupting audio; `MUTE + Pad` and `Hold MUTE + Pad` automatically mute/solo Racks in Global/Layer 1 or Tracks in
    Focused/Layer 2.
- **DeviceChain, Studio DSP Suite & DeviceView `800×480` (`PR #27`, `#29`, `#38`, `#40`, `#41`):**
  - **Universal `DeviceChain` & Sparse `DevicePool`:** Chain up to **6** Track devices (up to 64 active Track chains),
    **4** Rack devices per Rack, **4** Send A and **4** Send B devices, and **6** Master devices with lock-free hot-swap
    reclamation (`RetireQueue`), acyclic **Sidechain DAG** validation, and **DSP Budget Governor** (`80%` warn / `85%` cap).
  - **Studio DSP Core:** Added **`Utility`**, **`Studio EQ`** (plus live FFT `ParametricEQ`), **`Studio Comp`** (with
    external sidechain & `2 ms` look-ahead), **`Auto Filter`** (ZDF/ladder + sidechain), **`Saturator`** (2× oversampled),
    and **`Master Limiter`**.
  - **`Multi Delay` & `Multi Reverb`:** 6 stereo delay algorithms (`DigitalStereo`, `PingPong`, `TapeWarm`, `BbdAnalog`,
    `DualTap`, `Diffused`) and 6 stereo reverb algorithms (`Hall`, `Room`, `Plate`, `Chamber`, `Shimmer`,
    `SpringNonLinear`) with click-free `~10 ms` (`448`-frame) live algorithm crossfades.
  - **DeviceView (`800×480` Live Chain Strip):** Full-screen horizontal chain editor across **5 scopes** (`TRK`, `RCK`,
    `SND A`, `SND B`, `MST`) with `<`/`>` reordering, `+ FX`/`DEL`, `SC` sidechain picker, and single-owner **Prophet-6
    `AFS`** assignment (`Master`, `Rack`, or `Track`).
- **Dual-Track Nightlies & USB/SSH Deployment (`PR #21`, `#22`):**
  - Added automated `nightly` (Classic Base) and `nightly-twl` (SP16:LIVE) pre-release channels and one-command
    USB/SSH deployment scripts (`scripts/deploy-sp16.ps1` and `scripts/deploy-sp16.sh`).
- **Multi-bus stem export, full `.prj` interop & Touch Strip `SCRATCH / SCRUB` (`PR #15`–`#18`):**
  - Added per-output stereo stem rendering (`MASTER`, `OUT 3-4`, `OUT 5-6`, `OUT 7-8`) in `RENDER AUDIO`.
  - Added real-time Touch Strip **Scratch / Scrub** mode (`SHIFT + MODE`) for expressive vinyl-style scrubbing.
  - Completed full round-trip `.prj` project interoperability for Arranger sections, slice grids, Touch Strip user
    mappings, and MIDI scale settings, plus **`SHIFT + USB STOP`** (`1.5 s` hold) to return cleanly to `bootmenu`.
- **Pro Sampler, Auto-Slice, `.flac` loading & offline WAV editor:**
  - Added **Retro** audio capture (grab audio after you hear it), beat-synced **Overdub**, 8-layer recording Undo,
    Auto-Trim, Auto-Normalize, Zero-Crossing snap, Multi-Take history, native `.flac` loading, transient **Auto-Slice**,
    and an offline WAV Trim / Normalize / Fade In / Fade Out / Reverse editor.
- **Hardware protection, smooth display & low-latency audio:**
  - Added toggleable hardware output limiter, passive USB-A overcurrent & thermal warnings, tear-free double-buffered
    page flipping with `/dev/fb1` overlay, hybrid disk streaming, and the `64×3` (~`4.35 ms` round-trip) low-latency
    audio profile.

### Changed
- **Ola F MVVM Migration & God-File Splits (`#145`, `#148`):**
  - **`PR-F1` (`#145`):** Migrated `ArrangerView`, `DeviceMatrixView`, `MixerView`, and `SceneManagerView` to `src/viewmodel/`, centralized `UiSessionMemory.h`, and introduced typed `RouteId`/`MeterBusId`.
  - **`PR-F4` (`#148`):** Split `DeviceMatrixScreen`, `SceneManagerScreen`, and `Bootstrap` into `<= 500` LOC modules (and hoisted `TestTone` lifetime in `Bootstrap`).
- **PR-R1..R4 Architecture Refactoring (`#135`–`#138`):**
  - **`PR-R1` (`#135`):** Introduced typed parameter/meter IDs (`src/params/Ids.{h,cpp}`, `Formatters.h`), single-writer rack SSOT, and P2 `SettingsColumns`/`Meter` cleanup.
  - **`PR-R2` (`#136`):** Activated the `src/viewmodel/` (`app::viewmodel`) module and extracted pure projection structs (`FeedsView.h`, `UiStateView.h`).
  - **`PR-R3` (`#137`):** Split UI/app god-files (`FrameArea`, `Effects`, `Sampling`, `Shell`, `EffectScreens`, `TrackMenuScreen`, `SettingsList`) into `<= 500` LOC files and separated `ProjectSettingsStore` / `MachinePrefsStore`.
  - **`PR-R4` (`#138`):** Split RT/Cold engine god-files (`Engine`, `FxSlotBank`, `Mixer`, `GlobalVoicePool`) into `<= 600` LOC translation units with cross-TU parity coverage.
- **CI Path-Filtering, Utility Reorganization & Workflow Optimization (`#130`, `#132`–`#134`):**
  - **Fail-Safe CI Path Gates (`#130`):** Added `scripts/ci-path-gates.py`, deduplicated CI builds, and tuned `ccache` across `.github/workflows/ci.yml`.
  - **Utility Menu & UI Atlas U1-U5 (`PR-C0b`, `#132`):** Reordered `UTILITY` menus, promoted hardware settings, marked non-wired rows honestly, cleaned `SSOT-W1` paths, and documented the UI Atlas U1-U5 audit.
  - **Nightly & Release Workflow Optimization (`#133`, `#134`):** Decoupled `publish-nightly` pre-releases from the full PR matrix via `ci-path-gates.py` (`#133`), and migrated `nightly-hardening.yml` / `release.yml` onto pre-baked GHCR images + `ccache` v1.2 (`#134`).
- **Block 2 SSOT Projection & Hardware Feedback (`PR-SSOT-2`–`PR-SSOT-3`):**
  - **`PR-SSOT-2` (`#106`):** Drove the Prophet-6 AFS `ACTIVE` hardware LED exclusively from `feed->afsLooping` and aligned `Feeds::poll`/`UiSync` rack peak and gain-reduction silencing.
  - **`PR-SSOT-3` (`#107`):** Enforced strict `CommandBus::dirty()` projection in `UiSync`.
- **CI Containerization, Sharding & ARMv7 Parallelism (`PR-CI-1`–`PR-CI-2b`):**
  - Migrated host CI jobs (`clang-compile-gate`, `build`, `bench`, `sdk`, `rt-audit`, `clang-tidy`, `relsan`, `diff-coverage`) to pre-baked `ghcr.io/labestiaroot/livesp16-ci-host:ubuntu-24.04` with `defaults.run.shell: bash` while keeping `tsan` on bare `ubuntu-24.04` for `sysctl vm.mmap_rnd_bits=28`.
  - Split `armel` into `armel-build` + 2-shard `armel-qemu` (`publish-nightly` preserved on `armel-binary`), sharded `relsan` (`1/2`, `2/2`), removed Docker Buildx from `ci.yml`, and upgraded `scripts/armel-check.sh` with `ccache` support, `--build-only`/`--test-only`/`--shard`, and parallel `xargs -P "$(nproc)"` `qemu-arm` execution with per-binary logs.
- **Blocking Clang-Tidy Wave 2, Full-Tree Sweep & `9/9` Gate Promotion (`PR #55` / PR-E1B-3, `ca520d67`):**
  - **`.github/clang-tidy-wave2-excludes.txt`:** Removed the Wave 2 exclusion manifest now that every finding is remediated, restoring unhidden full-tree analysis.
  - **`.github/workflows/ci.yml`:** Promoted all `9/9` CI jobs (including full-tree `clang-tidy` across all `19` modules) from advisory to strictly blocking.
  - **`.github/workflows/release.yml`:** Promoted the `clang-tidy` gate to blocking.
- **Blocking Clang-Tidy Wave 1 Gate & RelSan Timeout (`PR #52` / PR-E1B-2, `7c0cd0b4`):**
  - **`.github/workflows/ci.yml`:** Promoted `clang-tidy (Wave 1 blocking)` across `14` Core/Platform/Plugin modules (`build/linux-clang` + deduplicated `build/headless --exclude-db`) and bumped `relsan.timeout-minutes` to `55`.
- **Blocking CI & Release Gate Promotion (`PR #51` / PR-E1B-1, `7bb8858d`):**
  - **`.github/workflows/ci.yml`:** Promoted **`rt-audit`**, **`armel`** ELF RT audit (`unit-armel` + `armel-headless`), **`relsan`**, and **`tsan`** (split `-LE "^unit:(midi|sync)$"` and `-L "^unit:(midi|sync)$"`) from diagnostic baseline to strictly blocking, and expanded `publish-nightly.needs` to `[lint, build, bench, sdk, armel, rt-audit, relsan, tsan]`.
  - **`.github/workflows/release.yml`:** Promoted `./scripts/ci-audit.sh --rt-audit` to blocking in both `build-armel` (`build/unit-armel`) and `build-linux` (`build/linux-release`, adding `binutils` and RT library build targets).
- **Workflow Timeouts & Release Input Binding (`PR #50` / PR-E1A, `27a6f02e`):**
  - **`.github/workflows/ci.yml` & `release.yml`:** Added explicit `timeout-minutes` across jobs and `release.yml` `env:` input binding while preserving all `7` blocking CI gates green.
- **Pioneer Rigid UI Surface Streamlining & Lazy Screens (`PR #49` / PR-D2, `0d32dc06`):**
  - **`SceneView` Dual `4×4`:** Removed the blue `PAD FOCUS` bar and `"HOLD PAD"` prompt for an uncluttered live performance matrix.
  - **`MixerScreen`:** Adopted `FolderTabs` and `16+3` over-VU draggable faders with **`SND A`** / **`SND B`** / **`MST`** footer labels and outline-only selection.
  - **`DeviceView` & `TrackMenu`:** Stripped 6 redundant circular knobs from `DeviceView` and simplified `TrackMenu` into a calm 3-band layout.
  - **Restored Stock `Playback` Tools & `RenderAudio`:** Restored offline `Playback` waveform tools (**`TRIM`** / **`NORM`** / **`FADE IN`** / **`FADE OUT`** / **`REV`** + `ZoomGauge` + `OverviewStrip`) and added Two-Layer `RenderAudio` `FolderTabs`.
  - **`UTILITY` & Lazy Screen Allocation:** Rebuilt `UTILITY` as a 2-pane Plug-and-Play layout (with full-screen **`Touch Calibration`**) and converted **`5`** legacy screens to lazy instantiation (`0%` CPU / `0` RAM while inactive).
- **Idle CPU, Thermal Scaling & Dual-Core DSP (`PR #22`, `#25`, `#35`):**
  - Added `UiSync` revision caching, idle redraw elimination on feeds/meters, `Engine`/`CodecGroup` S0 fast-paths, greedy
    `ForkJoin` Rack scheduling across CPU cores, and Linux `3.0.101` thermal scaling support so idle multi-rack sets
    stay cool and responsive.
- **Graphics, Controls & Memory Tuning:**
  - Streamlined hardware OpenGL ES2 shaders with scissor tracking, added touchscreen spike filtering/deadband smoothing,
    Touch Strip release debounce, selector acceleration, targeted RT memory locking, and off-RT disk streaming.

### Fixed
- **v1.0.0-rc Multi-Agent / Multi-Model Audit Remediation & 16×16 Parity Closure (`8d3467f6`..`ec6bed2f`):** closed all `4` P0, `32` P1, and `37` P2 findings across hardware/RT/DSP/CLAP/store/surface/GUI/build gates, updated `14` legacy test contracts, and added `47` new regression tests plus the Wave 6/7 Wire-to-Glass E2E suites:
  - **P0, RT, DSP & 16×16 Engine (`8d3467f6`, `76b6f485`, `5889101e`):** fixed hardware LED double-clamp, LFO/Render UAFs, StockZip `512 MiB` OOM guard, `ForkJoin`/`SourceBank` races, NaN limiter/RMS guards, `Sequencer` per-rack suppress (`P1-32`), `StripPlugModBus` bijection, and Wave 1.5 stabilization.
  - **CLAP Security, Store, Surface & UI (`1a07c84b`, `1ff010ca`):** hardened CLAP host isolation, FLAC peak RAM bounds, MIDI SysEx/ModelCodec sanitization, `StepKeys`/`LockEndMode`/`MuteLatch`, `Sequence`/`Motion`, `DeviceMatrix`, ADSR, and widgets.
  - **Build, SDK, CI & Docs/Atlas Sync (`08ee3db8`, `645750bc`, `bb1a82e0`):** aligned `check-docs-sync` manifest/version/fallback checks, `check-glibc`/`check-plugin`, `Deliverables.cmake`, `ci-audit`, and `SP16:LIVE` appinfo alongside `47` P0/P1/P2/16×16 regression tests.
  - **Wave 6 SSOT/RT Wiring & Cold-Path Overhead Restoration (`3f7a4aa2`, `f7627100`, `830aa4d3`):** added `SeqLock<UiFeed>` publication for `ScenePatternSwitcher`, cold `SeqLock<PatternFxMapFeed>` for `FxSlotBank::fxMap_` (`0 ns` steady-state overhead restoring `engine_empty` `1,137 ns` & `engine_afs_master_loop` `1,229 ns`), live `touch.calibrationPoint`/`touch.calibrate` `UiRouter` wiring, 2D `Sequencer::supBase_[16][16]`, `GuiHost -> ControlId::SelectedTrack`, `StripPlugModBus` bitmask, `AmpEnvelopeLanes::setFocusedRack`, `TrackMenu` FX1–FX3, `MixerScreen` SSOT, numeric `UiState::bpmValue`, `ModelCodec` sanitization, `MotionPlayer` `clang-tidy` dead-store fix, `SP16:LIVE` app-info regex, and `ci-audit.sh` `CI_AUDIT_REQUIRE_SHELLCHECK` opt-out precedence.
  - **Wave 7A–7C Complete 19-Case Zero-Mock Wire-to-Glass E2E & Benchmarks (`a76ef0d8`, `ec6bed2f`):** certified `2,754,735` assertions under ASan/UBSan/`APP_RT_CHECKS=ON` across `tests/integration/test_e2e_wire_to_glass_exhaustive.cpp`, `test_e2e_wire_to_glass_workflows.cpp`, and `test_e2e_wire_to_glass_stress_and_failsafe.cpp` (all `APP_HAL_CONTROLS`, live touch calibration, `46` active screens + all runtime popups, `184+` `UiRouter` commands, `22` built-in effects across `3/3/2/2/3` + Ducker A/B RMS, Arranger/`RackMaskPopup`, Live Sampling + `5` waveform-verified `SampleEdit` ops, Step P-Locks + Motion, real CLAP Synth/FX + crash/hang quarantine, Browser/StockZip, `DspBudgetGovernor`, `DevicePool` `439`-slot saturation/recycling, `GlobalVoicePool` `64/48/32` + `96` triggers + `ForkJoin`, `IdleSleep` `0`-block wake, full fail-safe & flood gauntlets, `OfflineRender` WAV + `Bundle` round-trip + `StandbyHandoff`, and `bench_engine` `16×16` `64`-voice `ForkJoin` efficiency benchmarks).
- **v1.0.0 Release Candidate Hardening & Certification (`#183`):** guarded `WaveformEditor::sampleAt` against null channel pointers and out-of-range channel/frame indices, closed Bloque 8 L4 Forensic Mutation Testing (`12/12`, `100% KILLED`, adding producer-side `markMuted=false` PostFader silence assertion for `MixerRack`), bumped version `0.0.1 -> 1.0.0`, updated `docs/HARDWARE-BURNIN-CHECKLIST.md` for all v1.0.0 stage features, and certified the hardware `armel softfp <= GLIBC_2.13` release binary.
- **PR-B7A-R3 — Bloque 7 Round 3 Final 16x16 Swiss-Watch SSOT Closure (`#181`):**
  - **16x16 Concurrent Background-Rack Motion Sequences (`MotionPlayer`, `Engine`):** added `MotionPlayer::processBackgroundRacks(...)` (zero-alloc, per-rack polymeter `ownGridMask` + `rackOriginsPpq`, exact `ModMatrix` override parity across Track/Rack/Send A/Send B FX and Track params, clean focused-rack handoff via `matrix_.touchAll()`, and full release on mute/stop/pattern change/reset) wired into `Engine::stepModulation`.
  - **Restored `sizeof(EngineMsg) <= 32` (`EngineMsg`, `EngineBridge`):** moved `MuteLatchMsg` (34 B) out of the `EngineMsg` variant (`variant_size == 9`) into a wait-free atomic seqlock staging path in `EngineBridge::setArmedMutes()`/`drain()` and restored `static_assert(sizeof(EngineMsg) <= 32)`.
  - **Single-Owner `devices.open` & Model SSOT Normalization (`EffectsDevice`, `FrameSceneManager`, `Project.h`, `Track.h`, `ModelCodec.h`):** removed duplicate `devices.open` command registration from `FrameSceneManager` leaving `EffectsDevice` as sole unconditional owner, and added `model::normalizeMidiPortSettings()` and `model::normalizeLfo()` wired into `ModelCodec`.
- **PR-B7A-R2 — Bloque 7 Round 2 Swiss-Watch 16x16 SSOT Closure (`#180`):**
  - **Muted Rack Bus Ghost Sidechain (`MixerRack`):** muted `BusKind::Rack` buses with active `PreFader` or `PostInsert` ghost subscribers now execute Rack FX / XY FX and publish real ghost sidechain taps while keeping `PostFader` silenced (BOMB #1 preserved).
  - **16x16 Engine & App SSOT:** removed ambiguous `rack == 0` sentinel in `Sequencer` and `PerfStage` (`sizeof(NoteEvent) <= 32` preserved), upgraded `ModelParamSource` to a per-rack `PatternResolver` across all 5 lock methods (`GuiHost` resolves `activePatternFor` per scene), wired live `midi.noteOn` / `midi.noteOff` audition commands to `EngineBridge::postNote`, unified `Performer::padPress`/`padPressForRack` via `postPadNote` with NaN/Inf velocity clamps, routed `EngineSync::syncFxSlot` through `prefetchFxForRack`, and added defensive CBOR decode reconciliation when both `channels` and `rackTrackChannels` are present.
  - **16x16 UI SSOT & Dead Code Purge:** implemented `StripOwner::stripScope()` on `EffectPanel` and `ShellStrip::activeStripScope()` so bottom encoders, `SHIFT+Push` reset, and lock-mode cycling always target the displayed device scope (with `R%02d T%02d.%d` caption), enforced single-owner command SSOT for `deviceMatrixRack` (reset on `scene.focus`/`scene.selectGlobal`, `TrackMenu` isolated to `activeScene`), `previewRack` (removed `TrackGrid::build` render-path mutation), and `mixerLayer`, purged dead `UiState::deviceReturnScreen` and unreachable `ContextBar` Quantize/PatternScope plumbing, added `R%02d T%02d` titles to `THRU SOURCE` and `SELECT CH`, and fixed `FxSelect::shownSlot()` context resolution.
- **PR-B7A — Bloque 7 Round 1 16x16 Full-Platform Parity P0/P1 Hardening (`#179`):**
  - **Background-rack LFO isolation (P0-1):** `LfoStage::processBackgroundRacks`, `ModMatrix::applyFx`, and `SourceBank` now route all LFO targets (pitch, AmpEnv incl. Decay/Sustain, FX, rack mix/sends) to their owning rack `0..15` with zero leaks into `focusedRack()`.
  - **Per-rack FX masks and Ducker Sidechain unification (P0-2):** `EngineCommands`/`FxSlotBank` provide per-rack `duckMask`, `triggerOffset`, `midiMasks_`, and `rackTriggerFlash_`; `Ducker` triggers exclusively from external Sidechain audio when connected (zero double-trigger with legacy `SOURCE`, preserving legacy trigger when SC is OFF) and is now enabled across all `5` scopes (Track Insert, Rack Bus, Send A, Send B, Master) under Stock FX.
  - **16x16 SidechainGraph DAG and PreFader ghost sidechain (P0-3):** fixed `srcEp.rack != dstEp.rack` cross-rack symmetry, expanded intra-rack `trackWaves` to all `16` racks `[0..15]` for zero-latency block-N resolution, and ensured muted-rack PreFader/PostInsert ghost Track taps stay alive across BOMB #1 while PostFader muted taps return silence.
  - **Global FX EngineSync and per-rack MIDI Out (P1-1 / P1-2):** wired `EngineSync::syncGlobalFx()` on global slot mutations/undo-redo (Send A/B/Master) and expanded `MidiStage::lastScene_` to `16` independent racks.
  - **Ducker all-scope SOURCE UI, universal Sidechain visuals, 16x16 R%02d screen context & ShellPopups modal tap fix (P0-4 / P1-3):** registered Ducker `SOURCE` popup across all `24` slot prefixes with `R%02d T%02d` labels, wired `DuckEnvelope` visual to universal Sidechain identity (`SC Rxx>Tyy` / `Rxx` / `SND A|B` / `MST`), keyed `MotionScreen`/`LfoScreen` refreshes by `(rack, track)`, added explicit `R%02d` context to LFO, Mixer SND PRE/POST, XY FX TRACKS, Sequence MUTE/SOLO, MIDI BY TRACK, and FxSelect subtitles, and reset `dragStartX_`/`stripDragged_` on modal strip touch-down in `ShellPopups`.
- **PR-B4A Zero-Jump Faders & Toast Truncation (`#170`):** Eliminated the `ZERO-JUMP ON kDown` fader jump in `MixerScreen` and double-tap volume reset; made `Toast` tap-to-dismiss and sized `rt-toast-long` dynamic width with clean ellipsis truncation, avoiding IEEE-754 spurious truncation.
- **Block 1 — Interop/Fuzz & GUI/Surface Screen Splits (`PR-B1A` / `PR-B1B`, `#161`–`#162`):**
  - **`PR-B1A` (`#162`, `dde77161`):** Normalized `BL-06` `afs.sendMode` across `ModelCodec`/`Commands`/`Importer`, added `3` libFuzzer targets (`fuzz_clap_events`, `fuzz_sp16_prj`, `fuzz_store_bundle`) with aligned ARMv7 event buffers, and added the interop/schema compatibility suite.
  - **`PR-B1B` (`#161`, `f534a2f4`):** Clamped LFO `PULSE12`, hardened `BL-09` `MixerScreen` popup lifetimes and `BL-11` `InputRouter` held-key watchdog, centralized `CommandIds.h` SSOT, and split `HomeScreen`, `MotionScreen`, and `ProjectScreen` into `<= 500` LOC modules.
- **Full-Repo Coverage & Bughunt Remediation (`PR-COV-1`..`PR-COV-5B`, `#155`–`#160`):**
  - **`PR-COV-1` (`#155`):** Fixed P0/P1 bughunt defects in `FlacDecoder`, `Params`, `ModelCodec`, `ValueTreeCodec`, CLAP `Instance`, and `base`/`hal`/`model`/`presets` plus 60 forensic regression tests.
  - **`PR-COV-2` (`#156`):** Fixed P0/P1 RT Engine/FX defects in `XyFx`, `xy_limiter_kernels`, `XyOwn`, `TrackSlot`, and `SidechainGraph` plus 4,569-LOC coverage suites.
  - **`PR-COV-5B` (`#157`):** Hardened 19 Python/Shell tools (`prj-synth`, `deploy-sp16`, `check-glibc`, `ci-audit`, linters), pooled `llvm-cov` diff-coverage gate (`ci-diff-coverage.py`), and added the 282-test `tests/ci/` suite.
  - **`PR-COV-3` (`#158`):** Hardened `SceneManager`, `RingView`, `ControllerPages`, `ProjectScreen`, and `MotionScreen` guards plus 8,059-LOC interactive GUI coverage suites.
  - **`PR-COV-5A` (`#159`):** Fixed 4 P0 / 14 P1 platform/SDK/tools bugs (`Imx6Storage`, `Imx6Tuning`, `TouchCalibrationFile`, `UsbGadget`, `ExampleSynth`/`ExampleScreen`, `FileAudioDevice`/`WavWriter`), added `StorageOps`/`TuningOps` seams, and added 5,140-LOC QA suites.
  - **`PR-COV-4` (`#160`):** Fixed 20 discovered P0/P1 bugs (moving `XyFx` `routeOutput`/buffer install off the UI thread for TSan, `StockIR` heap allocation, `LinuxStorage` label normalization, `Log`/`Cpu` bounds) and added 13,784-LOC full-repo coverage suites.
- **Tooling/Chaos Audit & Ola F Post-Merge Fixes (`#144`, `#150`, `#154`):**
  - **`PR-T4` (`#154`):** Remediated PR-T1..T3 audit P1/P2 findings (routed `tests/chaos` & `tests/fuzz` to TSan/RelSan/armel-qemu, hardened `ForkJoin` `deferredReap` chaos, `fuzz` `sanitizeProject`, and merge-base `clang-format`).
  - **`PR-F6` (`#150`):** Remediated 6 post-merge Ola F audit P1s (`consoleOn`, `looperSpeed`, LFO `SyncTable` SSOT, `Utility` `resume`/`autosave` wiring, and `lint-mvvm.py` rules).
  - **`PR-F0` (`#144`):** Polished SSOT state, atomic CLAP drop counter, shared `Base/Thresholds.h` constants, NaN guards, and lamp step-flash coherence.
- **Block C Runtime, Store, CLAP & MIDI/Sync Hardening (`PR-C1`–`PR-C4`, `#140`–`#143`):**
  - **`PR-C1` (`#140`):** GUI/surface hygiene, Global Rack SSOT, `TransportView` MVVM projection, `Navigator` LRU, `InputRouter` watchdog (`BL-11`), `MixerScreen` `[this]` safety (`BL-09`), and `LfoGraph` tempo (`BL-10`).
  - **`PR-C2` (`#141`):** Store CBOR/CRC/autosave hardening, `UndoStack`/`PresetFiles` fixes, FAT32 `MachinePrefsStore` batching, and `ForkJoin` worker stop TOCTOU SIGSEGV fix.
  - **`PR-C3` (`#142`):** CLAP `Instance`/`PluginTracks`/`PluginScreen`/`RemoteControls` teardown & NaN/Dekker hardening, `XyFx` fade/latch bounds, `MultiReverb` NaN guard, `Log` ring reset, and `Imx6Tuning` `from_chars`.
  - **`PR-C4` (`#143`):** `MidiStage`/`ClockFollower`/`OutScheduler`/`PortManager` & `ProDjLink` latency/bounds hardening, `writerDropped`/`tapDropped`/`parseDropped` telemetry, and `Pattern.trackMutes` SSOT boundary (`P1-07`).
- **PR-R5 & PR-C0a UI/Utility Bugfixes (`#131`, `#139`):**
  - **`PR-R5` (`#139`):** Unified `UtilitySync` `stretchBackend` post accounting and added direct headers in `EffectPanel.h`.
  - **`PR-C0a` (`#131`):** Fixed `Arranger` encoder bindings (`UI-P1-01`), `OutputScreen` HP VU & `dirty()` (`UI-P1-02`), `scene.bpmPrompt` popup, and `UtilitySync` backend wiring (`audio.stretchBackend`, `scene.switchMode`, `scene.bpmPolicy`).
- **Backlog BL-01..BL-08 & Hotfix Series (`#125`–`#129`):**
  - **`PR-BL08` (`#125`):** Unified `SettingsValues` persistence for `browse.*` keys and eliminated the `BrowsePart` split cache (`BL-08`).
  - **`PR-B1` (`#126`):** Fixed external MIDI nudge 1× rate (`BL-07`), wired `Arranger::afterSwitch()` in `Engine` (`BL-01`), and unified `0..75` swing semantics (`BL-05`).
  - **`PR-B2` (`#127`):** Extended `Scanner` `.log` FIFO pruning (`BL-02`), clamped CLAP `Events` NoteOff velocity (`BL-03`), fixed `InstanceProcess` cookie (`BL-W3-01`), and drained `DeviceManager` teardown (`BL-04`).
  - **`PR-H1` (`#128`):** Moved `XyFx` ring install/reclaim to an off-RT supervisor thread (P0), fixed `DeviceManager` active wait, `Shell` SLP dirty gate, single-writer `ControlId::MasterLimiter`, and `Scanner` disk FIFO pruning.
  - **`PR-H2` (`#129`):** Wired `SurfaceHost` `engineEvent` activity, `live.inputLatency` SSOT key, `Arranger`/`ChainPlayer` `ARR-007`, single `massStorage` owner, retired dead `track.exchange`, and documented `SSOT-W1..W3`.
- **Wave D hardware/storage/telemetry stability (`PR #92`–`#94` + QA):**
  - **PR-D1/D2 (`#92`):** Wired `hal::Power::setAudioDrain` / `enterStandbyStandalone` into `Imx6Power` slave-first ALSA teardown (`RED-09`) and standalone Trap C shutdown in `Bootstrap`, preserving frozen `rc=76` `bootmenu 1.3.0` receipt handoff; separated `PanelLink` `n==0` `EAGAIN` idle from torn-frame `shortReads` with `10 ms` backoff; routed `Imx6MidiSystem` DIN realtime ioctl explicitly through `queueDinRealtimeVerified` (`155:0` `fstat` guard vs `156:0` backlight); logged exact refused IRQ IDs in `Imx6Tuning`.
  - **PR-D3 (`#93`):** Added `ERR-12`-safe worker-thread `4 KiB` page pre-touch (`SamplePool::pretouchPages` / `pretouchSampleBuffer` and `StreamRing::pretouch` in `DiskStreamer::openStream`, strictly `MCL_CURRENT`-only, never `MCL_FUTURE`) with atomic `pretouchedPages` / `pretouchedBytes` telemetry; hardened `SamplePool::makeRoom` and `Decoder::decodedBytes` / `framesWanted` against signed overflow and non-finite rates while preserving `1 GiB` / `0`-swap RAM caps.
  - **PR-D4 (`#94`):** Added parent dir-sync after `Resume` guard removal; switched `UnitTouch::setCalibration` from fixed `.new` to unique `.tmp-<pid>-<hexSeq>` with synced replace; hardened `writeTelemetryJson` and `copyTelemetryToStick` with `fdatasync` + `syncDirectory`; added `TelemetrySnapshot::periods` and seeded `prevWindowXruns` at `audio->start` with `periods=<N>` logging in `Bootstrap`.
  - **Wave D QA certification (`#95`, forensic L4 + persistence):** `8/8` (`100%`) L4 mutation score (`M-D-01..08` killed) plus QEMU ARMv7 / TSan timing-flake stabilization in `test_multirack_persistence.cpp`.
- **Wave C voice-pool, CLAP runtime/host & scanner hardening (`PR #87`–`#90` + QA):**
  - **PR-C1 (`#87`):** Tri-state `domain::plugins::PresetResult` (`Applied`, `NoChange`, `EmptyPlugin`) for `setTrackPreset`/`Mark` and explicit `EmptyPlugin` guard in `PluginHost`.
  - **PR-C2 (`#88`):** Click-free `2 ms` `releaseRack` fade-out (hard-cut BLOCKER fix), stretch-lane mask-after-acquire and `MASTER_TEMPO -> OFF` lane release plus `stretchLaneFallbacks()`, `TrackVoice` `Event::Stop` overwrite protection with `droppedEvents()`, and `PreviewVoice` `forcedSteals()`.
  - **PR-C3 (`#89`):** `InstanceProcess` clamped frames in `silent()` (OOB-read fix), `CLAP_PROCESS_ERROR` `restartRequested_` plus `flushInstead()` activation/detach guards, bounded exponential busy-backoff in `PluginTracks`/`PluginFxSlots` (removes permanent `busyTries >= 300` bricked latch), and smooth 1-block `AllOff` bypass fade in `PluginInstrument`.
  - **PR-C4 (`#90`):** `ElfCheck` must-export `clap_entry` plus forbidden-host-interposition policy (replaces brittle `exports.size() != 1`), and i.MX6 `1 GiB` / `0`-swap `Scanner` caps (`maxBinaryBytes=64 MiB`, `maxScannedBinaries=256`, `maxFailureLogs=16` FIFO pruning, `maxCacheBytes=4 MiB`).
  - **Wave C QA certification (`#91`, forensic L4 + chaos):** `10/10` (`100%`) L4 mutation score (`M-C-01..10` killed) plus Wave C chaos storms (`test_c_wave_chaos.cpp`).
- **Wave B1 FX/DSP lifecycle & parity hardening (`PR #79`–`#81`):**
  - **PR-B1-1 (`#79`):** Restored `DevicePool` recycling with real descriptor plumbing, peek-before-pop retire, rate/block-aware `prepare`/`reset`, and pressure telemetry.
  - **PR-B1-2 (`#80`):** Stock FX RT `float32` `libm` hygiene, NaN-safe `Knobs::clamp01`/`convertSync`, and `44.1/48k` `tailHoldoutBlocks` parity.
  - **PR-B1-3 (`#81`):** DSP kernel hardening across `DelayLine`, filters, ramps, `Asrc`, oscillator, and stretchers (NaN/bounds/`44.1–48k` guards).
- **Wave B2 engine/AFS/bridge lifecycle hardening (`PR #82`–`#85`):**
  - **PR-B2-1 (`#82`):** `Engine::setFxPlugin` physical-slot-first validation, sparse `64`-chain guard with `chainAllocFailed` telemetry, and wrap-safe `RetireQueue` grace check.
  - **PR-B2-2 (`#83`):** `AnalogFilterSlot` deferred ping during dip/xfade, `keepAliveMaster` sleep-culling coherence, and `RED-01` signed correlation hardening.
  - **PR-B2-3 (`#84`):** `NoteRouter` Off-priority anti-stuck-note ordering, `AmpEnvelopeLanes` drop telemetry, `SourceBank` `kFading=4` quietest eviction, and `EngineBridge` per-queue drop stats.
  - **PR-B2-4 (`#85`):** `SecondaryBridge` fresh per-period publish plus `DriftController`/`MasterRateConverter` NaN and overrun bounds hardening.
- **Wave B QA certification (`#86`, forensic L4 + chaos):** `12/12` (`100%`) L4 mutation score (`M-B-01..12` killed) plus Wave B chaos storms (`test_b_wave_chaos.cpp`).
- **Hardware Bring-up & Sleep Parity Fixes (`PR-A` / `PR-B` / `PR-P0`, `#70`–`#72`):**
  - **`PR-A` (`#70`):** Fixed `MAIN OUT 1/2` silence on `ak4458` and eliminated startup ALSA XRUNs on `imx6/audio`.
  - **`PR-B` (`#71`):** Unified `focusedRack` ownership, Selector knob refresh/drill-down, and Global/Focused pad parity across GUI, surface, and engine.
  - **`PR-P0` (`#72`):** Fixed single-edge muted-rack sleep transitions, Send-A/Master idle-sleep gating, and `writeMain` anti-spin on `imx6`.
- **Touch Strip `Repeat` ordering, `STOP` handling & CLAP parameter guards (`fix/plugins-touchstrip-and-pitch-lock`):**
  - **`Mode::Repeat`:** `Off -> On` stable ordering within a frame/block across `Ribbon::quantizePadHits()`, `Ribbon::collectHits()`, and `NoteRouter::process()`; `STOP` calls `Ribbon::stopRepeats()` (`stoppedRepeats_`) until a fresh pad or strip press.
  - **`InstanceProcess.cpp`:** `Instance::automate`, `modulate`, and `flushInstead` guard `!std::isfinite(...)` and pass `ParamInfo::cookie` for Touch Strip `StripPlugMod` fallback paths.
- **Pre-PR-D2 Codebase Remediation Series (`PR #63`–`#67` / PR-E1E-1 → PR-E1E-5):**
  - **PR-E1E-1 (`#63`):** Hardware, platform, audio & MIDI guardrails — `Imx6Display` strict allowlist, `AlsaPcmDevice` removed `snd_pcm_link` + slave-first teardown + symmetric `period_size_near`, `Imx6Power`/`PanelLink` Trap C `20 ms` hold + `4 Hz` resend + display restore + audio drain preserving standby handoff (`rc = 76`), dynamic `stallTimeoutNs` with exponential backoff, analog-loop retry cooldown, and MIDI per-port `maxBacklogNs` + detach guards.
  - **PR-E1E-2 (`#64`):** FAT32 atomicity, anti-OOM & crash safety — decoder `kMaxDecodeFrames`/overflow/loop validation, capped streaming inflate (`64 MiB` cap + `64 KiB` chunks), `Packages`/`StockPackage` atomic-writer routing, single-join autosave + `64`-char safe filename, directory `fsync` + atomic swap recovery, and `statfs` magic detection.
  - **PR-E1E-3 (`#65`, `#69`):** Domain, render & live-set safety — render exclusive scene BPM parity + `bitDepth` validation + bounded `fileFor`, performer quiet-scope `SceneImage` invalidation + `1..64` pattern length + strip-LED idle guard, scene swap sidechain/AFS sanitization + accurate `place()` modulo wrap, size-based `UndoStack` accounting, and pending `domain`/`edit` regression assertions (`#69`).
  - **PR-E1E-4 (`#66`):** CLAP plugin host memory & RT hardening — atomic audio-thread exit handshake, output-event size guards + ARMv7 alignment `memcpy`, timer due-ID snapshot + `shared_ptr<Dso>` lifetime, `pushNote` choke/all-off passthrough, out-of-lock `create_plugin`, `MainThreadAudioGuard` for `loadState`/`loadPreset`, off-main-thread rejection + lock-free preset error buffer, untrusted port/param caps, atomic `offline_`, device-mode ELF check, and transport NaN/overflow clamp.
  - **PR-E1E-5 (`#67`):** App, surface & GUI wiring pre-PR-D2 — single rack-meter SSOT across `UiSync`/`EngineFeeds`/`GuiHost`, pre-reserved renderer fallback verts with zero per-frame alloc, standby-gated `Control::Power`, unified `UiState::activeScene()` vs view scene, revision-keyed sync cache, `10 ms` hardware debounce + single-writer key mirror, defensive `0..74` RGB clamp, encoder re-resolve + touch NaN/Inf/clamp + root `BACK` scene-focus command + summary revision cache, and bus SEND cap removal.
- **Clang-Tidy Wave 2 Findings (`PR #55` / PR-E1B-3, `ca520d67`):**
  - **Zero-`NOLINT` Wave 2 Remediation (`60` findings / `16` files):** Resolved all `60` `clang-tidy` findings with zero `NOLINT` suppressions across `16` files in `src/app/`, `src/gui/`, and `src/services/`.
- **Clang-Tidy Wave 1 Findings & `NullAudioDevice` Teardown (`PR #52` / PR-E1B-2, `7c0cd0b4`):**
  - **Zero-`NOLINT` Wave 1 Remediation (`44` findings / `23` files):** Resolved `44` `clang-tidy` findings with zero `NOLINT` suppressions across `Result.h`, `catalogue.def`, `lofi_biquad.h`, `GrainStretcher.cpp`, `LfoLaw.h`, `Model.cpp`, `Scales.h`, `EngineBridge.cpp`, `ClockOut.cpp`, `NoteEvent.h`, `InterpKernels.cpp`, `VoiceStretch.cpp`, `Gles2.h`, `SensorParsers.h`, `JackAudioDevice.cpp`, `PacedAudioDevice.cpp`, `WavWriter.cpp`, `EglSurface.cpp`, `HostImpl.cpp`, `ParamsState.cpp`, `RemoteControls.cpp`, `PluginTracks.cpp`, and `Scanner.cpp`.
  - **`NullAudioDevice` Thread Teardown (`NullAudioDevice.h`):** Added an explicit `NullAudioDevice` destructor to cleanly stop its period thread on teardown.
- **RT Lock-Free Guarantees, TSan/RelSan/ELF Fixes & Sync Hardening (`PR #51` / PR-E1B-1, `7bb8858d`):**
  - **`.rodata` `GainLaw` & `Mixer::outputTrimGain` (`0` `__cxa_guard_acquire`):** Replaced function-local static initialization with compile-time `constexpr` `.rodata` bit-cast tables in `src/dsp/GainLaw.h` and `src/engine/mix/Mixer.cpp`, eliminating `__cxa_guard_acquire` / `__cxa_guard_release` relocations from RT audio and control paths.
  - **`-O2` Sanitizer Compile Blockers:** Resolved GCC `-O2` `-Werror=array-bounds` in `src/engine/Engine.cpp` (`uint16_t` + `std::countr_zero` bitmask loops), `-Werror=null-dereference` under TSan in `sdk/sp16-clap/example/SynthCore.h` (`&voices_[0]` stealing seed), and `-O2` vector-assign diagnostics in `src/gui/screens/utility/SettingsList.cpp`.
  - **Embedded Atlas Legacy Symbol Removal (`EmbeddedAtlas.cpp`):** Renamed `APP_EMBED_ATLAS_0625` legacy assembly symbols in `src/gui/render/EmbeddedAtlas.cpp` to `livesp16_atlas_0625_{begin,end}` (`.hidden`), clearing `[LEGACY-SYMBOL]` ELF audit findings on `imx6` (`unit-armel` / `armel-headless`).
  - **`CaptureRing` C++20 Atomic Seqlock (`CaptureHub.h`):** Migrated `CaptureRing` backing buffers to `std::atomic<std::uint32_t>[]` with `std::bit_cast`, relaxed word stores, `seq_cst` head publication, and `acquire` + `std::atomic_thread_fence(std::memory_order_seq_cst)` reads (`is_always_lock_free`), eliminating C++20 data races during wraparound.
  - **`PortManager`, `MidiWire` & `SpscQueue` Synchronization Hardening:** Added startup `base::os::Event` barriers and clean spawn-failure rollback in `src/midi/PortManager.cpp`, cleared slot/mask (`release` on `outMask_`) and bumped generation prior to thread teardown, added directional `releaseProducer()` / `releaseConsumer()` ownership resets in `src/base/rt/SpscQueue.h` so re-attaching a slot never disturbs peer or audio threads, and enforced `release`/`acquire` ordering on `own_` / `unitOut_` in `src/engine/midi_rt/MidiWire.h`.
  - **`ForkJoin`, `TrackSlot`, `FxSlotBank` & `SourceBank` TSan Race Fixes:** Replaced relaxed loads + trailing fence with direct `memory_order_acquire` loads on `done_` in `src/engine/parallel/ForkJoin.cpp`, scoped `FxSlotBank::setParallelProcessing` / `commitParallelSlotUpdates` cleanly around worker dispatch in `src/engine/mix/TrackSlot.cpp` (`src/engine/fx/FxSlotBank.h`), and converted `SourceBank::multiRack_` to `std::atomic<bool>` (`is_always_lock_free`) in `src/engine/sources/SourceBank.h` and `src/engine/sources/SourceBank.cpp`.
- **Zero-Alloc Frame Budget, Shell Routing & Toolchain Hardening (`PR #49` / PR-D2, `0d32dc06`):**
  - **Zero-alloc UI frame budget (`8/8` screens):** Eliminated per-frame heap allocations across `FxKeys` (`StackKey`), `Effects` (`DeviceSlotPageCache`), `SettingsValues` (transparent lookup), `SettingsList` (`FixedText`), and `TrackMenu` (single pass).
  - **`Shell` & `ContextBar` routing:** Fixed modal z-order and owner-bar rendering in `Shell` and wired `ContextBar::Buses -> kDeviceMatrix`.
  - **Compiler & RT/QA Gates:** Resolved `-Werror=format-truncation=` (`HomeScreen`) and Clang `-Werror` warnings (`ListTable`, `test_surface_host`); verified **`0`** `rt-lint` findings across `313` RT files, **`15/15` (`100%`)** L4 Mutation Score, and **`7/7`** GitHub CI checks green.
- **Multi-Rack Playback, FAT32 Stability & BugHunt Series (`#44`–`#48`):**
  - **`PR-BH-01` (`#44`):** Hardened FX DSP kernels with NaN/UB guards, `4 s` tail holdout, `MultiReverb` early reflections, and `Saturator` `2x` latency reporting.
  - **`PR-BH-02` (`#45`):** Fixed RT metering, stem isolation, 64-chain render path, sidechain routing, and CLAP plugin state restoration.
  - **`PR-BH-03` (`#46`):** Fixed `DeviceView` chain state, `fx.meter` telemetry, AFS routing, CLAP chains, adapters, and rotary encoder UX.
  - **`PR-D0` (`#47`):** Audio engine playback stability & Multi-Rack RT hotfix across `engine`, `domain`, and `app`.
  - **`PR-D1` (`#48`):** FAT32/CLAP runtime stability, async USB project save, Multi-Rack `NoteRouter` fixes, and clean `/dev/fb0` display handoff.
- **Multi-Rack Focus, Sync & Surface Stability (`PR #28`, `#30`, `#38`):**
  - Unified `focusedScene`/`currentScene` tracking across app and GUI, fixed per-scene mixer/bus routing sync and 1-frame
    strip release behavior, and hardened dual Send A/B pre-master routing and concurrent CLAP state isolation.
- **Direct-DMA Playback Startup, Clean Shutdown & Device Isolation (`PR #16`):**
  - Fixed memory-mapped ALSA playback stream startup after prefill, replaced unbounded teardown waits with bounded checks
    to prevent standby/bootmenu exit hangs, fixed pending MIDI SPP handling, hardened `PRO DJ LINK` sync detection, and
    strictly isolated DIN MIDI and display backlight controls.
- **Wave E — MIDI, PRO DJ LINK, OutScheduler & Sequencer Hardening (`PR-E1`–`PR-E4`):**
  - **`PR-E1` (`#111`):** Unblocked MIDI Realtime (`0xF8`/`0xFA..0xFF`) over stalled SysEx drain and hardened `Parser.h` `kSysexChunk = 256` boundary.
  - **`PR-E2` (`#112`):** Hardened `PdjlPackets` size/offset/BPM bounds (passive IPv4-only, `ERR-05`).
  - **`PR-E3` (`#113`):** Fixed `OutScheduler::removePendingOff()` to clear all overlapping `(port, ch, note)` pending offs, included ownerless (`owner == -1`) rack notes in `rackNotesOff()` while protecting global `rack < 0` notes, and enforced half-open `[blockStart_, blockStart_ + kBlockFrames)` + overdue frame-0 clamping.
  - **`PR-E4` (`#114`):** Hardened `Sequencer` `gateFrames()`/`addSat` against non-finite `ppf_` and int64 overflow, bounded `offs_[1024]` heap eviction & `flushMutedRackOffs()`, and guarded `ScenePatternSwitcher::frameAt()` / `ChainPlayer` PPQ boundaries.

- **XY FX Surface & Monitor/SSOT-3 Closure (`PR-CLOSURE-1`–`PR-CLOSURE-2`):**
  - **`PR-CLOSURE-1` (`#109`):** Implemented the full interactive `XyFxScreen` (`480x272` 2D X/Y pad, 22-effect picker, Hold/Latch/Wet/Output/Strip/Bypass + KnobStrip), separated `XyField::StripTouch` from `XyField::Strip` (fixing `pos = 0` disabling strip mode), and wired `xyfx.latch`/`xyfx.bypass` end-to-end into `Engine::xyFx()` and `EngineSync`.
  - **`PR-CLOSURE-2` (`#110`, `9f703290`):** Enabled and persisted `browse.previewMonitor` in the Browse settings popup (`makeBrowseSetting`), wired 3-mode `transport.metronomeMonitor` (`0: Master+Headphones`, `1: Master` via `BlockBuffers::masterAux`, `2: Headphones` via `phonesAux`), removed dead `readSocTempC()` from `Telemetry.h`, and closed the remaining `focusedScene`, `ProjectScreen` `dirty`, and `surface::PadLamp::effectiveMuted` SSOT-3 gaps.
- **Block 2 Transport Adoption & Strip Lifecycle (`PR-SSOT-1`, `PR-SSOT-3`):**
  - **`PR-SSOT-1` (`#105`):** Eliminated the `kSettleBlocks` blind window via immediate seq-aware `Performer::observe()`/`observeQueued()` adoption.
  - **`PR-SSOT-3` (`#107`):** Reset stale performer strip state on project load via `Performer::resetStripState()` without clobbering PR `#99` `xyFxStripActive_` routing.

## [0.0.1] - 2026-12-02

Consolidation release for **SP16:LIVE (`livesp16`) `v0.0.1`** (`AGPL-3.0-only`, pure C++20, zero JUCE): merges
upstream v1/v2 open-source baseline (`0.2.1`–`0.2.3`) plug-in and workflow updates while preserving the classic SP-16 channel strip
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

### Changed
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

[Unreleased]: https://github.com/labestiaroot/livesp16/compare/v1.0.0...HEAD
[1.0.0]: https://github.com/labestiaroot/livesp16/compare/v0.0.1...v1.0.0
[0.0.1]: https://github.com/labestiaroot/livesp16/releases/tag/v0.0.1
[0.2.3]: https://github.com/freesp16/freesp16/releases/tag/v0.2.3
[0.2.2]: https://github.com/freesp16/freesp16/releases/tag/v0.2.2
[0.2.1]: https://github.com/freesp16/freesp16/releases/tag/v0.2.1
[0.2.0]: https://github.com/freesp16/freesp16/releases/tag/v0.2.0
[0.1.0]: https://github.com/freesp16/freesp16/releases/tag/v0.1.0
