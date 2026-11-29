# UTILITY (SettingsList): commands and popups

Values go through the ParamSource by key (gui/screens/utility/SettingsColumns.h); what is not a value:

- `audio.selectInterface` — a = the AUDIO INTERFACE option (0 = INTERNAL, then the view's `interfaces` in order); the app switches the device and stores the preference `audio.interface` (an option not connected falls back to INTERNAL).
- `library.selectLocation` — a = the index into the view's `savedLocations` of the location LIBRARY LOCATIONS is about to remove (sent just before the popup `utility.library.remove`); the view reports it as `selectedLocation`.
- `library.removeLocation` — a = the index into `savedLocations`: removes it from the preference list `library.locations` (sent by REMOVE).
- `midi.resetChannels` — a = 0 MIDI IN, 1 MIDI OUT: track t's channel = t + 1, one undo step (sent by RESET).
- `ribbon.pitchRange` — a = bottom cents, b = top cents: `ribbon.pitchBottom` / `ribbon.pitchTop` as one undo step (the PITCH RANGE popup tries it first).
- The view's `addLocation(folder)` — ADD LOCATION's folder, appended to `library.locations` (trailing / dropped, no duplicates).

Popups opened by id (the popup layer's; v1 built them inline as Message / Dialog / List requests):

- `utility.touchStrip.pitchRange` — TOUCH STRIP SETTING (PITCH RANGE)'s list (v1 registered it with this id); it sets `ribbon.pitchTop` / `ribbon.pitchBottom` to ±N × 100.
- `utility.channelMapReset.in` / `utility.channelMapReset.out` — "Reset the MIDI IN (OUT) channel mapping? Track n will receive (send) on channel n." CANCEL / RESET; RESET sets `midi.in.channel` (`midi.out.channel`) of track t (scope t) to t + 1, one undo step.
- `utility.library.add` — ADD LOCATION: "Folder to add to the library" (hint /media/usb/Samples), CANCEL / ADD; ADD appends the folder to the preference list `library.locations`.
- `utility.library.remove` — "Remove <path> from the library locations? The files stay where they are." CANCEL / REMOVE.
