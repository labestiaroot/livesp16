# app: start-up wiring, the UI loop and the executable.
app_module(app SOURCES Settings.cpp Bootstrap.cpp BootstrapAudioMidi.cpp BootstrapUi.cpp Document.cpp Loop.cpp DevConsole.cpp EngineHost.cpp GuiHost.cpp
                      ModelParamSource.cpp SampleHost.cpp MachinePrefsStore.cpp ProjectSettingsStore.cpp SettingsValues.cpp
                      SurfaceHost.cpp UiRouter.cpp UiSync.cpp
                      MidiHost.cpp AudioBeatSync.cpp ExtAudioHost.cpp UtilitySync.cpp PluginHost.cpp PluginPresets.cpp FxPresetSource.cpp
                      ControllerHost.cpp ControllerProfiles.cpp
                      PowerHost.cpp SystemMonitor.cpp TouchCalibrate.cpp SampleVolumes.cpp StandbyHandoff.cpp
                      views/SystemArea.cpp views/TrackArea.cpp views/system/Controllers.cpp
                      views/frame/FrameAfsAndRack.cpp views/frame/FrameState.cpp views/frame/FrameSceneManager.cpp
                      views/frame/FrameMixerAndTransport.cpp views/frame/FrameXyFx.cpp
                      views/frame/ProjectViews.cpp views/frame/RenderViews.cpp
                      views/track/Shared.cpp views/track/Sequence.cpp
                      views/track/EffectsSpectrum.cpp views/track/EffectsSlots.cpp
                      views/track/EffectsMatrix.cpp views/track/EffectsDevice.cpp
                      views/track/FxKeys.cpp
                      views/track/Browse.cpp views/track/Motion.cpp views/track/Slices.cpp views/track/Lfo.cpp
                      views/track/TrackMisc.cpp views/track/SampleEdit.cpp
                      views/track/SamplingSession.cpp views/track/SamplingTakes.cpp
                      views/track/SamplingEdit.cpp views/track/SamplingCommands.cpp
                      views/track/Plugins.cpp views/track/PluginPage.cpp views/track/PluginFx.cpp
           DEPS app::platform app::services app::edit app::params app::domain app::viewmodel app::surface app::gui
                app::engine app::midi app::sync app::audio app::plugin)
# The release version (project() in the top CMakeLists.txt): UTILITY › INFORMATION › Version No. and the start-up log.
target_compile_definitions(app_app PRIVATE APP_VERSION="${PROJECT_VERSION}")
add_executable(livesp16 Main.cpp)
target_link_libraries(livesp16 PRIVATE app::app app::plugin)

# The app-info ELF note (.note.appinfo): the name, version and 128 x 128 icon (resources/icons/app-icon.png) the boot
# menu shows without running the program (github.com/freesp16/bootmenu, docs/apps.md). Format: tools/gen/gen_app_info.py.
find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
set(APP_INFO_SOURCE ${CMAKE_BINARY_DIR}/generated/app/AppInfoNote.cpp)
add_custom_command(
    OUTPUT ${APP_INFO_SOURCE}
    COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/gen/gen_app_info.py ${PROJECT_SOURCE_DIR}/resources/icons/app-icon.png
            ${APP_INFO_SOURCE} "Live Sixteen" ${PROJECT_VERSION} org.livesp16.app
    DEPENDS ${PROJECT_SOURCE_DIR}/tools/gen/gen_app_info.py ${PROJECT_SOURCE_DIR}/resources/icons/app-icon.png
    COMMENT "Generating the app-info note"
    VERBATIM)
target_sources(livesp16 PRIVATE ${APP_INFO_SOURCE})
app_target_defaults(livesp16)
app_deliverable(livesp16)
