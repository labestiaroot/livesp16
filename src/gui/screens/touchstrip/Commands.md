# TOUCH STRIP SETTING: commands and popups

BOTTOM / TOP VALUE are ParamSource values (`ribbon.userBottom` / `ribbon.userTop`, 0–1, scope = set × 8 + place).

- `ribbon.selectPlace` — a = the set (0 USER1, 1 USER2), b = the place 0–7: the place the next popup is about.
- `ribbon.assignItem` / `ribbon.deleteItem` — sent by the popups below (a = set, b = place): assign the chosen target
  (a place past the list's end appends), remove the item (the later items move up). One undo step each.
  `ribbon.assignItem`'s c = the index into the view's `targets` (TouchStripView.h).

Popups opened by id (the popup layer's; v1 built them inline):

- `utility.touchStrip.select` — SELECT PARAMETER: NONE first, then the strip targets grouped with headers (FX groups for
  the effects in the selected track's slots), the current one marked; an empty place opens on the first PLAYBACK row.
- `utility.touchStrip.delete` — DELETE: "Remove <MODULE › NAME> from USER<n>?" CANCEL / DELETE (destructive).
