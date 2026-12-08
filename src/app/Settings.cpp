#include "app/Settings.h"

#include "base/os/File.h"

#include <cstddef>

namespace app
{
namespace
{
// Canonical and legacy/persisted developer-mode keys (H-3). All are locked off whenever environment sets DEV_MODE=0.
constexpr std::string_view kDevModeKeys[] = {"dev_mode", "app_dev_mode", "devMode", "settings.devMode"};
constexpr std::string_view kConsoleKey = "console";

std::string_view trim(std::string_view s) noexcept
{
    while (! s.empty() && (s.front() == ' ' || s.front() == '\t'))
        s.remove_prefix(1);
    while (! s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r'))
        s.remove_suffix(1);
    return s;
}

bool equalsIgnoreCase(std::string_view a, std::string_view lowerB) noexcept
{
    a = trim(a);
    if (a.size() != lowerB.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i)
    {
        char c = a[i];
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
        if (c != lowerB[i])
            return false;
    }
    return true;
}

bool isFalseValue(std::string_view v) noexcept
{
    return equalsIgnoreCase(v, "0") || equalsIgnoreCase(v, "false") || equalsIgnoreCase(v, "off") ||
           equalsIgnoreCase(v, "no");
}

bool isTrueValue(std::string_view v) noexcept
{
    return equalsIgnoreCase(v, "1") || equalsIgnoreCase(v, "true") || equalsIgnoreCase(v, "on") ||
           equalsIgnoreCase(v, "yes");
}

bool isDevModeKey(std::string_view key) noexcept
{
    for (const auto k : kDevModeKeys)
        if (key == k)
            return true;
    return false;
}

bool isDevOrConsoleKey(std::string_view key) noexcept
{
    return isDevModeKey(key) || key == kConsoleKey;
}

// Forces canonical dev_mode="0" and neutralizes any already-present alias or console entry so persisted
// preferences (e.g. settings.devMode=1 in preferences.json or console=1 in livesp16.conf) cannot re-enable dev mode.
void neutralizeDevAndConsoleKeys(hal::PlatformSettings& out)
{
    out["dev_mode"] = "0";
    for (const auto k : kDevModeKeys)
    {
        if (k == "dev_mode")
            continue;
        if (auto it = out.find(std::string(k)); it != out.end())
            it->second = "0";
    }
    if (auto it = out.find(std::string(kConsoleKey)); it != out.end())
        it->second = "0";
}
} // namespace

base::Result<hal::PlatformSettings> parseCommandLine(std::span<const char* const> args)
{
    hal::PlatformSettings s;
    for (const char* a : args)
    {
        std::string_view arg(a);
        if (arg == "--help" || arg == "-h")
        {
            s["help"] = "1";
            continue;
        }
        if (arg.starts_with("--"))
            arg.remove_prefix(2);
        const auto eq = arg.find('=');
        if (eq == std::string_view::npos || eq == 0)
        {
            if (! arg.empty() && a[0] == '-')
            {
                s[std::string(arg)] = "1"; // --flag
                continue;
            }
            return base::Result<hal::PlatformSettings>::failure("Bad argument", std::string(a));
        }
        s[std::string(arg.substr(0, eq))] = std::string(arg.substr(eq + 1));
    }
    if (isDevModeDisabled(s))
        neutralizeDevAndConsoleKeys(s);
    return s;
}

void mergeConfigText(std::string_view text, hal::PlatformSettings& out)
{
    while (! text.empty())
    {
        const auto nl = text.find('\n');
        auto line = text.substr(0, nl);
        text = nl == std::string_view::npos ? std::string_view {} : text.substr(nl + 1);
        if (const auto hash = line.find('#'); hash != std::string_view::npos)
            line = line.substr(0, hash);
        const auto eq = line.find('=');
        if (eq == std::string_view::npos)
            continue;
        const auto key = trim(line.substr(0, eq));
        if (key.empty())
            continue;
        // H-3: when dev_mode is already locked off (e.g. LIVESP16_DEV_MODE=0/false/off), persisted config files
        // cannot re-enable dev_mode, devMode, settings.devMode, app_dev_mode, or console.
        if (isDevOrConsoleKey(key) && isDevModeDisabled(out))
            continue;
        auto val = trim(line.substr(eq + 1));
        // PR-D2 D-19: silently map legacy "theme=light" in config files to dark (TORAIZ PRO STUDIO).
        if ((key == "theme" || key == "ui.theme") && equalsIgnoreCase(val, "light"))
            val = "dark";
        out.emplace(std::string(key), std::string(val));
    }
}

std::string environmentPrefix(std::string_view appId)
{
    std::string out;
    for (const char c : appId)
    {
        const bool alnum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        out += c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : alnum ? c : '_';
    }
    return out + '_';
}

void mergeEnvironment(std::span<const std::pair<std::string, std::string>> vars, std::string_view prefix,
                      hal::PlatformSettings& out)
{
    bool envDevDisabled = false;
    for (const auto& [name, value] : vars)
    {
        if (name.size() <= prefix.size() || ! name.starts_with(prefix))
            continue;
        std::string key = name.substr(prefix.size());
        for (char& c : key)
            if (c >= 'A' && c <= 'Z')
                c = static_cast<char>(c - 'A' + 'a');
        if ((key == "dev_mode" || key == "app_dev_mode") && isFalseValue(value))
        {
            envDevDisabled = true;
            continue;
        }
        if (isDevOrConsoleKey(key) && (envDevDisabled || isDevModeDisabled(out)))
            continue;
        out.emplace(std::move(key), value);
    }
    if (envDevDisabled || isDevModeDisabled(out))
        neutralizeDevAndConsoleKeys(out);
}

bool isDevModeDisabled(const hal::PlatformSettings& settings) noexcept
{
    for (const auto& [k, v] : settings)
        if (isDevModeKey(k) && isFalseValue(v))
            return true;
    return false;
}

bool devModeEnabled(const hal::PlatformSettings& settings) noexcept
{
    bool enabled = false;
    for (const auto& [k, v] : settings)
    {
        if (! isDevModeKey(k))
            continue;
        if (isFalseValue(v))
            return false;
        if (isTrueValue(v))
            enabled = true;
    }
    return enabled;
}

base::Result<void> mergeConfigFile(const std::string& path, hal::PlatformSettings& settings)
{
    auto text = base::os::readFile(path, 1 << 20);
    if (! text)
        return text.error();
    const auto& bytes = text.value();
    mergeConfigText(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), settings);
    return {};
}

const char* usage() noexcept
{
    return "usage: livesp16 [--config=<file>] [--<key>=<value>] ...\n"
           "  or LIVESP16_<KEY>=<value> in the environment (the command line wins, then the environment, then the\n"
           "  config file; LIVESP16_DEV_MODE=0|false|off always locks off dev_mode/console over persisted config)\n"
           "\n"
           "  audio_device=<id>     null | offline | file:<out.wav> | jack | a device id from --list_audio\n"
           "  audio_rate=<hz>       44100 (default)\n"
           "  audio_period=<frames> 256 (default)\n"
           "  audio_inputs=<n>      input channels to open (-1 = all; default: all on the unit, 0 on a desktop)\n"
           "  audio_mmap=0|1        ALSA direct mmap access when supported\n"
           "  dsp_threads=0|1       fork-join DSP helper thread (default: 1 on >= 2 cores)\n"
           "  test_tone=<hz>        play a sine on MAIN instead of the engine (diagnostics)\n"
           "  run_seconds=<s>       quit after s seconds (smoke tests)\n"
           "  list_audio=1          print the audio devices and quit\n"
           "  list_midi=1           print the MIDI ports and quit\n"
           "  midi=0                no MIDI ports and no PRO DJ LINK\n"
           "  plugins=0             no CLAP plug-ins (PLUGIN tracks stay silent)\n"
           "  dev_mode=0|1          developer mode (LIVESP16_DEV_MODE=0 overrides persisted config)\n"
           "  console=1             developer console on standard input (type help)\n"
           "  render=soft|gles2     the renderer (default soft)\n"
           "  gui=0                 no GUI (a plain frame; the engine and the document still run)\n"
           "  screenshot=<file>     write the last GUI frame (PPM) at quit\n"
           "  resources=<dir>       where atlas/ is (default: next to or above the program)\n"
           "  realtime=off          no real-time scheduling\n"
           "  thread_map=<spec>     override thread placement (role:cores@prio,...)\n"
           "  log_level=debug|info|warn|error\n"
           "  log_file=0|1|<path>   write log file (default: 1 -> <logs>/livesp16.log; 0 disables)\n"
           "  log_mirror=0|1        mirror log & crash report to BOOTMENU_STICK root (default: 1)\n"
           "  resume=0              start with a new project instead of the last one\n"
           "  autosave=0            no autosave copies (System/autosave)\n"
           "  autosave_interval=<s> autosave after s seconds of unsaved changes (default 60)\n"
           "  document=0            no project at all (no files written)\n"
           "  linux: jack=off, jack_library=<path>, jack_client=<name>, jack_connect=0, jack_midi=0\n"
           "  linux: display=none|x11|wayland (default wayland when WAYLAND_DISPLAY is set), window_scale=1|1.6\n"
           "  linux: network_interface=<name> (PRO DJ LINK), realtime=off, rtkit=0, logind=0, dbus_library=off\n"
           "  headless: display=offscreen, clock=virtual, data_root=<dir>\n";
}
} // namespace app
