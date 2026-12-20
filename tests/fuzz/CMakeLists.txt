# Fuzzing (PR-T2 pass 2): the entry bodies in FuzzEntries.h are shared by the libFuzzer targets (Clang,
# APP_FUZZERS=ON) and the Catch2 corpus regression suite (always built). The seeds under corpus/<target>/ are
# committed; test_fuzz_corpus.cpp feeds each one verbatim, truncated and bit-flipped, so the corpus stays honest on
# every host and sanitizer without libFuzzer.
add_executable(tests_fuzz test_fuzz_corpus.cpp)
target_link_libraries(tests_fuzz PRIVATE app::services app::model app::midi app::sync Catch2::Catch2WithMain)
target_include_directories(tests_fuzz PRIVATE ${PROJECT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(tests_fuzz PRIVATE APP_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
                                              APP_ARTIFACT_DIR="${APP_TEST_ARTIFACTS}")
app_target_defaults(tests_fuzz)
catch_discover_tests(tests_fuzz TEST_PREFIX "fuzz: " DISCOVERY_MODE ${APP_DISCOVERY_MODE}
                     PROPERTIES LABELS "fuzz")

if(APP_FUZZERS)
    # app_fuzz_target(<name> <source> DEPS <modules>): one libFuzzer executable. app_target_defaults adds the
    # fuzzer-no-link instrumentation (with ASan/UBSan); -fsanitize=fuzzer links the driver and its main().
    function(app_fuzz_target name source)
        cmake_parse_arguments(F "" "" "DEPS" ${ARGN})
        add_executable(${name} ${source})
        target_link_libraries(${name} PRIVATE ${F_DEPS})
        target_include_directories(${name} PRIVATE ${PROJECT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR})
        app_target_defaults(${name})
        target_link_options(${name} PRIVATE -fsanitize=fuzzer,address,undefined)
    endfunction()

    app_fuzz_target(fuzz_audio_file fuzz_audio_file.cpp DEPS app::services)
    app_fuzz_target(fuzz_cbor_and_model fuzz_cbor_and_model.cpp DEPS app::services app::model)
    app_fuzz_target(fuzz_midi_parser fuzz_midi_parser.cpp DEPS app::midi)
    app_fuzz_target(fuzz_pdjl_packet fuzz_pdjl_packet.cpp DEPS app::sync)
endif()
