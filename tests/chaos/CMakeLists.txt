# Chaos & ARMv7 weak-memory litmus suite (PR-T3): real multi-thread contention on the bridge, fork-join / voice pool,
# SeqLock / UiFeed, plugin rescan and Log, plus the happens-before hand-offs ARMv7 may reorder. Every case is bounded
# (no wall-clock assumptions) so it stays fast on the host, under TSan and under qemu-arm.
add_executable(tests_chaos
    test_chaos_engine_bridge.cpp
    test_chaos_forkjoin_voices.cpp
    test_chaos_uifeed_seqlock.cpp
    test_chaos_plugin_rescan.cpp
    test_chaos_arm_memory_order.cpp
    test_chaos_spi_held_watchdog.cpp)
target_link_libraries(tests_chaos PRIVATE app::app Catch2::Catch2WithMain)
target_include_directories(tests_chaos PRIVATE ${PROJECT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(tests_chaos PRIVATE APP_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
                                              APP_ARTIFACT_DIR="${APP_TEST_ARTIFACTS}")
if(TARGET clap_probe_tool)
    # PluginHost's scanner probe, when this tree builds it (the fixtures themselves are not needed: the rescan test
    # feeds the scanner empty / invalid .clap files, which ELF-checking rejects before any probe runs).
    add_dependencies(tests_chaos clap_probe_tool)
    target_compile_definitions(tests_chaos PRIVATE CLAP_PROBE_TOOL="$<TARGET_FILE:clap_probe_tool>")
endif()
app_target_defaults(tests_chaos)
catch_discover_tests(tests_chaos TEST_PREFIX "chaos: " DISCOVERY_MODE ${APP_DISCOVERY_MODE}
                     PROPERTIES LABELS "chaos")
