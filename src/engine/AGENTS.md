# `src/engine/` — Real-Time Audio & Sequencing Engine Rules (`livesp16`)

## 1. Purpose & Execution Context
`src/engine/` implements the `14`-step `64`-frame (`44.1 kHz`, `1.45 ms` / `700k` Cortex-A9 cycle budget) real-time engine: `Engine::processBlock()`, `GlobalVoicePool(48)`, `SidechainGraph`, `Mixer`, `AnalogFilterSlot`, `FxSlotBank`, `Sequencer`, `ScenePatternSwitcher`, `LiveSampler`, and `ForkJoin`.
- Runs on **Core 1** (`Role::Audio`, `SCHED_FIFO 80`) and **Core 3** (`Role::Dsp`, `ForkJoin::workerLoop()` via `WaitWord` futex).

## 2. Module DAG (`tools/lint/check-deps.py`)
- **Allowed includes:** `base/*`, `dsp/*`, `fx/*`, `model/*`, `params/*`.
- **Forbidden includes:** `edit/`, `audio/`, `midi/`, `sync/`, `plugin/`, `services/`, `domain/`, `surface/`, `gui/`, `app/`, `platform/*`.
- **No Upward Coupling:** `SceneImage` (`engine/scene/`) translates `model` structures off-thread into `std::is_trivially_copyable_v` POD for `EngineBridge::install`.

## 3. Hard Real-Time Lint (`tools/lint/rt-lint.py = 0`)
On all audio-thread paths, **STRICTLY PROHIBITED**:
- `new`, `delete` (except `= delete`), `malloc`/`calloc`/`realloc`/`free`, `std::make_unique`/`make_shared`.
- Container growth (`.push_back`, `.emplace_back`, `.resize`, `.insert`, `.reserve`, `.emplace`), `std::string`/`std::wstring`, `std::function`.
- Blocking locks (`std::mutex`, `lock_guard`, `unique_lock`, `condition_variable`), `printf`/`std::cout`, file I/O (`fopen`, `fstream`), `throw`.
- Message-thread setup routines residing in `src/engine/` (e.g., `prepare()`, `buildSceneImage()`) MUST carry `// rt-ok: <reason>`.
- Object swaps use `EngineBridge` SPSC (`4096`) / MPSC (`256`) and `base::rt::RetireQueue` (`kGraceBlocks >= 2`).

## 4. SMP, DSP & Hardware Safety Gates (`sp16_safety_preflight`)
1. **Preflight Mandatory:** Run `sp16_safety_preflight` before creating/editing any C/C++ code here.
2. **Denormal Flush (`FPSCR.FZ | FPSCR.DN`):** `Role::Audio` and `Role::Dsp` MUST run with `FPSCR.FZ | FPSCR.DN` (`0x63000010`) enabled; never rely on subnormals.
3. **Prophet-6 Analog Filter (`RED-01` & `ERR-11`):** Exclusive single-owner slot per scene (`Master`, `RackBus`, or `Track`). Enforce `sendGain = 0.5f`, `returnGain = 2.1672f`, `invertAnalogReturn = true` (`180°`), `804`-frame primed crossfade, `DAC7811` `[4..3276]` LUT + `50 ms` slew, and `GPIO5_IO05` pin `133 = 0`.
4. **Sidechain DAG & Governor (`ADR-TWL-03`):** Cycles and upstream sidechain edges MUST use the 1-block (`64`-frame) previous-block key buffer — never spin or recurse. Enforce `activeScenesMask`/`activeTracksMask`, greedy LPT `ForkJoin`, `S0` (`C1 <= 2%`, `C3 <= 0.2%`), `S2` (`C1 <= 70%`), and `DspBudgetGovernor (80%)`.
5. **No Magic Counts (`lint-specifics.py`):** Use `base::Limits.h` (`kTracks`, `kRackBuses`, `kGlobalVoices`, `kMaxChainSlots`) and `base::Scope`. Never use `mlockall(MCL_FUTURE)` (`ERR-12`).

## 5. SoD & Clean-Room Hygiene (`INV-FW-03`)
- **SoD (`src/` vs `tests/`):** Agents editing `src/engine/` MUST NOT edit `tests/`.
- Zero literal `dm-crypt` key filenames, zero RFC 1918 LAN IPs, zero host paths, zero `TODO`/`FIXME`, pure LF (`\n`).
- **Verification:** `check-deps.py` (`0`), `rt-lint.py` (`0`), `lint-specifics.py` (`0`).
