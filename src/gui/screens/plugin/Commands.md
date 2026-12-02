# PLUGIN commands (UiCommand ids)

The PLUGIN page (`track.plugin`) and a PLUGIN track's TRACK MENU, over the view `plugin.page` (PluginView.h). They act
on the selected track's plug-in in the current scene; the app ignores them (returns false) while it does not run.

- `plugin.screen` — a = 1: the PLUGIN page is shown (the plug-in's org.sixteen.screen/2 canvas opens), 0: it was left
  (the canvas closes).
- `plugin.turn` — a = encoder 0–5, b = detents, c = 1 while SHIFT is held: turns the parameter on the encoders' page
  (SHIFT: slots 7–8 on encoders 1–2 when the page has them, else a fine turn); one edit gesture until a pause.
- `plugin.page` — a = pages to step (±): the encoders' page (clamped).
- `plugin.touch` — a = phase (0 down, 1 move, 2 up), b, c = canvas pixel: a touch on the canvas.
- `plugin.selector` — a = detents: the rotary, to the canvas.
- `plugin.push` — the rotary's push, to the canvas.

BYPASS is the parameter `plugin.bypass` (an undoable track value), not a command. PRESETS is the popup `plugin.presets`
over the view `plugin.presets` (PluginPresets.h: a source object, since saving needs a name), not a command.
