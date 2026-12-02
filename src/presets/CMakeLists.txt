# presets/: the generic part of the preset system (the user preset library on disk, the file format, base64), shared by
# the built-in effects' presets (domain/FxPresets) and the plug-ins' (plugin/clap/UserPresets). A leaf module: base.
app_module(presets
    SOURCES
        PresetFiles.cpp
    DEPS app::base)
