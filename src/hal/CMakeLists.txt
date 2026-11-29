# hal: the interfaces the platform implements (audio, display, input, MIDI, storage, power, tuning …) and the control
# vocabulary. No OS code here: implementations live in platform/<target>.
app_module(hal
    SOURCES Clock.cpp
    DEPS app::base)
