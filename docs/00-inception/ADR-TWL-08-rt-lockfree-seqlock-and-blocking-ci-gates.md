---
id: ADR-TWL-08
title: "ADR-TWL-08: SP16:LIVE PR-E1B RT Lock-Free Guarantees, Atomic Seqlock CaptureRing, PortManager Thread Publication, RelSan/TSan/ELF Remediation & 3-Sub-PR Blocking CI/Release Gate Promotion"
type: architecture-decision
status: accepted
date: 2026-12-09
target_profile: livesp16-twl-e1b / linux-host + imx6q-armel-softfp
tags:
  - adr
  - adr-twl-08
  - pr-e1b
  - rt-audit
  - lockfree
  - seqlock
  - tsan
  - relsan
  - clang-tidy
  - blocking-ci
---

# ADR-TWL-08: RT Lock-Free Contracts, Atomic Seqlock `CaptureRing`, `PortManager` Synchronization & Blocking CI/Release Gate Promotion (`PR-E1B`)

> **Decision ID:** `ADR-TWL-08`  
> **Product / Branch:** `SP16:LIVE` (`projects/livesp16/`, `org.livesp16.app`, `AGPL-3.0-only`, Pure C++20, **`0% JUCE`**) · `two-layer` (`PR-E1B-1`, `PR-E1B-2`, `PR-E1B-3`)  
> **Status:** `Accepted (Binding — Wave 0 Inception & Spec-First)`  
> **Date:** `2026-12-09`  
> **Author:** `chief-architect` (Tier S)  
> **Companions:** [`ADR-TWL-07-hybrid-ci-and-diagnostic-baseline.md`](./ADR-TWL-07-hybrid-ci-and-diagnostic-baseline.md) · [`SPEC-TO-TEST-MATRIX-PR-E1B.md`](./SPEC-TO-TEST-MATRIX-PR-E1B.md) · [`ADR-TWL-03-sidechain-dag-and-forkjoin-engine.md`](./ADR-TWL-03-sidechain-dag-and-forkjoin-engine.md) · [`ADR-TWL-05-multi-rack-concurrent-engine.md`](./ADR-TWL-05-multi-rack-concurrent-engine.md)  
> **Clean-Room & Safety Policy:** `INV-FW-03` (zero `dm-crypt` key names/bytes, zero RFC 1918 LAN IPs, zero host absolute paths) · `sp16_safety_preflight` mandatory prior to Wave 1 C++ edits · WSL2 ext4 out-of-tree builds (`$HOME/builds/livesp16/*`, `ulimit -c 0`)

---

## 1. Context & Empirical Baseline Findings (`PR-E1A` -> `PR-E1B`)

`ADR-TWL-07` (`PR-E1A`) deployed TSan (`headless-tsan`), optimized sanitizers + RT allocator checks (`headless-relsan`), 2-tier `.clang-tidy`, and ELF `--rt-audit` (`scripts/ci-audit.sh`) in diagnostic baseline mode with zero edits to `src/**`. Running the `PR-E1A` suite locally in WSL2 (`$HOME/builds/livesp16/*`) surfaced **six concrete production/SDK/workflow gaps** that block promoting the diagnostic gates to hard failing gates in `.github/workflows/ci.yml` and `.github/workflows/release.yml`:

1. **`--rt-audit` (`linux-release` / `linux-clang`) Failure (`EXIT=1`):**
   `[RT-OBJ:engine::] <build>/src/engine/CMakeFiles/app_engine.dir/bridge/EngineBridge.cpp.o :: engine::bridge::EngineBridge::applyControl(engine::Engine&, engine::bridge::ControlMsg const&) -> forbidden reloc '__cxa_guard_acquire-0x4' (matched '__cxa_guard_acquire')`.
   Disassembly (`objdump -drC`) and source tracing prove the culprit is `guard variable for dsp::GainLaw::gain(int)::table`, pulled into `EngineBridge::applyControl` via `TransportStage::setMetronomeVolume(int)`.
2. **`headless-relsan` Build Failure (`-O2 -DNDEBUG -fsanitize=address,undefined -DAPP_RT_CHECKS=1`):**
   `src/engine/Engine.cpp:1168:56` fails compilation with `-Werror=array-bounds` (`array subscript 16 is above array bounds of 'std::__array_traits<short unsigned int, 16>::_Type'`) because `for (std::uint32_t rm = candidateRacks; rm != 0; rm &= rm - 1)` widens a 16-bit mask to 32 bits across `__builtin_ctz(rm)`.
3. **`headless-tsan` Build Failure (`tests_plugin` under `-O2 -fsanitize=thread -Wnull-dereference -Werror`):**
   `sdk/sp16-clap/example/SynthCore.h:73..82` fails compilation with `-Werror=null-dereference` on `*pick = Voice {};` and `pick->*` because `Voice* pick = nullptr;` permits a statically-reachable null path in GCC's `-O2 -fsanitize=thread` CFG despite `kVoices = 8`.
4. **`--rt-audit` (`unit-armel`, Slim-LTO) Failure (`EXIT=1`):**
   Two `[LEGACY-SYMBOL]` findings in `<build>/src/app/livesp16`: `003a4000 R freesp16_atlas_0625_begin` and `004b5e58 R freesp16_atlas_0625_end` emitted by `src/gui/render/EmbeddedAtlas.cpp` under `APP_PLATFORM=imx6`.
5. **Lock-Free & Concurrency Correctness Gaps under C++20 / TSan (`CaptureHub.h` & `PortManager.cpp`):**
   - `base::capture::CaptureRing` (`src/base/rt/CaptureHub.h`) uses non-atomic `std::unique_ptr<float[]>` backing buffers accessed concurrently via `std::memcpy` in `copyIn()` and `copyOut()` — undefined behavior under C++20 `[intro.races]` during seqlock wraparound overlap.
   - `midi::PortManager` (`src/midi/PortManager.cpp`) spawns `writerThread` and `reader` before slot/mask publication and rollback checks, calls cross-slot `SpscQueue::releaseOwnership()` while peer slots/audio threads are active, releases `Slot` before clearing `MidiHub::outMask_` in `detach()`, uses `memory_order_relaxed` on `MidiHub::outMask_`, and reads `own_`/`unitOut_` before `mergeFrom_.load(acquire)` in `forward()`.
6. **`clang-tidy` Rollout & CI Compute Budgeting:**
   Promoting 2-tier `clang-tidy` across `469` C++ `.cpp` files (`19` modules) requires a controlled 2-wave remediation (`PR-E1B-2` Core/Platform/Plugin + `PR-E1B-3` Services/Domain/Surface/GUI/App) and delta-aware `--changed-only` / `--exclude-from` execution in `scripts/ci-audit.sh` so routine PRs do not execute `~900` redundant `clang-tidy` passes.

`ADR-TWL-08` binds the exact C++20 contracts, memory orders, compiler-bound fixes, and 3-Sub-PR promotion roadmap (`PR-E1B-1` -> `PR-E1B-2` -> `PR-E1B-3`) while strictly preserving **`ADR-TWL-03` §5.1** SMP core partitioning.

---

## 2. Sealed Architectural Decisions (`D1`–`D6`)

### D1 — Eliminate `__cxa_guard_acquire` in `EngineBridge::applyControl` (`dsp::GainLaw` Compile-Time Table)

#### 1.1 Forensic Root Cause (`objdump -drC` + Source Inlining Chain)
Inspection of `$HOME/builds/livesp16/linux-release/src/engine/CMakeFiles/app_engine.dir/bridge/EngineBridge.cpp.o` via `objdump -drC` confirms:

```text
0000000000000000 <engine::bridge::EngineBridge::applyControl(engine::Engine&, engine::bridge::ControlMsg const&)>:
  5d: 4c 8d 2d 00 00 00 00    lea    0x0(%rip),%r13
      60: R_X86_64_PC32       dsp::GainLaw::gain(int)::table-0x4
  76: 0f b6 05 00 00 00 00    movzbl 0x0(%rip),%eax
      79: R_X86_64_PC32       guard variable for dsp::GainLaw::gain(int)::table-0x4
 ...
  be5: R_X86_64_PC32          guard variable for dsp::GainLaw::gain(int)::table-0x4
  bec: R_X86_64_PC32          dsp::GainLaw::gain(int)::table-0x4
  bf4: R_X86_64_PLT32         __cxa_guard_acquire-0x4
  c8c: R_X86_64_PLT32         __cxa_guard_release-0x4
```

Exact C++ call chain reaching `applyControl`:
1. `src/engine/bridge/EngineBridge.cpp:687`: `case ControlId::MetronomeVolume: e.transport().setMetronomeVolume(v); break;`
2. `src/engine/transport/TransportStage.h:42-46`: `setMetronomeVolume(int volume)` sets `clickGain_ = dsp::GainLaw::gain(volume_) * mix::Metronome::kPeak;`.
3. `src/dsp/GainLaw.h:62-72`: `dsp::GainLaw::gain(int)` initializes a function-local `static const std::array<float, kMaxIndex + 1> table` via an immediately invoked lambda calling `gainExact(i)` (`GainLaw.h:37-52`).
4. Because `gainExact(i)` invokes non-`constexpr` `<cmath>` transcendental functions (`std::pow(10.0, db / 20.0)` and `std::exp2(std::log(x) / std::log(1.27))`), neither GCC nor Clang constant-initializes `table` under `-std=c++20 -ffp-contract=off`. Consequently, every inline expansion of `GainLaw::gain(int)` emits Itanium C++ ABI thread-safe initialization guards (`__cxa_guard_acquire` / `__cxa_guard_release`), which are forbidden on real-time audio paths (`--rt-audit`) because contended first-call initialization invokes a `libstdc++` mutex/futex.
5. **Cross-TU Blast Radius:** Scanning all `442` objects in `linux-release/src/` confirms `guard variable for dsp::GainLaw::gain(int)::table` is identically emitted in `Engine.cpp.o`, `EngineBridge.cpp.o`, `HeadphoneRouter.cpp.o`, `InputMonitor.cpp.o`, `Mixer.cpp.o`, `GainTest.cpp.o`, `UiSync.cpp.o`, and `unit-armel/src/app/livesp16`.

#### 1.2 Binding Remediation Contract (`src/dsp/GainLaw.h`)
1. **Replace Lazy Function-Local `static` with `.rodata` `constexpr` Bit Table:**
   - Remove the function-local `static const std::array<float, kMaxIndex + 1> table` from `dsp::GainLaw::gain(int)` (`src/dsp/GainLaw.h:62-72`).
   - Define `inline static constexpr std::array<std::uint32_t, kMaxIndex + 1> kGainBits` (or `std::array<float, kMaxIndex + 1>` populated via `std::bit_cast<float>(kGainBits[...])`), adding `#include <bit>` and `#include <cstdint>`.
   - Why explicit IEEE-754 `uint32_t` bit constants instead of `constexpr` math formulas:
     - ISO C++20 does not mandate `constexpr` for `std::pow`, `std::log`, or `std::exp2` (Clang rejects them in constant expressions).
     - `tests/golden/harness/GoldenCase.cpp:117-136` enforces **exact bit equality** (`std::bit_cast<std::uint32_t>(dsp::GainLaw::gain(i)) == c.gainLawBits[i]`) across `i in [0, 127]`, and `tests/unit/dsp/test_gain_law.cpp:18-24` verifies `GainLaw::gain(i) == Catch::Approx(GainLaw::gainExact(i)).epsilon(1e-6)` on both host and `armel` QEMU.
     - Matches the established codebase idiom (`src/fx/effects/Chorus.cpp:23`, `Distortion.cpp:24`, `Flanger.cpp:23`, `Phaser.cpp:24`).
   - `gain(int index)` becomes a pure, branch-light lookup (`return std::bit_cast<float>(kGainBits[static_cast<std::size_t>(clampIndex(index))]);` or indexing a `constexpr` `std::array<float, 128>` initialized via `std::bit_cast`), with `static_assert` invariants checking exact IEEE-754 anchor bits (`kGainBits[0] == 0x00000000u`, `kGainBits[50] == 0x3e800000u`, `kGainBits[100] == 0x3f800000u`, `kGainBits[127] == 0x40000000u`) and `kGainBits.size() == kMaxIndex + 1`.
2. **Companion `Mixer.cpp` & RT Guard Hygiene Verification:**
   - `src/engine/mix/Mixer.cpp:226` (`outputTrimGain(int)`) also uses a 1024-entry function-local `static const std::array<float, 1024> table` computed via `std::pow(10.0, ...)`, emitting `__cxa_guard_acquire` inside `Mixer::prepare`, `Mixer::retarget`, and `Mixer::setGlobal`. Wave 1 of `PR-E1B-1` MUST also convert `outputTrimGain(int)` to a `constexpr` `std::bit_cast<float>` `.rodata` bit-table (verified bit-exact against the `std::pow` formula for all `1024` indices) and remove obsolete warmup comments (`(void) dsp::GainLaw::gain(0);` / `(void) outputTrimGain(0);`), ensuring **zero** `__cxa_guard_acquire` relocations exist anywhere in `EngineBridge.cpp.o`, `Engine.cpp.o`, `Mixer.cpp.o`, `HeadphoneRouter.cpp.o`, `InputMonitor.cpp.o`, and `GainTest.cpp.o`.

---

### D2 — `CaptureHub.h` C++20 Lock-Free, TSan-Clean, Zero-RT-Alloc Atomic Seqlock

#### 2.1 Root Cause
In `src/base/rt/CaptureHub.h:118-134`, `CaptureRing::l_` and `CaptureRing::r_` are `std::unique_ptr<float[]>`. `write()` (`CaptureHub.h:71-84`) calls `copyIn()` (`std::memcpy` into `l_.get()`, `r_.get()`), while concurrent reader threads call `read()` (`CaptureHub.h:97-115`) which executes `copyOut()` (`std::memcpy` out of `l_.get()`, `r_.get()`) before checking `from >= head() + kMaxWrite - capacity_`. Even though torn reads are logically discarded post-copy, concurrent non-atomic write + non-atomic read on the same physical ring offset during wraparound is **undefined behavior in C++20 (`[intro.races]`)**, triggers ThreadSanitizer data-race diagnostics, and lacks compiler/hardware guarantees against tearing or load reordering across seqlock re-validation on weakly-ordered `ARMv7`.

#### 2.2 Binding Atomic Seqlock Contract (`src/base/rt/CaptureHub.h`)
The public API and return semantics of `CaptureRing`, `CaptureStatus`, `CaptureHub`, and `releaseCaptureHub` MUST remain 100% unchanged:
- `static constexpr int kMaxWrite = 4096;`
- `bool allocate(std::int64_t frames)`
- `void write(const float* l, const float* r, int frames) noexcept`
- `std::int64_t head() const noexcept`
- `std::int64_t capacity() const noexcept`
- `std::int64_t oldest() const noexcept`
- `bool read(std::int64_t from, int frames, float* l, float* r) const noexcept`

Concrete implementation rules:
1. **Headers & Lock-Free Static Guarantees:**
   - Include `<bit>` (`std::bit_cast`), `<atomic>`, `<cstdint>`, `<algorithm>`, `<memory>`, `<new>`. Remove `<cstring>` once `std::memset`/`std::memcpy` are eliminated.
   - Assert lock-freedom and exact representation at compile time:
     - `static_assert(sizeof(float) == sizeof(std::uint32_t));`
     - `static_assert(std::atomic<std::uint32_t>::is_always_lock_free, "CaptureRing samples must be lock-free");`
     - Preserve existing `CaptureStatus` `static_assert` (`std::atomic<std::int64_t>`, `float`, `std::uint8_t` always lock-free -> zero `libatomic` on Cortex-A9). Note `<bit>` and `std::bit_cast` are already compiled cleanly across `unit-armel` (e.g., `Engine.cpp`, `Mixer.cpp`, `Cbor.cpp`, `Chorus.cpp`).
2. **Backing Buffer Storage & `allocate()` Initialization:**
   - Change `l_, r_` (`CaptureHub.h:131`) to `std::unique_ptr<std::atomic<std::uint32_t>[]> l_, r_;`.
   - In `allocate(std::int64_t frames)` (message thread only):
     - Allocate with `new (std::nothrow) std::atomic<std::uint32_t>[static_cast<std::size_t>(frames)] {}` and preserve exact **`// rt-ok: message thread`** comments on both lines so `tools/lint/rt-lint.py` passes `0` findings.
     - Initialize all slots via explicit `.store(0u, std::memory_order_relaxed)` loop (NEVER call `std::memset` on `std::atomic`, which triggers `-Werror=class-memaccess`).
     - Zero RT heap allocations occur after `allocate()`.
3. **Bit-Exact Atomic Sample Transfer (`copyIn` / `copyOut`) & Memory Ordering:**
   - **`copyIn(std::atomic<std::uint32_t>* dst, const float* src, std::size_t pos, std::size_t first, std::size_t n)`:**
     - Stores each sample with `dst[pos + i].store(std::bit_cast<std::uint32_t>(src[i]), std::memory_order_relaxed)` for `[0, first)` and wraps `[first, n)` at `dst[0 + (i - first)]`. Preserves `-0.0f`, subnormals, and all IEEE-754 bits identically.
   - **`write(...)` Publication & Overwrite Serialization:**
     - `const std::int64_t h = head_.load(std::memory_order_relaxed);`
     - Perform `copyIn(l_.get(), l, pos, first, n);` and `copyIn(r_.get(), r, pos, first, n);`.
     - Publish with **`head_.store(h + frames, std::memory_order_seq_cst);`**.
       *(Rationale: `release` alone only orders prior `copyIn` writes before `head_`; it does not prevent the NEXT `write()`'s relaxed `copyIn` stores from racing ahead of `head_` publication in a weakly-ordered ARMv7 store buffer. A single `seq_cst` store (`dmb ish; strd; dmb ish` once per 64-frame block = `1.45 ms`) globally orders `head_` publication ahead of subsequent overwrite `copyIn` stores with negligible overhead and exact `kMaxWrite` safety).*
   - **`read(std::int64_t from, int frames, float* l, float* r) const noexcept` Validation:**
     - Preserves fast bounds checks (`capacity_ == 0 || frames < 0 || from < 0 -> false`, `frames == 0 -> true`).
     - Leading read: `const std::int64_t h1 = head_.load(std::memory_order_acquire);`
     - Bounds check: `if (from + frames > h1 || from < h1 + kMaxWrite - capacity_) return false;`
     - `copyOut` reads atomic slots using `std::bit_cast<float>(src[idx].load(std::memory_order_relaxed))`.
     - Trailing barrier & check: execute `std::atomic_thread_fence(std::memory_order_seq_cst);` (`dmb ish` on ARMv7, preventing speculative hoisting/sinking of `copyOut` loads past the trailing head validation), then `const std::int64_t h2 = head_.load(std::memory_order_acquire);`, and return `from >= h2 + kMaxWrite - capacity_;`.
4. **Wraparound & Monotonic Counter Safety:**
   - Because `head_` is signed `std::int64_t` incremented at audio rate (`44.1 kHz`), wraparound requires `> 6.6 million` continuous years; unsigned modular wrap hazards are absent, and `allocate()` guarantees `capacity_ >= 2 * kMaxWrite` (`8192`) so `h + kMaxWrite - capacity_` is safe against negative overflow ambiguity (`oldest()` clamps `< 0` to `0`).
   - Because `copyIn` and `copyOut` both operate exclusively through `std::atomic<std::uint32_t>` elements, C++20 `[intro.races]` data races are eliminated even when writer and reader touch identical physical indices concurrently, yielding `0` TSan reports under concurrent stress.

```mermaid
sequenceDiagram
    participant Audio as "Audio Thread (Single Writer)"
    participant Ring as "CaptureRing (atomic uint32_t[])"
    participant Reader as "Recorder / UI / Take Reader"

    Audio->>Ring: copyIn (bit_cast<uint32_t>, memory_order_relaxed)
    Audio->>Ring: head_.store(h + frames, memory_order_seq_cst)
    Reader->>Ring: h1 = head_.load(memory_order_acquire)
    Note over Reader: Reject if from + frames > h1 or from < h1 + kMaxWrite - capacity_
    Reader->>Ring: copyOut (bit_cast<float>(load(relaxed)))
    Reader->>Ring: atomic_thread_fence(memory_order_seq_cst)
    Reader->>Ring: h2 = head_.load(memory_order_acquire)
    Note over Reader: Accept iff from >= h2 + kMaxWrite - capacity_
```

---

### D3 — `PortManager.cpp`, `MidiWire.h` & `SpscQueue.h` Thread Startup, Teardown & Ownership Contract

#### 3.1 Forensic Race & Ordering Inventory
Line-by-line inspection of `src/midi/PortManager.cpp`, `src/engine/midi_rt/MidiWire.h`, and `src/base/rt/SpscQueue.h` exposes five concrete synchronization flaws across startup (`attach`), teardown (`detach`), and concurrent routing:

1. **Pre-Publication Thread Startup & Rollback Race (`PortManager.cpp:96-118`):**
   - `attach(slot, ...)` spawns `writerThread` (`line 98`) and `reader` (`line 105`) passing `&ref` (`*s`) **before** `slots_[slot] = std::move(s)` (`line 115`), `updateMask()` (`line 116`), `hub_.bumpGeneration(slot)` (`line 117`), and before checking if `reader` spawn succeeds!
   - `writerLoop` immediately accesses `hub_.popOut`, `(*merge_)[slot]`, `s.port`, and `hardwareThru_` while `attach()` may still fail at line `105` (aborting `writerThread` via non-acquired `s->stopping.store(true)` at line `108`) or before `outMask_` is visible.
2. **Destroy-Before-Mask-Clear Teardown Race (`PortManager.cpp:125-133`):**
   - `detach(slot)` calls `s.reset()` (`line 130`) **before** `updateMask()` (`line 131`)! Between `130` and `131`, `hub_.outputMask()` still advertises bit `slot == 1` to the audio thread (`MidiHub::pushOut` / `signalOut`) and active `readerLoop`s (`PortManager::forward`), queueing stale events and signaling `outReady_[slot]` / `mergeReady_[slot]` after `Slot` is destroyed.
3. **`memory_order_relaxed` on `MidiHub::outMask_` (`MidiWire.h:139, 156, 180-181`):**
   - `setOutputMask()`, `outputMask()`, `pushOut()`, and `signalOut()` all use `std::memory_order_relaxed`, providing no happens-before edge between slot/routing/queue initialization and mask visibility.
4. **Destructive Cross-Thread `SpscQueue::releaseOwnership()` (`PortManager.cpp:82-93`, `MidiWire.h:183-187`, `SpscQueue.h:73-79`):**
   - `SpscQueue::releaseOwnership()` wipes **both** `producer_` and `consumer_` (`SpscQueue.h:75-78`) unconditionally to `nullptr`!
   - When `attach(slot)` runs while other ports (`from != slot`, `to != slot`) are running OR while the audio thread is running:
     - `hub_.releasePort(slot)` wipes the **audio thread's** active `consumer_` (`in_[slot]`) and `producer_` (`out_[slot]`).
     - `(*merge_)[slot][from].releaseOwnership()` wipes live peer `from`'s **`producer_`** and calls `q.pop(stale)` concurrently with any in-flight `from` `readerLoop` that read `outMask_` prior to `detach()`.
     - `(*merge_)[to][slot].releaseOwnership()` wipes live peer `to`'s active **`consumer_`**! Under `APP_RT_CHECKS=ON` + TSan, mutating an active peer thread's ownership pointer is an active concurrency bug / ownership race.
5. **`setRouting()` / `forward()` Ordering Gap (`PortManager.cpp:137-143`, `196-205`):**
   - `setRouting()` stores `own_` (`relaxed`) and `unitOut_` (`relaxed`) before `mergeFrom_[to].store(..., release)`.
   - `forward()` loads `own_` (`relaxed`) and `unitOut_` (`relaxed`) **before** `mergeFrom_[to].load(acquire)`, breaking the release-acquire happens-before edge for `own_` and `unitOut_`.

#### 3.2 Binding Remediation Contract
1. **Directional SPSC Ownership Release (`src/base/rt/SpscQueue.h` & `src/engine/midi_rt/MidiWire.h`):**
   - Add `void releaseProducer() noexcept` (`producer_.store(nullptr, std::memory_order_release)`) and `void releaseConsumer() noexcept` (`consumer_.store(nullptr, std::memory_order_release)`) to `base::rt::SpscQueue`, and make `checkOwner()` load/CAS safely with `acquire/acq_rel`; retain `releaseOwnership()` calling both for existing callers.
   - Update `MidiHub::releasePort(int port)` (`MidiWire.h:183-187`) to release ONLY the port-thread sides:
     - `in_[slot(port)].releaseProducer();` (audio thread stays consumer)
     - `out_[slot(port)].releaseConsumer();` (audio thread stays producer)
2. **Acquire/Release on `MidiHub::outMask_` (`src/engine/midi_rt/MidiWire.h`):**
   - Change `setOutputMask()` to `outMask_.store(mask, std::memory_order_release);`.
   - Change `outputMask()`, `pushOut()`, and `signalOut()` to `outMask_.load(std::memory_order_acquire)`.
3. **`Slot` Startup Gate & Ordered `attach()` (`src/midi/PortManager.cpp`):**
   - Add a startup synchronization gate to `PortManager::Slot`: e.g., `base::os::Event start;` + `std::atomic<bool> ready {false};` (or C++20 `std::atomic::wait`/`notify_all` — `Event` or `std::atomic<int>` start latch with `stopping` check is deterministic, self-contained, and TSan-clean because `Event`/atomic wait-notify avoids OS-specific futex false edges, or `Event start` checked together with `ready.load(acquire)` / `stopping.load(acquire)`!). Wait carefully: **`base::os::Event`** (`eventfd` read/write) is already interceptable and happens-before synchronized by TSan! Let's verify exact sequence:
     1. In `attach(slot, ...)`: call `detach(slot)` first (if already attached).
     2. Build `std::unique_ptr<Slot> s` (`index`, `options`, `hasIn`, `hasOut`, `writer.configure`, `port`).
     3. Before spawning new threads (`hasOut` / `hasIn` are still `false` in `outMask_` and previous `slot` threads are joined):
        - Consume stale wakeup events (`hub_.consumeOut(slot)`, `mergeReady_[slot].consume()`).
        - Release ONLY the stopped slot's queue ownership sides (`hub_.releasePort(slot)` for `in_[slot]` producer / `out_[slot]` consumer; `(*merge_)[slot][from].releaseConsumer()` for `from in [0..kSlots-1]`; `(*merge_)[to][slot].releaseProducer()` for `to in [0..kSlots-1]`).
        - Note on stale queue contents: Do **NOT** call `q.pop()` from the message thread on `(*merge_)[slot][from]` if another slot `from` could have observed an earlier mask without synchronization, OR drain stale messages inside `writerLoop()`? No — even simpler and cleaner: in `detach(slot)`, clear `outMask_` bit `slot` **first**; then when `attach(slot)` drains stale `(*merge_)[slot]` items, wait — if `from`'s `readerLoop` was running while `detach()` ran *right before* `attach()`, could `from`'s `readerLoop` have checked `(writers >> slot & 1u) != 0` just before `updateMask()` cleared bit `slot` and STILL be in `pushMerge(slot, from, ...)` while `attach(slot)` pops? YES! Draining inside `(*merge_)[slot]` on the message thread while `from`'s `readerLoop` is live violates SPSC single-consumer ONLY if `q.pop` runs concurrently with another consumer (`writerLoop` isn't running yet) — wait: `q.pop` + `q.push` IS safe as SPSC (one producer `from`'s reader + one consumer message thread BEFORE `writerThread` runs!), **EXCEPT** under `APP_RT_CHECKS=ON`, `q.pop(stale)` sets `consumer_ = message_thread` (then `releaseConsumer()` resets `consumer_ = nullptr` BEFORE starting `writerLoop`). Wait: check `hub_.out_[slot]` similarly! If `detach(slot)` ALREADY cleared `outMask_` bit `slot` before `writerLoop` joined? Look: `audio thread` might be mid-block when `updateMask()` clears bit `slot`, calling `pushOut(e)` until block ends (`<= 1.45 ms`), which is producer (`audio`), while message thread draining before starting `writerThread` (followed by `releaseConsumer()` BEFORE starting `writerLoop`) has ONLY ONE consumer at a time! Still better: let `writerLoop` drain? No, draining old pre-detach events inside `attach` (using single-consumer drain -> `releaseConsumer()`, NEVER `releaseProducer()`) preserves "fresh queue on attach" (`test_ports.cpp`) without ever touching `producer_` of live peers or the audio thread!
     4. Spawn `writerThread` (`if (s->hasOut)`) and `reader` (`if (s->hasIn)`). Both workers wait on `s->start` (`Poller` waiting on `{s->start.nativeHandle(), s->stop.nativeHandle()}` — OR loop `ready.wait(false, memory_order_acquire)` with `ready` set `true` and `notify_all()` / `start.signal()`). Note: using `std::atomic<bool> startGate {false}` + `.wait(false, std::memory_order_acquire)` / `.notify_all()` (available in ISO C++20 libstdc++ GCC 13 and natively instrumented, OR `base::os::Event` `start` which writes/reads a kernel `eventfd` — note: **with two worker threads `reader` + `writer` sharing ONE `Slot`, calling `Event::consume()` from two threads races on which thread gets woken if `eventfd` isn't semaphore or wakes one!** Instead, either **two `std::atomic<bool> go {false}`** with `.wait(false, std::memory_order_acquire)` / `.notify_all()` OR two separate `base::os::Event`s `writerStart`, `readerStart` guarantees BOTH threads wake deterministically without stealing each other's `eventfd` token!). **Binding choice:** Use separate per-thread `base::os::Event startWriter, startReader;` (or `ready.load(acquire)` checked right after `startGate` wakeup) — `base::os::Event` (`eventfd` write `signal()` -> `poll()` -> `consume()`) establishes a 100% deterministic OS+TSan happens-before edge for each spawned thread separately with zero futex spurious-wakeup edge cases!
     5. **Rollback on Spawn Failure (`!t.ok()`):**
        - Before publishing `slots_[slot]` or calling `updateMask()`: if `writerThread` spawn fails, immediately return failure (`hasOut` never runs). If `reader` spawn fails, set `s->stopping.store(true, std::memory_order_release)`, call `s->stop.signal()`, `s->startWriter.signal()`, `s->writerThread.join()`, and return failure — leaving `slots_[slot] == nullptr`, `outMask_` unchanged, and `0` live threads.
     6. **Ordered Publication on Success:**
        - `slots_[slot] = std::move(s);`
        - `updateMask();` (`hub_.setOutputMask(mask)` with `memory_order_release`)
        - `hub_.bumpGeneration(slot);` (`memory_order_release`)
        - `ref.published.store(true, std::memory_order_release);`
        - `if (ref.hasOut) ref.startWriter.signal();`
        - `if (ref.hasIn) ref.startReader.signal();`
4. **Ordered `detach(int slot)` (`PortManager.cpp:121-133`):**
   - Extract `auto s = std::move(slots_[static_cast<std::size_t>(slot)]);` (so `attached(slot)` becomes `false` immediately while keeping local `std::unique_ptr<Slot> s` alive until both threads join!).
   - Call **`updateMask()`** (`memory_order_release`) + **`hub_.bumpGeneration(slot)`** **BEFORE** joining/destroying `s` (stops new audio/forward routing toward `slot` immediately).
   - Set `s->stopping.store(true, std::memory_order_release);`, signal `s->stop.signal();` (plus `s->startWriter.signal(); s->startReader.signal();`), then `s->reader.join();` and `s->writerThread.join();` cleanly before `s` goes out of scope.
5. **`setRouting()` / `forward()` Synchronization (`PortManager.cpp:135-149`, `194-205`):**
   - Store `own_` and `unitOut_` with `std::memory_order_release` in `setRouting()`, and load `own_` and `unitOut_` with `std::memory_order_acquire` in `forward()` (regardless of loop skip order).

---

### D4 — Compiler Bounds / Null-Deref Hardening & Legacy ELF Symbol Hygiene

| Target File & Exact Location | Empirical Diagnostic (`PR-E1A`) | Exact Root Cause | Binding Remediation (`PR-E1B-1`) |
| :--- | :--- | :--- | :--- |
| `src/engine/Engine.cpp` (`1045-1054`, `1138-1141`, `1167-1168`, `1292-1295`) | `headless-relsan`: `-Werror=array-bounds` at `Engine.cpp:1168:56` (`array subscript 16 is above array bounds of 'std::array<unsigned short, 16>'`) | Loops widen 16-bit rack bitmasks (`keepAliveRacks`, `candidateRacks`, `sleepUpdateMask`) into `std::uint32_t rm` and extract `r = __builtin_ctz(rm)`. Across `rm &= rm - 1`, GCC `-O2` VRP loses the `0 <= r < 16` upper bound; inlined `sources_.type(r, t)` (`validRack(r)`) splits the CFG into `r < kScenes` and `r >= kScenes` (`16`), making `triggeredMasks[ri]` fail `-Werror=array-bounds`. | Convert all 3 loops (`1045`, `1138`, `1292`) to iterate `std::uint16_t rm = <mask>; rm != 0; rm = static_cast<std::uint16_t>(rm & static_cast<std::uint16_t>(rm - 1u))` using `const int r = std::countr_zero(rm);` (`<bit>` already included at line `11`) and `if (r >= kScenes) break;`. **Zero bare `16` literals** (`tools/lint/lint-specifics.py` compliant). |
| `sdk/sp16-clap/example/SynthCore.h` (`63-84`, `noteOn`) | `headless-tsan` (`tests_plugin`): `-Werror=null-dereference` at lines `73..82` (`*pick = Voice {};` .. `pick->inc[0]`) | `tests_plugin` compiles `SynthCore.h` with `-Wall -Wextra -Wnull-dereference -Werror -O2 -fsanitize=thread`. `Voice* pick = nullptr;` before two `for (auto& v : voices_)` loops leaves an unpruned `pick == nullptr` CFG branch after the stealing loop under `-O2 -fsanitize=thread`. | Keep free-voice search (`Voice* pick = nullptr; for (auto& v : voices_) if (v.stage == Stage::Off) { pick = &v; break; }`); if `pick == nullptr`, initialize `pick = &voices_[0];` and iterate `for (auto& v : voices_) if (v.age < pick->age) pick = &v;`. Because `voices_` has `kVoices = 8 > 0`, `pick` is provably non-null on every path, preserving 1:1 stealing determinism. |
| `src/gui/render/EmbeddedAtlas.cpp` (`9-27`) | `unit-armel` (`--rt-audit`): `2` `[LEGACY-SYMBOL]` findings (`003a4000 R freesp16_atlas_0625_begin`, `004b5e58 R freesp16_atlas_0625_end`) | `EmbeddedAtlas.cpp` defines inline asm `.rodata` labels named `freesp16_atlas_0625_{begin,end}` (`.globl` + `.hidden`) for `APP_EMBED_ATLAS_0625` (`APP_PLATFORM == imx6`). | Rename asm symbols and `extern "C"` declarations in `src/gui/render/EmbeddedAtlas.cpp:9-27` to **`livesp16_atlas_0625_begin`** and **`livesp16_atlas_0625_end`**. Preserves `.rodata` alignment, `.hidden` visibility, `GlyphAtlas::embedded(0.625f)` span contract, and zero leakage in `unit-armel`. *(Note: `tests/unit/plugin/test_example_synth.cpp` intentionally tests `org.freesp16.example-synth` SDK compatibility fixture ID outside `src/` and is left intact.)* |

---

### D5 — 3-Sub-PR Blocking Promotion Plan & `clang-tidy` CI Optimization

To ensure fast, deterministic merges, clean review diffs, and progressive enforcement without blocking urgent RT/sanitizer safety on 469 files of static cleanup, `PR-E1B` is decomposed into **three strictly ordered Sub-PRs**:

```mermaid
flowchart TB
    E1B1["PR-E1B-1: RT-Safety, TSan, RelSan & ELF Symbol Fixes"] --> G1["Promote blocking: rt-audit, armel rt-audit, relsan, tsan + release.yml rt-audit"]
    G1 --> E1B2["PR-E1B-2: clang-tidy Wave 1 (14 Core/Platform/Plugin Modules, 256 Disk TUs) + --exclude-from"]
    E1B2 --> G2["Promote blocking for Wave 1 modules via .github/clang-tidy-wave2-excludes.txt"]
    G2 --> E1B3["PR-E1B-3: clang-tidy Wave 2 (5 Services/Domain/Surface/GUI/App Modules, 213 Disk TUs) + --changed-only"]
    E1B3 --> G3["Promote ALL 4 gates + release.yml blocking; publish-nightly.needs = 9 blocking gates"]
```

#### 5.1 `PR-E1B-1` — RT, Sanitizer, Race & ELF Fixes + First Blocking Gate Promotion
- **Code Scope:** `D1` (`src/dsp/GainLaw.h`, `src/engine/mix/Mixer.cpp`), `D2` (`src/base/rt/CaptureHub.h`), `D3` (`src/base/rt/SpscQueue.h`, `src/engine/midi_rt/MidiWire.h`, `src/midi/PortManager.{h,cpp}`), `D4` (`src/engine/Engine.cpp`, `sdk/sp16-clap/example/SynthCore.h`, `src/gui/render/EmbeddedAtlas.cpp`), plus targeted concurrency/regression tests in `tests/unit/` and updated workflow assertions in `tests/unit/tools/test_ci_audit.py`.
- **CI Execution Refinement (`ci.yml` `tsan` job):** Mirror the `build` job's proven timing isolation inside `tsan`:
  - `setarch "$(uname -m)" -R ctest --preset headless-tsan -LE "^unit:(midi|sync)$" --output-on-failure --parallel "$(nproc)"`
  - `setarch "$(uname -m)" -R ctest --preset headless-tsan -L "^unit:(midi|sync)$" --output-on-failure`
  so timing-sensitive `midi`/`sync` loopback suites do not contend with heavy multi-threaded `FxSlotBank` TSan preparation runs.
- **Gates Promoted to Strictly Blocking (`continue-on-error` removed / `false`) in `PR-E1B-1`:**
  1. `.github/workflows/ci.yml`: **`rt-audit`** (`linux-clang` + `linux-release` ELF RT audit).
  2. `.github/workflows/ci.yml`: **`armel` -> `"ELF RT audit (unit-armel + armel-headless)"`** step.
  3. `.github/workflows/ci.yml`: **`relsan`** (`headless-relsan` `-O2` + ASan/UBSan + `APP_RT_CHECKS=ON`).
  4. `.github/workflows/ci.yml`: **`tsan`** (`headless-tsan` `-O2` + TSan).
  5. `.github/workflows/ci.yml`: **`publish-nightly.needs`** expanded to `[lint, build, bench, sdk, armel, rt-audit, relsan, tsan]`.
  6. `.github/workflows/release.yml`: Add strictly blocking `./scripts/ci-audit.sh --rt-audit build/unit-armel` inside `build-armel` AND `./scripts/ci-audit.sh --rt-audit build/linux-release` (building `livesp16 app_engine app_dsp app_fx app_plugin app_midi app_sync`) inside `build-linux`.

#### 5.2 `PR-E1B-2` — `clang-tidy` Wave 1 (`14` Core/Platform/Plugin Modules / `256` Disk TUs)
- **Module Partition (Verified Inventory = `256` `.cpp` files on disk; `244` TUs in `linux-clang` Linux build):**
  `base` (`23`), `hal` (`1`), `dsp` (`15`), `presets` (`1`), `model` (`2`), `params` (`1`), `edit` (`4`), `fx` (`54`), `engine` (`65`), `midi` (`4`), `sync` (`2`), `audio` (`6`), `plugin` (`22`), `platform` (`56` disk / `44` Linux).
- Includes strict Tier 2 RT checks (`bugprone-narrowing-conversions`, `clang-analyzer-security.FloatLoopCounter`) for `dsp`, `engine`, `fx`, `midi`.
- **Script Contract (`scripts/ci-audit.sh --clang-tidy`):**
  - Preserve existing `--clang-tidy <build_dir> [--keep-going]` behavior identically (`100%` backward compatible with `tests/unit/tools/test_ci_audit.py`).
  - Add `--exclude-from <file>` (accepts newline-delimited repo-relative path prefixes, `#` comments, empty lines ignored) to skip unmigrated modules cleanly during Wave 1.
- **CI Enforcement in `PR-E1B-2`:**
  - Add `.github/clang-tidy-wave2-excludes.txt` listing `src/services/`, `src/domain/`, `src/surface/`, `src/gui/`, `src/app/`.
  - `ci.yml` `clang-tidy` job executes Wave 1 **blocking** (`--clang-tidy build/linux-clang --exclude-from .github/clang-tidy-wave2-excludes.txt` and `build/headless`) while keeping the remaining 5 Wave 2 modules in a temporary diagnostic `--keep-going` step (`continue-on-error: true`) until `PR-E1B-3`.

#### 5.3 `PR-E1B-3` — `clang-tidy` Wave 2 (`5` Remaining Modules / `213` Disk TUs) + Delta-Only Optimization + Full Blocking Promotion
- **Module Partition (Verified Inventory = `213` `.cpp` files on disk; `256 + 213 = 469` = `100%` of `src/`):**
  `services` (`33`), `domain` (`20`), `surface` (`7`), `gui` (`106`), `app` (`47`).
- Remove `.github/clang-tidy-wave2-excludes.txt` once all `19/19` modules pass `clang-tidy` with `WarningsAsErrors: '*'`.
- **Delta-Only `clang-tidy` CI Optimization (`scripts/ci-audit.sh --changed-only <base_ref>`):**
  - Add `--changed-only <base_ref>` option to `--clang-tidy`:
    1. Queries `git diff --name-only <base_ref>...HEAD`.
    2. **Full-Sweep Fallback Triggers:** If ANY modified file matches `^\.clang-tidy$|/\.clang-tidy$|^CMakeLists\.txt$|^cmake/|^CMakePresets\.json$|^scripts/ci-audit\.sh$`, or `<base_ref>` cannot be resolved, falls back deterministically to auditing **100%** of `src/` TUs.
    3. **Header Reverse-Dependency Resolution:** For modified `.cpp` files, includes them directly. For any modified `.h`/`.hpp`/`.def` header under `src/`, parses compiler `.d` depfiles (`<build_dir>/**/*.o.d`) — or falls back to transitive `#include` scan when `.d` is missing — to enqueue every `.cpp` TU depending on the modified header!
    4. **Zero-TU Delta Handling:** If the PR modifies only non-C++ files (`docs/`, `.md`), prints `ci-audit: --clang-tidy PASS (0 changed C++ TUs)` and exits `0` cleanly.
  - **Workflow Execution Matrix (`ci.yml` & `release.yml`):**
    - On `pull_request`: `ci.yml` `clang-tidy` runs `--changed-only origin/${{ github.base_ref }}` against `build/linux-clang` and `build/headless` (fast incremental PR check while maintaining 100% sound transitive header coverage).
    - On `push` (`main` / `two-layer`), `workflow_dispatch`, and **every run of `.github/workflows/release.yml` (`build-linux`)**: runs **FULL 100% `--clang-tidy`** over all `src/` TUs with zero exclusions.
- **Final Blocking Gate Promotion (`PR-E1B-3`):**
  1. `.github/workflows/ci.yml`: Remove `continue-on-error: true` from **`clang-tidy`** job (`blocking`).
  2. `.github/workflows/ci.yml`: Set `publish-nightly.needs` to **`[lint, build, bench, sdk, armel, rt-audit, relsan, tsan, clang-tidy]`** (all `9` verification jobs strictly blocking).
  3. `.github/workflows/release.yml`: Run full blocking `--clang-tidy` (in addition to blocking `--rt-audit` from `PR-E1B-1`) inside `build-linux` before `publish` is unlocked.
  4. `tests/unit/tools/test_ci_audit.py`: Enforce zero `continue-on-error: true` anywhere across `ci.yml` and `release.yml`, assert `publish-nightly.needs` equals all `9` upstream blocking jobs, assert `release.yml` invokes `--rt-audit` and `--clang-tidy`, and unit-test `--exclude-from` and `--changed-only` (including header depfile transitive fan-out and `.clang-tidy` full-sweep fallback).

---

### D6 — SMP Affinity (`ADR-TWL-03`), `INV-FW-03`, `sp16_safety_preflight` & `ATLAS-SYNC`

1. **`ADR-TWL-03` Core Partition Unchanged:**
   `PR-E1B-1..3` make **zero** modifications to `src/base/threads/ThreadMap.cpp`. `Core 1` (`Role::Audio` FIFO 80) and `Core 3` (`Role::Dsp` FIFO 79) remain the sole audio/DSP worker cores; **`Core 2` remains strictly reserved for RT I/O** (`Role::Clock`, `Role::MidiIn`, `Role::Panel`, etc., with zero 2nd `ForkJoin` DSP worker).
2. **`sp16_safety_preflight` Hardware Survival Gate:**
   Before authoring any C++ changes in Wave 1 of `PR-E1B-1..3`, implementers MUST execute `sp16_safety_preflight` across modified/target C++ sources (preserving `H-05`, `ERR-11`, `ERR-12`, `RED-01`, `RED-09`, `FPSCR.FZ|DN`).
3. **Clean-Room Hygiene (`INV-FW-03`):**
   Zero `dm-crypt` key filenames/bytes, zero private RFC 1918 LAN IPs, and zero host absolute paths (use `${WORKSPACE_ROOT}` and `$HOME`) in any specification, script, workflow, or test.
4. **`ATLAS-SYNC` Verification:**
   Grounded against `sp16-atlas` MCP & `python3 tools/atlas/build-livesp16-corpus.py --check` (`status: FRESH`, `sourceTreeDigestSha256: 0db05024f67cdcfbd8ddd013f19d4a06e6db9f9db05d7a4b118a884b69ad0475`, `dagModules: 19`, `srcFiles: 1030` [`469` `.cpp`, `561` `.h`], `testFiles: 388`, `totalLoc: 289600`, `functionsCount: 10270`, `classesCount: 1769`, `edgesCount: 13209`, `dagViolations: 0`, `rtLintFindings: 0`). Wave 0 creates only `docs/00-inception/` specs with zero edits to `src/**`, `sdk/**`, `tests/**`, `scripts/**`, or `.github/**`. When `PR-E1B-1..3` modify `src/` and `tests/`, implementers MUST rebuild `dist/livesp16-atlas/index/` via `build-livesp16-corpus.py` and certify `build-livesp16-corpus.py --check` == `FRESH` + `npm.cmd test` 100% pass before PR close.
