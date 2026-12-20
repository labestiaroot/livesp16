# midi/: the platform-independent MIDI subsystem (plan §9.2): the port manager and its reader / writer threads, the
# parser (with SysEx), the per-port deadline writer, the DIN budget, the OUT MODE merge and the instrument profiles.
# Includes base, hal and the engine's API (engine/midi_rt/MidiWire: the wire to the MIDI stage).
app_module(midi
    SOURCES
        Merge.cpp
        PortManager.cpp
        Profiles.cpp
        Writer.cpp
    DEPS app::engine app::hal app::base)
app_rt_stack_limit(app_midi 16384)
