# SCENE MANAGER: commands

Scenes, patterns and tracks are 0-based. `at` = scene × 16 + pattern. `track` −1 = all tracks. Every edit is one
undo step on the session's one clipboard (EDT-010); a command returns false when the domain refuses it (no toast then).

- `scene.queue` a = scene, b = pattern: switch to it — queued to the switch boundary while playing, at once when stopped (SCN-021: the current one again cancels)
- `scene.copy` a = scene: copy the scene to the clipboard
- `scene.paste` a = scene: paste the clipboard's scene onto it
- `scene.swap` a, b = scenes: exchange two scenes (SHIFT + PASTE)
- `scene.delete` a = scene: reset the scene and its patterns to defaults
- `pattern.copy` a = scene, b = pattern: copy the pattern
- `pattern.paste` a = scene, b = pattern: paste the clipboard's pattern onto it
- `pattern.swap` a = source `at`, b = destination `at`: exchange two patterns (SHIFT + PASTE)
- `pattern.delete` a = scene, b = pattern: reset the pattern
- `steps.copy` a = `at`, b = track, c = first step << 8 | step count: copy a step range (SEQ. tab)
- `steps.paste` a = `at`, b = track, c = first step: paste the copied range there (wraps at the pattern length, EDT-005)
- `steps.delete` a = `at`, b = track, c = first step << 8 | step count: clear a step range
- `track.copy` a = scene, b = track, c = 1 with its sequence: copy a track (TRACK tab)
- `track.paste` a = scene, b = track, c = 1 with its sequence: paste the copied track onto it
- `track.delete` a = scene, b = track, c = 1 with its sequence: reset the track to defaults

Not a command: SCENE NAME is text, so the `"sceneManager"` view carries `setName(scene, name)`. Scene colour and scene
BPM are the scene.colour / scene.bpm parameters (scope = the scene's bits).
