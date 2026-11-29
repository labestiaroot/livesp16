# platform/windows — reserved

Not implemented yet (plan §13.3). Implements the `hal/` interfaces for Windows. Recorded requirement: **audio through
ASIO** (the driver's buffer callback is the audio thread; one driver per process; the engine stays at 44.1 kHz, with
the fixed-ratio converter of plan §8.6 when the driver cannot run at that rate). Everything else (window, input, MIDI,
storage, packaging) is to be designed when the port starts. Configuring with `-DAPP_PLATFORM=windows` stops with
"not implemented yet".
