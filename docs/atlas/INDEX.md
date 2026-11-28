---
id: livesp16-atlas-index
title: "LiveSP16 (SP16:LIVE) — Master SSOT Architecture Atlas"
version: "0.1.0"
app_id: "org.livesp16.app"
upstream_base: "freesp16/freesp16 @ 6e3cd3a"
status: active
date: "2026-11-28"
clean_room_policy: "INV-FW-03"
---

# LiveSP16 (`Live Sixteen`) — Master SSOT Architecture Atlas

> **Identity (`cmake/ProjectIdentity.cmake`):** `livesp16` · Display Name: `Live Sixteen` · App ID: `org.livesp16.app` · Version: `0.1.0`  
> **Upstream Lineage:** Active fork of `freesp16/freesp16` (`main` at `6e3cd3a`, plugin-tracks base `7a18247`, bootstrap `c2fc044`, Waves 1–5 `558a75b`, Waves 6–7 `5081430`).  
> **Target Silicon:** Pioneer DJ TORAIZ SP-16 — NXP i.MX6Q (`4× ARM Cortex-A9 @ 1.0 GHz`, NEON/VFPv3, `armel softfp <= GLIBC_2.13`), Vivante GC2000 `-fb` (`800×480 RGB565`, `SZ_16M` VRAM), Triple-SSI ALSA (`AK4458VN` + `AK4452` + `AK5386VT` + Prophet-6 DSF).  
> **Clean-Room Scope:** This Atlas resides strictly inside `projects/livesp16/docs/atlas/` (local workspace only) and is **never** exported to `community-export/` or the public `sp16-atlas` repository (`0% livesp16` leakage).

---

## 1. Navigation Map

| # | Atlas Chapter | Authoritative Scope | Machine-Readable Counterpart |
| :--- | :--- | :--- | :--- |
| **00** | **[Master Entrypoint](./INDEX.md)** | Identity, Wave `-1..8` history, system overview, and local MCP architecture. | [`livesp16-atlas-index.json`](./livesp16-atlas-index.json) |
| **01** | **[Module DAG & RT Runtime](./01-module-dag-and-runtime.md)** | 7-layer DAG (`4,212` include edges, `0` violations), `249` RT files (`0` `rt-lint` findings), 9 thread roles & SMP map, `RealtimeBridge`/`SwapTable`, `MidiEngine` bitmask hot-path. | `layers`, `runtimeThreads`, `bridge` |
| **02** | **[Audio, DSP & Plugin Hosting](./02-audio-dsp-and-plugins.md)** | Triple-SSI ALSA, `AnalogFilterSlot` (`RED-01`), `NestedRackEngine` + `VoicePool48`, `ScatterEngine`, `LiveLooperEngine`, `Sequencer128`, Unified Plugin Host (`CLAP` + `LV2` zero-`lilv` + `Tier-S`), `ZynCatalog` (`42` plugins / `574` pages), `DspBudgetGovernor`, `ZynthianPathResolver`. | `audioSubsystems`, `pluginEngines`, `zynCatalog` |
| **03** | **[UI Screens, Rendering & Workflows](./03-ui-screens-and-workflows.md)** | All **46 registered screens** & **14 registered popups** (exact IDs, parents, tabs, components), Vivante `-fb` / `SoftRasterizer` / `GlesRenderer`, `MagneticDragLock` (`0.25x`), `SoftwareKeyboard`, `SystemStatusScreen` (3 tabs), and `WF-01..WF-15`. | `screens`, `popups`, `workflows` |
| **04** | **[HAL, Storage, Network & Formats](./04-hal-storage-network-and-formats.md)** | Hardware survival invariants (`H-05`, `INV-MS-BL`, `INV-MS-WDG`, `DSI-DEADLOCK`, `DSX1128`, `RX[5] bit 4`, `0..74` LEDs), `.sixteen` v5, `.prj`/`.wav.dat`, `.zss`, `.midnam`, `dr_flac`, `ProDjLinkService`, and `bootmenu` handoff contract. | `hardwareInvariants`, `fileFormats`, `network` |

### Linked Sovereign Vault & Governance Documents

- **Sovereign Pillar 3 Vault MOC:** [`projects/livesp16/knowledge-vault/_index.md`](../../knowledge-vault/_index.md)
- **Binding Rework Architecture ADR:** [`ADR-024`](../../knowledge-vault/03-architecture-decisions/ADR-024-livesp16-freesp16-rework-architecture.md) · [`ADR-LIVESP16-001`](../../knowledge-vault/03-architecture-decisions/adr-livesp16-001-fork-strategy-and-groovebox-architecture.md)
- **Playbook & Postmortem:** [`livesp16-groovebox-os-and-wsl2-softfp.md`](../../knowledge-vault/01-playbooks/livesp16-groovebox-os-and-wsl2-softfp.md) · [`PM-LIVESP16-001`](../../knowledge-vault/02-postmortems/pm-livesp16-001-softfp-abi-vram-sz16m-and-gpiodrv-traps.md)
- **Fork Root Docs:** [`README.md`](../../README.md) · [`CHANGELOG.md`](../../CHANGELOG.md) · [`ARCHITECTURE-VISION.md`](../ARCHITECTURE-VISION.md) · [`HARDWARE-INVARIANTS.md`](../HARDWARE-INVARIANTS.md) · [`FORK-STRATEGY.md`](../FORK-STRATEGY.md)

---

## 2. System Architecture Overview

```mermaid
flowchart TB
    BOOT["bootmenu (autoexec.bin, FAT32 USB)\nZero-Flash Handoff + /root/data Redirect"] -->|"exec in RAM disk"| APP["src/app (Composition Root)\nApp.cpp · Document.cpp · PluginAdapter.h · SystemTuning.cpp"]

    APP --> UI["src/ui (60 Hz Message Thread, Core 0)\n46 Screens · 14 Popups · MagneticDragLock · SoftwareKeyboard\nGlesRenderer (Vivante -fb <= 9.64 MiB) / SoftRasterizer"]
    APP --> PLAT["src/platform (imx6 / linux / host / common)\nAlsaOutput (Triple-SSI Unlinked) · Imx6Display · PanelLink · AnalogBoard · StripSource"]
    APP --> SRV["src/services (Non-RT Workers, Cores 0+3 / Core 1)\nPluginCoordinator (CLAP + LV2 zero-lilv + Tier-S) · ZynCatalog (42/574)\nNativeCodec v5 (.sixteen) · Sp16Import/Export · ZssImporter · dr_flac · ProDjLinkService"]
    APP --> IO["src/io (Device-Independent Surface)\nControlSurface · PadCurve · MidiService · ControllerHub"]
    APP --> ENG["src/engine (SCHED_FIFO 70, Core 1, rt-lint = 0)\nEngine · Mixer · AnalogFilterSlot (RED-01) · NestedRackEngine + VoicePool48\nScatterEngine · LiveLooperEngine · Sequencer128 · MidiEngine · DspBudgetGovernor"]

    UI -->|"SPSC 4096 (ParamChange / ObjectSwap / TransportCmd)"| BRIDGE["RealtimeBridge + SwapTable (19 Kinds) + RetireQueue (1024)"]
    IO -->|"MPSC 256 (TriggerNow, Pad/MIDI Hot Path)"| BRIDGE
    SRV -->|"Prepared ObjectSwaps (Samples / Plugins / Patterns)"| BRIDGE
    BRIDGE --> ENG
    ENG -->|"Triple-Buffered PlayheadFeed / MeterFeed / FxMeterFeed + SPSC EngineEvent"| UI

    PLAT -->|"SSI1 AK4458VN (16ch TDM) · SSI2 AK4452+AK5386VT · SSI3 Prophet-6 DSF"| ENG
    PLAT -->|"ECSPI1 CS1 (/dev/subucom_spi0.1) · /dev/cdc_spi2.0 · /dev/dac_spi4.0 · /dev/backlight"| IO

    CORE["src/core (Pure C++20, Zero JUCE)\nProject Model · ParamRegistry · Commands/Undo · Realtime (FPSCR.FZ|DN) · SpscQueue"]
    ENG --> CORE
    SRV --> CORE
    IO --> CORE
    UI --> CORE
    PLAT --> CORE
    APP --> CORE
```

---

## 3. Engineering Waves History (`Wave -1` through `Wave 8`)

| Wave | Commit / Status | Milestones Delivered |
| :--- | :--- | :--- |
| **Wave -1** | `6e3cd3a` / `c2fc044` | Fork bootstrap (`livesp16`, `Live Sixteen`, `org.livesp16.app`), upstream sync to `freesp16 @ 6e3cd3a`, clean-room fork governance, CMake identity rules, and `a306d92` test alignment. |
| **Wave 0** | `ADR-024` Sealed | Architecture decision record (`ADR-024`), `LIVESP16-PRD-REWORK-V1`, `LIVESP16-SPEC-TO-TEST-MATRIX`, `LIVESP16-USER-WORKFLOW-MATRIX` (`WF-01..WF-15`), VRAM (`<= 9.64 MiB <= SZ_16M`) & RAM (`<= 720 MiB`) ceilings. |
| **Wave 1** | `558a75b` | Bare-metal HAL safety & hardware parity: `RED-01` (Prophet-6 `180°` `invertReturn` + `PING LOOP` correlation + Mixer PDC + `DAC7811` `50 ms` slew), `RED-02` (`~GlesRenderer()` + `/dev/fb0` `FBIOPAN_DISPLAY(0,0)`), `RED-03`/`RED-09` (unlinked Triple-SSI ALSA + `IC5203` `LINE IN` + atomic `SSI3->SSI2->SSI1` teardown), `RED-07` (`/dev/backlight` `0x40047000`), `RED-08` (`FPSCR.FZ|DN` + UI-aware `LoadMeter`), `H-05` write-only GPIO RAM shadows, `PNL-06` (`USB STOP`), `TCH-03` (touch calibration). |
| **Wave 2** | `558a75b` | Core Groovebox RT engines: `NestedRackEngine` (`4×16 = 64` cells) + `VoicePool48` (Idle-Sleep `<= -90 dBFS`, `KickSub` protection), `DspBudgetGovernor` (`80%` ceiling, `INV-LTG-09`), `ScatterEngine` (`<= 1.75 MiB`, `16` patterns), `LiveLooperEngine` (`<= 64 MiB`, `QREC`, `8`-layer undo, Auto-Slice), `Sequencer128` (`128` steps, `8×` Motion, `Split 8+8` `ClipMatrix`), `dr_flac` MIT read-only FLAC import, `ProDjLinkService` (`UDP 50000-50002`, `20808` Link). |
| **Wave 3** | `558a75b` | Unified Plugin Hosting & Zynthian Oram portability: `PluginCoordinator`, `ClapHost` (`org.sixteen.screen/1`), `Lv2HostAdapter` (zero-`lilv`, `LV2_Worker` Core 1, `jalv -D`, `2 ms` micro-fade), `ZynthianPathResolver` (no `unshare -m`, CWE-22 jail), `ZynCatalog` (`42` plugins / `574` 6-encoder pages), `TierSNativeEngines` (`Acid303`, `MacroOsc`, `DrumSynth808909`, `AirwindowsCoreFx`, headless `FluidSynth`/`Sfizz` hooks), `MidnamParser` (XXE-hardened), `ZssImporter`. |
| **Wave 4–5** | `558a75b` | Groovebox & Diagnostic UI: `NestedRackScreen` (5-axis L1/L2 disambiguation + 1-tap Panic), `PluginScreen` (CLAP/LV2/Tier-S + `BAR 1..4` page banks + 5 popups), `ScatterScreen`, `MotionScreen`, `SystemStatusScreen` (`utility.status` 3 tabs), `TouchCalibrationView`, `MagneticDragLock` (`0.25x` Fine-Scrub), `BrowseScreen` -> `SoftwareKeyboard` OSK, `Split 8+8` Home layout. |
| **Wave 6–7** | `5081430` | CI & runtime hardening, Tier-S 6-encoder knob wiring, L3 Wire-to-Glass UI test coverage, boundary fuzzing (`NaN`/overflow/CWE-22/corrupt media), and L4 Mutation Testing (`100%` mutants killed), `check-deps.py = 0`, `rt-lint.py = 0`. |
| **Wave 8** | Active | SSOT Architecture Atlas (`projects/livesp16/docs/atlas/` + `livesp16-atlas-index.json`), Sovereign Vault sync, local-only `sp16-atlas` MCP extension design (zero `community-export/` leakage), and final verification gates. |

---

## 4. Verification Snapshot (Live Codebase Parity)

| Gate / Metric | Verified Command / Source | Verified Value |
| :--- | :--- | :--- |
| **Layer DAG Integrity** | `python projects/livesp16/tools/check-deps.py` | `4,212` include edges checked, **`0` violations** |
| **Real-Time Lint (`src/engine/`)** | `python projects/livesp16/tools/rt-lint.py` | `249` RT files (`45,535` lines), **`0` findings** |
| **Registered UI Screens** | `APP_REGISTER_SCREEN` across `src/ui/screens/` | **`46` screens** (expanded from `41` baseline in Waves 5–7) |
| **Registered UI Popups** | `APP_REGISTER_POPUP` across `src/ui/screens/` | **`14` popups** (expanded from `13` baseline in Waves 5–7) |
| **Precomputed Zynthian Catalog** | `resources/plugins/zyn-catalog.json` + `zyn-ui-pages.json` | **`42` plugins** / **`574` 6-encoder pages** |
| **Native Project Schema** | `src/services/store/Migrations.h` (`kSchemaVersion`) | **Schema `v5`** (`.sixteen` bundle + `v1 -> v5` migration chain) |
| **Clean-Room Isolation** | `public-exporter.js` (`FORBIDDEN_FORK_REFERENCE`) | **`0%`** LiveSP16 references in `community-export/` |
