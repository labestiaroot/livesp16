# audio/: the platform-independent audio I/O layer (plan §8): secondary devices bridged to the master clock domain
# (bridge/: rings, drift controller, the bridge itself — real-time code), device manager, endpoint policy, routing.
# Includes base, hal, dsp and the engine's API only; no OS code (devices come from hal::AudioSystem).
app_module(audio
    SOURCES
        Endpoint.cpp
        RoutingMatrix.cpp
        DeviceManager.cpp
        bridge/DriftController.cpp
        bridge/SecondaryBridge.cpp
        bridge/MasterRateConverter.cpp
    DEPS app::hal app::dsp app::base)
