# Effect screens commands (FX1 / FX2, and MIXER's MASTER/SEND FX through the same panel)

- `fx.toggleBypass` — a = FX slot (FxSlot: 0 FX1, 1 FX2, 2 SEND, 3 MASTER), b = scene 0–15, c = track 0–15: flips the slot's bypass (SetFxBypass, FX-044). Shared with TRACK MENU's FX cards.
- `fx.meter` — a = FX slot (FxSlot), b = scene 0–15, c = track 0–15: the slot whose peaks and telemetry the engine measures for the panel's visual (FxMeteredSlot; one slot at a time), read back as view `fx.live`.
- `fx.setMode` — a = scene 0–15, b = FX mode (FxMode: 0 BOTH, 1 SEND, 2 MASTER): sets the scene's FX mode (SetFxMode, FX-008) — the bus page's MASTER | SEND segment in a parity mode, and the banner's USE SEND / USE MASTER.

Option values and knob values are parameters (`FxSlotView::options[i].key`, `columns[n]`) written through the ParamSource.

Popup ids opened:
- `fx.select` — the SELECT FX grid of the slot shown (the popup reads `ScreenHost::current().id`: `track.fx2` → FX2, `mixer.busFx` → the bus page, else FX1); its choice is the domain's SelectFxType (FX-041).
- an option's key (e.g. the effect's TYPE parameter) — the list over that enum parameter (v1 openSelector: title = its label, rows = its labels, current ✓).

Views read: `fx.slots` (FxView.h) and `fx.live` (FxLiveView: the metered slot's IN / OUT, telemetry and track triggers). `fx.slots` supplies per slot the effect id / name / icon, bypass, the six knob keys (the synced forms while the effect's SYNC is on), the option row (key, control, cell), the LO-FI bracket, the MIX hint, SYNC, the visual kind and the scene's FX mode.
