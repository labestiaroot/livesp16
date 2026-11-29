# sync/: PRO DJ LINK (plan §9.3): packet parsing, the followed master and its beat grid, the listener thread.
# Includes base, hal and the engine's API (engine/midi_rt/MidiWire: the grid goes to the MIDI stage through the hub).
app_module(sync
    SOURCES
        PdjlPackets.cpp
        ProDjLink.cpp
    DEPS app::engine app::hal app::base)
