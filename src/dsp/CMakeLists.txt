# dsp/: pure signal kernels (plan §3.3): gain law, block operations, filters, delay lines, oscillators, ramps, the
# effects' kernels (kernels/), the sample buffer and the time-stretch backends (stretch/). Includes base only;
# real-time safe (tools/lint/rt-lint.py). SIMD only through base/simd.
app_module(dsp
    SOURCES
        Asrc.cpp
        DelayLine.cpp
        Filters.cpp
        Oscillator.cpp
        Ramps.cpp
        SampleBuffer.cpp
        SampleOps.cpp
        stretch/Backends.cpp
        stretch/GrainStretcher.cpp
        stretch/NoneStretcher.cpp
        stretch/PvocStretcher.cpp
        stretch/ScratchScrubber.cpp
        stretch/StretchFft.cpp
        stretch/StretchKernels.cpp
        stretch/WsolaStretcher.cpp
    DEPS app::base)
app_rt_stack_limit(app_dsp 16384)
