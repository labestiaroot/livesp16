---
id: threat-model-pr-d2
status: approved
target: livesp16-0.2.0-pr-d2
version: 0.2.0-dev
date: 2026-12-08
author: security-director (red-team-critic)
tier: Tier S
branch: feat/d2-ui-overhaul-matrix
invariants_enforced:
  - INV-FW-03
  - INV-MS-BL
  - INV-MS-WDG
  - H-05
  - ERR-11
  - ERR-12
  - UID-913
  - ZERO-FLASH
sanitization_policy: "Strict INV-FW-03 clean-room hygiene: zero dm-crypt key material/filenames, zero RFC 1918 private IPs, zero host absolute paths, zero placeholder tokens"
---

# Threat Model & Adversarial Security Specification — `PR-D2` (`UI Overhaul & Devices Matrix`)

> **Estado:** `SELLADO FORMAL (Wave 0 — Especificación Vinculante para PR-D2)`
> **Alcance:** `projects/livesp16/` (`AGPL-3.0-only`, C++20, `0% JUCE`, `PR-D2` UI Overhaul Matrix).
> **Documentos Vinculados:** `pr_d2_ui_architecture_decisions.md` · `HARDWARE-INVARIANTS.md`.
> **Higiene Clean-Room (`INV-FW-03` & `ADR-011`):** Cero nombres o bytes de llaves `dm-crypt`, cero direcciones IP privadas RFC 1918 literales, cero rutas absolutas del host, cero marcadores incompletos, cero mocks de datos.

---

## 1. Modelo STRIDE / CWE & Superficie de Seguridad Hardware SP-16

La reestructuración de la interfaz gráfica y la matriz de ruteo en `PR-D2` requiere confinar la superficie táctil y de sistema operativo para prevenir corrupciones RT, cierres inesperados y violaciones de hardware (especialmente en la capa de audio ALSA y pines de control).

### 1.1 Fail-Closed `DEVELOPER MODE: OFF` (`UTILITY`)
- **Riesgo (CWE-1321 / CWE-843):** Exposición de configuraciones desktop (`OUTPUT CHANNEL MAP` con `AFS SEND/RETURN`, `PARITY MODE`, `HW LIMITER`, `UI SCALE`, `SIXTEEN EXTENSIONS`, `mixer.afs`) en hardware físico que pueden romper las convenciones de audio e inducir panics.
- **Mitigación:** Garantizar un `DEVELOPER MODE` en estado `OFF` (fail-closed) por defecto. Todas las opciones peligrosas quedan ocultas y nunca alteran el ruteo de hardware del DAC `AK4458`/`AK4452` ni del Prophet-6 DSF. Específicamente, el pin `GPIO5_IO05` (`ERR-11`) debe permanecer siempre en `0` (Runtime THRU) para no activar el Factory Audio Test Mode.

### 1.2 Integridad de Entrada Táctil & Modals (`UID-913` / CWE-20 / CWE-129)
- **Riesgo:** Desbordamientos de buffer por nombres largos, índices de pantalla fuera de límites, o acciones ocultas destructivas originadas en eventos passthrough a través de Modals.
- **Mitigación:** 
  - Clamping estricto en el arrastre (drag) de faders sobre los Vúmetros (`16` canales + `3` buses `SND A/B/MST`).
  - Validación rígida de índices en `DeviceMatrix` (`rack 0..15`, `track 0..15`, `slot 0..5`).
  - Prevención de desbordamientos al usar `FixedText<24>` y `snprintf`.
  - En Modals, aislamiento passthrough `UID-913` seguro: el mapeo de `SHIFT = Fine Tune` y pads/encoders debe filtrar eventos y no disparar acciones de pantallas subyacentes destructivas si no están explícitamente autorizadas (los pads/encoders sin binding pasan a la pantalla posterior, pero se debe bloquear mutaciones críticas ocultas).

### 1.3 Invariantes de Supervivencia Hardware & RT (`H-05`, `ERR-12`, `INV-MS-BL`)
- **Riesgo (CWE-400 / CWE-362):** La GUI invoca ioctls de kernel que causan OOM, Oops del kernel o stalls impredecibles.
- **Mitigación (Obligatorio):**
  - **NO** abrir `/dev/watchdog` (`INV-MS-WDG`).
  - **NO** leer pines prohibidos de `/dev/gpiodrv` (`H-05`, pins `{5, 93, 126, 133, 134, 159}`).
  - **NO** usar `mlockall(MCL_FUTURE)` (`ERR-12`, causa deadlock con Vivante).
  - **NO** tocar `/sys/class/backlight/backlight*` (`INV-MS-BL`, causa do_DataAbort).
  - Mantener `0` heap allocations (bloqueos) en los hilos RT/GUI.
  - Asegurar `VBO <= 768 KiB` en la memoria del Vivante GC2000 (`SZ_16M` pool).
  - Compilación cruzada estricta para `armel <= GLIBC_2.13`.

### 1.4 Seguridad del Futuro Loader de Custom Themes (`D-19`)
- **Riesgo (CWE-22 / CWE-78):** Inyección de path transversal, ejecución de código o parseo inseguro cuando se carguen temas `.json` desde USB/SD en el futuro.
- **Mitigación Preventiva:** Definir en esta fase (`D-19`) que `ThemeStyle` emplee validación estricta de claves y colores hexadecimales en rangos cerrados. Fallback fail-closed automático hacia el tema base `TORAIZ PRO STUDIO`. No permitir paths ni strings ejecutables dentro del theme.

### 1.5 Higiene Clean-Room (`INV-FW-03`) & Anti-Mock (`ADR-011`)
- Cumplimiento absoluto: `0` mocks, `0` datos sintéticos inyectados en runtime.
- Sin IPs privadas RFC 1918 hardcodeadas, sin rutas `C:\...` de Windows en el binario.

---

## 2. Lista de Controles Verificables (Auditorías Posteriores)

| Fase / Sub-agente | Tarea de Verificación |
| :--- | :--- |
| **Ola 3 (`dev-core-hardener`)** | Fuzzing táctil sobre los `16` canales del fader-sobre-VU; pruebas de clamping de índices (`rack/track/slot`); validación del OOM Vivante y `VBO`. |
| **Ola 3 (`dev-core-hardener`)** | Garantizar `DEVELOPER MODE: OFF` bloqueado por defecto y que `ERR-11` (pin `133`) permanece en `0`. |
| **Ola 5 (`qa-mutation-auditor`)** | Matar `100%` de los mutantes inyectados en la lógica de selección táctil, passthrough modal (`UID-913`) y clamping de bounds de `DeviceMatrix`. |
