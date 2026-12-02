# platform/imx6/io: the unit's device-independent pieces — the panel, touch and strip codecs, the lamp schedule, the
# SPI link threads over a file descriptor, the unit's MIDI helpers, the codec port map. Built on every Linux target
# (no device needed) so tests/unit/platform_imx6 runs them on the host; the imx6 platform links it.
app_module(platform_imx6_io
    SOURCES
        CdcStrip.cpp
        CodecMap.cpp
        IrqPlan.cpp
        LampSchedule.cpp
        PanelCodec.cpp
        PanelLink.cpp
        SpiDevice.cpp
        TempPathPolicy.cpp
        TouchCalibrationFile.cpp
        TouchDecoder.cpp
        UnitMidi.cpp
        UsbGadget.cpp
    DEPS app::hal app::platform_shared)
