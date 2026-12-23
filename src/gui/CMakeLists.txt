# gui/: the GUI (plan §12): render (DrawList, damage, the offline glyph atlas, the software rasteriser), theme (generated
# from resources/design/tokens.json by tools/gen/gen_theme.py). Includes base, viewmodel, params and hal.
find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
set(APP_GUI_GENERATED ${CMAKE_BINARY_DIR}/generated)
set(APP_THEME_HEADER ${APP_GUI_GENERATED}/gui/ThemeTokens.h)
add_custom_command(
    OUTPUT ${APP_THEME_HEADER}
    COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/gen/gen_theme.py ${PROJECT_SOURCE_DIR}/resources/design/tokens.json
            ${APP_THEME_HEADER}
    DEPENDS ${PROJECT_SOURCE_DIR}/resources/design/tokens.json ${PROJECT_SOURCE_DIR}/tools/gen/gen_theme.py
    COMMENT "Generating the theme from tokens.json"
    VERBATIM)

# Screens: one directory per screen (gui/screens/<screen>/), registered by gui/screens/Screens.cpp.
file(GLOB_RECURSE APP_GUI_SCREENS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/screens/*.cpp)
# Widgets (gui/widgets/) and the feature popups (gui/popups/, registered by gui/screens/Screens.cpp registerPopups):
# globbed so the screen lanes add files without touching this list.
file(GLOB APP_GUI_WIDGETS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/widgets/*.cpp)
file(GLOB_RECURSE APP_GUI_POPUPS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/popups/*.cpp)

app_module(gui
    SOURCES
        ${APP_THEME_HEADER}
        render/Damage.cpp
        render/GlesRenderer.cpp
        render/GlyphAtlas.cpp
        render/EmbeddedAtlas.cpp
        render/OffscreenRenderer.cpp
        render/SoftRasterizer.cpp
        core/Columns.cpp
        core/Feeds.cpp
        core/Navigator.cpp
        core/ShellCore.cpp
        core/ShellStrip.cpp
        core/ShellRender.cpp
        core/ShellInput.cpp
        core/ShellPopups.cpp
        core/TouchGesture.cpp
        theme/Draw.cpp
        theme/Glyphs.cpp
        ${APP_GUI_WIDGETS}
        ${APP_GUI_POPUPS}
        ${APP_GUI_SCREENS}
    DEPS app::base app::hal app::params app::viewmodel)
target_include_directories(app_gui PUBLIC ${APP_GUI_GENERATED})
# The unit's build carries its 0.625 atlas inside the program (GlyphAtlas::embedded): a boot menu starts it from a RAM
# disk, where no resources/ folder sits beside it.
if(APP_PLATFORM STREQUAL "imx6")
    set(APP_EMBEDDED_ATLAS ${PROJECT_SOURCE_DIR}/resources/atlas/atlas-inter-4.1-0.625.bin)
    set_source_files_properties(render/EmbeddedAtlas.cpp PROPERTIES
        COMPILE_DEFINITIONS "APP_EMBED_ATLAS_0625=\"${APP_EMBEDDED_ATLAS}\""
        OBJECT_DEPENDS ${APP_EMBEDDED_ATLAS})
endif()
