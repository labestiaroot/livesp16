# ARRANGER commands (UiCommand ids the domain implements; rows are 0-based)

- `arranger.insertCurrent` — a = row: insert the current scene / pattern (REPEAT 1, BPM --) before row a (UI-303).
- `arranger.move` — a = from, b = to: move a row (SHIFT + turn, ARR-003).
- `arranger.duplicate` — a = row: duplicate the row directly after itself (SHIFT + COPY).
- `arranger.copy` — a = row: copy the row to the arrangement clipboard (ARR-012).
- `arranger.paste` — a = row: insert the clipboard's row before row a (UI-304).
- `arranger.delete` — a = row: delete it (undoable, EDT-007).
- `arranger.clear` — delete every row (SHIFT + DELETE after the question, UID-582).
- `arranger.edit` — a = row, b = field (0 SCENE, 1 PATTERN, 2 REPEAT, 3 BPM), c = value (BPM × 10; 0 = "--").
- `arranger.append` — a = field, b = value (as `arranger.edit`): append the current scene / pattern row with the turned
  field (UI-302).
- `arranger.start` — a = row: start the song from that row (SHIFT + push with ARRANGEMENT on, UI-305).
- `edit.undo`, `edit.redo` — the document's undo / redo (ext.undo / ext.redo on this screen).
