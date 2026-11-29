# TOUCH PANEL CALIBRATION: commands

- `touch.calibrationPoint` — a = the target 0–2 (TouchCalibrationView.h `kTargets`), b / c = the logical point
  (800 × 480) the touch reported for it under the current calibration.
- `touch.calibrate` — the three points are in: the app solves the correction, composes it with the platform's current
  calibration and sets it (the unit saves it). false = not applied (a degenerate or implausible set of touches, or
  no touch screen to calibrate): the screen asks for another round.
