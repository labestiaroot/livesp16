# Matriz de Especificación a Pruebas (Spec-to-Test) - PR-D2

Trazabilidad estricta 1:1 para los requisitos `D-01` a `D-19` y `Lote 4+` de `PR-D2`. Mandatorio para la certificación QA (L0-L4) en la Ola 5.

| Spec ID | Decisión Base | Archivo / Componente Objetivo | Suite de Prueba (Catch2) | Aserciones Exigidas & Detalles | L4 Mutation Target |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **SPEC-D2-01** | `D-01` Geometría Base | `src/gui/core/Layout.h` | `tests/unit/gui/test_layout_rigid.cpp` (NUEVO) | `REQUIRE(L::ContextBar.y == 32)`, `REQUIRE(L::KnobStrip.h == 96)`. `static_assert(L::onGrid(4))`. | `Layout::onGrid` |
| **SPEC-D2-02** | `D-01` Body Space | `src/gui/core/Layout.h` | `tests/unit/gui/test_layout_rigid.cpp` (NUEVO) | `REQUIRE(L::Body.h == 560)` asumiendo KnobStrip normal. | `Layout::Body` |
| **SPEC-D2-03** | `D-02` Colapso `KnobStrip` | `src/gui/core/Shell.cpp` | `tests/unit/gui/test_shell_modals.cpp` (NUEVO) | `REQUIRE(shell.getKnobStripHeight() == 0)` en pantallas unlinked. | `Shell::layoutUpdate` |
| **SPEC-D2-04** | `D-02` Body Collapse | `src/gui/core/Shell.cpp` | `tests/unit/gui/test_shell_modals.cpp` (NUEVO) | `REQUIRE(shell.getBodyHeight() == 656)` cuando KnobStrip colapsa. | `Shell::layoutUpdate` |
| **SPEC-D2-05** | `D-18` `FolderTabs` Rígido | `src/gui/theme/Theme.h` / `ThemeStyle` | `tests/unit/gui/test_theme_rigid.cpp` (NUEVO) | `REQUIRE(ThemeStyle::cornerRadius <= 2)`. Render pestaña activa sin divisor inferior. | `ThemeStyle::cornerRadius` |
| **SPEC-D2-06** | `D-19` No Light Theme | `tools/gen/gen_theme.py` | `tests/unit/gui/test_theme_gen.cpp` (NUEVO) | `REQUIRE_FALSE(tokens.contains("light"))`. Falla si existe paleta light. | `gen_theme.py` |
| **SPEC-D2-07** | `D-19` Theme Palette | `src/gui/core/UiState.h` (`ThemeStyle`) | `tests/unit/gui/test_theme_rigid.cpp` (NUEVO) | `REQUIRE(Palette.size() >= 21)`. 0 heap allocations en getters de color. | `ThemeStyle::color` |
| **SPEC-D2-08** | `D-07` `MixerScreen` Width | `src/gui/screens/mixer/MixerScreen.cpp` | `tests/unit/gui/test_mixer_screen.cpp` (NUEVO) | Valida ancho = `1244 lpx`: `16*68 + 12 + 3*48`. | `MixerScreen::layout` |
| **SPEC-D2-09** | `D-07` VU Faders Drag | `src/gui/widgets/Meter.cpp` | `tests/unit/gui/test_mixer_screen.cpp` (NUEVO) | `REQUIRE(meter.markerOver == true)`. Drag events actúan como fader. | `Meter::onDrag` |
| **SPEC-D2-10** | `D-07` Selección Marco | `src/gui/screens/mixer/MixerScreen.cpp` | `tests/unit/gui/test_mixer_screen.cpp` (NUEVO) | Dibujo de selección limitado a `2 lpx` de marco. | `MixerScreen::draw` |
| **SPEC-D2-11** | `D-06` `DeviceMatrixScreen` | `src/gui/screens/effects/DeviceMatrixScreen.cpp` | `tests/unit/gui/test_device_matrix_screen.cpp` (NUEVO) | 4 tabs principales + Outputs. `FixedText<24>` presente, std::string ausente. | `DeviceMatrixScreen::layout` |
| **SPEC-D2-12** | `D-06` Zero Dev Text | `src/gui/screens/effects/DeviceMatrixScreen.cpp` | `tests/unit/gui/test_device_matrix_screen.cpp` (NUEVO) | Ausencia de `"TOUCH SCROLL"`, `"1-TAP PATCHBAY..."`. | Texts estáticos |
| **SPEC-D2-13** | `D-11` Routing `Bar1..4` | `src/surface/InputRouter.cpp` | `tests/unit/surface/test_input_router.cpp` (EXISTENTE) | `dispatch(Btn::Bar1)` ejecuta contexto activo y no constantes globales incondicionales. | `InputRouter::handle` |
| **SPEC-D2-14** | `D-13` Fix Modal Name | `src/gui/core/Shell.cpp` (L275) | `tests/unit/gui/test_shell_modals.cpp` (NUEVO) | `REQUIRE(tab_.set(modalTitle) == true)` en invocación modal. | `Shell::enterModal` |
| **SPEC-D2-15** | `D-13` UID-913 Knobs 1:1 | `src/gui/core/Shell.cpp` | `tests/unit/gui/test_shell_modals.cpp` (NUEVO) | Knobs hardware ocultos o inactivos visualmente si modal no los provee. | `Shell::knobRouting` |
| **SPEC-D2-16** | `D-16` Dev Mode CBOR | `src/model/Project.h` | `tests/unit/services/test_two_layer_persistence.cpp` (EXISTENTE) | `REQUIRE(project.developerMode == false)` si el blob omitió el campo. | `Project::serialize` |
| **SPEC-D2-17** | `D-16` Sequence Follow | `src/model/Project.h` | `tests/unit/services/test_two_layer_persistence.cpp` (EXISTENTE) | Mutación CBOR de `sequenceFollow` = `true` persiste exitosamente. | `Project::serialize` |
| **SPEC-D2-18** | Seam `useDeviceTarget` | `src/app/parts/Effects.h` | `tests/unit/app/test_ui_router.cpp` (EXISTENTE) | Función `useDeviceTarget()` devuelve `"device.matrix"` o `"device.fx"`. | `EffectsPart::useDeviceTarget` |
| **SPEC-D2-19** | Seam `device.matrix` | `src/gui/popups/FxSelect.cpp` | `tests/unit/app/test_ui_router.cpp` (EXISTENTE) | FxSelect retorna action `"device.matrix.open"` y similares. | `FxSelect::commit` |
| **SPEC-D2-20** | `D-08` Lazy Load Screens | `src/gui/core/Shell.cpp` | `tests/unit/gui/test_shell_modals.cpp` (NUEVO) | Pantallas legacy (Ej. Utility v1) no instanciadas al arrancar (0 bytes RAM). | `Shell::lazyInit` |
| **SPEC-D2-21** | `Lote 4+` Playback Strip | `src/gui/screens/playback/PlaybackScreen.cpp` | `tests/unit/gui/test_playback_screen.cpp` (NUEVO) | Banda inferior `OverviewStrip` debe ser exactamente `h=44 lpx`. | `PlaybackScreen::layout` |
| **SPEC-D2-22** | `Lote 4+` Rail 160 | `src/gui/screens/playback/PlaybackScreen.cpp` | `tests/unit/gui/test_playback_screen.cpp` (NUEVO) | `Left Rail` mide `160 lpx` estrictos en `Playback`. | `PlaybackScreen::layout` |
| **SPEC-D2-23** | `D-04` SceneView No-Blue | `src/gui/screens/home/HomeScreen.cpp` | `tests/unit/gui/test_home_screen.cpp` (NUEVO) | `SceneView` dibuja sin barra azul `PAD FOCUS` y sin label `HOLD PAD`. | `HomeScreen::draw` |
| **SPEC-D2-24** | `D-10` TrackMenu Layout | `src/gui/screens/trackmenu/TrackMenuScreen.cpp`| `tests/unit/gui/test_trackmenu.cpp` (NUEVO) | `REQUIRE` tres bandas proporcionales y LEDs compactos `4+4+4+4`. | `TrackMenuScreen::layout` |
| **SPEC-D2-25** | `D-17` Utility UI | `src/gui/screens/utility/SettingsList.cpp` | `tests/unit/app/test_settings.cpp` (EXISTENTE) | Panel dividido en 2 columnas, tap validado en listado. | `SettingsList::draw` |
| **SPEC-D2-26** | RAM RT Budgets | Todas las Pantallas | `tests/unit/app/test_rt_allocs.cpp` (NUEVO) | `REQUIRE(AppAllocCount() == 0)` durante rendering activo. | Render Loops |

*(La suite de pruebas requiere el uso de Catch2 estricto. Está prohibido validar contra strings estáticas para lógicas de estado. El framework de mutación debe certificar el 100% en los targets L4).*