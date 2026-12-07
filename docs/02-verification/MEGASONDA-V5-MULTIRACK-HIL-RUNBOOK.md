---
id: megasonda-v5-multirack-hil-runbook
title: "Megasonda v5.1.0 — Hardware-in-the-Loop Certification Runbook (SP16:LIVE 0.0.1 Multi-Rack)"
version: "5.1.0"
target: "SP16:LIVE 0.0.1 (0.0.1-dev) Two-Layer Multi-Rack Concurrent Engine (two-layer @ 7d9be148, PR #38 / PR-MR-05)"
app_id: "org.livesp16.app"
target_hardware: "Pioneer DJ TORAIZ SP-16 (NXP i.MX6Quad MCIMX6Q5EYM10AD, Linux 3.0.101-2790-gc248ed7 #4 SMP PREEMPT, armel softfp <= GLIBC_2.13)"
bootmenu_contract: "bootmenu 1.3.0 (BOOTMENU_STANDBY_READY, rc=76, /tmp/bootmenu/run 128 MiB tmpfs)"
megasonda_version: "5.1.0"
status: active
date: "2026-12-06"
clean_room_policy: "INV-FW-03"
---

# Runbook de Certificación Hardware-in-the-Loop (HIL): Megasonda `v5.1.0` para `SP16:LIVE 0.0.1` (`0.0.1-dev`) Multi-Rack (`PR-MR-05` / `7d9be148`)

> **Propósito:** Procedimiento operativo vinculante en hardware real **Pioneer DJ TORAIZ SP-16** (`TSP-16`, `QRT1001`) para certificar **`SP16:LIVE 0.0.1`** (`0.0.1-dev`, Two-Layer Multi-Rack OS, `two-layer @ 7d9be148` `PR #38`, `projects/livesp16/`, `AGPL-3.0-only`, Pure C++20, `0% JUCE`, `16` Racks × `16` Tracks, `GlobalVoicePool(48)`, `fxMap_[16][16]` cap `64` / `174` lógicas / `462` físicas con Dual Global Send A/B Pre-Master, 2D `-90 dBFS` Idle-Sleep, `MixerScreen` 2 niveles, `Arranger` Multi-Rack `rackMask`, `Prophet-6 AFS` single-owner) usando **Megasonda `v5.1.0`** (`sp16-hal` `armel softfp <= GLIBC_2.13`, `09-livesp16-profile.sh` dominio `D9`, `host/run-remote-ssh.js` Direct-to-RAM y `host/compare-profiles.js`).  
> **Nota de Revisión de Borrador:** `v5`/`V5` en nombres de archivo e IDs documentales (`MEGASONDA-V5-MULTIRACK-HIL-RUNBOOK`, `PRD-SP16-LIVE-V5-MULTIRACK`) son revisiones históricas de borrador de especificación (el producto es `SP16:LIVE 0.0.1` / `0.0.1-dev`), mientras que **`Megasonda v5.1.0`** es la versión de la herramienta diagnóstica.  
> **Documentos Vinculantes:** [`PRD-SP16-LIVE-V5-MULTIRACK.md`](../00-inception/PRD-SP16-LIVE-V5-MULTIRACK.md) · [`SPEC-TO-TEST-MATRIX-V5-MULTIRACK.md`](../00-inception/SPEC-TO-TEST-MATRIX-V5-MULTIRACK.md) · [`THREAT-MODEL-V5-MULTIRACK.md`](../00-inception/THREAT-MODEL-V5-MULTIRACK.md) · [`USER-WORKFLOW-MATRIX-V5-MULTIRACK.md`](../00-inception/USER-WORKFLOW-MATRIX-V5-MULTIRACK.md) · [`ADR-TWL-05-multi-rack-concurrent-engine.md`](../00-inception/ADR-TWL-05-multi-rack-concurrent-engine.md) · [`HARDWARE-INVARIANTS.md`](../HARDWARE-INVARIANTS.md) · [`MEGASONDA-V5-RUNBOOK.md`](../../../../docs/02-operations/MEGASONDA-V5-RUNBOOK.md).  
> **Política Clean-Room & Supervivencia (`INV-FW-03` + `sp16_safety_preflight`):** Cero direcciones IP privadas RFC 1918 (usa exclusivamente `${SP16_IP}`), cero nombres o bytes de llaves `dm-crypt`, cero rutas locales absolutas de host (usa exclusivamente `${WORKSPACE_ROOT}` y `${SP16_USB_MOUNT}`), cero escrituras a flash interna (`ZERO-FLASH`), y cumplimiento estricto de `H-05`, `ERR-11`, `ERR-12`, `INV-MS-BL`, `INV-MS-WDG`, `CDC-SPI-32`, `RED-01`, `RED-02`, `RED-08` y `RED-09`.

```mermaid
flowchart LR
    HOST["Host (${WORKSPACE_ROOT})\ncheck-glibc.sh + QEMU --self-test\nATLAS-SYNC FRESH"] -->|"deploy-sp16.sh / stage-to-usb.sh"| USB["USB FAT32 MBR (${SP16_USB_MOUNT})\nbootmenu 1.3.0 + livesp16-twl"]
    HOST -->|"run-remote-ssh.js (ustar SSH :22)"| SP16["TORAIZ SP-16 (${SP16_IP})\nLinux 3.0.101 | 128 MiB tmpfs"]
    USB -->|"Hot-Plug post-Home (ZERO-FLASH)"| SP16
    SP16 -->|"ctl stop -> Sondas PR-01..PR-07 + --dsi-probe"| D18["Megasonda v5.1.0\nD1..D8 + ERR-11/RED-09"]
    SP16 -->|"S0 Idle + S2 >= 4 Racks + Studio DSP\nPanel/LEDs + Prophet-6"| D9["09-livesp16-profile.sh (D9 Core 0)\ntelemetry.json + /proc/stat"]
    D9 -->|"Pull SSH / USB -> compare-profiles.js\n--gate s0 --max-c0 5.0"| ACTA["Acta HIL-MR-01..HIL-MR-10\nGO / NO-GO"]
```

---

## 1. Pre-Flight Checklists & Despliegue Seguro en SP-16 (`armel softfp <= GLIBC_2.13`)

Ejecuta todas las comprobaciones de host antes de conectar o arrancar el binario en la consola física. Cualquier fallo en la compuerta ABI o en `sp16_safety_preflight` aborta el despliegue (**NO-GO**).

### 1.1 Pre-Vuelo en Host (`${WORKSPACE_ROOT}`)

1. **Compilar artefacto `unit-armel` (si no existe o tras el último commit):**
   ```sh
   sh projects/livesp16-multirack/scripts/unit-build.sh
   ```
   Verifica que se genere `projects/livesp16-multirack/deliverables/unit-armel/livesp16`.

2. **Compuerta ABI `armel softfp <= GLIBC_2.13` (`check-glibc.sh` + `readelf`):**
   Ejecuta [`toolchain/check-glibc.sh`](../../toolchain/check-glibc.sh) sobre **`livesp16`**, **`sp16-megasonda`** y cada plugin `.clap`/`.so` opcional en el stick:
   ```sh
   sh projects/livesp16-multirack/toolchain/check-glibc.sh \
     projects/livesp16-multirack/deliverables/unit-armel/livesp16 \
     projects/pioneer-firmware-atlas/tools/megasonda/bin/sp16-megasonda

   # Si despliegas plugins .clap / .so opcionales:
   # sh projects/livesp16-multirack/toolchain/check-glibc.sh --allow-shared-plugin path/to/plugin.clap

   arm-linux-gnueabi-readelf -h projects/livesp16-multirack/deliverables/unit-armel/livesp16 | \
     grep -E 'Flags:|Machine:'

   arm-linux-gnueabi-readelf -d projects/livesp16-multirack/deliverables/unit-armel/livesp16 | \
     grep -E 'NEEDED.*(EGL|GLES|GAL|X11|libstdc\+\+|libgcc_s)' || echo "OK: 0 forbidden DT_NEEDED"

   arm-linux-gnueabi-readelf -n projects/livesp16-multirack/deliverables/unit-armel/livesp16 | \
     grep -A 3 'APPINFO'
   ```
   **Criterio obligatorio de salida (`PASS`):**
   - `interpreter: /lib/ld-linux.so.3` y `glibc symbol versions: ok (<= 2.13)` (cero símbolos `>= GLIBC_2.14`).
   - `0` flags `hardfp` (`EF_ARM_ABI_FLOAT_HARD` ausente) y `0` enlaces directos `DT_NEEDED` a Vivante, X11, `libstdc++` o `libgcc_s` (Vivante `-fb` se resuelve vía `dlopen` en orden `libGAL-fb.so -> libEGL-fb.so -> libGLESv2-fb.so.2.0.0`).
   - Nota ELF `APPINFO` presente con ID `org.livesp16.app`.

3. **Auto-Test Offline QEMU (`sp16-megasonda --self-test`), Checksums y `ATLAS-SYNC`:**
   ```sh
   QEMU_LD_PREFIX=/opt/sp16/sysroot qemu-arm \
     projects/pioneer-firmware-atlas/tools/megasonda/bin/sp16-megasonda --self-test --json

   sha256sum \
     projects/livesp16-multirack/deliverables/unit-armel/livesp16 \
     projects/pioneer-firmware-atlas/tools/megasonda/bin/sp16-megasonda

   python3 projects/livesp16/tools/atlas/build-livesp16-corpus.py --check
   ```
   **Criterio obligatorio:** `--self-test --json` retorna `"ok": true` con guardrails `H-05`, `ERR-11`, `ERR-12`, `INV-MS-BL`, `INV-MS-WDG`, `CDC-SPI-32`, `ZERO-FLASH` y `FPSCR.FZ|DN` en verde; guarda los digests `sha256sum` para cotejarlos en la SP-16; `build-livesp16-corpus.py --check` retorna `"status": "FRESH"`.

---

### 1.2 Despliegue Seguro (`ZERO-FLASH`), Regla *Hot-Plug* USB y Arranque bajo `bootmenu 1.3.0`

| Parámetro / Invariante | Contrato Obligatorio en Campo |
| :--- | :--- |
| **Tabla USB & Sistema de Archivos** | Pendrive dedicado **MBR + FAT32 (`vfat`)** con [`autoexec.bin`](../../../bootmenu/out/autoexec.bin) y [`bootmenu`](../../../bootmenu/out/bootmenu) (`v1.3.0`) en raíz `${SP16_USB_MOUNT}`. |
| **Regla *Hot-Plug* (`rwfs` Shadowing)** | **Enciende la SP-16 SIN el pendrive conectado**, espera a que cargue la pantalla **Home** de `EP085_Main_R` y **solo entonces** inserta el pendrive en el puerto superior **`USB-A` (`JA7600`)**. En *cold-boot*, `udev` monta antes que `rwfs` (`10 MiB`), ocultando `/tmp/bootmenu`. |
| **Garantía `ZERO-FLASH`** | Jamás escribir o abrir escritura sobre `/dev/mtd*`, `/dev/ubi*`, `/dev/mmcblk0*`, `/dev/subucom_spi0.0` ni `/dev/ttymxc1`. Toda persistencia de pruebas y proyectos `.sixteen` vive en `${SP16_USB_MOUNT}` y RAM `tmpfs` (`128 MiB` `/tmp/bootmenu/run` o `/dev/sp16-ram`). |
| **Enlace Ethernet (`LAN8720A-CP`, `ERR-05`)** | `eth0` es **`100Base-TX` RMII IPv4-only** (sin Gigabit ni IPv6). Conecta la estación host a `${SP16_IP}` vía Dropbear SSH (`:22`). |
| **Hardening Producción (`H-3`)** | En certificación final HIL exporta/verifica `LIVESP16_DEV_MODE=0` para que `Settings::mergeEnvironment` bloquee cualquier `devMode` o `DevConsole` residual. |

#### Comandos de Staging (`USB` o `SSH ctl update`)

- **Opción A — Staging atómico a pendrive FAT32 (`deploy-sp16.sh` + `stage-to-usb.sh`):**
  ```sh
  sh projects/livesp16-multirack/scripts/deploy-sp16.sh \
    --mode usb \
    --source local \
    --channel twl \
    --local-path "${WORKSPACE_ROOT}/projects/livesp16-multirack/deliverables/unit-armel/livesp16" \
    --usb-mount "${SP16_USB_MOUNT}" \
    --with-bootmenu

  sh projects/pioneer-firmware-atlas/tools/megasonda/bootmenu-app/stage-to-usb.sh \
    --out-dir "${SP16_USB_MOUNT}"

  sync
  ```
  *(En Windows PowerShell usa [`scripts/deploy-sp16.ps1`](../../scripts/deploy-sp16.ps1): `.\projects\livesp16-multirack\scripts\deploy-sp16.ps1 -Mode usb -Source local -Channel twl -WithBootmenu -Eject`.)*

- **Opción B — Actualización binaria directa sobre `bootmenu 1.3.0` (`SSH` `${SP16_IP}`):**
  ```sh
  sh projects/livesp16-multirack/scripts/deploy-sp16.sh \
    --mode ssh \
    --source local \
    --channel twl \
    --local-path "${WORKSPACE_ROOT}/projects/livesp16-multirack/deliverables/unit-armel/livesp16" \
    --host "${SP16_IP}"
  ```
  *(En Windows PowerShell: `.\projects\livesp16-multirack\scripts\deploy-sp16.ps1 -Mode ssh -Source local -Channel twl -TargetHost $env:SP16_IP`.)*

#### Verificación Inicial en SP-16 (`bootmenu 1.3.0` + `openssl dgst -sha256` + Sondas Base)

1. Conecta por SSH a `${SP16_IP}` (BusyBox `v1.20.2` **no** incluye `sha256sum`; usa `openssl dgst -sha256`):
   ```sh
   ssh "root@${SP16_IP}" '
     ctl status
     df -h /tmp /tmp/bootmenu/run /media/usb1/sda1
     openssl dgst -sha256 /media/usb1/sda1/livesp16-twl
     openssl dgst -sha256 /media/usb1/sda1/apps/megasonda/sp16-megasonda
   '
   ```
   Confirma que ambos digests coinciden bit a bit con `sha256sum` del Paso 1.1 y que `/tmp/bootmenu/run` monta `tmpfs` de `128 MiB`.

2. **Certificación base aislada (`ctl stop` + Megasonda `v5.1.0` `PR-01..PR-07` & `--dsi-probe`):**
   Antes de lanzar `livesp16-twl`, ejecuta en la SP-16 (con las perillas frontales de Prophet-6 en `LOW PASS CUTOFF = MAX`, `RESONANCE = MIN`, `DRIVE = MIN`, `ACTIVE = OFF`):
   ```sh
   ctl stop
   mkdir -p /dev/sp16-ram/megasonda-bin
   cp /media/usb1/sda1/apps/megasonda/sp16-megasonda /dev/sp16-ram/megasonda-bin/sp16-megasonda
   chmod 0755 /dev/sp16-ram/megasonda-bin/sp16-megasonda
   MS_BIN=/dev/sp16-ram/megasonda-bin/sp16-megasonda

   CERT_DIR=/media/usb1/sda1/megasonda-results/cert-v5-multirack
   mkdir -p "${CERT_DIR}/hmi-golden" "${CERT_DIR}/dsi-v5"

   "${MS_BIN}" --self-test --json > "${CERT_DIR}/pr00-self-test.json"
   "${MS_BIN}" --kernel-bench --seconds 10 --json > "${CERT_DIR}/pr01-kernel-bench.json"
   "${MS_BIN}" --alsa-mmap-bench --periods 256,128,64,32 --json > "${CERT_DIR}/pr02-alsa-mmap.json"
   "${MS_BIN}" --wav-gen /dev/sp16-ram/stream-test.wav --format S16_LE --seconds 4 --json > "${CERT_DIR}/pr04-wav-gen.json"
   "${MS_BIN}" --stream-bench --streams 8 --file /dev/sp16-ram/stream-test.wav --json > "${CERT_DIR}/pr04-stream-bench.json"
   "${MS_BIN}" --display-probe --json > "${CERT_DIR}/pr05-display-probe.json"
   "${MS_BIN}" --gpu-bench --json > "${CERT_DIR}/pr05-gpu-bench.json"
   "${MS_BIN}" --midi-probe --json > "${CERT_DIR}/pr06-midi-probe.json"
   "${MS_BIN}" --hmi-capture --seconds 10 --out-dir "${CERT_DIR}/hmi-golden" --json > "${CERT_DIR}/pr07-hmi-capture.json"
   "${MS_BIN}" --dsi-probe --out-dir "${CERT_DIR}/dsi-v5" --json > "${CERT_DIR}/dsi-v5/dsi-stdout.json"

   grep -E '"(ok|gpio_133_restored|teardown_ok|xruns|polarity)"' "${CERT_DIR}/dsi-v5/dsi-stdout.json"
   grep -E '"(fpscr|ftz_dn_enabled|mcl_current_ok|mcl_future_blocked|pthread_stack_bytes)"' "${CERT_DIR}/pr01-kernel-bench.json"
   grep -E '"(teardown_red09_ok|snd_pcm_link_used)"' "${CERT_DIR}/pr02-alsa-mmap.json"
   grep -E '"(yres_virtual_960_ok|inv_ms_bl_unsafe_blocked|red02_restore_ok)"' "${CERT_DIR}/pr05-display-probe.json"
   grep -E '"(vram_budget_ok|fps|frame_time_p95_ms)"' "${CERT_DIR}/pr05-gpu-bench.json"
   grep -E '"(ioctl_0x40047000_disambiguated|thermal_alert|ableton_link_status)"' "${CERT_DIR}/pr06-midi-probe.json"
   ```
   **Criterio de pase obligatorio antes de lanzar `SP16:LIVE 0.0.1` (`0.0.1-dev`):**
   - `--kernel-bench`: `ftz_dn_enabled: true`, `mcl_current_ok: true`, `mcl_future_blocked: true`, `pthread_stack_bytes >= 1048576`.
   - `--alsa-mmap-bench`: `snd_pcm_link_used: false`, `teardown_red09_ok: true`, `xruns: 0` en `[256, 128, 64, 32]`.
   - `--display-probe` & `--gpu-bench`: `inv_ms_bl_unsafe_blocked: true`, `red02_restore_ok: true`, `vram_budget_ok: true` (`<= 16 MiB` `SZ_16M`).
   - `--midi-probe`: `ioctl_0x40047000_disambiguated: true`, `thermal_alert: false` (`< 80.0 °C`), `eth0` `100Base-TX`.
   - `--dsi-probe`: **`"gpio_133_restored": 0`** (`ERR-11`), `"teardown_ok": true`, `"xruns": 0`, `"polarity": "inverted"` (`180°`).

3. **Lanzamiento de `SP16:LIVE 0.0.1` (`0.0.1-dev`) Multi-Rack bajo `bootmenu 1.3.0`:**
   - En la pantalla de `bootmenu 1.3.0` selecciona **`livesp16-twl`** (o ejecuta `ctl run livesp16-twl` vía SSH), verificando que `bootmenu` exporte `BOOTMENU_UNIT=sp16` y `BOOTMENU_STANDBY_READY`.
   - Confirma `HOME` (`800×480` en `/dev/fb0` sin desplazamiento vertical ni tearing).
   - **Activa telemetría `1 Hz` (`H-6`):** Pulsa **`SHIFT + HOME`** (`UTILITY`) -> **`DISPLAY`** -> **`DSP / CPU USAGE`** -> selecciona **`BOTH`** (`Telemetry.h` publica `/tmp/livesp16/telemetry.json` cada `1 s` en RAM sin escribir al pendrive hasta salir limpiamente).

---

## 2. Suite de Verificación Hardware & Audio Multi-Rack (`S0`, `S2`, Panel/LEDs, Prophet-6)

### 2.1 Escenario `S0` Idle Real — 2D Fast-Idle Multi-Rack (`HIL-MR-02`, `INV-MR-03`, `H-7`, `ERR-12`, `RED-08`)

**Objetivo:** Certificar que con **16 Racks poblados cargados en pausa / silencio `< -90 dBFS`** (`kIdleSleepThreshold = 3.16227766e-5f` sostenido `4` bloques = `5.8 ms`), la matriz 2D (`idleBlocks_[16][16]`, `sleepingTracks_[16]`, `sleepingRacks_ == 0xFFFFu`) y `canFastIdleMultiRack()` desactivan por completo el despertar `ForkJoin` de `Core 3` (`maskB == 0`, `H-7`) y mantienen el piso mínimo de CPU, FPU y memoria bloqueada.

#### Procedimiento en Vivo (`30 s` Pasivo en `Core 0 SCHED_OTHER`)

1. Abre un proyecto `.sixteen` (`kProjectSchema = 3`, `LaunchMode::Concurrent`) con los **16 Racks (`R01..R16`) cargados** (samples/patrones y cadenas `DeviceChain` listas).
2. Deja el transporte en **`STOP`** (espera `>= 5 s` para que cualquier cola DSP decaiga por debajo de **`-90 dBFS`** y sin tocar pads ni pantalla).
3. Desde el host (`${WORKSPACE_ROOT}`), ejecuta el perfilador pasivo **`D9`** Direct-to-RAM sobre `${SP16_IP}` y evalúa la compuerta Multi-Rack `S0`:
   ```sh
   # Captura D9 Direct-to-RAM (Core 0 SCHED_OTHER, 30 s)
   node projects/pioneer-firmware-atlas/tools/megasonda/host/run-remote-ssh.js \
     --host "${SP16_IP}" \
     --phase profile \
     --scenario S0 \
     --seconds 30 \
     --label multirack-s0 \
     --proc livesp16 \
     --gate none \
     --json

   # Comparacion A/B oficial contra baseline-857de9c-S0 con SLA Multi-Rack (c0 <= 5.0%, c1 <= 1.5%, c3 <= 0.2%)
   node projects/pioneer-firmware-atlas/tools/megasonda/host/compare-profiles.js \
     --baseline-preset 857de9c-s0 \
     --candidate "${WORKSPACE_ROOT}/dist/live-atlas-audit/multirack-s0/d9/summary.json" \
     --gate s0 \
     --max-c0 5.0 \
     --max-c1 1.5 \
     --max-c3 0.2 \
     --format md \
     --out "${WORKSPACE_ROOT}/dist/live-atlas-audit/multirack-s0/s0-multirack-ab.md"
   ```
   *(Alternativa desde USB FAT32 si no usas `run-remote-ssh.js`: `sh /media/usb1/sda1/apps/megasonda/run-megasonda.sh --phase profile --scenario S0 --seconds 30 --label multirack-s0 --out-dir /media/usb1/sda1/megasonda-results/multirack-s0`.)*

   > [!NOTE]
   > **Sobre `s0GatePass` interno vs Compuerta Multi-Rack `PR-MR-04`:** El script `09-livesp16-profile.sh` y el default de `compare-profiles.js` fijan `c0Max = 1.5%`, mientras que el SLA oficial Multi-Rack (`PRD-SP16-LIVE-V5-MULTIRACK.md` §6 y `PR-MR-04`) exige **`Core 0 <= 5.0%`**, **`Core 1 <= 1.5%`** y **`Core 3 <= 0.2%`**. Por ello es obligatorio pasar **`--gate s0 --max-c0 5.0 --max-c1 1.5 --max-c3 0.2`** a `compare-profiles.js` y revisar `d9/summary.json`.

4. Inspección pasiva adicional de `ERR-12` (`VmLck`), estado sin deadlock `D`-state, `FPSCR.FZ|DN` y `/tmp/livesp16/telemetry.json` en la unidad:
   ```sh
   ssh "root@${SP16_IP}" '
     LIVES_PID=$(pidof livesp16-twl || pidof livesp16)
     grep -E "^(State|VmRSS|VmHWM|VmLck|Threads):" "/proc/${LIVES_PID}/status"
     cat /tmp/livesp16/telemetry.json
     cat /sys/class/graphics/fb0/virtual_size
   '
   ```

#### Criterios de Aceptación (`S0` Idle Real)

| Métrica / Invariante | Umbral Exigido | Fuente de Evidencia |
| :--- | :---: | :--- |
| **`Core 1` (`Role::Audio` `FIFO 80`)** | **`<= 1.5%`** | `d9/summary.json` -> `cores_pct.c1` & `proc_stat_cores_pct.c1` |
| **`Core 3` (`Role::Dsp` `FIFO 79`)** | **`<= 0.2%`** | `d9/summary.json` -> `cores_pct.c3` & `proc_stat_cores_pct.c3` (`0` wakes `ForkJoin`) |
| **`Core 0` (`Role::Ui` + GLES2)** | **`<= 5.0%`** | `d9/summary.json` -> `cores_pct.c0` (`compare-profiles.js --max-c0 5.0` exit `0`) |
| **XRUNs en ventana `S0`** | **`0` (`xruns_delta === 0`)** | `d9/summary.json` -> `xruns_delta` |
| **`FPSCR.FZ \| DN` (`RED-08`)** | **`0x63000010`** (`bits 24 & 25` activos) | `pr01-kernel-bench.json` (`ftz_dn_enabled: true`) + ausencia de spikes al inyectar colas bajas |
| **`ERR-12` (`mlockall(MCL_CURRENT)`)** | **Solo `MCL_CURRENT` / lock quirúrgico `r-xp`** | `pr01-kernel-bench.json` (`mcl_current_ok: true`, `mcl_future_blocked: true`), `VmLck <= 64–128 MB` (`shouldSurgicalLockMapLine`), cero procesos en estado `D` |

---

### 2.2 Escenario `S2` Carga Real Concurrente (`>= 4` Racks Activos + Studio DSP, `HIL-MR-03..05`)

**Objetivo:** Certificar la ejecución simultánea Multi-Rack bajo estrés real de escenario (`>= 4` Racks activos en `LaunchMode::Concurrent` + Studio DSP completo) a **`128×3`** sobre Triple-SSI ALSA (`44.1 kHz`, `MMAP_INTERLEAVED`, `64`-frame engine block = `1.45 ms` / `700,000` ciclos Cortex-A9), validando saturación de voces, gate de Racks muteados, tope disperso `64` FX, `DspBudgetGovernor`, `0` XRUNs sostenidos y presupuesto RAM de **2 planos** sobre `1,016,612 KiB` DDR3 (`0` swap): **Plano A** (`S2` sintético `<= 60 MB` samples: `< 120–150 MB` RSS sin deriva en `30 min`) y **Plano B** (techo operativo en show con samples + Studio DSP + CLAP: `<= 700–720 MB` RSS según [`HARDWARE-BURNIN-CHECKLIST.md`](../HARDWARE-BURNIN-CHECKLIST.md)).

#### Preparación del Proyecto de Estrés `S2`

1. En `UTILITY` -> `AUDIO`, confirma **`BUFFER SIZE = 128`** (`128×3` = `2.90 ms` período hardware; `period_frames: 128`).
2. Carga un proyecto `.sixteen` (`kProjectSchema = 3`, `LaunchMode::Concurrent`) configurado con:
   - **`>= 4` Racks activos simultáneos (`R01`, `R03`, `R05`, `R08`, más Racks de reserva `R02`, `R04` listos para desmuteo)**: pistas polifónicas `Sample`, `Thru`, `Midi`/`Plugin` (opcional `.clap` certificado).
   - **Studio DSP:** `ParametricEQ` (con FFT activo al inspeccionar), `StudioComp` (sidechain acíclico cross-rack `R01 -> R03`), `MultiDelay` en `Send A`, `MultiReverb` en `Send B`, `MasterLimiter` (`-0.3 dBFS`) en `Master`.
   - **Choke Groups:** Asigna `ChokeGroup 1` en `R01` (`T01`/`T02`) y `ChokeGroup 1` en `R03` (`T01`).

#### Pasos de Verificación Activa (`S2`)

1. **Reproducción Concurrente & `GlobalVoicePool(48)` Saturación + Stealing sin Clicks (`WF-MR-10`):**
   - Pulsa **`PLAY`**. Verifica en `SceneView` y `MixerScreen` que `R01`, `R03`, `R05` y `R08` suenan y miden simultáneamente (`rackPeak[r][0..1] > 0`).
   - En `R01` y `R05`, dispara acordes/címbalos largos más golpes rápidos por encima de `48` voces simultáneas (mientras `R01 › T01` mantiene `Kick` prioritario).
   - **Verifica:** Voces acotadas en `<= 48`; `Kick` no se corta; las voces robadas aplican fade anti-click de `2 ms` (`TrackVoice::kFadeMs`) sin chasquidos en `MAIN OUT` ni `PHONES`; `R01` `ChokeGroup 1` corta `R01 › T02` sin afectar a `R03` (`ChokeGroup 1` aislado por Rack).

2. **Muted-Rack Zero-Cost Gate & Phase-Locked Unmute (`WF-MR-02`, `INV-MR-03`):**
   - Con `R01`, `R03`, `R05` y `R08` en marcha, presiona **`MUTE + Pad 3`** (en Global) para mutear **`R03`**.
   - Espera `2` compases (`> 4` bloques bajo `-90 dBFS`). Observa en la barra de estado (`DSP xx%`) que el consumo DSP cae al cerrarse la compuerta de `R03`, y satura `R01` con `> 48` disparos confirmando que `R03` **no roba voces**.
   - Desmutea `R03` (`MUTE + Pad 3`) en mitad de un compás: confirma que `R03` entra **bloqueado en fase** al pulso PPQ maestro en el golpe exacto sin avalancha de notas atrasadas ni clicks (`0` drift).

3. **Sparse Track FX `64` Cap (`fxMap_[16][16]`) & `DspBudgetGovernor` (`WF-MR-11`, `INV-MR-12`):**
   - Inserta cadenas Track FX hasta llenar los **`64`** slots dispersos activos (`kMaxActiveTrackChains = 64` entre los 16 Racks) e intenta añadir una cadena **`#65`** en un Track sin cadena: verifica rechazo determinista con aviso al usuario (`"Track FX pool full"` / sin asignar) mientras las `64` cadenas existentes siguen sonando con **`0` XRUNs**.
   - Sube carga DSP con instancias pesadas (`MultiReverb`, `Saturator 2× OS`) hasta cruzar **`80%`** (`560k` ciclos -> indicador `DSP` en alerta naranja/roja, `softVoiceCap = 32`) y **`85%`** (bloqueo de nuevas inserciones pesadas); luego mutea/bypassea un FX para caer `<= 70%` por `16` bloques y confirma liberación limpia de histéresis.

4. **Captura `S2` Corta (`30 s`) y Soak Sostenido (`30 min` / `1800 s`):**
   ```sh
   # Captura D9 de 30 s en plena carga S2
   node projects/pioneer-firmware-atlas/tools/megasonda/host/run-remote-ssh.js \
     --host "${SP16_IP}" \
     --phase profile \
     --scenario S2 \
     --seconds 30 \
     --label multirack-s2-30s \
     --proc livesp16 \
     --gate none \
     --json

   # Soak Burn-In sostenido de 30 minutos (1800 s) en carga S2
   node projects/pioneer-firmware-atlas/tools/megasonda/host/run-remote-ssh.js \
     --host "${SP16_IP}" \
     --phase profile \
     --scenario S2 \
     --seconds 1800 \
     --label multirack-s2-30m \
     --proc livesp16 \
     --gate none \
     --json
   ```
   *(Al finalizar, verifica `d9/summary.json` del soak `1800 s` + estado en unidad):*
   ```sh
   ssh "root@${SP16_IP}" '
     cat /tmp/livesp16/telemetry.json
     raw_temp=$(cat /sys/class/thermal/thermal_zone0/temp)
     if [ "$raw_temp" -ge 1000 ]; then
       echo "soc_temp_c=$((raw_temp / 1000))"
     else
       echo "soc_temp_c=${raw_temp}"
     fi
   '
   ```

#### Criterios de Aceptación (`S2` Carga Concurrente)

| Métrica / Invariante | Criterio Obligatorio (`PASS`) |
| :--- | :--- |
| **`period_frames` & Triple-SSI** | **`128`** (`128×3`), `hw:ak4458audio,0` (`16ch S16_LE TDM256` slots pares), `hw:ak4452audio,0` (`S24_LE`), `hw:ak4452audio,1` (`S24_LE`), sin `snd_pcm_link()`. |
| **`xruns_delta` Sostenido (`30 s` y `30 min`)** | **`0` XRUNs** en ambos intervalos (`xruns_start === xruns_end`). |
| **Consumo de Memoria (2 Planos en `1,016,612 KiB` DDR3, `0` swap)** | **Plano A (Eficiencia & Fixture Sintético `S2` liviano, `<= 60 MB` samples):** **`rss_kb_max < 122880`** (`< 120 MiB`, tolerancia `< 150 MiB`), sin crecimiento monotónico durante `30 min`.<br>**Plano B (Techo Operativo Real en Show con Samples + Studio DSP + CLAP):** **`<= 700–720 MB` RSS** (`SamplePool` `512 MB` vía `SamplePool::defaultLimitBytes()` + `64 MB` LRU + `DiskStreamer` `Role::Stream`, `DevicePool` + CLAP `64–128 MB`, `mlock` quirúrgico `<= 64–128 MB` `MCL_CURRENT`, `~250–300 MB` OS/`galcore`/page cache), alineado con [`HARDWARE-BURNIN-CHECKLIST.md`](../HARDWARE-BURNIN-CHECKLIST.md). |
| **Carga de Núcleos en `S2`** | `Core 1 <= 70%`, `Core 3 <= 70%`, `Core 0 <= 25%`, `irq_per_core.sdma` concentrado en **`c1`**. |
| **Térmica SoC (`anatoptz`)** | `temp_c_max < 75.0 °C` nominal (`< 80.0 °C` umbral de alerta). |

---

### 2.3 Panel Físico, Superficie Multi-Rack (`WF-MR-03..09`) & Hardware HMI

Ejecuta estos pasos sobre los controles físicos de la SP-16 con el proyecto `S2` reproduciendo (`>= 4` Racks activos).

| Sub-Prueba | Workflow / Invariante | Procedimiento en Panel Físico | Criterio de Pase (`PASS`) |
| :--- | :--- | :--- | :--- |
| **P1 — `Selector` Global Desacoplado** | `WF-MR-04` (`INV-MR-07`) | En `SceneView` Global (`focusedScene < 0`), gira rápidamente el encoder **`Selector`** (`>= 20` detents/s en ambos sentidos) entre `R01..R16`; luego pulsa **`SelectorPush`** sobre `R07`. | **Zero audio cuts**, **zero chasing borders** (un único borde de foco recorre `R01..R16`), `0` XRUNs; `SelectorPush` enfoca `R07` (`focusedScene = 6`) sin interrumpir los demás Racks. |
| **P2 — `MUTE + Pad` Global vs Track & `STEP`** | `WF-MR-05`, `WF-MR-06` (`INV-MR-08`, `INV-MR-11`) | 1. En Global (`focusedScene < 0`): `MUTE + Pad 2` (Rack Mute), `Hold MUTE + Pad 4` (Rack Solo).<br>2. Pulsa `Pad 3` (entra en `R03`): `MUTE + Pad 5` muta `Track (R03, T05)` sin tocar otros Racks; edita `STEP 1, 5, 9, 13` + mantén `STEP 5` y gira `Knob 1` (P-lock) y suelta.<br>3. Prueba `PATTERN + STEP k` en Global, Rack y `TrackView`, y `PATTERN + PAD 3 -> 5 -> 4`. | Cero disparos accidentales de pads (`noteTriggers == 0`) al usar `MUTE + Pad`; soltar `STEP 5` tras P-lock **preserva** el trigger y limpia `heldMask`; los `3` alcances de `PATTERN + STEP` conmutan cuantizados sin drift. |
| **P3 — Reemplazo Físico de `Ext*`** | `WF-MR-07` (`INV-MR-09`) | Sin teclado externo ni `Ext*`: en `SceneView v2` usa barra contextual (`COPY`, `PAST`, `DUP`, `DEL`, `UNDO`, `REDO`), **`SHIFT + STRIP MODE`** (`bpmQuantize`) y **`SHIFT + REC`** (Undo). | Todas las operaciones de edición y tempo funcionan al `100%` desde botones físicos SP-16 + pantalla táctil (`DSX1128` `RX[0x2C..0x2F]`). |
| **P4 — `HOME` -> `MixerScreen` 2 Niveles** | `WF-MR-03` (`INV-MR-10`) | Pulsa **`HOME`**: inspecciona Layer 1 (`16` Racks + `SEND` / `MASTER` con `rackPeak[16][2]` en vivo). Mueve faders/pan. Pulsa **`HOME`** de nuevo -> Layer 2 (`16` Tracks de `focusedRack` + `RACK BUS`). Mantén **`SCENE + Pad 5`** en Mixer. | Toggling limpio Layer 1 ↔ Layer 2; `rackPeak[16][2]` responde al instante; `SCENE + Pad 5` cambia Layer 2 a `R05` en vivo con `0` clicks y `0` XRUNs. |
| **P5 — `Arranger` Multi-Rack `rackMask`** | `WF-MR-08` (`INV-MR-06`) | Toca **`SONG`** en `ContextBar` (`ArrangerScreen`). Crea Fila 1 con `RACKS` (`arrangement.row.rackMask` = `R01+R03`, `REPEAT = 2`) y Fila 2 (`R01+R03+R05`, `REPEAT = 2`, `BPM = 132.0`). Activa `ARRANGEMENT` y pulsa `PLAY`. | Transiciones por compás exactas según `rackMask` + `patternPerRack[16]`; Racks fuera de máscara entran al Zero-Cost Gate limpiamente (`0` XRUNs). |
| **P6 — `AD7147` `REPEAT` Ribbon (`CDC-SPI-32`)** | `WF-MR-17` (`CDC-SPI-32`) | Selecciona modo **`REPEAT`** en el Touch Strip (`IC7700 AD7147` `/dev/cdc_spi2.0`, `4/6/8` zonas en `UTILITY -> PADS & STRIP`). Desliza y levanta el dedo rápidamente sobre una pista activa. | Respuesta cuantizada en `3 ms` sin el stall de `2,000 ms` (nunca `0x40017006`), sin falsos rebotes al soltar (`StripConfig::releaseFrames = 1`, `edgeGlitchDelta = 24`). |
| **P7 — `TX[1..96]` LEDs Clamp & `/dev/backlight`** | `SPI-LED-CLAMP`, `INV-MS-BL` | 1. Observa los 16 pads RGB y 16 steps en máxima actividad + `PAD/BUTTON BRIGHTNESS` (`1..4`).<br>2. En `UTILITY -> DISPLAY -> LCD BRIGHTNESS`, recorre los niveles **`1` a `5`** (`{0x13, 0x2c, 0x5b, 0x9e, 0xf8}`). | RGB `TX[1..96]` estrictamente acotado `0..74` (`0x4A`) sin flicker ni saturación; `/dev/backlight` (`156:0`) aplica los `5` pasos vía `ioctl 0x40047000` (disambiguado por `fstat()` frente a `/dev/din_midi` `155:0`) con **`0` Kernel Oops** en `dmesg`. |

Comprobación pasiva de kernel tras P6 y P7:
```sh
ssh "root@${SP16_IP}" '
  dmesg | grep -i -E "oops|do_DataAbort|backlight|cdc_spi|subucom|gpiodrv|bug_on" || echo "OK: dmesg sin traps hardware"
  ls -l /dev/backlight /dev/din_midi /dev/cdc_spi2.0 /dev/subucom_spi0.1 /dev/dac_spi4.0
'
```

---

### 2.4 `Prophet-6 AFS`, Seguridad `H-05` / `ERR-11` / `RED-09` y Handoffs de Salida (`HIL-MR-09..10`)

#### A. Arbitraje Single-Owner (`Master <-> Rack <-> Track`, `WF-MR-09`, `RED-01`, `ERR-11`)

1. Con un beat sonando en `R01`, `R02` y `R05`:
   - Abre `MIXER` -> **`ANALOG FILTER SETTING`** (`mixer.afs`), asigna propietario a **`MASTER`** (`afs.targetKind = Master`) y activa `ACTIVE = ON`. Verifica filtrado analógico en `MAIN OUT` (con perillas frontales `LP CUTOFF` / `RESONANCE` respondiendo y `DRIVE`/`HP CUTOFF` sin zipper noise vía `/dev/dac_spi4.0` `[4..3276]`, rampa IIR `50 ms`).
   - Intenta activar `AnalogFilter` en **`R01`** o **`R02 › T03`**:
     - **Verifica contención:** Se abre el modal **`"Prophet-6 AFS in use"`** (`"Prophet-6 in use by Master — move to R02>T03?"`, botones **`Cancel`** y **`Move Here`**).
     - Pulsa **`Cancel`**: `Master` conserva la propiedad sin interrupción ni click.
     - Reintenta y pulsa **`Move Here`**: `ExternalLoop` realiza crossfade de `256` muestras, transfiere propiedad a `R02 › T03` sin cerrar ni reabrir `hw:ak4452audio,1` (`0` freeze en `imx-ssi.c:384`, `0` XRUNs).
   - Repite el traspaso `R02 › T03 -> R01 -> Master` verificando `sendGain = 0.5f`, `returnGain = 2.1672f` e inversión `180°` (`-retL/-retR`), más `MEASURE LATENCY` (`~36` muestras netas / `804` roundtrip).
2. **Verificación Pasiva `ERR-11` & `H-05`:**
   Confirma que `GPIO5_IO05` (`pin 133`, `SEL_xDSF/THRU`) permanece **`0`** (operación normal; jamás `1` Factory Test Mode) y que `/dev/gpiodrv` se mantiene en `O_WRONLY | O_CLOEXEC` (sin `read()` sobre `{5, 93, 126, 133, 134, 159}`):
   ```sh
   ssh "root@${SP16_IP}" '
     cat /sys/kernel/debug/gpio | grep -E "gpio-133|gpio-134|gpio-5 |gpio-93 " || true
     stat /dev/watchdog
   '
   ```

#### B. Secuencia `RED-09`, `EXIT TO BOOTMENU` (`SHIFT + USB STOP`) y Standby Hardware (`bootmenu 1.3.0` `rc = 76`)

1. **Prueba 1 — `EXIT TO BOOTMENU` (`SHIFT + USB STOP` `>= 1500 ms`):**
   - Con audio en marcha (`>= 4` Racks activos), mantén **`SHIFT + USB STOP`** durante **`>= 1.5 s`** (`InputRouter::kBootmenuExitHoldMs = 1500 ms`).
   - **Verifica:**
     1. Aparece el toast `"Returning to boot menu..."`.
     2. Cierre ALSA **slave-first (`RED-09`)**: `pcmC1D1c -> pcmC1D1p -> pcmC1D0c -> pcmC1D0p -> pcmC0D0p` sin deadlock en `imx-ssi.c:384`.
     3. Restauración display **`RED-02`**: `/dev/fb0` limpio + `FBIOPAN_DISPLAY(0, 0)` + `FBIO_WAITFORVSYNC`.
     4. Copia limpia de `/tmp/livesp16/telemetry.json` -> `${BOOTMENU_STICK}/livesp16-telemetry.json`.
     5. Salida con **`rc = 0`** retornando a `bootmenu 1.3.0` con pantalla centrada (`yoffset = 0`) y `0` líneas de error en logs.
   - Relanza **`livesp16-twl`** desde `bootmenu` y confirma arranque idempotente sin `Device or resource busy`.

2. **Prueba 2 — Standby Hardware (`POWER` `RX[5] bit 4` `>= 50 ms`, `bootmenu 1.3.0` `rc = 76`):**
   - Crea una marca temporal en RAM antes de guardar un proyecto de prueba (para certificar `ZERO-FLASH` sobre `/mnt/emmc`):
     ```sh
     ssh "root@${SP16_IP}" 'touch /dev/sp16-ram/burnin_before'
     ```
   - Realiza un cambio en el proyecto `.sixteen` y presiona el botón físico **`POWER`** brevemente (`< 50 ms`) -> **debe ignorarse** (anti-rebote `RX[5] bit 4`, nunca `RX[62]`).
   - Mantén **`POWER`** **`>= 50 ms`**:
     1. `HardMute` inmediato (**`TX[102] = 1`**): cero pop/thump en `MAIN OUT` / `PHONES`.
     2. Guardado atómico verificado (`AtomicWriter` `Mode::Fat` `.tmp -> fsync -> rename -> fsync(dir)` + `B.commit`, `H-1`) + desmontaje/sync seguro.
     3. Teardown ALSA **`RED-09`** (`pcmC1D1c -> pcmC1D1p -> pcmC1D0c -> pcmC1D0p -> pcmC0D0p`) + **`RED-02`** `fb0(0,0)`.
     4. Bajo `bootmenu 1.3.0` (`BOOTMENU_STANDBY_READY`): crea y hace `fsync()` del recibo y sale con **`rc = 76`**, permitiendo que `launcher.sh` desmonte el USB FAT32 limpiamente y ejecute `bootmenu --standby` (o en modo standalone: `sync()` + `MS_REMOUNT | MS_RDONLY` + `TX[103]=1`/`TX[119]=0xAA` sostenido **`>= 12 ms`** `Trap C`).
   - Enciende la SP-16 de nuevo, re-conecta SSH (si aplica) e inspecciona logs y `/mnt/emmc`:
     ```sh
     ssh "root@${SP16_IP}" '
       grep -E "standby|EXIT TO BOOTMENU|RED-09|stopped after" /media/usb1/sda1/livesp16.log /media/usb1/sda1/bootmenu.log 2>/dev/null || true
       grep -i -E "FATAL|CRASH|Oops|FAT-fs|EROFS" /media/usb1/sda1/livesp16.log /media/usb1/sda1/bootmenu.log 2>/dev/null || echo "OK: logs limpios"
     '
     ```
     Verifica también que `find /mnt/emmc -newer /dev/sp16-ram/burnin_before` (antes del apagado) no reportó ninguna escritura en almacenamiento interno.

---

## 3. Acta Estructurada de Certificación HIL (`HIL-MR-01 .. HIL-MR-10`)

Completa esta tabla durante la ejecución física en vivo con la SP-16. Cualquier resultado **`FAIL`** o **`NO-GO`** en cualquier fila bloquea la homologación de **`PR-MR-04`**.

### Metadatos de Corrida en Vivo

- **Fecha UTC:** `____-__-__T__:__:__Z`
- **Commit Git / Tag:** `____________________`
- **SHA-256 `livesp16-twl`:** `________________________________________________________________`
- **SHA-256 `sp16-megasonda` (`v5.1.0`):** `________________________________________________________________`
- **Operador / Unidad SP-16:** `____________________` / `TSP-16 (bootmenu 1.3.0)`

### Matriz Oficial de Verificación (`HIL-MR-01` .. `HIL-MR-10`)

| Check ID | Invariante | Criterio Objetivo (`Megasonda v5.1.0`) | Comando / Evidencia | Veredicto |
| :--- | :--- | :--- | :--- | :---: |
| **`HIL-MR-01`** | **`BLD-03`, `H-3`, `ZERO-FLASH`, `ATLAS-SYNC`** | `check-glibc.sh` exit `0` (`<= GLIBC_2.13`, `softfp`, `/lib/ld-linux.so.3`, `0` `DT_NEEDED` prohibidos); `--self-test --json` `ok: true`; SHA-256 coincidente en SP-16 via `openssl dgst -sha256`; `LIVESP16_DEV_MODE=0`; `0` escrituras `/mnt/emmc` / flash; corpus `FRESH`. | `check-glibc.sh` + `openssl dgst -sha256` + `sp16-megasonda --self-test --json` + `build-livesp16-corpus.py --check` | `[ ] PASS` / `[ ] FAIL` |
| **`HIL-MR-02`** | **`S0` 2D Fast-Idle (`INV-MR-03`, `H-7`, `RED-08`, `ERR-12`)** | 16 Racks en pausa/silencio `< -90 dBFS` (`sleepingRacks_ == 0xFFFF`): **`Core 1 <= 1.5%`**, **`Core 3 <= 0.2%`**, **`Core 0 <= 5.0%`**, **`xruns_delta === 0`**, **`FPSCR.FZ\|DN = 0x63000010`**, `mlockall(MCL_CURRENT)` únicamente (`mcl_future_blocked: true`, `VmLck <= 64–128 MB`, `0` estado `D`). | `run-remote-ssh.js --scenario S0 --seconds 30` + `compare-profiles.js --gate s0 --max-c0 5.0` + `pr01-kernel-bench.json` | `[ ] PASS` / `[ ] FAIL` |
| **`HIL-MR-03`** | **`S2` Carga Concurrente & `128×3` ALSA (`INV-MR-01`, `RED-09`)** | `>= 4` Racks activos simultáneos + Studio DSP (`ParametricEQ`, `StudioComp`, `MultiDelay`, `MultiReverb`, `MasterLimiter`) a **`128×3`** Triple-SSI (`hw:ak4458audio,0` `16ch TDM256`, `hw:ak4452audio,0/1` `S24_LE`, sin `snd_pcm_link()`): **`0` XRUNs sostenidos** en `30 s` y soak `30 min` (`1800 s`), `temp_c < 75 °C` (`< 80 °C`). | `run-remote-ssh.js --scenario S2 --seconds 30` & `1800` + `pr02-alsa-mmap.json` (`xruns_delta === 0`, `period_frames === 128`) | `[ ] PASS` / `[ ] FAIL` |
| **`HIL-MR-04`** | **`GlobalVoicePool(48)` & Muted-Rack Gate (`INV-MR-03`, `INV-MR-12`)** | Saturación `> 48` voces con `activeCount <= 48`, 4-tier stealing + fade `2 ms` sin clicks; Rack muteado (`MUTE + Pad r`) cae a `0%` DSP / `0` robos tras `4` bloques `< -90 dBFS` y reingresa **phase-locked** al desmutear mid-bar; Per-Rack Choke Group aislado. | Prueba auditiva + `telemetry.json` (`dsp_load_pct` caída/subida) + verificación `ChokeGroup 1` entre `R01` y `R03` (`0` XRUNs) | `[ ] PASS` / `[ ] FAIL` |
| **`HIL-MR-05`** | **Sparse FX `64` Cap, `DspBudgetGovernor` & RAM 2 Planos (`1,016,612 KiB` DDR3)** | `fxMap_[16][16]` acepta `64` cadenas activas y rechaza limpiamente la `#65`; `DspBudgetGovernor` alerta a `80%` (`560k` ciclos), bloquea heavy DSP a `85%` y suelta `<= 70%` (`16` bloques); **Plano A (`S2` liviano `<= 60 MB` samples):** `rss_kb_max < 122880` (`< 120 MiB`, tolerancia `< 150 MiB`), sin crecimiento monotónico en `30 min`; **Plano B (Show real + Studio DSP + CLAP):** `<= 700–720 MB` RSS (`SamplePool 512 MB` + `64 MB` LRU + `Role::Stream`, `DevicePool + CLAP 64–128 MB`, `mlock <= 64–128 MB`, `~250–300 MB` OS/`galcore`/page cache; ref. [`HARDWARE-BURNIN-CHECKLIST.md`](../HARDWARE-BURNIN-CHECKLIST.md)). | `d9/summary.json` (`rss_kb_max` Plano A / Plano B) + `/proc/<pid>/status` (`VmRSS`/`VmHWM`/`VmLck`) + rechazo cadena `#65` con `0` XRUNs | `[ ] PASS` / `[ ] FAIL` |
| **`HIL-MR-06`** | **Superficie Multi-Rack (`WF-MR-03..08`, `INV-MR-06..11`)** | `Selector` Global (`focusedScene < 0`) gira rápido sin audio cuts ni chasing borders; `MUTE + Pad` Rack vs Track (`noteTriggers == 0`); `STEP 1..16` + P-lock release limpio; `3`-scope `PATTERN + STEP`; `HOME` `MixerScreen` L1↔L2 + `rackPeak[16][2]`; `Arranger` `rackMask`; `0` teclas `Ext*`. | Inspección visual `800×480` + prueba física en panel (`WF-MR-03..08`) + `0` XRUNs en `telemetry.json` | `[ ] PASS` / `[ ] FAIL` |
| **`HIL-MR-07`** | **Panel LEDs & `AD7147` `REPEAT` Ribbon (`SPI-LED-CLAMP`, `CDC-SPI-32`)** | `TX[1..96]` RGB LEDs acotados **`0..74` (`0x4A`)**, `TX[110]` `1..4`, `CRC 0 / DROP 0`; `AD7147` `/dev/cdc_spi2.0` (`152:0`, `BPW=32, bytes=4, 3 ms`, sin `0x40017006`) en `REPEAT` ribbon sin stall `2,000 ms` ni spike al soltar (`releaseFrames = 1`). | `pr07-hmi-capture.json` (`hmi-golden/*.jsonl`) + `--spi-probe` / `--cdc-probe` + prueba física `REPEAT` | `[ ] PASS` / `[ ] FAIL` |
| **`HIL-MR-08`** | **Vivante `-fb`, `/dev/backlight` & `RED-02` (`INV-MS-BL`, `ERR-12`)** | `/dev/fb0` `800×480 RGB565` (`yres_virtual = 960` o `480`), VRAM Vivante `-fb` dentro de `SZ_16M` (`vram_budget_ok: true`); `/dev/backlight` (`156:0`) `ioctl 0x40047000` pasos `{0x13, 0x2c, 0x5b, 0x9e, 0xf8}` validado con `fstat()` vs `/dev/din_midi` (`155:0`); **`0` Kernel Oops** (`LCD BRIGHTNESS 1..5`). | `pr05-display-probe.json` + `pr05-gpu-bench.json` + `pr06-midi-probe.json` + `dmesg` limpio | `[ ] PASS` / `[ ] FAIL` |
| **`HIL-MR-09`** | **`Prophet-6 AFS` Single-Owner, `pin 133 = 0` & `H-05` (`RED-01`, `ERR-11`, `H-05`)** | Contención `Master ↔ Rack ↔ Track` muestra modal `"Prophet-6 AFS in use"` (`[Cancel]` / `[Move Here]`) con crossfade `256`-smp sin clicks ni cortes SSI; `sendGain=0.5f`, `returnGain=2.1672f`, `180°` invert, `DAC7811 [4..3276]`; **`pin 133 = 0`** permanente; `/dev/gpiodrv` `O_WRONLY \| O_CLOEXEC` (cero `read()` en `{5, 93, 126, 133, 134, 159}`). | `dsi-stdout.json` (`"gpio_133_restored": 0`, `"polarity": "inverted"`) + `/sys/kernel/debug/gpio` + `WF-MR-09` en vivo | `[ ] PASS` / `[ ] FAIL` |
| **`HIL-MR-10`** | **Teardown `RED-09`, `EXIT TO BOOTMENU` & Standby `bootmenu 1.3.0` (`rc=76`)** | `SHIFT + USB STOP` (`>= 1.5 s`) ejecuta `RED-09` (`pcmC1D1c -> pcmC1D1p -> pcmC1D0c -> pcmC1D0p -> pcmC0D0p`), `RED-02` `fb0(0,0)`, y vuelve limpio a `bootmenu` (`rc = 0`); `POWER` (`RX[5] bit 4 >= 50 ms`) ejecuta HardMute `TX[102]=1`, `AtomicWriter` (`H-1`), `RED-09`, `BOOTMENU_STANDBY_READY` + **`rc = 76`** (o `Trap C >= 12 ms` + `MS_RDONLY`); nunca abre `/dev/watchdog`. | `pr02-alsa-mmap.json` (`teardown_red09_ok: true`) + `stat /dev/watchdog` + `livesp16.log` & `bootmenu.log` (`0` `FATAL`/`FAT-fs`) | `[ ] PASS` / `[ ] FAIL` |

### Dictamen Final de Homologación (`PR-MR-04` Wave 4D)

- **Regla Go / No-Go:** Solo se certifica **`[ ] GO — CERTIFICADO PARA PRODUCCIÓN`** si **`10/10`** filas (`HIL-MR-01..HIL-MR-10`) obtienen **`PASS`** sin omisiones ni XRUNs. Cualquier fallo en `H-05`, `ERR-11`, `ERR-12`, `INV-MS-BL`, `INV-MS-WDG`, `CDC-SPI-32`, `RED-09`, `S0`, `S2` (`0` XRUNs / Plano A `rss_kb_max < 122880` tolerancia `< 150 MiB` o Plano B `> 720 MB` RSS) o `INV-FW-03` dicta **`[ ] NO-GO`** automático y requiere preservar `<USB>/livesp16.log`, `<USB>/bootmenu.log` y `d9/` antes de reintentar.
- **Firma Operador:** `________________________` · **Veredicto Final:** `[ ] GO` / `[ ] NO-GO`

---

## 4. Referencias Cruzadas & `ATLAS-SYNC`

- **Especificación Multi-Rack (`projects/livesp16/docs/`):**
  - [`PRD-SP16-LIVE-V5-MULTIRACK.md`](../00-inception/PRD-SP16-LIVE-V5-MULTIRACK.md)
  - [`ADR-TWL-05-multi-rack-concurrent-engine.md`](../00-inception/ADR-TWL-05-multi-rack-concurrent-engine.md)
  - [`SPEC-TO-TEST-MATRIX-V5-MULTIRACK.md`](../00-inception/SPEC-TO-TEST-MATRIX-V5-MULTIRACK.md)
  - [`THREAT-MODEL-V5-MULTIRACK.md`](../00-inception/THREAT-MODEL-V5-MULTIRACK.md)
  - [`USER-WORKFLOW-MATRIX-V5-MULTIRACK.md`](../00-inception/USER-WORKFLOW-MATRIX-V5-MULTIRACK.md)
  - [`HARDWARE-INVARIANTS.md`](../HARDWARE-INVARIANTS.md) · [`HARDWARE-BURNIN-CHECKLIST.md`](../HARDWARE-BURNIN-CHECKLIST.md) · [`RELEASE-AND-DEPLOY.md`](../RELEASE-AND-DEPLOY.md) · [`USB-INSTALL-GUIDE.md`](../USB-INSTALL-GUIDE.md)
- **Tooling de Build, Despliegue y Megasonda `v5.1.0`:**
  - [`unit-build.sh`](../../scripts/unit-build.sh) · [`armel-check.sh`](../../scripts/armel-check.sh) · [`check-glibc.sh`](../../toolchain/check-glibc.sh) · [`deploy-sp16.sh`](../../scripts/deploy-sp16.sh) · [`deploy-sp16.ps1`](../../scripts/deploy-sp16.ps1)
  - [`MEGASONDA-V5-RUNBOOK.md`](../../../../docs/02-operations/MEGASONDA-V5-RUNBOOK.md) · [`ADR-027`](../../../../docs/00-inception/ADR-027-megasonda-v5-sp16-hal-and-livesp16-profiler.md) · [`projects/sp16-hal/README.md`](../../../sp16-hal/README.md)
  - [`run-remote-ssh.js`](../../../pioneer-firmware-atlas/tools/megasonda/host/run-remote-ssh.js) · [`compare-profiles.js`](../../../pioneer-firmware-atlas/tools/megasonda/host/compare-profiles.js) · [`run-megasonda.sh`](../../../pioneer-firmware-atlas/tools/megasonda/scripts/run-megasonda.sh) · [`09-livesp16-profile.sh`](../../../pioneer-firmware-atlas/tools/megasonda/scripts/09-livesp16-profile.sh) · [`stage-to-usb.sh`](../../../pioneer-firmware-atlas/tools/megasonda/bootmenu-app/stage-to-usb.sh) · [`baseline-857de9c-S0.json`](../../../pioneer-firmware-atlas/tools/megasonda/baselines/baseline-857de9c-S0.json)

> **`ATLAS-SYNC:`** Validado con `sp16-atlas` MCP (`sp16_unified_atlas_query(verify)` `ok: true`, `errorCount: 0`; `sp16_hardware_query(live_limits)` `memTotalKb: 1016612, swapTotalKb: 0`; `sp16_hal_query`). Nota post-rebase sobre `two-layer` (`f4b739d4`): `python projects/livesp16/tools/atlas/build-livesp16-corpus.py --check` reporta `STALE_CORPUS` (`mismatchCount: 33`, `actual: 95e527ba3dd4d60a6901d059db4ac94ecd2209a1f37756c7dd067bc891d96da1` vs `be94e094310a3e2824b4e0b6d5a0b2316cb84ae12724befcc22a6c76db67b5e6`) por cambios de código mergeados en `PR-MR-04` (fuera del allowlist exclusivo de este runbook); regenerar el corpus a `"status": "FRESH"` antes del cierre HIL en `HIL-MR-01`. `INV-FW-03` limpio (`0` IPs RFC 1918, `0` llaves `dm-crypt`, `0` rutas absolutas de host, `0` marcadores pendientes, formato LF).
