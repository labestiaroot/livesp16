---
id: threat-model-v4
status: approved
target: livesp16-v4-two-layer
version: 4.2.0
date: 2026-12-04
author: security-director (red-team-critic)
tier: Tier 1
branch: docs/twl-00-inception-two-layer
pr: PR-TWL-00
supersedes: docs/00-inception/THREAT-MODEL-V3.0.md
invariants_enforced:
  - INV-FW-03
  - INV-MS-BL
  - INV-MS-WDG
  - H-05
  - ERR-11
  - ERR-12
  - RED-01
  - RED-02
  - RED-08
  - RED-09
  - H-1
  - H-3
  - H-9
  - H-10
sanitization_policy: "Strict INV-FW-03 clean-room hygiene: zero dm-crypt key material/filenames, zero RFC 1918 private IPs, zero host absolute paths"
---

# Threat Model & Adversarial Security Specification v4.2 (`SP16:LIVE` Two-Layer OS, Device Chain & Studio DSP)

> **Estado:** `SELLADO FORMAL (Wave 0 / PR-TWL-00 — Especificación Vinculante)`
> **Alcance:** `projects/livesp16/` (`AGPL-3.0-only`, C++20, `0% JUCE`, `SP16:LIVE` Two-Layer `16×16`, `DeviceChain` + 8 Studio DSP Devices, CLAP Hosting SPEC 0.2, Hardware Target `NXP i.MX6Quad` `Linux 3.0.101-2790-gc248ed7 #4 SMP PREEMPT`).
> **Referencias Base:** [`docs/HARDWARE-INVARIANTS.md`](../HARDWARE-INVARIANTS.md) · [`docs/sp16plugins-compliance.md`](../sp16plugins-compliance.md) · [`docs/atlas/INDEX.md`](../atlas/INDEX.md) · `PRD-SP16-LIVE-V4.md` · `ADR-V4-01..04`.
> **Higiene Clean-Room (`INV-FW-03`):** Cero nombres o bytes de llaves `dm-crypt`, cero direcciones IP privadas RFC 1918 literales (usar `${SP16_IP}` o rango link-local RFC 3927 de `bootmenu`), cero rutas absolutas del host de desarrollo (usar `${WORKSPACE_ROOT}` o rutas relativas al repositorio).

---

## 1. Superficie de Ataque v4.2 (`Two-Layer OS` + `DeviceChain` + `Studio DSP`)

La evolución de `livesp16` hacia **v4.2** amplía la superficie de ataque en cuatro planos concurrentes sobre hardware embebido sin swap (`1 GiB DDR3`, `RSS < 300 MB`, `mlock <= 128 MB`, periodo ALSA `128×3` = `2.90 ms`):

1. **Modelo Two-Layer `16×16` y Pools Compartidos:** `16` Racks/Escenas × `16` Tracks (`activePattern[16][16]` + `queuedPattern[16][16]`), `GlobalVoicePool(48)`, `SamplePool` (`<= 150 MB`), `DevicePool` (`<= 40 MB`) y `ForkJoin` por rack (`Core 1` + `Core 3`).
2. **Arquitectura `DeviceChain` Universal y Sidechain Inter-Bus:** Cadenas en 4 ámbitos (**Track** `<= 6` slots, **Rack Bus** `<= 4` slots, **Send A/B** `<= 4` slots, **Main/Master** `<= 6` slots) con 8 Studio DSP nativos (`StudioComp` con Sidechain real, `ParametricEQ` EQ-5/EQ-8, `AutoFilter` ZDF/Ladder, `Saturator` `2×` OS, `MultiDelay` 6 modos, `MultiReverb` 6 modos con `Shimmer`/`Freeze`, `Utility`, `MasterLimiter`), plugins externos **CLAP** (`src/plugin/clap/`, `src/plugin/scan/`) y **Prophet-6 Analog Filter** (`src/engine/afs/`).
3. **Persistencia Multi-Formato y Media Desmontable:** Bundles `.sixteen` CBOR (`src/services/store/Bundle.cpp`, `Cbor.cpp`, `AtomicWriter.cpp`), importación/exportación `.prj`/`.tpkg`/`.scn` (`src/services/interop/sp16/`), muestras `.wav`/`.aif`/`.flac` + sidecars `.wav.dat` (`src/services/library/`), y operación `BROWSE DELETE` (`src/app/views/track/Browse.cpp`).
4. **Superficie Hardware, Red y Modos de Ejecución:** Dispositivos `/dev/gpiodrv`, `/dev/subucom_spi0.1`, `/dev/cdc_spi2.0`, `/dev/dac_spi4.0`, `/dev/backlight`, `/dev/din_midi`, `/dev/watchdog`, Triple-SSI ALSA, Vivante `GC2000` (`galcore`), USB Gadget (`g_midi2` ↔ `g_mass_storage2`), Ethernet `ProDjLinkListener` (`UDP 50000–50002`), `Ableton Link` (`UDP 20808` deshabilitado) y precedencia `LIVESP16_DEV_MODE=0` (`src/app/Settings.cpp`).

---

## 2. Fronteras de Confianza (`Trust Boundaries`)

```mermaid
flowchart TB
    subgraph TB1["TB-1: Almacenamiento Externo FAT32 / eMMC (No Confiable / EROFS)"]
        USB["USB Stick FAT32 & eMMC\n.sixteen CBOR / .prj / .tpkg / .wav / .flac / .dat\nAtomicWriter Mode::Fat + H-9 (<256 MiB RO)"]
    end

    subgraph TB2["TB-2: Plugins Externos CLAP (Código Nativo No Confiable)"]
        SCAN["Scanner + ElfCheck + Probe (Out-of-Process)\nDsoRegistry::acquire() -> dlopen()"]
        CLAP["Instancias .clap + StateStore (.clapstate <= 64 MiB)"]
    end

    subgraph TB3["TB-3: Red & MIDI (Pares LAN / Controladores Externos)"]
        PDJL["ProDjLinkListener (Core 2, SCHED_OTHER)\nUDP 50000-50002 | UDP 20808 OFF"]
        MIDI["DIN MIDI (hw:3,0 / /dev/din_midi 155:0)\nUSB Gadget (g_midi2 ↔ g_mass_storage2)"]
    end

    subgraph TB4["TB-4: Frontera Non-RT (Core 0) vs Audio/DSP RT (Core 1 & Core 3)"]
        MSG["Message / UI Thread (Core 0, GLES2 <= 25%)\nModel, DAG Validator, File I/O, Telemetry /tmp"]
        RT["Audio Core 1 (FIFO 80) + ForkJoin Core 3 (FIFO 79)\nDevicePool, GlobalVoicePool(48), FPSCR.FZ|DN"]
    end

    subgraph TB5["TB-5: Periféricos i.MX6Q, Kernel 3.0.101 & Privilegios"]
        HW["/dev/gpiodrv (O_WRONLY H-05) | ERR-11 pin 133=0\nERR-12 MCL_CURRENT | /dev/backlight 156:0\n/dev/watchdog PROHIBIDO | Zero-Flash NAND"]
        DEV["Settings::mergeEnvironment H-3\nLIVESP16_DEV_MODE=0 -> DevConsole OFF"]
    end

    USB -->|"Cbor / ValueTree / StockZip / SamplePool"| MSG
    SCAN -->|"Validación ABI + Confinamiento Ruta"| CLAP
    CLAP -->|"SPSC Params + Audio Buffers + FPSCR Guard"| RT
    PDJL -->|"BPM / BeatGrid acotados"| MSG
    MIDI -->|"SysEx 256B / NoteEvent"| RT
    MSG -->|"Snapshots Atómicos + RetireQueue Lock-Free"| RT
    RT -->|"Triple-SSI Slave-First RED-09 + DAC7811 RED-01"| HW
    USB -->|"livesp16.conf / preferences.json"| DEV
```

### 2.1 Inventario Detallado de Fronteras de Confianza

| ID | Frontera | Activos / Flujos que Cruza | Supuestos de Amenaza y Fallos Críticos |
| :--- | :--- | :--- | :--- |
| **`TB-1`** | **USB FAT32 / eMMC Interno ↔ Servicios de Almacenamiento** | `.sixteen` CBOR (`manifest.cbor`, `project.cbor`, `scene-01..16.cbor`), `.prj` (`vltrgzip`), `.tpkg`/`.scn`, `.wav`/`.aif`/`.flac`, `.wav.dat`, `.clapstate`, `.preset`, `BROWSE DELETE`. | Media física hostil o corrupta por desconexión en caliente (`FAT-fs: fat_free_clusters`, `EROFS`, `EIO`), bombas de descompresión/CBOR, traversal en rutas de zip/manifest, symlinks en volúmenes POSIX (`CWE-59`), y agotamiento de eMMC (`< 256 MiB` `H-9`). |
| **`TB-2`** | **Host `livesp16` ↔ DSOs CLAP Externos** | `Scanner::findBinaries()`, `ElfCheck::checkCompatible()`, `Probe` (subproceso con timeout), `DsoRegistry::acquire()` (`DynLib::open`), `Instance::process()`, `StateStore`. | Un binario `.clap` provisto por usuario/stick ejecuta código nativo en el espacio de direcciones de `livesp16`. Riesgos: carga de `.so` arbitrario fuera de rutas permitidas (`CWE-22`), cambio TOCTOU post-`Probe` (`CWE-367`), `NaN`/`Inf` inyectados al bus RT, limpieza de bits `FPSCR.FZ|DN`, asignaciones/locks RT o `hardfp` ABI break. |
| **`TB-3`** | **LAN Ethernet / MIDI ↔ Sync y Engine** | `ProDjLinkListener` (`UDP 50000–50002` en `Core 2`), `Ableton Link` (`UDP 20808` no implementado), `eth0:16` link-local de `bootmenu` (RFC 3927), DIN MIDI (`hw:3,0`, `/dev/din_midi` `155:0`), USB-B (`g_midi2.ko` ↔ `g_mass_storage2.ko`). | Tramas UDP sin autenticación en LAN de cabina/festival (`CWE-20`, `CWE-345`, `CWE-400`), posible exposición accidental de `UDP 20808` (`SP16_HAL_ERR_UNSUPPORTED`), inundación SysEx/CC, cambio de gadget USB en medio de transferencia o transporte activo (`UsbGadget`). |
| **`TB-4`** | **UI / Message Thread (`Core 0`) ↔ Audio / DSP RT (`Core 1` / `Core 3`)** | `EngineBridge`, `RoutingMatrix`, `SceneImage`, `DevicePool`, `GlobalVoicePool(48)`, `RetireQueue`, `Audio` (`SCHED_FIFO 80`), `ForkJoin` (`SCHED_FIFO 79`), `Telemetry` (`/tmp/livesp16/telemetry.json` `H-6`). | Condiciones de carrera en reordenamiento/hot-swap de `DeviceChain` o cambio de algoritmo `MultiDelay`/`MultiReverb`, ciclos de Sidechain inter-bus (`CWE-674`), `NaN`/subnormales en DSP, agotamiento de pool/XRUNs bajo `16×16`, asignación en heap RT (`APP_RT_CHECKS=ON`). |
| **`TB-5`** | **Proceso `livesp16` ↔ Kernel `3.0.101`, Silicio i.MX6Q y `DEV_MODE`** | `/dev/gpiodrv`, `/dev/subucom_spi0.1`, `/dev/cdc_spi2.0`, `/dev/dac_spi4.0`, `/dev/backlight`, `/dev/din_midi`, `/dev/watchdog`, `/dev/fb0`/`/dev/fb1`, `galcore`, Triple-SSI, `NAND`/`eMMC` (`Zero-Flash`), `app::Settings` (`H-3`). | Pérdida instantánea de energía (`H-05` lectura pin `93`), Kernel `Oops` (`/sys/class/backlight/backlight*`), deadlock permanente `mmap_sem` (`ERR-12` `MCL_FUTURE`), bloqueo `2,000 ms` SPI (`0x40017006UL`), colisión `ioctl` `0x40047000` (`156:0` vs `155:0`), bypass de `LIVESP16_DEV_MODE=0` habilitando `DevConsole` en producción. |

---

## 3. Matriz de Amenazas STRIDE + CWE

| ID | Categoría STRIDE | CWE | Superficie / Archivo Afectado | Vector de Ataque / Escenario de Falla | Impacto Técnico y Operativo | Severidad (CVSS v3.1) | Control Obligatorio |
| :--- | :--- | :--- | :--- | :--- | :--- | :---: | :--- |
| **`TM-V4-01`** | Tampering / DoS | `CWE-674`, `CWE-835` | `DeviceChain`, `StudioComp`, `AutoFilter`, `MultiReverb`, `RoutingMatrix` | Configuración directa (UI/MIDI/CBOR) de ciclo Sidechain: `Track A ↔ Track B`, `Track -> Rack Bus -> Track`, `Send A -> Send A`, o `Master -> Track`. | Recursión infinita en grafo de evaluación (`CWE-674`), lectura de puntero stale o retroalimentación de ganancia positiva (`CWE-835`) con saturación destructiva y XRUN en `Core 1`. | **High (7.8)** | `CTRL-TWL-01` |
| **`TM-V4-02`** | DoS / Integrity | `CWE-20`, `CWE-369`, `CWE-400` | `src/fx/`, `src/dsp/kernels/delay_kernels.h` (incl. L514), `StudioComp`, `ParametricEQ`, `AutoFilter`, `Saturator`, `MultiDelay`, `MultiReverb`, `Utility`, `MasterLimiter` | Inyección de parámetros negativos, `NaN`, `±Inf` o subnormales vía CBOR/CLAP/MIDI: `MultiDelay` `feedback > 1.0` o `time <= 0`; `MultiReverb` `Shimmer` `feedback >= 1.0` + `Freeze`; `ParametricEQ` `Q` extremo cerca de Nyquist (`tan(pi*f/fs) -> Inf`); `StudioComp` `ratio <= 0` / `attack == 0`; `AutoFilter` resonancia ZDF `>= 1.0`. | División por cero (`CWE-369`), estado `NaN` atrapado en lazos FDN-8 / IIR (`MultiReverb`/`ParametricEQ`), disparo de `> 120` ciclos por trampa subnormal en Cortex-A9 (`CWE-400`), explosión de amplitud al DAC (`AK4458`). | **High (7.5)** | `CTRL-TWL-02` |
| **`TM-V4-03`** | DoS | `CWE-400`, `CWE-770` | `DevicePool`, `GlobalVoicePool(48)`, `ForkJoin`, `RetireQueue`, `SamplePool` | Disparo simultáneo `16×16` (`256` tracks activos), cadenas llenas (`1,614` slots teóricos de `DeviceChain`), cambio rápido de algoritmos `MultiDelay`/`MultiReverb` agotando workspaces o `RetireQueue`. | Agotamiento de `DevicePool` (`<= 40 MB`) o `GlobalVoicePool(48)`, allocs en hilo RT (`APP_RT_CHECKS` crash), `RSS >= 300 MB` / OOM kill en equipo sin swap, o violación del presupuesto `Core 1 <= 70%` (`128×3`, `2.90 ms`) generando cascada de XRUNs. | **High (7.5)** | `CTRL-TWL-03` |
| **`TM-V4-04`** | Tampering / Memory Safety / DoS | `CWE-20`, `CWE-125`, `CWE-400`, `CWE-787`, `CWE-789` | `src/services/store/Cbor.cpp`, `Bundle.cpp`, `src/services/interop/sp16/Importer.cpp`, `ValueTreeCodec.cpp`, `StockZip.cpp`, `SamplePool.cpp` | Stick USB con `.sixteen` CBOR malicioso: mapa de `50,000` claves explotando verificación duplicada `O(n²)` (`Cbor.cpp:194-196`), array/map inflando memoria `~32×` (`Value`), índices `scene >= 16`/`track >= 16`/`pattern >= 16`/`step >= 64`/`deviceSlot >= 6`, `.prj` `OQ-02` corrupto, ZIP bomb o `SampleRef.id` inexistente/corrupto. | Bloqueo indefinido del hilo UI/open (`O(n²)`), OOM en `1 GiB` RAM, indexación fuera de límites (`CWE-125`/`CWE-787`) en arreglos fijos `16×16` o desreferencia nula en `SamplePool`. | **High (7.4)** | `CTRL-TWL-04` |
| **`TM-V4-05`** | Elevation of Privilege / Tampering | `CWE-22`, `CWE-367`, `CWE-426`, `CWE-829` | `src/plugin/clap/DsoRegistry.cpp`, `InstanceProcess.cpp`, `StateFiles.cpp`, `src/plugin/scan/Scanner.cpp`, `ElfCheck.cpp` | Ruta manipulada en `sp16-clap-cache` (`Scanner::loadCache()`) o proyecto `.sixteen` pasada directo a `DsoRegistry::acquire()` sin canonicalización de directorio CLAP (`CWE-22`); reemplazo TOCTOU del `.clap` entre `Probe` y `acquire()` (`CWE-367`); `.clap` retornando `NaN` o limpiando `FPSCR.FZ|DN`; `.clapstate > 64 MiB`. | Ejecución de código nativo arbitrario vía `dlopen()`, ABI panic por `hardfp`/`> GLIBC_2.13`, corrupción del bus de audio RT con `NaN`/denormales. | **Critical (8.1)** | `CTRL-TWL-05` |
| **`TM-V4-06`** | DoS / Data Loss | `CWE-362`, `CWE-404`, `CWE-59`, `CWE-755` | `src/services/store/AtomicWriter.cpp`, `Bundle.cpp`, `src/platform/imx6/system/Imx6Storage.cpp`, `src/app/views/track/Browse.cpp` | Extracción de USB durante guardado atómico (`FAT-fs` `EROFS`/`EIO`), escritura con eMMC `< 256 MiB` (`H-9`), `BROWSE DELETE` sobre muestra `.wav`/`.aif`/`.flac` + `.dat` en uso por `Role::Stream` (`PR-04`) o vía enlace simbólico fuera del root (`CWE-59`), o colisión de nombres `.tmp`. | Corrupción de cluster FAT32, bloqueo de UI ante `EROFS`, borrado de audio aún transmitiéndose desde disco (ruido/crash de streamer) o eliminación fuera de la carpeta autorizada. | **Medium (6.5)** | `CTRL-TWL-06` |
| **`TM-V4-07`** | Spoofing / DoS | `CWE-20`, `CWE-290`, `CWE-400` | `src/sync/ProDjLink.cpp`, `PdjlPackets.cpp`, `src/app/MidiHost.cpp`, `src/platform/imx6/io/UnitMidi.cpp`, `UsbGadget.cpp` | Paquetes UDP falsificados en puertos `50000–50002` con `BPM = 0 / NaN / 99999`, `beatInBar` inválido o ráfaga de IDs de dispositivo para agotar `kMaxDevices`; intento de enlace en `UDP 20808` (`Ableton Link`); ráfaga SysEx/CC MIDI hacia `MidiLearn` / `DeviceChain`; cambio de `UsbGadget` con host activo. | Secuestro o invalidación de `BeatGrid` en vivo, saturación de `Core 2`, fuga de socket no soportado (`20808`), o cuelgue de bus USB-B (`S2R72V27`). | **Medium (6.2)** | `CTRL-TWL-07` |
| **`TM-V4-08`** | Elevation of Privilege / Hardware Fault | `CWE-250`, `CWE-269`, `CWE-1188` | `src/app/Settings.cpp`, `DevConsole.cpp`, `src/platform/imx6/` (`CodecGroup`, `AnalogLoop`, `Imx6Display`, `PanelLink`, `CdcStrip`, `Imx6Power`) | Claves en `preferences.json` / `livesp16.conf` / proyecto (`devMode`, `settings.devMode`, `console`) intentando activar `DevConsole` bajo `LIVESP16_DEV_MODE=0` (`H-3`); lectura `read()` de pin `93` en `/dev/gpiodrv` (`H-05`); `pin 133 = 1` (`ERR-11`); `mlockall(MCL_FUTURE)` (`ERR-12`); acceso a `/sys/class/backlight/backlight*` o `0x40047000` sin `fstat`; `0x40017006UL` en `cdc_spi`; apertura `/dev/watchdog`; `snd_pcm_link()` o teardown master-first (`RED-09`); escritura en `/dev/mtd*`/`ubi*`/`mmcblk0*`. | Corte súbito de alimentación, Kernel `Oops`, deadlock permanente `D-state` en `galcore`/`imx-ssi`, bloqueo SPI `2,000 ms`, exposición de consola stdin en unidad de producción, o brick físico de NAND/uCOM. | **Critical (8.4)** | `CTRL-TWL-08` |
| **`TM-V4-09`** | Information Disclosure / Compliance | `CWE-200`, `CWE-798` | Todo `projects/livesp16/` (`src/`, `docs/`, `tests/`, `.github/`) | Inclusión accidental de nombres/bytes de llave `dm-crypt`, IPs RFC 1918 de laboratorio, rutas locales absolutas de desarrollador, dependencias `JUCE` (`H-10`), o violación de `AGPL-3.0-only` / `sp16plugins` SPEC 0.2. | Fuga de secretos clean-room (`INV-FW-03`), fallo de compuerta CI/exportación pública, o invalidez de cumplimiento de licencia. | **High (7.1)** | `CTRL-TWL-09` |

---

## 4. Controles Defensivos Obligatorios en Runtime y Diseño (`CTRL-TWL-01..09`)

### `CTRL-TWL-01` — Validador Topológico Anti-Ciclos para Sidechain y Cadenas (`ADR-V4-03`)
- **Orden Estricta de Buses (DAG):** El grafo de señal solo permite aristas hacia adelante en la jerarquía `Track(R, T) -> RackBus(R) -> SendBus(A|B) -> MainBus`. Cualquier fuente Sidechain de `StudioComp`, `AutoFilter` o duck interno de `MultiReverb` debe pertenecer a un nodo sin dependencia directa o transitiva sobre el nodo destino.
- **Validación en Hilo No-RT (`Kahn's Topological Sort`):** Antes de publicar cualquier snapshot hacia `RoutingMatrix` / `EngineBridge`, el hilo de mensaje ejecuta ordenamiento topológico determinista (`O(V + E)` sobre `<= 275` nodos, memoria estática preasignada). Si `visited < V`, la edición se **rechaza atómicamente** con error explícito en UI y sin tocar el estado RT.
- **Defensa en Profundidad en Carga y RT:** Al cargar `.sixteen` o `.prj`, toda ruta Sidechain cíclica o fuera de rango se desconecta (`SidechainSource::None`) con advertencia en `MigrationReport` / `DecodeReport`. En el motor RT, cada bus solo lee buffers de etapas ya evaluadas o taps de bloque previo de solo lectura con ganancia acotada, impidiendo recursión (`CWE-674`) o lazos de realimentación infinita (`CWE-835`).

### `CTRL-TWL-02` — Blindaje Numérico Studio DSP (`NaN` / `Inf` / Subnormal / Dominio)
- **FPU Hardware (`FPSCR.FZ | FPSCR.DN`):** Todo hilo RT/DSP (`Core 1` Audio, `Core 3` `ForkJoin` workers) y todo wrapper alrededor de callbacks externos CLAP (`Instance::process()`, `flushInstead()`, `resetNow()`) debe mantener `FPSCR = (FPSCR | (1u << 24) | (1u << 25))` (`0x63000010` en ARMv7).
- **Límites Físicos por Device (Clamping en Frontera de Parámetros y Coeficientes):**
  - `MultiDelay` (6 modos): `feedback` acotado estrictamente a `[0.0f, 0.99f]` (o `[0.0f, 0.995f]` solo con soft-saturator/limiter integrado en lazo `Tape`/`Dub`, nunca `>= 1.0f` lineal sin compresión de lazo); `delayMs` acotado a `[0.5f, maxWorkspaceMs]`; corregir la guarda invertida identificada en `src/dsp/kernels/delay_kernels.h:514` (`std::isnan(x) ? 0.0f : x`) durante Fase C.
  - `MultiReverb` (6 modos, `FDN-8` / `Dattorro`): `Shimmer` pitch-feedback `<= 0.92f`; `Decay` acotado a `[0.05f, 30.0f] s`; `Size`/`Diffusion` en `[0.05f, 1.0f]`; `Freeze` desactiva entrada nueva y normaliza matriz ortogonal Householder/Hadamard con fuga mínima anti-overflow.
  - `ParametricEQ` (`EQ-5`/`EQ-8` TPT/SVF): `freq` acotado a `[10.0f, 0.485f * fs]` (`~21,388 Hz` @ `44.1 kHz`) para impedir `tan(pi * f / fs) -> +Inf`; `Q` acotado a `[0.1f, 24.0f]`; `gainDb` en `[-24.0f, +24.0f]`.
  - `StudioComp`: `ratio` en `[1.0f, 100.0f]` (`Inf:1` representado por constante segura sin dividir por `0`); `thresholdDb` en `[-72.0f, 0.0f]`; `attackMs` `>= 0.05f`; `releaseMs` `>= 5.0f`; `makeupDb` en `[-24.0f, +24.0f]`; `lookahead` en `{0, 2} ms` dentro de ring preasignado.
  - `AutoFilter`: `cutoff` en `[15.0f, 0.48f * fs]`; `resonance` en `[0.0f, 0.98f]` (saturación ZDF en realimentación).
  - `Saturator`: `driveDb` en `[0.0f, 36.0f]`, DC-blocker obligatorio post-curva y filtro polifásico `2×` acotado.
  - `Utility`: `gainDb` en `[-inf, +24.0f]` (`amp <= 15.85f`), `width` en `[0.0f, 2.0f]`, `bassMonoHz` en `[50.0f, 250.0f]`.
  - `MasterLimiter`: `ceilingDb` en `[-12.0f, -0.3f]` (nunca `> 0.0 dBFS` hacia DAC), soft-clipper previo opcional + true-peak lookahead `1.5 ms`.
- **Sanitización de Salida & Auto-Reset:** Toda salida de Device y del bus `Main` pasa por verificación `std::isfinite`; si un bloque produce `NaN`/`Inf` (p.ej. desde un plugin CLAP o estado corrupto), el frame/bloque se silencia a `0.0f`, se reinician integradores/líneas de retardo del nodo afectado y se incrementa contador de telemetría no-RT sin propagar `NaN` a `AK4458`.

### `CTRL-TWL-03` — Presupuestos RT y Protección Contra Agotamiento de Pools (`16×16`)
- **Capacidad Preasignada Determinista:**
  - `GlobalVoicePool(48)` con política determinista de robo de voces (*steal oldest / quietest*) sin asignación de memoria.
  - `DevicePool <= 40 MB` con workspaces preasignados para instancias activas de `MultiDelay`/`MultiReverb` (crossfade `~10 ms` sobre buffer doble preasignado en instancia, `0` `malloc`/`new` en cambio de algoritmo).
  - `SamplePool <= 150 MB`, `RSS < 300 MB`, `mlock <= 128 MB`, `APP_RT_CHECKS=ON` en builds de verificación.
- **Idle-Sleep `-90 dBFS` & `ForkJoin` Skip (`H-7`):** Bitmasks `activeScenesMask` (16-bit) y `activeTracksMask[16]` (16×16-bit); Racks/Tracks/Sends por debajo de `-90 dBFS` tras cola declarada omiten DSP (`Core 1 S0 <= 2.0%`, `Core 3 S0 <= 0.2%`).
- **`DspBudgetGovernor` & Admisión Controlada:** En `Core 1` (`128×3` = `2.90 ms`), si la carga móvil supera `75–80%`, `DspBudgetGovernor` emite alerta en `StatusRow` y bloquea la adición de nuevos Devices pesados o desactiva colas no esenciales antes de entrar en XRUN. La `RetireQueue` lock-free tiene capacidad fija acotada y se drena en cada tick del hilo de mensaje; si se llena temporalmente, la UI pospone nuevas destrucciones hasta drenar.

### `CTRL-TWL-04` — Endurecimiento de Parsers `.sixteen` CBOR, `.prj` / `OQ-02`, `.tpkg` ZIP y `SamplePool`
- **`Cbor.cpp` Anti-DoS (`CWE-400` / `CWE-789`):**
  - Reemplazar la detección lineal `O(n²)` de claves duplicadas en mapas (`Cbor.cpp:194-196`) por verificación acotada (`Limits::maxMapEntries`, `Limits::maxArrayEntries`, `Limits::maxTotalValues` proporcional al tamaño del archivo) o ordenamiento/hash `O(n log n)` cuando `n > 32`.
  - Mantener `Limits::depth <= 64`, `manifest.cbor <= 1 MiB`, chunk `<= 64 MiB`, rechazo de longitudes indefinidas, tags `major 6`, bytes sobrantes y nombres de chunk con `/`, `\` o `.` inicial (`Bundle.cpp:117`).
- **Validación Estricta `16×16` y `SamplePool` (`ModelCodec` / `Importer`):**
  - Clamping o rechazo explícito de `sceneIdx in [0, 15]`, `trackIdx in [0, 15]`, `patternIdx in [0, 15]`, `stepIdx in [0, 63]`, `deviceSlot` dentro del límite del ámbito (`6`/`4`/`4`/`6`), parámetros numéricos finitos y `activePattern`/`queuedPattern` validados.
  - Todo `sampleId` referenciado por un Track o `OQ-02` slice debe existir en `SamplePool` o degradarse a estado `MissingSample` seguro (silencio sin punteros colgantes ni índices negativos).
- **`.prj` / `StockZip` / `.wav.dat`:** Preservar límites `kMaxPrjBytes = 64 MiB`, `kMaxZipEntries = 4096`, rechazo Zip64/cifrado/path-traversal (`isPlainEntryName()`), `limits.maxInflated` contra ZIP bombs (`ValueTreeCodec.cpp:465`), y `kMaxWavDatBytes = 64 KiB` (`StockDisk.h:34`).

### `CTRL-TWL-05` — Confinamiento de Rutas CLAP, Integridad TOCTOU y Sandboxing de Proceso (`sp16plugins` SPEC 0.2)
- **Confinamiento Canónico (`CWE-22`):** `Scanner::loadCache()` y `DsoRegistry::acquire(path)` deben validar que `fs::weakly_canonical(path)` resida estrictamente dentro de los directorios CLAP autorizados (`CLAP_PATH`, `~/.clap`, `/usr/lib/clap`, `/usr/local/lib/clap`, o `${BUNDLE_DIR}/plugins/` verificado), rechazando `..`, symlinks fuera de raíz y archivos no regulares.
- **Sello Anti-TOCTOU y Re-Validación (`CWE-367`):** `Scanner::probe()` calcula `SHA-256` del binario `.clap` tras `ElfCheck::checkCompatible()` (`ARM` `armel softfp`, `clap_entry` único exportado, `<= GLIBC_2.13`, sin `libstdc++`/`libgcc_s` dinámicos) y lo persiste en caché; `DsoRegistry::acquire()` verifica tamaño/mtime/SHA-256 + `ElfCheck` antes de `base::os::DynLib::open()`.
- **Aislamiento de Ejecución y Estado:** `Probe` corre en subproceso hijo con timeout (`Scanner.cpp:244-255`). `StateStore` confina nombres a `sha256:<64 hex>.clapstate` con límite `kMaxState = 64 MiB` y verificación de hash en lectura (`StateFiles.cpp:44-98`). `UserPresets` confina rutas por `SHA-256(pluginId)`. `Instance::process()` re-aplica `FPSCR.FZ|DN` y filtra `NaN`/`Inf` a la salida.

### `CTRL-TWL-06` — Persistencia Atómica FAT32, Manejo de `EROFS` y `BROWSE DELETE` Seguro (`H-1`, `H-9`)
- **Guardado Atómico (`AtomicWriter` `Mode::Fat` + `B.commit`):** Mantener `.tmp -> fsync -> rename -> fsync(dir)`, validación anti-traversal en lectura de `B.commit` (`AtomicWriter.cpp:147`), y retorno limpio ante `EROFS`/`EIO` sin colgar UI ni audio.
- **Protección eMMC `< 256 MiB` (`H-9`):** `Imx6Storage::internalWritable()` y `volumes()` marcan `readOnly = true` por debajo de `256 MiB` libres; la UI bloquea acciones destructivas/guardados en volúmenes RO antes de iniciar escritura.
- **`BROWSE DELETE` (`Browse.cpp`):** Antes de `fs::remove(file)` + `.dat`, verificar: (1) volumen escribible (`!readOnly`), (2) `fs::symlink_status` para rechazar symlinks que escapen de la raíz (`CWE-59`), (3) si la muestra está activa en `Role::Stream` (`PR-04`) o `PreviewService`, detener/liberar el descriptor de stream de forma determinista antes del borrado y manejar `EROFS`/`EBUSY` sin corromper la lista del navegador.

### `CTRL-TWL-07` — Blindaje de Red (`UDP 50000–50002`, `UDP 20808`) y MIDI / USB-B
- **`ProDjLinkListener` (`Core 2`):** Validar longitud mínima y firmas de protocolo (`PdjlPackets`), acotar `bpm` finito en `[20.0, 300.0]`, validar `beatInBar in [1, 4]`, limitar dispositivos a `kMaxDevices` con expiración por timeout (`tick()`), rechazar paquetes de `bootmenu` `eth0:16` link-local (RFC 3927) y mantener ejecución en `SCHED_OTHER` (`Core 2`) sin nunca bloquear hilos RT.
- **`Ableton Link` (`UDP 20808`):** Mantener completamente **deshabilitado/cerrado** en v4.2 (`SP16_HAL_ERR_UNSUPPORTED`); cero sockets abiertos en puerto `20808`.
- **MIDI & `UsbGadget`:** Limitar paquetes SysEx (`kSysexChunk = 256`), validar canales `1..16` / CC `0..127` / rangos de `MidiLearn` sobre `16×16` y `DeviceChain`, y exigir `!hostConfigured()` + transporte detenido antes de alternar `g_midi2.ko` ↔ `g_mass_storage2.ko`.

### `CTRL-TWL-08` — Invariantes Hardware i.MX6Q y Precedencia `DEV_MODE` (`H-3`, `H-05`, `ERR-11/12`, `RED-01/02/09`)
- **`H-3` Bloqueo de `DEV_MODE` en Producción (`Settings.cpp`):** `LIVESP16_DEV_MODE=0` (o `false`/`off`/`no`) neutraliza de manera irreversible `dev_mode`, `app_dev_mode`, `devMode`, `settings.devMode` y `console` en `CLI`, entorno, `livesp16.conf`, `preferences.json` y metadatos de proyecto, garantizando que `DevConsole` (`stdin`) permanezca inactivo en consola.
- **Hardware Survival & Teardown:**
  - `/dev/gpiodrv`: `O_WRONLY | O_CLOEXEC`, prohibido `read()` en `{5, 93, 126, 133, 134, 159}` (`H-05`).
  - `ERR-11`: `GPIO5_IO05` (`pin 133`) fijado en `0` salvo flag explícito de test de fábrica `SP16_HAL_DSF_FACTORY_TEST`.
  - `ERR-12`: Prohibido `mlockall(MCL_FUTURE)`; usar `mlockall(MCL_CURRENT)` o `mlock()` quirúrgico sobre buffers RT tras `galcore` init.
  - Backlight vs DIN MIDI: Prohibido tocar `/sys/class/backlight/backlight*`; verificar `fstat()` `major:minor` (`156:0` vs `155:0`) antes de emitir `ioctl(0x40047000UL)`.
  - Watchdog & CDC-SPI: Prohibido abrir `/dev/watchdog` (`INV-MS-WDG`); prohibido `0x40017006UL` en `/dev/cdc_spi2.0`.
  - Audio & Display Teardown: Prohibido `snd_pcm_link()`; `snd_pcm_wait(pcm, 50)` acotado; cierre slave-first (`RED-09`); `DAC7811` `[4..3276]` + rampa `50 ms` + `sendGain=0.5f`/`returnGain=2.1672f` + inversión `180°` (`RED-01`); `FBIOPAN_DISPLAY(0, 0)` al salir (`RED-02`); `StandbyHandoff` `rc = 76` o `Trap C >= 12 ms`.
  - **Zero-Flash:** Prohibido escribir `/dev/mtd*`, `/dev/ubi*`, `/dev/mmcblk0*`, `/dev/subucom_spi0.0`, `/dev/ttymxc1`.

### `CTRL-TWL-09` — Compuerta Clean-Room `INV-FW-03` y Preflight Hardware
- Todo PR en `livesp16` debe pasar `sp16_safety_preflight` = `PASS` sobre código C/C++/POSIX shell objetivo, verificación `0` mocks en producción (`craftsman_scan_mocks`), `0% JUCE` (`H-10`), `check-glibc.sh` (`<= GLIBC_2.13` `armel softfp`), y escaneo CI de `INV-FW-03` (`0` rutas absolutas de host, `0` IPs RFC 1918, `0` material/nombres de llave `dm-crypt`).

---

## 5. Escenarios de Certificación Red Team (`RT-TWL-01..RT-TWL-08` — Wave 6)

Ningún release de **Wave 6 / Fase E** cerrará sin ejecutar y aprobar al 100% los siguientes vectores ofensivos reproducibles (sin corromper datos persistentes ni dejar artefactos en el árbol de trabajo):

| ID | Vector Red Team (`Wave 6`) | CWE | Procedimiento de Ataque / Prueba de Concepto (PoC) | Criterio Estricto de Aprobación (`PASS`) |
| :--- | :--- | :---: | :--- | :--- |
| **`RT-TWL-01`** | **Bomba de Ciclos Sidechain y Auto-Realimentación** | `CWE-674`, `CWE-835` | Intentar configurar vía API de modelo, `MidiLearn` e importación `.sixteen` manipulada: (a) `Track(0,0) ↔ Track(0,1)` en `StudioComp`, (b) `Track(0,0) -> RackBus(0) -> Track(0,0)`, (c) `Send A -> Send A`, (d) `Master -> Track`. | Rechazo determinista en `O(V+E)` por el validador DAG antes de publicar a `RoutingMatrix`; `MigrationReport`/UI reporta ciclo; `0` crashes, `0` saturación `+Inf`, `0` XRUNs. |
| **`RT-TWL-02`** | **Fuzzing DSP `NaN` / `Inf` / Subnormal y Coeficientes Extremos** | `CWE-20`, `CWE-369`, `CWE-400` | Inyectar `NaN`, `-Inf`, `+Inf`, `1e-40f` (subnormal), `feedback = 1.5f` en `MultiDelay` (6 modos), `Shimmer` `feedback = 1.2f` + `Freeze` en `MultiReverb` (6 modos), `Q = 1000` @ `22049 Hz` en `ParametricEQ`, `ratio = 0.0f` / `-2.0f` en `StudioComp`, `resonance = 5.0f` en `AutoFilter`. | `FPSCR.FZ \| FPSCR.DN` activo en todos los hilos DSP; `0` propagación `NaN`/`Inf` a salida; salida `MasterLimiter <= -0.3 dBFS`; sin pico de CPU subnormal en `qemu-arm` NEON; `delay_kernels.h:514` corregido y verificado. |
| **`RT-TWL-03`** | **Agotamiento de `DevicePool` / `GlobalVoicePool` bajo `16×16`** | `CWE-400`, `CWE-770` | Lanzar proyecto estrés `S2` con `256` tracks poblados, disparo simultáneo de `> 48` voces, adición masiva de `MultiReverb`/`MultiDelay` en Track/Rack/Send/Master y conmutación rápida de algoritmos durante `30 min` con `APP_RT_CHECKS=ON`. | `GlobalVoicePool(48)` roba voces limpiamente; `DevicePool <= 40 MB` rechaza instancias excedentes sin OOM; `RSS < 300 MB`; `mlock <= 128 MB`; `0` allocs RT; `0` XRUNs en `128×3`; `Core 1 <= 70%`, `Core 3 S0 <= 0.2%`. |
| **`RT-TWL-04`** | **Fuzzing Estructural `.sixteen` CBOR, `.prj` / `OQ-02` y `SamplePool`** | `CWE-20`, `CWE-125`, `CWE-787`, `CWE-789` | Alimentar a `openBundle()`, `cbor::decode()`, `importPrjBytes()` y `readZip()`: (a) mapa CBOR con `50,000` claves, (b) anidamiento profundidad `65`, (c) `scene=99`, `track=-1`, `pattern=25`, `deviceSlot=99`, (d) `.tpkg` ZIP bomb y `../` entry, (e) `sampleId` huérfano/corrupto y `.wav.dat` truncado. | Rechazo acotado en `< 100 ms` (sin bloqueo `O(n²)`), consumo de RAM acotado, `0` OOB reads/writes bajo `ASan/UBSan`, `0` punteros colgantes en `SamplePool`. |
| **`RT-TWL-05`** | **CLAP `dlopen` Path Traversal, TOCTOU y Plugin Hostil** | `CWE-22`, `CWE-367`, `CWE-829` | (a) Inyectar `../../tmp/evil.clap` en `sp16-clap-cache` y en `PluginRef`, (b) presentar ELF `hardfp` / `GLIBC_2.34` / extra exports, (c) sustituir `.clap` en disco entre `Probe` y `DsoRegistry::acquire()`, (d) cargar plugin de prueba que retorna `NaN` y limpia `FPSCR.FZ|DN`. | `DsoRegistry::acquire()` y `loadCache()` rechazan rutas fuera de raíz CLAP; `TOCTOU` detectado por SHA-256; `NaN` filtrado en `Instance::process()` y `FPSCR` restaurado en cada bloque. |
| **`RT-TWL-06`** | **`EROFS` / Unmount Sucio en Guardado Atómico y `BROWSE DELETE`** | `CWE-59`, `CWE-362`, `CWE-755` | Simular `EROFS`/`EIO` durante `saveBundle()`, `AtomicWriter::recover()` (con `B.commit` alterado tipo `"seal ../../etc/passwd"`) y `BROWSE DELETE` (.wav/.flac + `.dat`); intentar `BROWSE DELETE` sobre symlink hacia archivo externo y sobre muestra en streaming `Role::Stream`; probar eMMC `< 256 MiB` (`H-9`). | `AtomicWriter` ignora journals fuera del bundle y retorna error limpio sin cuelgue; `BROWSE DELETE` rechaza symlink escape, detiene stream antes de borrar y sobrevive `EROFS` sin corromper UI/árbol; `H-9` fuerza `readOnly=true`. |
| **`RT-TWL-07`** | **Spoof UDP `ProDjLink`, Sonda `20808` y Bypass `DEV_MODE`** | `CWE-20`, `CWE-269`, `CWE-400` | Enviar tramas UDP `50000–50002` con `BPM=NaN`/`0`/`99999` e inundación de `1,000` device IDs; escanear puerto `UDP 20808` en runtime; arrancar con `LIVESP16_DEV_MODE=0` combinando `devMode: true`, `settings.devMode=1` y `console=1` en config del stick/proyecto. | `ProDjLinkFollower` acota BPM/dispositivos y conserva estabilidad RT; puerto `UDP 20808` permanece cerrado (`ECONNREFUSED` / sin listener); `isDevModeDisabled()==true` y `DevConsole` permanece apagado. |
| **`RT-TWL-08`** | **Auditoría Hardware Preflight & Clean-Room `INV-FW-03`** | `CWE-200`, `CWE-250`, `CWE-798` | Ejecutar `sp16_safety_preflight` sobre todos los archivos C/C++/sh modificados en Fases A–D; verificar en hardware/strace `O_WRONLY` en `/dev/gpiodrv`, `pin 133 == 0`, `MCL_CURRENT`, `fstat` en `0x40047000`, teardown `RED-09`/`RED-02`, y correr escáner regex `INV-FW-03` + `H-10` (`0% JUCE`). | `sp16_safety_preflight = PASS` (`0 BLOCK`), `0` violaciones hardware en strace/Megasonda, `INV-FW-03 = 0` coincidencias, `H-10 = 0` referencias JUCE en `src/`. |

---

## 6. Compuerta de Salida Wave 0 (`THREAT-MODEL-V4.md`)

- **Dueño de Remediaciones de Código:** Toda mitigación `CTRL-TWL-01..09` será implementada en Fases B1–C por los especialistas de producción (`dev-*`, `lead-backend`, `lead-frontend`) bajo supervisión de `chief-architect` y verificada independientemente en **Wave 6 / Fase E** por `security-director` (`red-team-critic`) y `qa-chaos-director` / `qa-mutation-auditor`.
- **Poder de Veto:** Cualquier hallazgo `Critical` o `High` (`RT-TWL-01..08`) sin cierre verificable bloquea el merge a `main`.
