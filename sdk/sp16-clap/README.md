# freesp16 CLAP SDK

Plug-ins for PLUGIN tracks are ordinary [CLAP](https://github.com/free-audio/clap) 1.2 plug-ins. This folder has
what a plug-in needs beyond the CLAP headers (`third_party/clap/include`):

| File | What |
|---|---|
| `include/sixteen/screen.h` | `org.sixteen.screen/2`: the plug-in's own picture on the track's body screen |
| `CMakeLists.txt` | `sp16_clap_plugin(<target> <sources>)`: a `.clap` module with the flags below, and the example |
| `clap-entry.map` | version script: `clap_entry` is the only exported symbol |
| `toolchain-sp16.cmake` | the unit's cross toolchain (ARMv7-A, armel softfp + NEON, glibc 2.13, static C++ runtime) |
| `check-plugin.sh` | the scanner's checks before it probes a binary; `--unit` adds the SP-16 ABI checks |
| `example/` | a small polyphonic synth using every extension the host reads |

Build the example on a desktop and for the unit:

```sh
cmake -S sdk/sp16-clap -B build-sdk && cmake --build build-sdk
cmake -S sdk/sp16-clap -B build-sdk-unit -DCMAKE_TOOLCHAIN_FILE=sdk/sp16-clap/toolchain-sp16.cmake
cmake --build build-sdk-unit && sdk/sp16-clap/check-plugin.sh build-sdk-unit/sp16_example_synth.clap --unit
```

What the host does with a plug-in:

- **Scanning.** Each binary is opened in a separate probe process (a crash or hang there blocklists the file with
  the reason, it never takes the app down). Its descriptors are cached by path, size and modification time.
  `freesp16 --clap-scan [folder...]` prints what the scanner finds, blocklist reasons included.
- **Threads.** `init`, `activate`, the params/state/preset calls and every `org.sixteen.screen` call are on the
  main thread; `start_processing`, `process` and `stop_processing` on the audio thread. The host checks this and logs
  violations both ways (`thread-check` is available).
- **Processing.** Blocks of 64 frames. Notes arrive sample-accurately in the dialect the note port prefers (CLAP, or
  MIDI 1.0: note on/off, pitch bend ±2 semitones, channel pressure, CC). The host calls `stop_processing` when the
  process status allows it (`SLEEP`, `CONTINUE_IF_NOT_QUIET` when quiet, `TAIL` after the `tail` extension's frames,
  `CONTINUE` after every voice's `NOTE_END` or 5 s of silence) and starts again on the next note or edit.
- **Restart.** `request_restart`, a latency change or a note-port change fades the output out over one block,
  stops processing on the audio thread, deactivates and re-activates on the main thread, and fades back in.
- **Encoders.** The six encoders follow `remote-controls`: slots 1–6 of the current page, 7–8 with SHIFT. Without
  the extension the host pages through the automatable, visible, writable parameters six at a time.
- **Presets.** `preset-discovery` locations of kind PLUGIN and FILE (walked for the declared file types) are
  indexed and loaded with `preset-load`; only presets naming the plug-in (or none) are kept. User presets are the
  plug-in's `state` saved by the host.
- **Scenes.** Only the current and the queued scene's plug-ins are instances; leaving the window saves the state,
  lets the voices ring out (an all-notes-off is a wildcard NOTE_OFF / CC 123, not a choke), then destroys it.
- **Screen.** No `clap.gui`. If the plug-in has `org.sixteen.screen/2` the host gives it a canvas (780 x 285 unless
  it prefers less), calls `render` when the plug-in calls `request_redraw` or an input was consumed, and uploads only
  the dirty rectangles. Otherwise the host draws its own parameter page.
- **ABI on the unit.** 32-bit ARM, soft-float calling convention, nothing newer than glibc 2.13, libstdc++ and
  libgcc linked statically, only `clap_entry` exported. `check-plugin.sh --unit` checks all of it.
