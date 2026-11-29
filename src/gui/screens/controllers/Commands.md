# CONTROLLERS / KEYBOARD MAP: commands and popups

The controller layer applies these and keeps the views `utility.controllers` / `utility.keyboardMap` current
(ControllersView.h). a = the port index into `ControllersView::ports`.

- `controllers.setRole` — b = 0 AUTO, 1 CONTROLLER, 2 INSTRUMENT.
- `controllers.setCurve` — b = PAD CURVE 0–7 (HARD 3 … SOFT 3, FIXED).
- `controllers.setThreshold` / `controllers.setSensitivity` — b = 1–16.
- `controllers.setFixedVelocity` — b = 1–127.
- `controllers.setTrim` — b = the pad 0–15, c = −20…+20.
- `controllers.selectPort` — the port the next PROFILE popup is about (sent just before `utility.controllers.profile`);
  the view reports it as `selectedPort`.
- `controllers.setProfile` — b = 0 AUTO (by port name), else the profile `ControllersView::profiles[b − 1]` (sent by
  the PROFILE popup).
- `controllers.assignLearned` — a = the index into `ControllersView::logicalControls`: binds the captured message
  (sent by the LOGICAL CONTROL popup); learning goes on (`learn` = Waiting).
- `controllers.startLearn` — arms MIDI LEARN on the port (false = refused: the page stays in the list).
- `controllers.cancelLearn` — ends MIDI LEARN (the page's ‹ CONTROLLERS row, leaving the page).
KEYBOARD MAP's rows are the platform's hal::KeyBindings rows (a desktop's keyboard; none elsewhere):

- `keyboard.capture` — a = the KEYBOARD MAP row: wait for a key (`capturing` = a until it arrives or Esc cancels).
- `keyboard.reset` — a = the row: back to its default key (SHIFT + push, CLEAR).
- `keyboard.cancel` — ends a capture (leaving the page).

Popups opened by id (the popup layer's lists; v1 built them inline):

- `utility.controllers.profile` — PROFILE: "AUTO (by port name)" then every profile; sets the selected port's profile.
- `utility.controllers.learnControl` — LOGICAL CONTROL: every logical control (`ControllersView::logicalControls`);
  saves the learned message as the learn port's user profile and keeps learning.
