---
id: livesp16-atlas-index
title: "LiveSP16 (Live Sixteen) v0.0.1 — Master SSOT Architecture Atlas"
version: "0.0.1"
app_id: "org.livesp16.app"
upstream_base: "freesp16/freesp16 @ 399e516 (selective sync, excl. ea2a485)"
license: "AGPL-3.0-only"
git_commit: "7c0cd0b4b368"
status: active
date: "2026-12-10"
clean_room_policy: "INV-FW-03"
---

# LiveSP16 (`Live Sixteen`) `v0.0.1` — Master SSOT Architecture Atlas

> **Identity ([`CMakeLists.txt`](../../CMakeLists.txt)):** `livesp16` · Display Name: `Live Sixteen` · App ID: `org.livesp16.app` · Version: **`0.0.1`** · License: **`AGPL-3.0-only`** ([`LICENSE`](../../LICENSE) · [`LICENSING.md`](../../LICENSING.md) · [`CHANGELOG.md`](../../CHANGELOG.md))  
> **Architecture & Upstream Lineage:** Pure **C++20 (`0% JUCE`, `19` `src/` modules)** downstream fork of [`freesp16/freesp16`](https://github.com/freesp16/freesp16) `v2`, selectively synced through `0.2.3 @ 399e516` (**excluding `ea2a485`** to retain stock `ChannelStrip` proportions), hardened with **Ola 1.5 (`H-1..H-10`)** and hardware fixes (`8d0d2ad7` + `bootmenu 1.3.0`); legacy JUCE `v1` archived on `archive/v1-juce` / `v1-legacy-8a437bf`, see [`FORK-STRATEGY.md`](../FORK-STRATEGY.md).  
> **Unified Atlas v2 Alignment:** Target `B` (`livesp16`) of [`ADR-025`](../../../../docs/00-inception/ADR-025-unified-sp16-atlas-v2.md), backed by the AST/corpus index under `dist/livesp16-atlas/index/` (`livesp16-manifest.json`, synchronized `7c0cd0b4b368` via `build-livesp16-corpus.py`, status **`FRESH`**) and compatible with [`sp16-hal`](../../../sp16-hal/README.md) ([`ADR-026`](../../../../docs/00-inception/ADR-026-universal-sp16-hal-architecture.md)).  
> **Target Silicon:** Pioneer DJ TORAIZ SP-16 — NXP `i.MX6Quad` (`MCIMX6Q5EYM10AD`, `4× ARM Cortex-A9`, `VFPv3-D32 + NEON` with `FPSCR.FZ | DN`, `armel softfp <= GLIBC_2.13`, `Linux 3.0.101`, `1 GiB` DDR3, `0` swap), Vivante `GC2000` `-fb` (`800×480 RGB565`, `SZ_16M` VRAM, `/dev/backlight` `156:0`), Triple-SSI ALSA (`AK4458VN` + `AK4452` + `AK5386VT` + Prophet-6 DSF `returnGain = 2.1672f`, `DAC7811` LUT + `50 ms` slew).

---

## 1. Navigation Map

| # | Atlas Chapter | Authoritative Scope (`livesp16 v0.0.1`) | Machine Index (`livesp16-atlas-index.json`) |
| :--- | :--- | :--- | :--- |
| **00** | **[Master Entrypoint](./INDEX.md)** | Identity (`0.0.1`), `0% JUCE` C++20 `19`-module topology (`+ src/presets/`), corpus baseline & Wave 1B status, and navigation. | [`livesp16-atlas-index.json`](./livesp16-atlas-index.json) |
| **01** | **[Module DAG & RT Runtime](./01-module-dag-and-runtime.md)** | `19`-module DAG (`tools/lint/check-deps.py`), RT-lint rules (`tools/lint/rt-lint.py`), `18` `base::threads::Role` threads & SMP map, `ForkJoin` (`H-7` idle-skip), `EngineBridge` (`SPSC 4096` + `MPSC 256` + `RetireQueue 1024`, `12` `InstallKind`s), `FPSCR.FZ \| DN`, `MidiStage`. | `layers`, `threads` |
| **02** | **[Audio, DSP & CLAP Hosting](./02-audio-dsp-and-plugins.md)** | `CodecGroup` Triple-SSI ALSA (`MMAP_INTERLEAVED` + `CODECMAP_NEON` + `RED-09`), `AnalogFilterSlot` (`0.5f`/`2.1672f` unity gain, `804`-frame crossfade, `DAC7811` LUT + `50 ms` slew, minimal-indispensable-delay), `Engine` 14-step block, `dsp/`, `fx/`, external **CLAP** (`sp16plugins` SPEC 0.2, `org.sixteen.screen/1` & `/2`) + `src/presets/`. | `audio`, `plugins`, `zyn_catalog` |
| **03** | **[UI Screens, Rendering & Workflows](./03-ui-screens-and-workflows.md)** | **`61` screen records (`53` unique IDs + `utility` hub = `54` UI screens)** including `device.matrix` (`BUSES`) & `device.fx`, **`42` registered popups**, **`94` params**, `PR-D2` Pioneer Rigid Design System (`TORAIZ PRO STUDIO`, `ThemeStyle`, `4 lpx` grid, `FolderTabs`), `GlesRenderer` (`3`-slot VBO ring `<= 768 KiB`), `StatusRow` (`OFF / DSP / CPU / BOTH`), and `WF-01..WF-15` + `WF-D2-01..WF-D2-18`, plus the U1-U5 code-first audit (`HEAD 169656b1`: 3-limiter map, `UI-P1-01`/`UI-P1-02`, `UTILITY` NO-OP rows, Ola F backlog). | `screens`, `popups`, `workflows` |
| **04** | **[HAL, Storage, Network & Formats](./04-hal-storage-network-and-formats.md)** | Hardware survival invariants (`H-05`, `ERR-11`, `ERR-12`, `INV-MS-BL` `/dev/backlight` `156:0`, `INV-MS-WDG`, `CDC-SPI-32`, `RED-01/02/08/09`), `H-1..H-10` hardening, `.sixteen` CBOR (`AtomicWriter` `Mode::Fat` + `EROFS`), `PresetFiles`, `.prj`/`.wav.dat`, `USB MASS STORAGE MODE`, `ProDjLinkListener`, `bootmenu 1.3.0` (`rc=76`), CI `H-4` / `PR-E1A`, `PR-E1B-1` & `PR-E1B-2` (`APP_TSAN`, `RelSan`, `clang-tidy`, blocking `scripts/ci-audit.sh`). | `invariants`, `formats`, `network` |
| **05** | **[SSOT State Machines, 19-Module Dataflow Graph & Anti-Patch Contract](./05-ssot-state-machines-and-anti-patch-contract.md)** | Canonical 4-owner SSOT architecture, 19-module state inventory (W1..W9), verified SSOT gap registry — **SSOT-01..SSOT-10 ALL CLOSED via PR #117–#122 (`5c6dca44..ee33cb0a`)** with per-gap `file:line` closure evidence, post-campaign W1..W9 ECO-Go re-audit (**`0` P0 SSOT gaps remaining**) + lateral-bug backlog (BL-01..BL-11 + deferred `PR-UX-MIXER-NAV`), permanent anti-patch engineering contract (5 rules + Pre-PR checklist), and the planned-vs-executed wiring roadmap (§6.1). Audit commit `e3bbd3a9`; closure HEAD `ee33cb0a`. | `ssot_state_machines` |

### Linked Governance & Hardware Documents

- **Developer SSOT Handbook:** [`DEVELOPER-SSOT-GUIDE.md`](../DEVELOPER-SSOT-GUIDE.md) — practical anti-patch recipes for maintaining SP16:LIVE without shadow states or patches: the 4 canonical SSOT owners (Model/CommandBus, Engine RT & sleep FSMs, UiState/GuiHost/UiSync, `ShellPort::isGlobalRackView()`), six how-to recipes, the Anti-Patch PR Checklist, and the WSL2 (`D:\`, `ulimit -c 0`) + 16/16 CI verification workflow.
- **Fork Governance & Install:** [`README.md`](../../README.md) · [`CHANGELOG.md`](../../CHANGELOG.md) · [`FORK-STRATEGY.md`](../FORK-STRATEGY.md) · [`USB-INSTALL-GUIDE.md`](../USB-INSTALL-GUIDE.md) · [`HARDWARE-INVARIANTS.md`](../HARDWARE-INVARIANTS.md) · [`HARDWARE-BURNIN-CHECKLIST.md`](../HARDWARE-BURNIN-CHECKLIST.md) · [`sp16plugins-compliance.md`](../sp16plugins-compliance.md)
- **Unified Atlas v2 & Universal HAL ADRs:** [`ADR-025`](../../../../docs/00-inception/ADR-025-unified-sp16-atlas-v2.md) · [`ADR-026`](../../../../docs/00-inception/ADR-026-universal-sp16-hal-architecture.md) · [`sp16-hal README`](../../../sp16-hal/README.md)
- **Local Sovereign Vault:** [`_index.md`](../../knowledge-vault/_index.md) · [`livesp16-v2-build-hardware-safety-and-upstream-sync.md`](../../knowledge-vault/01-playbooks/livesp16-v2-build-hardware-safety-and-upstream-sync.md) · [`ADR-LIVESP16-002`](../../knowledge-vault/03-architecture-decisions/adr-livesp16-002-v2-zero-juce-two-layer-and-device-chain.md) · [`PM-LIVESP16-001`](../../knowledge-vault/02-postmortems/pm-livesp16-001-softfp-abi-vram-sz16m-and-gpiodrv-traps.md) · [`PM-LIVESP16-003`](../../knowledge-vault/02-postmortems/pm-livesp16-003-alsa-mmap-start-exit-deadlock-and-dropbear-v052.md) · [`99-archive/_index.md`](../../knowledge-vault/99-archive/_index.md)

---

## 2. System Architecture Overview (`19` C++20 Modules, `0% JUCE`)

```mermaid
flowchart TB
    BM["bootmenu 1.3.0 (autoexec.bin, FAT32 USB)\nRAM Copy + /root/data Redirect + rc=76 Standby"] -->|"exec armel softfp"| APP["app\nBootstrap · Loop · EngineHost · GuiHost · MidiHost · PluginHost · StandbyHandoff"]

    APP --> GUI["gui (1280x768 -> 800x480)\n61 Screen Records (53 IDs + utility) · 42 Popups · FolderTabs · TORAIZ PRO STUDIO\nGlesRenderer (VBO3) / SoftRasterizer / OffscreenRenderer"]
    APP --> SURF["surface\nInputRouter · PadModes · StepKeys · LampRules"]
    APP --> DOM["domain\nPerformer · EngineSync · PadTriggers · Recorder · FxPresets · PowerPolicy"]
    APP --> PLAT["platform/* (imx6 / linux / headless / shared)\nCodecGroup · Imx6Display (/dev/backlight 156:0) · PanelLink · CdcStrip · AnalogLoop · UsbGadget"]
    APP --> SRV["services\nBundle (.sixteen CBOR) · AtomicWriter (FAT/EROFS) · Sp16Import/Export (.prj) · Decoder"]
    APP --> PLUG["plugin (sp16plugins SPEC 0.2)\nCLAP Host (DsoRegistry · InstanceProcess · org.sixteen.screen/1 & /2 · Scanner)"]
    APP --> PRES["presets\nPresetFiles (Presets/Plugins & Presets/FX)"]
    APP --> AUDIO["audio\nDeviceManager · RoutingMatrix · SecondaryBridge · MasterRateConverter"]
    APP --> MIDI["midi & sync\nPortManager · Writer · DinBudget · ProDjLinkListener (UDP 50000-50002)"]

    PLUG --> PRES
    DOM --> PRES
    DOM -->|"EngineBridge (SPSC 4096 / RetireQueue 1024, 12 InstallKinds)"| ENG["engine (SCHED_FIFO 80, rt-lint = 0)\nEngine (14-step block) · Mixer · AnalogFilterSlot · Sequencer · LiveSampler · MidiStage · ForkJoin"]
    SURF -->|"MPSC 256 (LiveNote fast-path)"| ENG
    ENG -->|"SeqLock UiFeed + SPSC 1024 EventQueue"| GUI

    ENG --> FX["fx (34 slots + Plugin FX wrapper)"]
    ENG --> DSP["dsp (ASRC/ZDF/Stretch)"]
    ENG --> EDIT["edit & params (94 params) & model"]
    PLAT --> HAL["hal (platform-neutral traits)"]
    HAL --> BASE["base + base/os (Threads/RT/FPSCR.FZ|DN/POSIX/Linux)"]
```

---

## 3. Verified Corpus & Quality Gate Snapshot (`livesp16-manifest.json` Baseline)

Every AST metric below is synchronized with `dist/livesp16-atlas/index/livesp16-manifest.json` (`schemaVersion: "2.0.0"`, `two-layer` HEAD `gitCommit: "7c0cd0b4b368"` after PR #52 `PR-E1B-2`, `ATLAS-SYNC` status **`FRESH`**):

| Metric / Verification Gate | Authoritative Source | Status / Value |
| :--- | :--- | :--- |
| **Project Version & License** | [`CMakeLists.txt`](../../CMakeLists.txt) | `livesp16` **`0.0.1`**, `AGPL-3.0-only`, C++20, **`0% JUCE`** (`H-10`) |
| **Module DAG Architecture** | [`tools/lint/check-deps.py`](../../tools/lint/check-deps.py) | **`19`** `src/` modules (`18` baseline + `src/presets/`), `0` violations |
| **Indexed Source & Test Files** | `dist/livesp16-atlas/index/livesp16-manifest.json` (`7c0cd0b4b368`) | **`1,030`** src (`469 .cpp` + `561 .h`) · **`388`** test files · **`290,752`** LOC |
| **Indexed Symbols & Graph** | `dist/livesp16-atlas/index/livesp16-manifest.json` (`7c0cd0b4b368`) | **`10,278`** functions · **`1,768`** classes/structs/enums · **`13,237`** callgraph edges · **`379`** hwXrefs |
| **UI Screens, Popups & Params** | `dist/livesp16-atlas/index/livesp16-ui-and-params-map.json` | **`60`** screen records (**`52`** unique IDs + `utility` hub) · **`42`** popups · **`94`** catalogued params |
| **Plugin Architecture** | `src/plugin/`, `src/presets/`, [`sp16plugins-compliance.md`](../sp16plugins-compliance.md) | External **CLAP** host (**`sp16plugins` SPEC 0.2**, `org.sixteen.screen/1` & `/2`, `PresetFiles`); `zynCatalog` = `0` |
| **Network Sync Status** | [`ProDjLink.h`](../../src/sync/ProDjLink.h) & [`MidiHost.h`](../../src/app/MidiHost.h) | Passive **Pro DJ Link** (`UDP 50000-50002`); **Ableton Link = `future_roadmap`** |
| **HAL Migration Path** | [`ADR-026`](../../../../docs/00-inception/ADR-026-universal-sp16-hal-architecture.md) | `src/platform/imx6/` currently implements direct syscalls; migration to [`sp16-hal`](../../../sp16-hal/README.md) (`libsp16_hal.a`) is a planned optional follow-up |
