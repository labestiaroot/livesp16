# Deliverables: the programs a build makes (the app and the host tools, not the tests or the benchmarks) are copied to
# deliverables/<build>/ at the project root, so the executables of every build tree are found in one place.
#
#   <build>   the build tree's folder name (build/unit-armel → deliverables/unit-armel, build/linux-gcc →
#             deliverables/linux-gcc): the desktop and the unit builds never overwrite each other
#   Release   the copy is stripped with the toolchain's strip (CMAKE_STRIP, arm-linux-gnueabi-strip for the unit):
#             it is the file that goes on the stick; build/<build>/… keeps the original with its debug info
#   Debug     a plain copy (symbols kept)
#
# The copy is part of the default build (`cmake --build --preset <p>`, scripts/unit-build.sh) and is made again when the
# program relinks or the copy is missing. The app finds resources/ up to five folders above itself, so
# deliverables/<build>/livesp16 runs in place. APP_DELIVERABLES_DIR overrides the folder.
get_filename_component(APP_BUILD_NAME "${CMAKE_BINARY_DIR}" NAME)
set(APP_DELIVERABLES_DIR "${PROJECT_SOURCE_DIR}/deliverables/${APP_BUILD_NAME}"
    CACHE PATH "Where the build copies its programs (the app and the host tools)")

# app_deliverable(<executable target>): copies the target to APP_DELIVERABLES_DIR (stripped in Release).
function(app_deliverable target)
    set(dest "${APP_DELIVERABLES_DIR}/${target}${CMAKE_EXECUTABLE_SUFFIX}")
    if(CMAKE_BUILD_TYPE STREQUAL "Release" AND CMAKE_STRIP)
        set(copy "${CMAKE_STRIP}" -o "${dest}" "$<TARGET_FILE:${target}>")
        set(how "stripped")
    else()
        set(copy "${CMAKE_COMMAND}" -E copy "$<TARGET_FILE:${target}>" "${dest}")
        set(how "copied")
    endif()
    add_custom_command(OUTPUT "${dest}"
                       COMMAND "${CMAKE_COMMAND}" -E make_directory "${APP_DELIVERABLES_DIR}"
                       COMMAND ${copy}
                       DEPENDS ${target} "$<TARGET_FILE:${target}>"
                       COMMENT "Deliverable (${how}): deliverables/${APP_BUILD_NAME}/${target}${CMAKE_EXECUTABLE_SUFFIX}"
                       VERBATIM)
    add_custom_target(${target}_deliverable ALL DEPENDS "${dest}")
endfunction()
