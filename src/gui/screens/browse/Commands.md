# BROWSE commands (UiCommand ids; the domain's library adapter keeps the "browse" view current)

- `browse.open` — a = track 0–15: (re)builds the tree from the locations (LIB-001/002), collapsed, then opens it down to the track's assigned file and asks the screen to focus it (`BrowseView::focusRow` + `focusSerial`; LIB-018). Sent on entry and by ASSIGNED SAMPLE.
- `browse.resume` — a = track 0–15: entry. The first time as `browse.open`; later the tree as it was left (its open folders listed afresh, the focus on the same row; a TEXT list kept as it is), from any screen or track.
- `browse.focus` — a = row: the focused row changed (the view's free space follows its location, LIB-004; INFO its length).
- `browse.preview` — a = row, or −1 = stop: plays the row's file (LIB-011, UI-313). The screen sends −1 when it leaves, when PREVIEW goes off and when the focus moves to a folder.
- `browse.toggle` — a = row, b = SORT (0 A→Z, 1 Z→A): expands a closed folder (BACK on the screen sends it for the focused row's folder: up one level) (its entries listed in that order; an empty folder holds one "Empty" row) or collapses an open one. The listing may arrive later; the view changes when it does.
- `browse.load` — a = track, b = row, c = LOAD TO (0 TRACK, 1 SLICES, 2 FOLDER → TRACKS): loads the row's file onto the track (undoable). Progress shows in `BrowseView::loading` / `loadingRow`; a failure is the domain's "Can't load" message (error glyph, OK).
- `browse.unload` — a = track: removes the track's sample (undoable). The screen toasts "Unloaded" (UID-683).
- `browse.delete` — a = row: a file of a writable location (`BrowseRowInfo::deletable`). The app asks first (DELETE SAMPLE: the name, how many tracks of the project use it, CANCEL / DELETE), then removes the file and its stock `.dat` sidecar for good, relists the tree (the focus on the row after it) and toasts "Deleted <name>"; a failure is "Can't delete".
- `browse.setting` — a = setting (0 FILTER TYPE, 1 SORT, 2 PREVIEW, 3 PREVIEW VOLUME, 4 PREVIEW MONITOR, 5 LOAD TO), b = value: a browse preference changed (v1 kept them as Global parameters; v2 has no catalogue row, so the screen keeps the value unless the ParamSource knows the `browse.*` key).

- `browse.search.<text>` — the search dialog's GO: FILTER TYPE = TEXT, the hits of `<text>` over every location (the text rides on the id: UiCommand carries none; an empty text = back to FOLDER).

Popup ids opened: `browse.filterType` (FILTER TYPE list FOLDER / TEXT; TEXT opens `browse.search`, the "Search samples" text dialog with CANCEL / GO whose result lists the hits with the title `TEXT: "<query>"`, or one row `No samples match "<query>"`), `browse.setting` (SETTING: PREVIEW MONITOR MASTER + HEADPHONES / HEADPHONES, PREVIEW VOLUME 0–127).

View read: `browse` (BrowseView.h).
