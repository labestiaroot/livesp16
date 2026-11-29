# CLAP 1.2.9 C headers (MIT, LICENSE): the plug-in ABI of PLUGIN tracks (plan §10.2). Header-only; unchanged.
add_library(app_clap INTERFACE)
add_library(app::clap ALIAS app_clap)
target_include_directories(app_clap SYSTEM INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)
