# Effect screens commands (FX1 / FX2, and MIXER's MASTER/SEND FX through the same panel)

- `fx.toggleBypass` — a = FX slot (FxSlot: 0 FX1, 1 FX2, 2 SEND, 3 MASTER), b = scene 0–15, c = track 0–15: flips the slot's bypass (SetFxBypass, FX-044). Shared with TRACK MENU's FX cards.
- `fx.meter` — a = FX slot (FxSlot), b = scene 0–15, c = track 0–15: the slot whose peaks and telemetry the engine measures for the panel's visual (FxMeteredSlot; one slot at a time), read back as view `fx.live`.
- `fx.setMode` — a = scene 0–15, b = FX mode (FxMode: 0 BOTH, 1 SEND, 2 MASTER): sets the scene's FX mode (SetFxMode, FX-008) — the bus page's MASTER | SEND segment in a parity mode, and the banner's USE SEND / USE MASTER.

- `fx.plugin.page` — a = FX slot (FxSlot), b = scope (UiState::trackScope), c = pages to step (wraps): the PLUGIN slot's encoder page (its remote-control pages).
- `fx.plugin.editor` — a = FX slot, b = scope, c = 1 open / 0 close: the PLUGIN slot's EDITOR (the plug-in's screen; one open at a time; the app closes it once no effect page shows it).
- `fx.plugin.touch` — a = phase (0 down, 1 drag, 2 up), b / c = x / y in the open screen's pixels.
- `fx.plugin.selector` — a = 0 turn by b detents / 1 push, c = scope: the selector on the open screen.

Option values and knob values are parameters (`FxSlotView::options[i].key`, `columns[n]`) written through the ParamSource.

Popup ids opened:
- PLUGIN's PRESETS — no id: `ScreenHost::showList(pluginPresetsList(host, source))` over the slot's source (`fx.plugin`'s `presets`), the PLUGIN tracks' PRESETS list (gui/screens/plugin/PluginPresets.h: SAVE PRESET…, the user presets, the bundled ones or INIT; a load is one undo step).
- `fx.select` — the SELECT FX grid of the slot shown (the popup reads `ScreenHost::current().id`: `track.fx2` → FX2, `mixer.busFx` → the bus page, else FX1); its choice is the domain's SelectFxType (FX-041).
- an option's key (e.g. the effect's TYPE parameter) — the list over that enum parameter (v1 openSelector: title = its label, rows = its labels, current ✓).

A PLUGIN slot's knobs are parameter keys too: `<slot>.plugin.c1` … `c6` (the plug-in's current page, slots 1–6) and `<slot>.plugin.mix`.

Views read: `fx.plugin` (FxPluginView.h: per slot the plug-in's name, loaded, screen, editor, page, its PRESETS source; the open screen's pixels), `fx.slots` (FxView.h) and `fx.live` (FxLiveView: the metered slot's IN / OUT, telemetry and track triggers). `fx.slots` supplies per slot the effect id / name / icon, bypass, the six knob keys (the synced forms while the effect's SYNC is on), the option row (key, control, cell), the LO-FI bracket, the MIX hint, SYNC, the visual kind and the scene's FX mode.
