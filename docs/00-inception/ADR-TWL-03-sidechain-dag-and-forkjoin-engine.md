---
id: ADR-TWL-03
title: "ADR-TWL-03: Sidechain Topological DAG, GlobalVoicePool(48), Active Bitmasks & Greedy ForkJoin SMP Scheduling"
type: architecture-decision
status: accepted
date: 2026-12-04
target_profile: livesp16-twl-v4.2 / imx6q-quad-a9
tags:
  - adr
  - adr-twl-03
  - sidechain
  - dag
  - voice-pool
  - forkjoin
  - smp
  - dsp-governor
---

# ADR-TWL-03: Sidechain Topological DAG, GlobalVoicePool(48), Active Bitmasks & Greedy ForkJoin SMP Scheduling

> **Decision ID:** `ADR-TWL-03`  
> **Status:** `Accepted (Binding — Wave 0 Inception, PR-TWL-00)`  
> **Date:** `2026-12-04`  
> **Author:** `chief-architect` (Tier 1)  
> **Companions:** `ADR-TWL-01` (16×16 Model) · `ADR-TWL-02` (DeviceChain & StudioComp/AutoFilter) · `ADR-TWL-04` (UI & Core 0 GPU)  
> **Real-Time Gate:** `tools/lint/rt-lint.py = 0` · `tools/lint/check-deps.py = 0` · `1.45 ms` (`64` frames @ `44.1 kHz`) Block Deadline (`700k` Cortex-A9 cycles)
>
> **Current-state note (PR #166):** the shipped `DspBudgetGovernor` uses a real monotonic wall-time budget of `1,445,442` cycles (`996 MHz` Cortex-A9, `64` frames) with `85%` engage / `75%` release hysteresis. The `700k` / `80%` figures below are the original `PR-TWL-00` design record.

---

## 1. Context & Architectural Drivers

Introducing `16` `RackBus`es, inter-bus sidechain keying (`StudioComp`, `AutoFilter`, `Ducker`, external CLAP sidechains), and polyphonic voice sharing on the NXP `i.MX6Quad` (`4× ARM Cortex-A9 @ 1 GHz`) introduces three real-time hazards:

1. **Dependency Cycles & Latency Ambiguity:** Arbitrary Track-to-Track, Rack-to-Track, or Rack-to-Rack sidechain routing can form cyclic dependencies or force sequential stalls if not ordered deterministically.
2. **Polyphony vs. Fixed Track Voices:** A rigid 1-voice-per-track allocation wastes unused voice slots on silent tracks while limiting layered chords/pads on active tracks.
3. **SMP Imbalance in `ForkJoin`:** Static split (`tracks 0..7` on Core 1 vs `8..15` on Core 3) stalls one core whenever heavy CLAP/Reverb/Stretch chains cluster in one half, risking XRUNs past the `700,000`-cycle block budget.

---

## 2. Decision 1 — Sidechain Inter-Bus Topological Ordering & Cycle Prevention

### 2.1 Three-Tier Acyclic Bus Execution Order
`Engine::processBlock()` executes audio rendering in three strictly ordered bus tiers:

1. **Tier A (`Tracks[0..15]`):** Voice rendering -> Track `DeviceChain[0..5]` -> Track strip (pan/mute/fader) -> Send tap + Rack/Output accumulation.
2. **Tier B (`RackBuses[0..15]`):** Sum assigned Tier A tracks -> Rack `DeviceChain[0..3]` -> Rack strip -> Send tap + Output accumulation.
3. **Tier C (`Send & Master`):** Send `DeviceChain[0..3]` -> Master sum + Send return -> Master `DeviceChain[0..5]` -> `OutputRouterStage`.

### 2.2 Inter-Bus Sidechain Resolution (Same-Block vs. Pre-Chain / Previous-Block Rule)
Every `SidechainSource` specifies `(BusKind::{None, Track, Rack, Send, Master}, uint8_t index, TapPoint::{PreChain, PostChain})`:

- **Downstream Cross-Tier Edges (Zero Extra Latency):**
  - `Tier A -> Tier B` (Track keys RackBus), `Tier A/B -> Tier C` (Track or RackBus keys Send/Master): Because upstream tiers finish before downstream tiers start, key buffers are valid in the **current 64-frame block** (`0`-sample latency).
- **Intra-Tier & Upstream Edges (Pre-Chain / Previous-Block Rule — Cycle Prevention):**
  - **Rule 1 (UI/Edit Prevention + Safe Fallback):** `domain/` and `edit/` validate intra-tier graphs (`Track -> Track` or `Rack -> Rack`). Direct self-sidechain (`X -> X`) is rejected or routed to `PreChain` (internal self-key).
  - **Rule 2 (Topological Waves for Acyclic Intra-Tier Chains):** If `Track a` keys `Track b` (`PostChain`) with no cycle, `SidechainGraph` (compiled off-thread inside `SceneImage`) assigns wave ranks `wave[b] < wave[a]` so `Track b` renders before `Track a`.
  - **Rule 3 (Cyclic or Upstream Fallback — Previous-Block `1`-Block Buffer):** Whenever an edge forms an intra-tier cycle (`Track a <-> Track b`), targets a `PreChain` tap on the same tier, or taps a downstream bus upstream (`Rack/Master -> Track` or `Master -> Rack`), `SidechainGraph` marks the edge in `prevBlockMask` and reads the **`1`-block (`64`-frame = `1.45 ms`) double-buffered key signal** from block `N - 1` (written at the end of each tier/block).
  - **Guarantee:** Cycles **NEVER** deadlock, allocate, or cause unbounded recursion on the audio thread; `SidechainGraph` is a flat POD array inside `SceneImage`.

```mermaid
flowchart TB
    subgraph S1["Tier A: Tracks 0..15 (Wave-Sorted)"]
        TA["Active Tracks\n(Voice -> DeviceChain[0..5] -> Strip)"]
    end
    subgraph S2["Tier B: RackBuses 0..15 (Wave-Sorted)"]
        TB["Active Racks\n(Sum -> DeviceChain[0..3] -> Strip)"]
    end
    subgraph S3["Tier C: Send & Master"]
        TC["Send Chain[0..3] -> Master Chain[0..5] -> Out"]
    end
    PREV["Double-Buffered Previous-Block Key Ring\n(64 frames = 1.45 ms for Cycles / Upstream)"]

    TA -->|"Same-Block Key (Tier A -> B/C)"| TB
    TA -->|"Routed Audio"| TB
    TB -->|"Same-Block Key (Tier B -> C)"| TC
    TB -->|"Routed Audio"| TC
    TC -->|"Write Key Ring (Block N)"| PREV
    TB -->|"Write Key Ring (Block N)"| PREV
    TA -->|"Write Key Ring (Block N)"| PREV
    PREV -.->|"Read Key (Block N-1): Cycle / Upstream"| TA
    PREV -.->|"Read Key (Block N-1): Cycle / Upstream"| TB
```

---

## 3. Decision 2 — `GlobalVoicePool(48)`

Replace fixed per-track single-voice limits with a pre-allocated shared voice pool of **`48` stereo voices** (`inline constexpr int kGlobalVoices = 48;` in `src/base/Limits.h`):

- **Zero RT Allocation:** `std::array<voice::TrackVoice, base::kGlobalVoices>` + `std::array<VoiceSlotMeta, base::kGlobalVoices>` pre-allocated and `prepare()`d on the message thread.
- **Per-Track Guarantee & Polyphony:** Every active track may trigger mono/choke-grouped drums OR polyphonic chords/unison layers up to the global `48`-voice pool ceiling (`trackId` + `sceneId` tagged per voice).
- **Deterministic Stealing Priority (when `activeVoices == 48`):**
  1. Voices in `ReleaseTail` state (`tail_.active`) with lowest instantaneous envelope gain.
  2. Oldest active voice belonging to the same `trackId` / `chokeGroup`.
  3. Oldest active voice across any track with lowest envelope amplitude.
- Each stolen voice receives a `2 ms` (`kFadeMs = 2.0f`) click-free cut fade before reassignment.

---

## 4. Decision 3 — Hierarchical Active Bitmasks (`activeScenesMask` & `activeTracksMask[16]`)

Extend `engine::BlockBuffers` (`src/engine/BlockBuffers.h`) with three hierarchical bitmasks computed once at block start (`O(1)` bitwise ops):

- `std::uint16_t activeScenesMask`: bit `s` is set if Scene `s` owns active voices in `GlobalVoicePool(48)`, ringing FX/DeviceChain tails (`> -90 dBFS`), or active `Thru`/`AnalogFilterSlot` keep-alive loops (supporting seamless tail carryover across live scene changes).
- `std::array<std::uint16_t, base::kScenes> activeTracksMask`: bit `t` of `activeTracksMask[s]` is set if Track `t` in Scene `s` has active voices, triggered notes, non-sleeping `DeviceChain` slots, or active `Thru`/`AFS` input.
- `std::uint16_t activeRacksMask`: bit `r` is set if `RackBus[r]` receives audio from any bit in `activeTracksMask` OR holds a non-sleeping `DeviceChain` tail (`> -90 dBFS`).
- **Idle-Skip Guarantee:** Any Scene, Track, or RackBus with its bit cleared skips voice rendering, `DeviceChain` execution, and mixer summing completely.

---

## 5. Decision 4 — Greedy Cost-Based `ForkJoin` (Core 1 + Core 3) & `DspBudgetGovernor (80%)`

### 5.1 SMP Core Assignment (`src/base/threads/ThreadMap.cpp`)
On `i.MX6Quad` (`4` cores):
- **Core 0:** `Role::Ui` + `Role::Render` + `Role::Worker` + Network/USB (`<= 25%` GPU/UI cap, `ADR-TWL-04`).
- **Core 1:** `Role::Audio` (`SCHED_FIFO 80`), runs `Engine::processBlock()`, `ForkJoin` Partition A, Send/Master chains, and ALSA Triple-SSI DMA.
- **Core 2:** RT I/O (`Role::Clock`, `Role::MidiIn`, `Role::MidiOut`, `Role::Panel`, `Role::Stream`), isolated from heavy DSP compute.
- **Core 3:** `Role::Dsp` (`SCHED_FIFO 79`, updated from legacy Core 2 in `unitThreadMap()`), runs `ForkJoin::workerLoop()` executing Partition B via `WaitWord` futex wake.

### 5.2 Greedy LPT Cost-Based Partitioning (`ForkJoin`)
When executing independent items within a dependency wave (e.g., active Tracks in Wave 0, or active RackBuses in Tier B):

1. Maintain per-item smoothed cycle weights `cost[i]` (measured via block cycle delta + `EffectDescriptor` cost + active voice count for item `i`).
2. **Idle-Skip Threshold (`H-7`):** If active item count `<= 1` OR `totalActiveCost <= kForkWakeThresholdCycles`, execute `100%` on Core 1 (`0` futex syscalls).
3. **Greedy 2-Way Partition:** Sort/select active indices in descending `cost[i]` order and assign each item to whichever partition (`maskA` on Core 1, `maskB` on Core 3) currently has smaller accumulated cost.
4. **Deterministic Sum Order:** Both cores write strictly to disjoint per-track/per-rack stereo buffers (`BlockBuffers`). After `ForkJoin::run()` joins, Core 1 sums active outputs into Rack/Send/Master buses in fixed index order `0..15` — guaranteeing bit-identical output regardless of worker timing.

### 5.3 CPU Targets & `DspBudgetGovernor (80%)`
| Operating Scenario | Core 1 (`Role::Audio`) Ceiling | Core 3 (`Role::Dsp`) Ceiling | Enforcement |
| :--- | :---: | :---: | :--- |
| **`S0` Idle (Stopped, `-90 dBFS` Sleep)** | **`<= 2.0%`** | **`<= 0.2%`** | `activeTracksMask == 0`, `ForkJoin` not woken |
| **`S2` Heavy Stress (Active Chains + Voices)** | **`<= 70.0%`** (`490k` cycles) | **`<= 70.0%`** | Greedy `ForkJoin` + `DspBudgetGovernor` |
| **Governor Trigger (`80%` Block Budget)** | `560,000` cycles (`1.16 ms`) | `560,000` cycles | Degrades gracefully without audio drop |

**`DspBudgetGovernor (80%)` Policy** (extending `engine::voice::stretch::StretchGovernor`):
When rolling block cycle usage crosses **`80%`** of the `700,000`-cycle (`1.45 ms`) deadline:
1. Engage `StretcherBank` Tier-1 low-CPU mode and `holdNew = true` (`MASTER TEMPO` new notes fall back to `RESAMPLE`).
2. Soft-cap new polyphonic voice spawns above `32` voices (`GlobalVoicePool` steals idle/quietest tails early) and shorten `-90 dBFS` tail holdout.
3. Publish `dspHigh = true` in `UiFeed` (`StatusRow` caution chip) without muting or cutting sounding tracks.

---

## 6. Verification & Acceptance Criteria (Wave 1+)

- `SidechainGraph` fuzz tests verify `0` infinite loops, `0` deadlocks, and deterministic 1-block fallback on any cyclic Track/Rack/Master graph.
- `GlobalVoicePool(48)` tests verify `0` RT allocations, `48`-voice polyphony, and click-free `2 ms` stealing.
- `ForkJoin` tests verify bit-exact parity (`0.0` ULPs difference) between single-thread (`dsp_threads = 0`) and Core 1 + Core 3 greedy partitioning.
- Target benchmarks (`bench_engine`) certify `S0` (`C1 <= 2%`, `C3 <= 0.2%`), `S2` (`C1 <= 70%`), and `DspBudgetGovernor` activation at `80%`.
