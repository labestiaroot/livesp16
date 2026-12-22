---
id: ADR-TWL-09
title: "ADR-TWL-09: SP16:LIVE PR-B3B Two-Layer Authority Organigram, Routing Safety, Pre/Post Sends, AFS & MIDI Channel Ownership"
type: architecture-decision
status: accepted
date: 2026-12-22
target_profile: livesp16-twl-b3b / linux-host + imx6q-armel-softfp
tags:
  - adr
  - adr-twl-09
  - pr-b3b
  - authority-organigram
  - routing
  - sends
  - afs
  - midi
  - two-layer
---

# ADR-TWL-09: Two-Layer Authority Organigram, Routing Safety, Pre/Post Sends, AFS & MIDI Channel Ownership (`PR-B3B`)

> **Decision ID:** `ADR-TWL-09`  
> **Product / Branch:** `SP16:LIVE` (`projects/livesp16/`, `org.livesp16.app`, `AGPL-3.0-only`, Pure C++20, **`0% JUCE`**) — `two-layer` (`feat/b3b-organigram-outputs-sends-afs-midi`, PR `#167`)  
> **Status:** `Accepted (Binding — implemented & QA-certified)`  
> **Date:** `2026-12-22`  
> **Author:** `docs-architect` (recording sealed PR `#167` implementation)  
> **Companions:** [`ADR-TWL-05-multi-rack-concurrent-engine.md`](./ADR-TWL-05-multi-rack-concurrent-engine.md) · [`ADR-TWL-06-pr-d2-pioneer-rigid-ui-and-buses-matrix.md`](./ADR-TWL-06-pr-d2-pioneer-rigid-ui-and-buses-matrix.md) · [`ADR-TWL-08-rt-lockfree-seqlock-and-blocking-ci-gates.md`](./ADR-TWL-08-rt-lockfree-seqlock-and-blocking-ci-gates.md) · [`../atlas/02-audio-dsp-and-plugins.md`](../atlas/02-audio-dsp-and-plugins.md) · [`../atlas/03-ui-screens-and-workflows.md`](../atlas/03-ui-screens-and-workflows.md) · [`../atlas/05-ssot-state-machines-and-anti-patch-contract.md`](../atlas/05-ssot-state-machines-and-anti-patch-contract.md)  
> **Clean-Room & Safety Policy:** `INV-FW-03` (zero `dm-crypt` key names/bytes, zero RFC 1918 LAN IPs, zero host absolute paths) · no legacy project naming.

---

## 1. Context

PR `#167` (Pass 1A `7a96e4d7`, Pass 1B `aa600953`, P0 UAF fix `c904d383`, Pass 2 QA `0c680357`) seals the SP16:LIVE **Two-Layer Authority Organigram**: a single, explicit ownership and routing hierarchy that removes ambiguous mute/output/send/AFS/MIDI behavior across the concurrent 16-Rack engine and the 800×480 performance UI.

The work resolves two routing safety bombs (BOMB #1 / BOMB #2), makes Send routing Pre/Post selectable at Track and Rack scope, formalizes Prophet-6 AFS as a strict single-owner two-layer resource, and makes MIDI channel mapping a two-layer, backward-compatible project contract.

---

## 2. Sealed Authority Hierarchy (D1)

The canonical runtime/project authority is:

```text
Master
 └─ Global Buses (Send A, Send B, AFS)
     └─ Racks (1..16)
         └─ Tracks (1..16 per Rack)
             └─ Devices (3 / 3 / 2 / 2 / 3)
                 └─ Modulators
```

- **Master** is the final stereo authority before hardware output and project-global Master chain.
- **Global Buses** own the shared Send A, Send B, and single Prophet-6 AFS resource.
- **Racks** (`R01..R16`) are concurrent stereo bus authorities; each owns 16 Tracks and a Rack FX chain.
- **Tracks** (`T01..T16` per Rack) own per-track source/FX/modulation state and tap routing.
- **Devices** follow the sealed slot limits per scope: Track `3`, Rack `3`, Send A `2`, Send B `2`, Master `3`.
- **Modulators** are leaf authorities; they modulate owned parameters but never own routing topology.

This hierarchy is the reference for UI focus, routing decisions, mute/solo gating, AFS ownership, and MIDI mapping.

---

## 3. BOMB #1 — Rack Mute/Solo Gating with PreFader Ghost-Key Preservation (D2)

**Decision:** Rack Mute/Solo is the rack-bus authority gate for audible rack contribution, but it must not break sidechain keying contracts that are explicitly PreFader.

When a Rack is muted (or loses solo eligibility):

- **Gated (silenced / disconnected from audible contribution):**
  - Child Track contributions to `rackBus`.
  - Child Track **Send A** taps.
  - Child Track **Send B** taps.
  - Child Track **Direct Out** contribution.
  - **Sidechain PostFader** subscriptions (they follow the audible/post-fader signal).

- **Explicitly preserved:**
  - **Sidechain PreFader Ghost Key** subscription remains valid so keyed dynamics/filtering can still react to the pre-fader key source as designed.
  - **Real Zero-Cost Gate** remains in force: when the rack/track path is settled closed, with no ghost-key subscription requiring evaluation and no FX tails, the path stays in the zero-cost idle/sleep state (no phantom wakeups, no spurious DSP cost).

**Rationale:** This keeps live mute/solo behavior musically safe (no accidental bleed through sends, direct outs, or post-fader sidechain) while preserving deterministic sidechain keying and the SP16:LIVE zero-cost idle contract.

---

## 4. BOMB #2 — Track Direct Out Exclusivity & All-Rack Independence (D3)

**Decision:** Track Direct Out is a strict exclusive routing target against the parent `rackBus`.

- When a Track **Direct Out** is assigned (`OUT 3/4`, `5/6`, or `7/8`), that track's audible signal is routed to the selected direct output and **does not** also feed the parent `rackBus`. This eliminates double-output (no simultaneous bleed to `MAIN` via rack bus plus `OUT 3/4`).
- When a Track Direct Out is not assigned, normal rack-bus routing applies.
- Direct-out routing operates across **all 16 active racks** independently of UI screen focus.
- The engine uses zero-allocation per-block routing buffers (`BlockBuffers::rackTrack` / `rackStripOut`) for this path; no heap allocation is introduced on the audio path.

**Send A / Send B dedicated analog output assignment (project scope):**

- Project adds dedicated output assignment fields: `project.sendAOutput` and `project.sendBOutput`.
- The BUSES → OUTPUTS matrix exposes Send A / Send B output assignment in the **4-column analog layout**: `RACKS | TRACKS | BUSES` (Send A / Send B rows under BUSES), hiding dead USB columns on Linux 3.0.101.
- USB UAC2 **6.12** output remains **DEV STAGE** on Linux 3.0.101 (not exposed as a live analog assignment column there).

**Rationale:** Exclusive direct out makes hardware routing predictable and prevents accidental level/polarity summing. Project-scope Send output assignment keeps global buses routable without overloading rack/track semantics.

---

## 5. Sends Pre/Post-Fader (D4)

**Decision:** Send tap point is explicitly selectable per Track and per RackBus, with backward-compatible defaults.

- **Track fields:** `send.preFader` (Send A) and `send.preFaderB` (Send B).
- **RackBus fields:** `rack.sendAPreFader` (Send A) and `rack.sendBPreFader` (Send B).
- **Modes:**
  - **Pre-fader** = post-FX / pre-fader tap. The tap is still **gated by Rack Mute** (BOMB #1), so a muted rack does not leak into sends.
  - **Post-fader** = default, tap follows the fader/post-fader level.
- **UI:** Mixer exposes the Pre/Post selection for the relevant Track/Rack send controls; defaults preserve existing post-fader behavior.

**Rationale:** Pre/post selection is required for parallel FX and monitor-style sends while keeping mute safety deterministic.

---

## 6. Prophet-6 AFS Two-Layer Strict Single-Owner (D5)

**Decision:** The onboard Prophet-6-derived AFS is a single global hardware resource with a strict single-owner invariant.

- Valid owner scopes are exactly: **`MASTER`**, **`RACK 01..16`**, **`RACK XX -> TRACK 01..16`** (a track inside a selected rack).
- No ambiguous/duplicate owner state is permitted. Assignment/move follows the established clickless move contract (fade-out old owner, fade-in new owner) without interrupting unaffected audio.
- **ModelCodec** clamps/deserializes AFS owner data to valid two-layer targets (non-fatal sanitization for out-of-range/legacy-shape data).
- **AfsProcessorScreen** provides a direct two-layer selector aligned with the same owner model (Master / Rack / Rack->Track selection), so UI and model cannot drift.

**Rationale:** One physical analog filter cannot be multi-owned. The two-layer selector makes ownership explicit and auditable.

---

## 7. MIDI Channel Mapping IN & OUT Two-Layer (D6)

**Decision:** MIDI channel mapping is two-layer and symmetric for IN/OUT, with backward-compatible storage.

- **BY RACK:** 16 Racks map to MIDI channels `CH 1..16`.
- **BY TRACK:** a Rack selector (`R01..R16`) scopes Tracks `1..16` for per-track channel mapping.
- **Backward compatibility:** the legacy `channels[16]` mirror is preserved/kept in sync for compatible serialization and existing flows.
- **RESET:** integrated reset action restores the default mapping for the active two-layer scope/mode as exposed by the UI.
- UI provides the Two-Layer MIDI Channel Map with clear RACK/TRACK context.

**Rationale:** Two-layer mapping matches the project hierarchy and avoids per-track ambiguity when working across 16 racks.

---

## 8. Verification & QA Evidence (D7)

- **P0 safety fix (Pass 2 QA):** `c904d383` fixes a `SettingsBody::write` ASan use-after-free after `rebuildRows` on `midi mapMode` change (UI/settings path; no RT audio-path allocation contract change).
- **Pass 2 QA certification:** `0c680357` certifies Authority Organigram BOMB #1/#2, Sends Pre/Post, AFS, Outputs & MIDI Two-Layer suites.
- **Test result:** `3,168 / 3,168` CTest PASS.
- **Coverage:** `88.56%` diff-line coverage for the PR-B3B deliverable.
- **New forensic test suites:** 5 suites covering the sealed behaviors above (routing/mute/direct-out exclusivity, pre/post sends, AFS ownership/clamping, MIDI two-layer mapping, and regression guards).

---

## 9. Consequences

- Routing, mute, send, AFS, and MIDI ownership now have one documented authority reference for engine, model, UI, and QA.
- Direct-out and send-tap behavior is deterministic and testable; accidental double-output and muted-rack send bleed are prohibited by contract.
- AFS and MIDI UI selectors must remain projections of model/engine ownership state (no local shadow ownership).
- Future changes to routing/mapping must update this ADR (or a superseding ADR) and the SSOT atlas together.

## 10. Non-Goals

- No change to USB UAC2 6.12 DEV STAGE status on Linux 3.0.101.
- No new RT allocations; no change to the `0% JUCE` / Pure C++20 constraint.
- No legacy project naming and no firmware/bootloader behavior changes.
