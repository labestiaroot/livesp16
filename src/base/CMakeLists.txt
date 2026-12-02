# base: types, limits, real-time primitives, threads, time, SIMD, log — and base/os, the only OS boundary.
set(BASE_OS_SOURCES)
if(APP_OS STREQUAL "linux")
    file(GLOB BASE_OS_SOURCES CONFIGURE_DEPENDS os/posix/*.cpp os/linux/*.cpp)
endif()

app_module(base
    SOURCES
        Log.cpp
        Names.cpp
        Sha256.cpp
        rt/RealtimeContract.cpp
        threads/ThreadMap.cpp
        threads/Spawn.cpp
        ${BASE_OS_SOURCES}
    LIBS Threads::Threads ${CMAKE_DL_LIBS})
if(APP_OS STREQUAL "linux")
    # glibc < 2.17 (the unit's 2.13): clock_gettime and clock_nanosleep live in librt. Newer glibc keeps an empty
    # librt for compatibility, and --as-needed drops it there.
    target_link_libraries(app_base PUBLIC rt)
endif()
