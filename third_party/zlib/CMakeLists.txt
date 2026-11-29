# zlib 1.3.2 (zlib licence, LICENSE). The library code only (no gz* file I/O, no minizip). Vendored so every target
# deflates with the same code: re-exported stock projects are byte-identical to what the firmware's JUCE-bundled zlib
# wrote, whatever the host's or the sysroot's zlib (the unit's wheezy sysroot has 1.2.7).
add_library(app_zlib STATIC adler32.c compress.c crc32.c deflate.c inffast.c inflate.c inftrees.c trees.c uncompr.c
                            zutil.c)
add_library(app::zlib ALIAS app_zlib)
target_include_directories(app_zlib SYSTEM PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(app_zlib PRIVATE Z_HAVE_UNISTD_H)
target_compile_options(app_zlib PRIVATE -w)
set_target_properties(app_zlib PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(APP_SANITIZERS)
    target_compile_options(app_zlib PRIVATE -fsanitize=address,undefined)
endif()
