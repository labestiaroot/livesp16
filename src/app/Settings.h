// Program settings: key=value pairs from the command line, the environment and a config file, in that order of
// precedence. The same map is handed to the platform (hal::PlatformSettings).
//
//   livesp16 [--config=<file>] [--<key>=<value> | <key>=<value>] …
//
// Environment: LIVESP16_<KEY>=value is the setting <key> (LIVESP16_AUDIO_DEVICE → audio_device). Started by the boot
// menu (github.com/freesp16/bootmenu, docs/apps.md), the prefix is the one the menu gives the app's id
// (BOOTMENU_APP_ID; a stick file renamed livesp16-v2 reads LIVESP16_V2_*), and the menu exports the key=value lines
// of <stick>/<id>.conf with it.
// Config file: one key=value per line, '#' starts a comment.
//
// Security invariant (H-3 — strict environment precedence for developer mode):
//   When <PREFIX>DEV_MODE (e.g. LIVESP16_DEV_MODE) or <PREFIX>APP_DEV_MODE is present in the environment with a falsy
//   value ("0", "false", "off", "no", case-insensitive), it takes absolute fail-closed precedence over any persisted
//   setting or prior map entry (dev_mode, app_dev_mode, devMode, settings.devMode, console in livesp16.conf,
//   preferences.json, or command line), regardless of merge order. While dev mode is disabled in `out`,
//   mergeConfigText() / mergeConfigFile() refuse to activate any developer-mode or console key from disk.
#pragma once

#include "base/Result.h"
#include "hal/Platform.h"

#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace app
{
// Parses argv (without argv[0]). "--help" sets the key "help". Enforces fail-closed dev-mode lock-off if any
// dev_mode / app_dev_mode / devMode / settings.devMode flag is disabled.
base::Result<hal::PlatformSettings> parseCommandLine(std::span<const char* const> args);
// Merges a key=value file under `settings` (existing keys are kept; dev-mode lock-off is preserved).
base::Result<void> mergeConfigFile(const std::string& path, hal::PlatformSettings& settings);
// Parses one key=value text (a config file's contents) into `out`, keeping keys already present and blocking any
// persisted activation of developer-mode or console keys when `isDevModeDisabled(out)` holds.
void mergeConfigText(std::string_view text, hal::PlatformSettings& out);
// The environment prefix of an app id, as the boot menu makes it: upper case, every other character '_', then '_'
// ("livesp16" → "LIVESP16_").
std::string environmentPrefix(std::string_view appId);
// Merges the `prefix`ed (name, value) pairs under `out` as lower-case keys (existing keys are kept, except that a
// falsy <prefix>DEV_MODE / <prefix>APP_DEV_MODE forces dev_mode=0 and neutralizes devMode/console aliases).
void mergeEnvironment(std::span<const std::pair<std::string, std::string>> vars, std::string_view prefix,
                      hal::PlatformSettings& out);
// Returns true iff `settings` explicitly disables developer mode ("0", "false", "off", "no", case-insensitive).
bool isDevModeDisabled(const hal::PlatformSettings& settings) noexcept;
// Fail-closed developer mode check: returns true only when explicitly enabled and not disabled by any dev-mode key.
bool devModeEnabled(const hal::PlatformSettings& settings) noexcept;

const char* usage() noexcept;
} // namespace app
