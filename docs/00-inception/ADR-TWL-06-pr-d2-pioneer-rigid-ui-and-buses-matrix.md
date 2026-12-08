# ADR-TWL-06: PR-D2 UI Overhaul, Pioneer Rigid Geometry & Devices Matrix

**Status:** Accepted (Ola 0 Inception & Spec-First)
**Context:** `PR-D2` / `livesp16` (`feat/d2-ui-overhaul-matrix`)

## 1. Context & Motivation
El diseño actual en `livesp16` presenta un tema visual blando heredado de iteraciones previas (`freesp16`), radios de borde excesivos, redundancia de controles dev y un espacio ineficiente en la matriz `800x480`. `PR-D2` establece la gramática visual "Pioneer Rígida" (basada en el diseño de estudio TORAIZ PRO), optimiza cada pixel al rigor de `4 lpx`, implementa pestañas contenedoras estilo carpeta (`gui::FolderTabs`), y resuelve de forma nativa la arquitectura de `MixerScreen`, `DeviceMatrixScreen` y el colapsado contextual del `KnobStrip`.

## 2. Decisiones de Arquitectura Design System (D-18 & D-19)
- **D-19: Eliminación del Tema `light` & Contrato `ThemeStyle`**:
  - Eliminación absoluta del tema "light" en `resources/design/tokens.json`, `tools/gen/gen_theme.py`, `src/gui/theme/Theme.h`, y `src/gui/screens/utility/SettingsList.cpp`.
  - El tema oficial es `TORAIZ PRO STUDIO` (Dark).
  - El contrato `ThemeStyle` se desacopla en `src/gui/core/UiState.h`, definiendo `struct ThemeStyle { float cornerRadius; float outlineWidth; };` con radios `0..2 lpx`, contornos `1.5..2 lpx` y `Palette` (21 colores base + `track[16]`). No existen reservas dinámicas (cero allocs RT). Listo para inyección externa futura.
- **D-18: Primitiva `gui::FolderTabs`**:
  - Implementación de pestañas reales estilo carpeta. La pestaña activa se fusiona con el marco de contenido (sin línea divisora inferior) y lleva una barra de acento superior de `2-3 lpx`. Las pestañas inactivas se dibujan por detrás, alineadas a la grilla estricta de `4 lpx`.

## 3. Geometría Exacta a 4 lpx (`static_assert(L::onGrid)`)
Contratos exactos en `src/gui/core/Layout.h`:
- **Regiones Globales (`1280x768 lpx`)**:
  - `StatusRow`: `RectF{0, 0, 1280, 32}` (h=32)
  - `ContextBar`: `RectF{0, 32, 1280, 80}` (h=80). `slotA`, `slotB BPM`, `slotD BAR:BEAT:STEP`, `slotE [MIXER] [BUSES] [XY FX reserved] [SONG] [UTILITY]`.
  - `KnobStrip`: `RectF{0, 672, 1280, 96}` (h=96).
  - `Body` (cuando `KnobStrip` está activo): `RectF{0, 112, 1280, 560}`.
  - `Body` (cuando `KnobStrip` está colapsado a `h=0`): `RectF{0, 112, 1280, 656}`.
  - `Left Rail`: Ancho fijo `w=160`.
  - `OverviewStrip`: Altura fija `h=44` (Playback/Waveform).
- **Vista `SceneView` (D-04)**: Dual `4x4` asimétrica (44% Racks, 56% Tracks). Sin barra azul de foco. Eliminado el texto `"HOLD PAD"`. Cabecera atenuada.
- **Vista `MixerScreen` (D-07)**:
  - Estructura base de `FolderTabs` en la cabecera superior.
  - Aritmética exacta de ancho confirmada: `16` canales x `68 lpx` pitch (`1088 lpx`) + `12 lpx` divisor + `3` faders de bus x `48 lpx` (`144 lpx`) = `1244 lpx`. Cabe perfecto dentro del ancho útil de `1248 lpx` / `1280 lpx`.
  - Vúmetros integrados en `src/gui/widgets/Meter.cpp` con `markerOver = true`, arrastrables sobre toda el área vertical. Selección visual únicamente mediante marco interior de acento de `2 lpx`.
- **`DeviceMatrixScreen` & `TrackMenuScreen` (D-06, D-10)**:
  - `DeviceMatrixScreen`: 4 Tabs principales + `O1` (Outputs). Sin textos dev/debug en pantalla.
  - `TrackMenuScreen`: 3 Bandas horizontales para flujo de señal ("Signal Flow Pioneer"), histogramas unificados compactos (4+4+4+4 LEDs).
- **Modals 1:1**: Pantallas estandarizadas a marcos limpios y proporcionados 1:1, ocultando controles inactivos al fondo (`UID-913`). `SHIFT` = Fine Tune.

## 4. Seams de Backend & Surface (Ola 1A)
- `DeviceMatrixView` (en `src/gui/screens/home/DeviceChainView.h`): Tipos estrictos vía `FixedText<24>` (cero heap allocs).
- `EffectsPart::useDeviceTarget()` (`src/app/parts/Effects.h` y `src/gui/popups/FxSelect.cpp`): Resoluciones limítrofes entre `"device.matrix"` y `"device.fx"`. Soporte a los comandos `device.matrix.{select, open, toggleBypass, move, setRack}`.
- `UiFeed::rackPeakHold[16]`: Exposición mediante struct en `src/gui/core/Feeds.h` para visualización `Peak dB` numérica en el Mixer.
- **Ajustes de Modelo (`src/model/Project.h`)**: 
  - `SEQUENCE FOLLOW` y `DEVELOPER MODE`: Campos `bool` persistidos en CBOR (append-only, default = `OFF`). Se actualizan desde `UTILITY -> SYSTEM` (fail-closed).
- **Hardware Integration & Routing**:
  - Eventos `Bar1..Bar4` rutados de manera contextual en `src/surface/InputRouter.h` y `.cpp`.
  - Fix en `src/gui/core/Shell.cpp:275` para llamar `tab_.set(modalTitle)`.

## 5. Contratos de Presupuesto Hardware
- Todo el código debe compilar limpio bajo la toolchain `armel softfp <= GLIBC_2.13`.
- **RAM / GPU**: Anillo VBO acotado `<= 768 KiB`. `5` Pantallas legacy bajo carga lazy (`Shell::enterScreen` / `Shell::lazyInit`) consumiendo `0%` CPU / `0` bytes RAM inactivos.
- **CPU RT**: Core 0 `<= 25%` max budget para UI thread @ 60 FPS fijos.
- **Memoria RT**: Cero asignaciones en RT (`APP_RT_CHECKS=ON`).

## 6. Plan de Particionamiento Anti-Colisión (Olas)
El flujo de ejecución está estrictamente delimitado para evitar colisiones:
- **Ola 1A (`lead-backend`)**: `src/model/**`, `src/app/**`, `src/domain/**`, `src/surface/**`, `src/gui/core/Feeds.h`, `src/gui/core/UiState.h`, `src/gui/screens/home/DeviceChainView.h` (`DeviceMatrixView`, `EffectsPart::useDeviceTarget()`, comandos `device.matrix.*`, `UiFeed::rackPeakHold[16]`, `SEQUENCE FOLLOW`, `DEVELOPER MODE`, `Bar1..Bar4` contextuales).
- **Ola 1B (`lead-frontend`)**: `resources/design/tokens.json`, `tools/gen/gen_theme.py`, `src/gui/theme/**` (`Theme.h` sin `light` + `ThemeStyle`), `src/gui/core/Layout.h`, `src/gui/core/Shell.h/.cpp` (colapso `KnobStrip`, fix `L275` `tab_.set(...)`, modals `1:1` + `UID-913`), `src/gui/widgets/**` (`StatusRow`, `ContextBar`, `KnobStrip`, nueva primitiva `FolderTabs`, `ChannelStrip`, `Meter`).
- **Ola 1C (`dev-frontend`)**: `src/gui/screens/home/HomeScreen.cpp`, `src/gui/screens/mixer/MixerScreen.cpp`, nueva `src/gui/screens/effects/DeviceMatrixScreen.cpp` (o insertado en `Screens.cpp`), `src/gui/screens/effects/EffectScreens.cpp`, `src/gui/popups/FxSelect.cpp`.
- **Ola 1D (`dev-frontend`)**: `src/gui/screens/trackmenu/TrackMenuScreen.cpp`, `src/gui/screens/playback/PlaybackScreen.cpp`, `src/gui/widgets/WaveformEditor.h/.cpp`, `src/gui/screens/sequence/SequenceScreen.cpp`, `src/gui/screens/motion/MotionScreen.cpp`, `Sampling*`, `RenderAudio*`, Modals `1:1` (`AmpEnvelope`, `Lfo`, `SetScale`, `Browse`, `Cc1/2`, `Project`, `Utility` 2-Panes + `src/gui/screens/utility/SettingsList.cpp`), `BpmQuantize`, Rename `Dialog` `8` quick-chips, y herencia lazy `5` pantallas en desuso.