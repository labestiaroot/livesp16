# plugin/: the CLAP host of PLUGIN tracks (plan §10.2). A leaf module: base, hal, engine (API: InstrumentSource,
# the bridge) and the plug-in ABI headers (third_party/clap, the SDK's sixteen/ extensions).
app_module(plugin
    SOURCES
        clap/DsoRegistry.cpp
        clap/Events.cpp
        clap/HostImpl.cpp
        clap/Instance.cpp
        clap/InstanceProcess.cpp
        clap/ParamsState.cpp
        clap/PluginScreen.cpp
        clap/Presets.cpp
        clap/RemoteControls.cpp
        clap/ScreenExt.cpp
        clap/StateFiles.cpp
        clap/UserPresets.cpp
        scan/ElfCheck.cpp
        scan/Probe.cpp
        scan/ScanTool.cpp
        scan/Scanner.cpp
        adapters/PluginEffect.cpp
        adapters/PluginInstrument.cpp
        host/OfflinePlugins.cpp
        host/PluginFxSlots.cpp
        host/PluginRef.cpp
        host/PluginTracks.cpp
    DEPS app::engine app::presets app::base app::clap)
target_include_directories(app_plugin SYSTEM PUBLIC ${PROJECT_SOURCE_DIR}/sdk/sp16-clap/include)
