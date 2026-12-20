# fx/: the effects (plan §6): descriptors and knob sets (data), the shell and the slot processor, every built-in
# effect. Includes base, dsp and params; real-time safe in process() (tools/lint/rt-lint.py).
file(GLOB APP_FX_KNOBS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/knobs/*.cpp)
file(GLOB APP_FX_EFFECTS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/effects/*.cpp)
app_module(fx
    SOURCES
        DevicePool.cpp
        EffectRegistry.cpp
        EffectRegistryOrder.cpp
        FxProcessor.cpp
        FxShell.cpp
        Knobs.cpp
        ${APP_FX_KNOBS}
        ${APP_FX_EFFECTS}
    DEPS app::dsp app::params app::base)
app_rt_stack_limit(app_fx 16384)
