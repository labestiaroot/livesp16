# `livesp16` against the `sp16plugins` standard, SPEC 0.2

How the CLAP host in `src/plugin` (with the engine and app code that drives it) measures up to
[SPEC 0.2](https://github.com/hdslave/sp16plugins/blob/main/SPEC.md), section by section, checked against the kit at
`52f165b`. **Yes** means the host does what the section asks of a host. **Partly** means it does part of it, or departs
from a SHOULD on purpose. **No** means it does not. **n/a** means the section asks nothing of a host. Rules that bind
only plug-ins are marked n/a; the host still copes with plug-ins that break them where it can.

Test paths are under `tests/unit/`. The conformance test (`plugin/test_sp16plugins_conformance.cpp`) runs the kit's
conformance plug-in through the scanner, PLUGIN tracks, FX slots, presets, the state store and teardown, and requires
its report to list no violation. It covers every section the plug-in checks: 3, 4, 5, 6, 7, 8.1, 9, 10, 11, 12 and
14.

## Running the conformance test

The kit is built outside this tree. Only the report's header is vendored, in `third_party/sp16plugins`.

```sh
git clone https://github.com/hdslave/sp16plugins.git
cmake -S sp16plugins -B sp16plugins-build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build sp16plugins-build -j16
```

Then point `livesp16` at the plug-in. Use either the CMake cache variable or the environment variable at run time:

```sh
cmake --preset linux-clang -DSP16PLUGINS_CONFORMANCE_CLAP=$PWD/sp16plugins-build/conformance/sp16plugins-conformance.clap
cmake --build build/linux-clang -j16
ctest --test-dir build/linux-clang -R sp16plugins --output-on-failure
```

```sh
SP16PLUGINS_CONFORMANCE_CLAP=/path/to/sp16plugins-conformance.clap ./build/linux-clang/tests/tests_plugin '[sp16plugins]'
```

Without either, the test skips. The `[sp16plugins]` tag also selects the rule tests in
`plugin/test_sp16plugins_rules.cpp`, which need no kit.

## 1. Format and binary

| § | Status | Notes | Tests |
|---|---|---|---|
| 1.1 | yes | Every plug-in of a file's factory is listed; one file may hold several. | `plugin/test_clap_scanner.cpp` (probe) |
| 1.2, 1.3 | n/a | Plug-in rules. On the unit the scanner's ELF check enforces them (1.4). | `plugin/test_clap_scanner.cpp` (elf check) |
| 1.4 | yes | An ELF check runs before loading: the architecture, the float ABI, `clap_entry`, the glibc version, the C++ runtime and the exports. The file is then loaded in a probe child process with a timeout. A crash or a hang blocks the file, and the reason is shown. | `plugin/test_clap_scanner.cpp` |
| 1.5 | yes | Projects store the id, plus the path as a hint (2.4). | `plugin/test_plugin_tracks.cpp` |

## 2. Files and folders

| § | Status | Notes | Tests |
|---|---|---|---|
| 2.1 | yes | `<shared>` is `$BOOTMENU_STICK` when it is set and not empty, else `/root/data`. Plug-ins and presets live under it, not in an app folder. | `platform_shared/test_shared_folder.cpp` |
| 2.2 | partly | `<shared>/Plugins/` comes first, then `$CLAP_PATH`, `~/.clap`, `/usr/lib/clap` and `/usr/local/lib/clap`, scanned five levels deep. The scanner also enters `.clap` folders, to find the binaries a bundle such as Cardinal keeps inside; 2.2 says a host SHOULD NOT. | `plugin/test_clap_scanner.cpp` |
| 2.3 | yes | Folders are searched in that fixed order, and the paths within each folder in byte order. A file reached twice keeps its first place. The first file that offers an id is used; each ignored duplicate is logged with the file used instead. The order holds when the scan comes from the cache. | `plugin/test_clap_scanner.cpp` "search order, byte order ..." |
| 2.4 | yes | The path hint is used when that file still offers the id; otherwise the id decides. | `plugin/test_plugin_tracks.cpp`, conformance test (mount from refs) |
| 2.5 | n/a | Release ZIP layout. `livesp16` does not install ZIPs. | — |
| 2.6 | yes | User presets are in `<shared>/Presets/Plugins/` (8.3). | `plugin/test_presets.cpp` |
| 2.7 | yes | `PluginDocs/` is not a search folder. | — |

## 3. Audio

| § | Status | Notes | Tests |
|---|---|---|---|
| 3.1 | yes | 44100 Hz on the unit. A desktop states its rate in `activate`. | `plugin/test_clap_lifecycle.cpp` |
| 3.2 | yes | `activate(rate, 1, 64)`, and blocks of 1 to 64 frames. | `plugin/test_clap_instance.cpp`, conformance test |
| 3.3 | partly | The main ports are `IS_MAIN`, else port 0. Other inputs get silence, and other outputs are not heard. A plug-in without `clap.audio-ports` gets a stereo output and a stereo input. For an instrument that input is silent, as 3.3 allows. An effect gets its track's audio there (PR #16's fallback, kept so old effects still work), which goes past what 3.3 describes. | `plugin/test_clap_instance.cpp` (port layouts) |
| 3.4 | yes | An instrument's inputs are silent, with `constant_mask` set. A mono output is copied to both sides. | `plugin/test_clap_instance.cpp` "an instrument gets silent inputs ..." |
| 3.5 | yes | One main input and one main output of 1 or 2 channels; other layouts are refused. A mono input gets (L + R) / 2. | `plugin/test_clap_instance.cpp` "effects respect ... port layouts" (0.75 / -0.25 in, 0.0625 out), conformance test (mono fx) |
| 3.6 | yes | On `request_restart`, a latency change or a note-port rescan, the host chokes what the plug-in holds, stops processing, deactivates, reads the ports, note ports and parameters again, and activates again. Latency is read after each `activate`, and up to 8192 frames are compensated in FX slots. | `plugin/test_clap_lifecycle.cpp`, `plugin/test_plugin_effect.cpp`, conformance test (mono fx latency 74) |
| 3.7 | yes | Any number of instances, including state-only and offline instances. | `plugin/test_clap_lifecycle.cpp`, `plugin/test_queued_state.cpp` |

## 4. Notes

| § | Status | Notes | Tests |
|---|---|---|---|
| 4.1 | yes | Notes go to the first input note port that supports the CLAP dialect, as CLAP events, whatever it prefers. Failing that, they go to the first port that supports MIDI, as MIDI 1.0. A plug-in without `clap.note-ports` gets CLAP events on port 0. Notes use channel 0 unless a MIDI input's channel is passed through. Expressions name the same port. | `plugin/test_sp16plugins_rules.cpp` "4.1", `plugin/test_clap_instance.cpp` (dialects), conformance test |
| 4.2 | yes | Events are at their frame, in time order (stable within a frame). | `plugin/test_clap_instance.cpp` |
| 4.3 | yes | Key 60 is the track's pitch 0. Velocity runs 0..1. | `plugin/test_clap_instance.cpp` |
| 4.4 | yes | Note ids are unique among held notes and are repeated on the off and the choke. An event that names no note is sent with id -1, never 0. In MIDI, each note-on gets one note-off. | `plugin/test_sp16plugins_rules.cpp` "4.4 / 4.5" |
| 4.5 | yes | Wildcards have port, channel, key and id all -1, or CC 123 / CC 120 in MIDI. The first STOP releases every note and the second chokes them. A scene change releases the outgoing scene's instrument. Choke groups and held tracks choke by id or by wildcard. | `plugin/test_sp16plugins_rules.cpp` "4.4 / 4.5" and "4.5: the first STOP ...", `engine/test_transport.cpp` |
| 4.6 | yes | BYPASS, retiring an instrument and a detach each choke what the plug-in holds in its last block. | `plugin/test_clap_host_rules.cpp` (BYPASS, detach, fades) |
| 4.7 | yes | Pads send their off when lifted; steps send theirs at the end of their length. Touch Strip `Mode::Repeat` keeps `Off -> On` stable ordering within a frame/block across `Ribbon::quantizePadHits()`, `Ribbon::collectHits()`, and `NoteRouter::process()`, and `STOP` calls `Ribbon::stopRepeats()` (`stoppedRepeats_`) until a fresh pad or strip press. | engine note router and sequencer tests, `engine/test_ribbon_bend.cpp` |
| 4.8 | yes | Pitch bend is sent as a TUNING expression or a MIDI bend of ±2 semitones; pressure is sent too; CCs go only to MIDI ports. Touch Strip `Mode::Pitch` sends `NoteKind::Bend` ±2.0 st clamped with spring-back to `0.0` across `HeldPads`/`SelectedTrack`/`AllTracks` on `focusedRack_`; `USER 1/2` `MidiCc` `0..119` routes only to MIDI-dialect ports and is ignored cleanly by CLAP-only ports. | `plugin/test_clap_instance.cpp`, `engine/test_ribbon_bend.cpp`, `engine/test_strip_mods.cpp`, `plugin/test_strip_mods.cpp` |
| 4.9 | yes | `NOTE_END` frees the host's record of a voice and, once every voice has ended, lets a CONTINUE plug-in sleep (11.4). | `plugin/test_clap_lifecycle.cpp` |

## 5. Transport

| § | Status | Notes | Tests |
|---|---|---|---|
| 5 | yes | `transport` is never NULL. It sets tempo, the beats timeline, the time signature, and `IS_PLAYING` while the sequencer plays. `steady_time` counts frames. | `plugin/test_clap_host_rules.cpp` "the transport declares the time signature", conformance test |

## 6. Parameters and the encoders

| § | Status | Notes | Tests |
|---|---|---|---|
| 6.1 | yes | Edits are sent as `PARAM_VALUE` in the next block, or by `flush`. Automation runs at any frame. `PARAM_MOD` goes only to modulatable parameters. Touch Strip `USER 1/2` (`ClapTrack` & `ClapFx` via `StripPlugModSpsc` / `StripPlugModBus`) emits `CLAP_EVENT_PARAM_MOD` (`0.0` release) for `CLAP_PARAM_IS_MODULATABLE` params with automatic fallback to `CLAP_EVENT_PARAM_VALUE` (restoring `baseVal` on release, respecting `stepped` rounding); `Instance::automate`/`modulate` pass `ParamInfo::cookie` and guard `!std::isfinite`. | `plugin/test_clap_instance.cpp`, `plugin/test_strip_mods.cpp`, `engine/test_strip_mods.cpp` |
| 6.2 | yes | Encoders 1 to 6 follow the remote-controls pages; `suggest_page` and `changed` are honoured. The fallback offers automatable parameters that are not hidden and not read-only, six per page. | `plugin/test_remote_screen.cpp`, conformance test |
| 6.3 | yes | Under screen version 1, `knobs()` sets the encoders' parameters and the tab name. | `plugin/test_screen_v1.cpp`, conformance test (params-only knob bank) |
| 6.4 | yes | Encoder turns are wrapped in gestures. A gesture still open across a plug-in restart is begun again in the new activation, so its end is matched. | `plugin/test_sp16plugins_rules.cpp` "6.4", conformance test (mono fx Delay) |
| 6.5 | n/a | Step sizes are the host's choice. | — |
| 6.6 | yes | Current values are saved in projects, `params-v1:` and presets. | `plugin/test_params_state.cpp` |
| 6.7 | yes | The plug-in's own `PARAM_VALUE` events update the shown value and mark the state unsaved. `request_flush` is answered by the next block while the plug-in is active, and by a main-thread `flush` in `idle()` while it is not. | `plugin/test_clap_instance.cpp`, `plugin/test_clap_host_rules.cpp` "an active plug-in's flush ...", conformance test |

## 7. State

| § | Status | Notes | Tests |
|---|---|---|---|
| 7.1 | yes | `clap.state` bytes are stored as they are. | `plugin/test_clap_instance.cpp` |
| 7.2 | yes | Plug-ins with `clap.params` but no `clap.state` are saved as `params-v1:`. Each value keeps PR #16's spelling (so v1 files stay the same bytes) where that spelling has at most 17 significant digits and reads back as the same double; otherwise it is written with `%.17g`. Non-finite values are left out, and no writable parameter gives `[]`. The reader takes any JSON whitespace and number. It skips fractional, out-of-range, unknown and read-only ids, clamps values (an infinity included), applies pairs in order and refuses a malformed array in full. A valid array with nothing to apply changes nothing. | `plugin/test_params_state.cpp` |
| 7.3 | yes | A save taken while edits are still queued either waits for them or saves through a temporary instance with them applied; otherwise the state stays marked unsaved. | `plugin/test_queued_state.cpp` |
| 7.4 | yes | A state is restored before `activate`. | `plugin/test_plugin_tracks.cpp`, conformance test (remount) |

## 8. Presets

| § | Status | Notes | Tests |
|---|---|---|---|
| 8.1 | yes | Bundled presets come from the preset-discovery factory (or its `_COMPAT` id), with PLUGIN and FILE locations, and load through `preset-load`. Presets that name the plug-in are listed, plus those that name none when the file holds a single plug-in. | `plugin/test_presets.cpp` "a FILE location ...", conformance test (every bundled preset loads) |
| 8.2 | yes | An INIT entry sets every parameter to its default. | `app/test_plugin_presets.cpp` |
| 8.3 | yes | Folder, file names, members, base64, name rules, ASCII case, atomic write and refusals all follow 8.3. The writer adds CRLF whitespace and takes an advisory folder lock, which 8.3 allows. A `params-v1:` preset whose ids are all unknown now loads and changes nothing (7.2). | `plugin/test_presets.cpp` |
| 8.4 | yes | Base64 bytes go to `state.load`; `params-v1:` text is applied as edits when the plug-in has `clap.params`. | `plugin/test_presets.cpp`, `plugin/test_params_state.cpp` |

## 9. The plug-in's screen

| § | Status | Notes | Tests |
|---|---|---|---|
| 9.1 | yes | Version 2: the size is clamped to 32..780 x 32..285, `force_full` is set after `on_open`, dirty rectangles are honoured, renders happen on request, and touch and the selector are passed on. | `plugin/test_remote_screen.cpp`, `app/test_plugin_page.cpp`, conformance test |
| 9.2 | yes | Version 1: a 780 x 285 canvas, rendered at the frame rate while open, with touch, the selector and `knobs()`. | `plugin/test_screen_v1.cpp`, conformance test |
| 9.3 | yes | Both versions are supported; version 2 wins when a plug-in offers both. | `plugin/test_screen_v1.cpp` |
| 9.4 | yes | Pixels are `0xAARRGGBB`; every call is on the main thread. | `plugin/test_remote_screen.cpp` |
| 9.5 | yes | The PLUGIN page shows the canvas 1:1. The FX EDITOR scales it with its aspect ratio kept and maps touches through the drawn rectangle. | not unit-tested |
| 9.6 | yes | Without the extension, the host shows its own parameter page. | `app/test_plugin_page.cpp` |
| 9.7 | yes | Nothing is sent after `on_close`; `on_close` comes before an open page's instance is destroyed. | conformance test (close and reopen, teardown) |

## 10. Threads and lifecycle

| § | Status | Notes | Tests |
|---|---|---|---|
| 10.1 | yes | `clap_entry.init` runs once per library, reference-counted per entry, whatever path spelling reaches it. | `plugin/test_clap_host_rules.cpp` "one clap_entry init per library" |
| 10.2 | yes | Each call runs on its CLAP thread. `stop_processing` comes before sleep, BYPASS, retiring and deactivation. | `plugin/test_clap_instance.cpp`, `plugin/test_clap_host_rules.cpp` |
| 10.3 | yes | `flush` runs on the audio thread while the plug-in is active, and on the main thread only while it is not (including a requested flush, 6.7). | `plugin/test_clap_host_rules.cpp` |
| 10.4 | yes | A failed `start_processing` gets no `process` until the plug-in is activated again. Its edits arrive by `flush`, and the failure is logged once. | `plugin/test_clap_host_rules.cpp` "a plug-in that cannot start processing ..." |
| 10.5 | yes | On `CLAP_PROCESS_ERROR` the block's output is discarded and processing stops until the next wake. | not unit-tested |
| 10.6, 10.7 | n/a | Plug-in rules. The host calls state, preset and screen functions on the main thread. | — |

## 11. Sleep

| § | Status | Notes | Tests |
|---|---|---|---|
| 11.1 | yes | SLEEP: stopped until the next wake, once no note is held. | `plugin/test_clap_lifecycle.cpp` |
| 11.2 | yes | CONTINUE_IF_NOT_QUIET: stopped after a quiet block with no note held and, for an effect, silent input. | `plugin/test_clap_lifecycle.cpp` |
| 11.3 | yes | TAIL: stopped after `clap.tail` frames of quiet, re-read after `changed`. A tail of `INT32_MAX` or more never ends. | `plugin/test_clap_lifecycle.cpp`, `plugin/test_sp16plugins_rules.cpp` "11.3" |
| 11.4 | yes | CONTINUE: stopped after 3450 quiet blocks with no note held and silent input, or earlier once every started voice has sent `NOTE_END` (4.9). | `plugin/test_clap_lifecycle.cpp` |
| 11.5 | yes | A plug-in wakes for a note, an edit, a state or preset load, `request_process`, the transport starting, and (effects) input that is not silent. The note or edit that woke it is in that block. | `plugin/test_sp16plugins_rules.cpp` "11.5", `plugin/test_clap_lifecycle.cpp` |
| 11.6 | n/a | A plug-in rule. | — |

## 12. BYPASS

| § | Status | Notes | Tests |
|---|---|---|---|
| 12.1 | yes | A bypassed instrument is not heard and gets no notes. Its first bypassed block chokes what it holds. Its edits still reach it. | `plugin/test_clap_host_rules.cpp` "BYPASS ends the notes ...", conformance test |
| 12.2 | yes | A bypassed effect is crossfaded over one block. | `plugin/test_plugin_effect.cpp`, conformance test |

## 13. Versions of this standard

| § | Status | Notes | Tests |
|---|---|---|---|
| 13.1, 13.2, 13.4 | n/a | About the standard itself. | — |
| 13.3 | yes | Unknown extensions are ignored, and every optional plug-in extension is checked before use. | conformance test |

## 14. Host extensions and the host's identity

| § | Status | Notes | Tests |
|---|---|---|---|
| 14.1 | yes | The host offers `clap.log`, `clap.params` (`rescan` and `clear` re-read the parameters), `thread-check`, `state`, `latency`, `tail`, `audio-ports`, `note-ports`, `timer-support`, `preset-load`, `remote-controls` and `org.sixteen.screen-host/2`. | `plugin/test_clap_instance.cpp`, conformance test |
| 14.2–14.4 | n/a | Plug-in rules. | — |

## Known departures

- 2.2: the scanner goes inside `.clap` folders (a SHOULD NOT), because bundles such as Cardinal keep their binaries
  there.
- 3.3: an effect without `clap.audio-ports` gets its track's audio on the fallback stereo input, not silence, so older
  effects keep working (as in PR #16).
- 4.9 / 11.4: a CONTINUE plug-in also sleeps once every voice it started has sent `NOTE_END` and the output is quiet,
  before the 3450-block limit. 4.9 lets a host use `NOTE_END` to know that nothing sounds.

## The test fixtures under sp16plugins-check

`sp16plugins-check` (kit `52f165b`) was run on the plug-ins the test suite builds
(`build/linux-clang/tests/clap-fixtures/`). These are test doubles, several of them broken on purpose, so failures
here are expected and are not host bugs:

| File | Result | What fails |
|---|---|---|
| `sp16_example_synth.clap` (the SDK example) | pass (32 passed, 1 warning) | — |
| `clap_delay_fixture.clap` | pass (16 passed) | — |
| `clap_effect_fixture.clap` | 11 failed | Its gain effects return `CLAP_PROCESS_ERROR` for an input flagged constant, which is the checker's silent block (11). `test.unsupported` is the 6-channel effect the host must refuse (3.5). Its instrument applies notes per block, not per frame, and keeps one voice per key (3.2, 4.4). |
| `clap_behaviour_fixture.clap` | 7 failed | A single voice per instance (4.4). It ignores CC 120 / CC 123 in MIDI (4.5). `test.synth.nonotes` has no note port on purpose (4.1). |
| `clap_screen1_fixture.clap` | 12 failed | `knobs()` names missing parameters on purpose (6.3). Its version 2 screen paints only what it changed (9.1). |
| `clap_crash_fixture.clap`, `clap_hang_fixture.clap` | 1 failed each | They crash or hang while loading, on purpose; the scanner must block them (1.4). |
