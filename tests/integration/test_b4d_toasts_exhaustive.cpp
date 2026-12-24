// PR-B4D Pass 2 Forensic QA: exhaustive runtime verification of all 14 Toast families (incl. PR-B6C SendHint).
// Exercises real Shell / Toast, UiRouter area handlers, SurfaceHost, bootstrapUi, SampleHost,
// EngineHost, PresetBrowser, and concrete Screen bodies in headless execution (no static source checks).
#include "app/BootstrapInternal.h"
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/SampleHost.h"
#include "app/SettingsValues.h"
#include "app/SurfaceHost.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"

#include "base/Limits.h"
#include "base/os/Process.h"
#include "base/rt/CaptureHub.h"
#include "base/threads/ThreadMap.h"
#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "gui/core/Columns.h"
#include "gui/core/CommandIds.h"
#include "gui/core/Feeds.h"
#include "gui/core/Layout.h"
#include "gui/core/Popup.h"
#include "gui/core/Presets.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/Shell.h"
#include "gui/core/Timing.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/screens/Screens.h"
#include "gui/screens/arranger/ArrangerView.h"
#include "gui/screens/browse/BrowseView.h"
#include "gui/screens/mixer/MixerHelpers.h"
#include "gui/screens/mixer/MixerView.h"
#include "gui/screens/motion/MotionView.h"
#include "gui/screens/project/ProjectSource.h"
#include "gui/screens/render/RenderColumns.h"
#include "gui/screens/render/RenderHost.h"
#include "gui/screens/sampling/SamplingView.h"
#include "gui/screens/sequence/SequenceView.h"
#include "gui/screens/utility/SettingsBody.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/PresetBrowser.h"
#include "gui/widgets/Toast.h"
#include "hal/Controls.h"
#include "hal/Midi.h"
#include "hal/Platform.h"
#include "hal/System.h"
#include "model/Enums.h"
#include "model/Project.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace b4d_toasts
{
namespace fs = std::filesystem;
namespace L = gui::layout;
using Kind = hal::ControlEvent::Kind;

float fixedMeasure(gui::TextStyleId, std::string_view s)
{
    return 8.0f * static_cast<float>(s.size());
}

bool hasExactText(const gui::DrawList& dl, std::string_view needle)
{
    for (const auto& cmd : dl.commands())
        if (cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd) == needle)
            return true;
    return false;
}

std::optional<gui::RectF> findToastPill(const gui::DrawList& dl)
{
    for (const auto& cmd : dl.commands())
        if (cmd.op == gui::DrawCmd::Op::Fill && cmd.rect.y == L::toastY && cmd.rect.h == L::toastH)
            return cmd.rect;
    return std::nullopt;
}

std::optional<std::string> findTextInRect(const gui::DrawList& dl, const gui::RectF& r)
{
    for (const auto& cmd : dl.commands())
        if (cmd.op == gui::DrawCmd::Op::Text && cmd.rect.x >= r.x && cmd.rect.x <= r.right() && cmd.rect.y >= r.y &&
            cmd.rect.y <= r.bottom())
            return std::string(dl.textOf(cmd));
    return std::nullopt;
}

bool hasToastLog(const std::vector<std::string>& log, std::string_view text)
{
    const std::string want = "TOAST " + std::string(text);
    return std::find(log.begin(), log.end(), want) != log.end();
}

std::string lastToastLog(const std::vector<std::string>& log)
{
    for (auto it = log.rbegin(); it != log.rend(); ++it)
        if (it->rfind("TOAST ", 0) == 0)
            return it->substr(6);
    return {};
}

struct TempDir
{
    fs::path dir;
    explicit TempDir(std::string_view tag)
        : dir(fs::path(APP_ARTIFACT_DIR) / "integration" /
              ("b4d-toasts-" + std::string(tag) + "-" + std::to_string(base::os::processId())))
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
        fs::create_directories(dir, ec);
    }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

struct ScopedEnv
{
    std::string name;
    std::optional<std::string> previous;
    explicit ScopedEnv(const char* varName) : name(varName)
    {
        if (const char* existing = std::getenv(name.c_str()))
            previous = std::string(existing);
    }
    ~ScopedEnv()
    {
#if defined(_WIN32)
        if (previous)
            _putenv_s(name.c_str(), previous->c_str());
        else
            _putenv_s(name.c_str(), "");
#else
        if (previous)
            ::setenv(name.c_str(), previous->c_str(), 1);
        else
            ::unsetenv(name.c_str());
#endif
    }
    void set(const char* value) const
    {
#if defined(_WIN32)
        _putenv_s(name.c_str(), value);
#else
        ::setenv(name.c_str(), value, 1);
#endif
    }
    void unset() const
    {
#if defined(_WIN32)
        _putenv_s(name.c_str(), "");
#else
        ::unsetenv(name.c_str());
#endif
    }
    ScopedEnv(const ScopedEnv&) = delete;
    ScopedEnv& operator=(const ScopedEnv&) = delete;
};

void put32(std::ofstream& f, std::uint32_t v)
{
    f.write(reinterpret_cast<const char*>(&v), 4);
}

void put16(std::ofstream& f, std::uint16_t v)
{
    f.write(reinterpret_cast<const char*>(&v), 2);
}

void writeToneWav(const fs::path& file, int frames)
{
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    std::ofstream f(file, std::ios::binary | std::ios::trunc);
    REQUIRE(f.good());
    f.write("RIFF", 4);
    put32(f, static_cast<std::uint32_t>(36 + frames * 2));
    f.write("WAVEfmt ", 8);
    put32(f, 16);
    put16(f, 1);
    put16(f, 1);
    put32(f, 44100);
    put32(f, 44100 * 2);
    put16(f, 2);
    put16(f, 16);
    f.write("data", 4);
    put32(f, static_cast<std::uint32_t>(frames * 2));
    for (int i = 0; i < frames; ++i)
        put16(f, static_cast<std::uint16_t>(
                     static_cast<std::int16_t>(16000.0 * std::sin(2.0 * 3.14159265358979 * 220.0 * i / 44100.0))));
    REQUIRE(f.good());
}

void writeTextFile(const fs::path& file, std::string_view content)
{
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    std::ofstream f(file, std::ios::binary | std::ios::trunc);
    REQUIRE(f.good());
    f.write(content.data(), static_cast<std::streamsize>(content.size()));
    REQUIRE(f.good());
}

dsp::SampleBuffer* makeTestSample(int frames)
{
    auto* b = dsp::allocateSampleBuffer(frames, 1, 44100.0, dsp::SampleStorage::Float32);
    REQUIRE(b != nullptr);
    auto* data = dsp::writableChannel(b, 0);
    for (int i = 0; i < frames; ++i)
        data[i] = 0.25f * std::sin(2.0f * 3.14159265f * 220.0f * static_cast<float>(i) / 44100.0f);
    return b;
}

class TableParamSource final : public gui::ParamSource
{
public:
    const gui::ColumnSpec* spec(std::string_view key) const override
    {
        if (const auto* c = gui::columns::find(key))
            return c;
        if (const auto* s = gui::screens::utility::findSetting(key))
            return &s->column;
        if (const auto* r = gui::screens::renderColumn(key))
            return r;
        return nullptr;
    }
    float get(std::string_view key, std::uint16_t scope) const override
    {
        if (const auto it = values_.find({std::string(key), scope}); it != values_.end())
            return it->second;
        if (const auto* p = params::find(key))
            return static_cast<float>(p->defaultValue);
        if (const auto* s = gui::screens::utility::findSetting(key))
            return s->defaultAt(scope);
        if (gui::screens::renderColumn(key) != nullptr)
            return gui::screens::renderDefault(key);
        return 0.0f;
    }
    void set(std::string_view key, std::uint16_t scope, float v) override
    {
        if (const auto* p = params::find(key))
            values_[{std::string(key), scope}] = static_cast<float>(p->clamp(static_cast<double>(v)));
        else if (const auto* s = gui::screens::utility::findSetting(key))
            values_[{std::string(key), scope}] = s->column.clamp(v);
        else if (const auto* r = gui::screens::renderColumn(key))
            values_[{std::string(key), scope}] = r->clamp(v);
        else
            values_[{std::string(key), scope}] = v;
    }

private:
    std::map<std::pair<std::string, std::uint16_t>, float> values_;
};

class RecordingHost final : public gui::ScreenHost
{
public:
    explicit RecordingHost(gui::ParamSource& s) : source_(s) {}
    bool open(std::string_view id) override
    {
        page_.id = std::string(id);
        return true;
    }
    void back() override {}
    void home() override {}
    void selectTrack(int t) override { ui.selectedTrack = t; }
    void bindStrip(const gui::StripSpec*) override {}
    using gui::ScreenHost::showToast;
    void showToast(std::string_view text) override { toasts.emplace_back(text); }
    gui::Toast* showToast(gui::ToastRequest r) override
    {
        toasts.push_back(r.text);
        return nullptr;
    }
    void showMessage(gui::MessageRequest r) override { messages.push_back(std::move(r)); }
    void dragColumn(int) override {}
    bool command(const gui::UiCommand& c) override
    {
        commands.push_back(c);
        return commandHandler ? commandHandler(c) : false;
    }
    const void* view(std::string_view) const override { return nullptr; }
    gui::UiState& state() override { return ui; }
    const gui::EngineFeeds& feeds() const override { return feeds_; }
    gui::ParamSource& values() override { return source_; }
    const gui::ScreenSpec& current() const override { return page_; }

    gui::UiState ui{};
    std::vector<std::string> toasts;
    std::vector<gui::MessageRequest> messages;
    std::vector<gui::UiCommand> commands;
    std::function<bool(const gui::UiCommand&)> commandHandler;

private:
    gui::ParamSource& source_;
    gui::EngineFeeds feeds_;
    gui::ScreenSpec page_{};
};

struct ShellRig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    TableParamSource values;
    gui::DrawList dl;
    double now = 10000.0;
    std::vector<std::string> log;
    std::vector<gui::UiCommand> commands;
    std::map<std::string, const void*, std::less<>> views;
    std::function<bool(const gui::UiCommand&)> commandHandler;
    std::unique_ptr<gui::Shell> shell;

    ShellRig()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.measure = &fixedMeasure;
        cfg.log = [this](const std::string& line) { log.push_back(line); };
        cfg.commands = [this](const gui::UiCommand& c)
        {
            commands.push_back(c);
            return commandHandler ? commandHandler(c) : true;
        };
        cfg.views = [this](std::string_view name) -> const void*
        {
            const auto it = views.find(name);
            return it == views.end() ? nullptr : it->second;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
        frame(1, 0.0);
    }

    void frame(int count = 1, double stepMs = 16.0)
    {
        for (int i = 0; i < count; ++i)
        {
            now += stepMs;
            dl.clear();
            shell->frame(dl, now);
        }
    }

    void touchDown(float cx, float cy)
    {
        hal::ControlEvent e;
        e.kind = Kind::Touch;
        e.control = hal::Control::Screen;
        e.x = static_cast<std::int16_t>(std::lround(cx / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(cy / gui::touch::kToCanvas));
        e.value = gui::touch::kDown;
        shell->dispatch(e, now);
    }

    void touchUp(float cx, float cy)
    {
        hal::ControlEvent e;
        e.kind = Kind::Touch;
        e.control = hal::Control::Screen;
        e.x = static_cast<std::int16_t>(std::lround(cx / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(cy / gui::touch::kToCanvas));
        e.value = gui::touch::kUp;
        shell->dispatch(e, now);
    }

    void tap(float cx, float cy)
    {
        touchDown(cx, cy);
        touchUp(cx, cy);
        frame(1, 0.0);
    }

    void tapRect(const gui::RectF& r) { tap(r.x + r.w * 0.5f, r.y + r.h * 0.5f); }

    void keyPress(hal::Control c, int value = 127)
    {
        hal::ControlEvent e;
        e.kind = Kind::Press;
        e.control = c;
        e.value = static_cast<std::int16_t>(value);
        shell->dispatch(e, now);
    }

    void turn(hal::Control c, int detents)
    {
        hal::ControlEvent e;
        e.kind = Kind::Turn;
        e.control = c;
        e.value = static_cast<std::int16_t>(detents);
        shell->dispatch(e, now);
    }
};

class FakeMidiSystem final : public hal::MidiSystem
{
public:
    hal::UsbDeviceMode mode = hal::UsbDeviceMode::Unavailable;
    std::optional<std::string> setFailure;
    std::vector<hal::MidiPortInfo> list() override { return {}; }
    base::Result<std::unique_ptr<hal::MidiPort>> open(const std::string&) override
    {
        return base::Result<std::unique_ptr<hal::MidiPort>>::failure("No MIDI ports");
    }
    hal::UsbDeviceMode usbDeviceMode() const override { return mode; }
    base::Result<void> setUsbDeviceMode(hal::UsbDeviceMode next) override
    {
        if (setFailure)
            return base::Result<void>::failure(*setFailure);
        mode = next;
        return {};
    }
};

class FakeStorage final : public hal::Storage
{
public:
    hal::StoragePaths storagePaths;
    std::vector<hal::Volume> vols;
    std::optional<std::string> ejectError;
    std::vector<std::string> ejectedIds;
    hal::StoragePaths paths() const override { return storagePaths; }
    std::vector<hal::Volume> volumes() override { return vols; }
    base::Result<void> eject(const std::string& id) override
    {
        ejectedIds.push_back(id);
        if (ejectError)
            return base::Result<void>::failure(*ejectError);
        return {};
    }
};

class FakePlatform final : public hal::Platform
{
public:
    explicit FakePlatform(std::unique_ptr<hal::Platform> basePlat) : base_(std::move(basePlat))
    {
        storage_.storagePaths = base_->storage().paths();
    }
    std::string_view id() const noexcept override { return base_->id(); }
    std::string describe() const override { return base_->describe(); }
    hal::Capabilities caps() const noexcept override
    {
        auto c = base_->caps();
        c.safeEject = true;
        return c;
    }
    const hal::BoardProfile& board() const noexcept override { return base_->board(); }
    hal::Clock& clock() noexcept override { return base_->clock(); }
    hal::AudioSystem& audio() noexcept override { return base_->audio(); }
    hal::MidiSystem& midi() noexcept override { return midi_; }
    hal::Storage& storage() noexcept override { return storage_; }
    hal::Power& power() noexcept override { return base_->power(); }
    hal::Sensors& sensors() noexcept override { return base_->sensors(); }
    hal::SystemTuning& tuning() noexcept override { return base_->tuning(); }
    base::threads::ThreadMap& threadMap() noexcept override { return base_->threadMap(); }

    FakeMidiSystem midi_;
    FakeStorage storage_;

private:
    std::unique_ptr<hal::Platform> base_;
};

class FakePresetSource final : public gui::PresetSource
{
public:
    bool hasInfo = true;
    bool listOk = true;
    std::vector<gui::PresetItem> entries;
    std::uint64_t tok = 1;
    std::optional<std::string> failLoadName;
    std::string loadedName;

    bool info(gui::PresetInfo& out) const override
    {
        if (! hasInfo)
            return false;
        out.target = "DELAY";
        out.name = currentName();
        out.origin = gui::PresetKind::User;
        return true;
    }
    bool list(std::vector<gui::PresetItem>& out, std::uint64_t& token) override
    {
        if (! listOk)
            return false;
        out = entries;
        token = tok;
        return true;
    }
    std::string validateName(std::string_view utf8) const override
    {
        return utf8.empty() ? std::string("Empty") : std::string();
    }
    Saved save(std::uint64_t, const std::string& name, bool replace, std::string&) override
    {
        for (auto& e : entries)
            if (e.kind == gui::PresetKind::User && e.name == name)
            {
                if (! replace)
                    return Saved::Exists;
                markCurrent(name);
                return Saved::Done;
            }
        entries.push_back({name, gui::PresetKind::User, false});
        markCurrent(name);
        return Saved::Done;
    }
    bool load(std::uint64_t, std::size_t index, std::string& message) override
    {
        if (index >= entries.size())
            return false;
        if (failLoadName && entries[index].name == *failLoadName)
        {
            message.clear();
            return false;
        }
        loadedName = entries[index].name;
        markCurrent(loadedName);
        return true;
    }
    bool remove(std::uint64_t, std::size_t index, std::string&) override
    {
        if (index >= entries.size() || entries[index].kind != gui::PresetKind::User)
            return false;
        entries.erase(entries.begin() + static_cast<std::ptrdiff_t>(index));
        return true;
    }
    Saved rename(std::uint64_t, std::size_t index, const std::string& to, std::string&) override
    {
        if (index >= entries.size() || entries[index].kind != gui::PresetKind::User)
            return Saved::Failed;
        for (std::size_t i = 0; i < entries.size(); ++i)
            if (i != index && entries[i].name == to)
                return Saved::Exists;
        entries[index].name = to;
        return Saved::Done;
    }

private:
    std::string currentName() const
    {
        for (const auto& e : entries)
            if (e.current)
                return e.name;
        return {};
    }
    void markCurrent(std::string_view name)
    {
        for (auto& e : entries)
            e.current = (e.name == name);
    }
};

class FakeRenderHost final : public gui::screens::RenderHost
{
public:
    bool refuseStart = false;
    gui::screens::RenderStatus st{};
    bool start(const gui::screens::RenderRequest&) override
    {
        if (refuseStart)
        {
            st.error.clear();
            return false;
        }
        st.busy = true;
        st.cancelled = false;
        st.failed = false;
        st.count = 1;
        st.index = 0;
        st.fraction = 0.25f;
        return true;
    }
    void cancel() override
    {
        st.busy = false;
        st.cancelled = true;
        ++st.finished;
    }
    void finishError(std::string msg)
    {
        st.busy = false;
        st.cancelled = false;
        st.failed = true;
        st.error = std::move(msg);
        ++st.finished;
    }
    void finishOk(int written, double peakDb, double bars, double bpm)
    {
        st.busy = false;
        st.cancelled = false;
        st.failed = false;
        st.written = written;
        st.peakDb = peakDb;
        st.bars = bars;
        st.bpm = bpm;
        ++st.finished;
    }
    const gui::screens::RenderStatus& status() const override { return st; }
    std::string_view destinationName(bool external) const override { return external ? "USB" : "Library"; }
};

class FakeProjectSource final : public gui::screens::ProjectSource
{
public:
    std::string name = "DemoSet";
    bool saved = true;
    std::vector<gui::screens::ProjectEntry> projects;
    std::vector<gui::screens::ProjectEntry> packs;
    std::uint32_t rev = 0;

    std::vector<gui::screens::ProjectEntry> list(gui::screens::ProjectSort) override { return projects; }
    const std::string& currentName() const override { return name; }
    bool dirty() const override { return false; }
    bool hasFile() const override { return saved; }
    bool exists(std::string_view n) override
    {
        for (const auto& e : projects)
            if (e.name == n)
                return true;
        return false;
    }
    std::string validateName(std::string_view utf8) const override
    {
        return utf8.empty() ? std::string("Empty") : std::string();
    }
    void create(const std::string&, std::function<void(bool, std::string)> done) override { done(true, {}); }
    void open(const gui::screens::ProjectEntry&, std::function<void(float)>,
              std::function<void(bool, std::string, std::vector<std::string>)> done) override
    {
        done(true, {}, {});
    }
    void save(gui::screens::SaveTarget, const std::string&, std::function<void(float)> prog,
              std::function<void(bool, std::string)> done) override
    {
        if (prog)
            prog(1.0f);
        done(true, {});
    }
    bool remove(const gui::screens::ProjectEntry& entry, std::string&) override
    {
        std::erase_if(projects, [&](const gui::screens::ProjectEntry& e) { return e.name == entry.name; });
        ++rev;
        return true;
    }
    bool rename(const gui::screens::ProjectEntry&, const std::string&, std::string&) override { return true; }
    bool duplicate(const gui::screens::ProjectEntry&, std::string&) override { return true; }
    std::vector<gui::screens::ProjectEntry> scenePacks() override { return packs; }
    std::uint32_t revision() const override { return rev; }
};

void pumpEngine(app::EngineHost& host, int blocks)
{
    std::vector<float> l(256, 0.0f);
    std::vector<float> r(256, 0.0f);
    float* outs[] = {l.data(), r.data()};
    hal::AudioIO io{};
    io.outputs = std::span<float* const>(outs, 2);
    io.frames = 256;
    for (int i = 0; i < blocks; ++i)
    {
        host.process(io);
        host.collect();
    }
}
} // namespace b4d_toasts

TEST_CASE("b4d-toast: Shell Toast short, rt-toast-long bounds, replace, expire, progress and tap-to-dismiss",
          "[b4d][toast]")
{
    b4d_toasts::ShellRig rig;

    // 1. Short toast: no spurious ellipsis, exact text drawn & logged.
    auto* shortToast = rig.shell->showToast(gui::ToastRequest{"Saved", false, {}, -1.0f, {}});
    REQUIRE(shortToast != nullptr);
    rig.frame(1, 0.0);
    const auto shortPill = b4d_toasts::findToastPill(rig.dl);
    REQUIRE(shortPill.has_value());
    CHECK(shortPill->y == gui::layout::toastY);
    CHECK(shortPill->h == gui::layout::toastH);
    const auto shortText = b4d_toasts::findTextInRect(rig.dl, *shortPill);
    REQUIRE(shortText.has_value());
    CHECK(*shortText == "Saved");
    CHECK(shortText->find("...") == std::string::npos);
    CHECK(b4d_toasts::hasToastLog(rig.log, "Saved"));

    // 2. rt-toast-long (140+ chars): dynamically bounded between breadcrumb and right status indicators, ends with
    // "...".
    rig.values.set("ui.showDsp", 0, 1.0f);
    rig.shell->setDspLoadSource([] { return gui::Shell::DspLoad{0.42f, 0}; });
    rig.frame(1, 1000.0);
    const std::string longMsg = "LONG_TOAST_MESSAGE_0123456789_"
                                "ABCDEFGHIJKLMNOPQRSTUVWXYZ_"
                                "abcdefghijklmnopqrstuvwxyz_"
                                "EXTRA_BOUNDARY_PAYLOAD_0123456789_"
                                "END_OF_LONG_TOAST_MESSAGE_XYZ";
    REQUIRE(longMsg.size() >= 120);
    gui::ToastRequest longReq;
    longReq.text = longMsg;
    auto* longToast = rig.shell->showToast(longReq);
    REQUIRE(longToast != nullptr);
    rig.frame(1, 0.0);
    const auto longPill = b4d_toasts::findToastPill(rig.dl);
    REQUIRE(longPill.has_value());
    CHECK(longPill->x >= gui::layout::breadcrumbX + gui::layout::toastMinPad);
    float dspOrIndicatorLeft = gui::layout::indicatorsRight;
    for (const auto& cmd : rig.dl.commands())
        if (cmd.op == gui::DrawCmd::Op::Text && cmd.rect.y <= gui::layout::statusH)
        {
            const auto tv = rig.dl.textOf(cmd);
            if (tv.rfind("DSP", 0) == 0 || tv == "IN" || tv == "OUT")
                dspOrIndicatorLeft = std::min(dspOrIndicatorLeft, cmd.rect.x);
        }
    CHECK(longPill->right() <= dspOrIndicatorLeft);
    const auto longText = b4d_toasts::findTextInRect(rig.dl, *longPill);
    REQUIRE(longText.has_value());
    CHECK(longText->size() < longMsg.size());
    CHECK(longText->size() >= 3);
    CHECK(longText->substr(longText->size() - 3) == "...");
    CHECK(b4d_toasts::hasToastLog(rig.log, longMsg));

    // 3. Immediate replacement drops the previous toast immediately.
    rig.shell->showToast("First toast");
    rig.shell->showToast("Second toast");
    rig.frame(1, 0.0);
    CHECK(b4d_toasts::hasExactText(rig.dl, "Second toast"));
    CHECK_FALSE(b4d_toasts::hasExactText(rig.dl, "First toast"));

    // 4. Expiration: stays visible before toastMs, fades/expires by toastMs + motionFastMs.
    rig.frame(1, gui::timing::toastMs - 100.0);
    CHECK(b4d_toasts::hasExactText(rig.dl, "Second toast"));
    rig.frame(1, 100.0 + gui::tokens::motionFastMs + 10.0);
    CHECK_FALSE(b4d_toasts::hasExactText(rig.dl, "Second toast"));
    CHECK_FALSE(b4d_toasts::findToastPill(rig.dl).has_value());

    // 5. Running progress toast stays alive past toastMs + motionFastMs until progress >= 1.
    gui::ToastRequest progReq;
    progReq.text = "Job running";
    progReq.progress = 0.5f;
    auto* progToast = rig.shell->showToast(progReq);
    REQUIRE(progToast != nullptr);
    rig.frame(1, 0.0);
    rig.frame(1, gui::timing::toastMs + gui::tokens::motionFastMs + 500.0);
    CHECK(b4d_toasts::hasExactText(rig.dl, "Job running"));
    progToast->setProgress(1.0f);
    rig.frame(1, 0.0);
    rig.frame(1, gui::timing::toastMs + gui::tokens::motionFastMs + 10.0);
    CHECK_FALSE(b4d_toasts::hasExactText(rig.dl, "Job running"));

    // 6. Tap-to-dismiss invokes onClick and closes immediately.
    int clicked = 0;
    gui::ToastRequest clickReq;
    clickReq.text = "Tap me";
    clickReq.onClick = [&clicked] { ++clicked; };
    auto* clickToast = rig.shell->showToast(clickReq);
    REQUIRE(clickToast != nullptr);
    rig.frame(1, 0.0);
    const auto clickRect = clickToast->rect();
    REQUIRE(clickRect.w > 0.0f);
    rig.tapRect(clickRect);
    CHECK(clicked == 1);
    CHECK_FALSE(b4d_toasts::hasExactText(rig.dl, "Tap me"));
}

TEST_CASE("b4d-toast: FrameMixerAndTransport mixer.clearMuteSolo toast and clean no-op", "[b4d][toast]")
{
    edit::CommandBus bus;
    app::UiRouter router;
    b4d_toasts::RecordingHost host(router.values());
    app::AppContext ctx;
    ctx.bus = &bus;
    ctx.host = &host;
    app::registerFrameArea(router, ctx);

    CHECK_FALSE(router.command({"mixer.clearMuteSolo"}));
    CHECK(host.toasts.empty());

    auto p = model::newProject();
    p->scenes[0].tracks[0].mute = true;
    p->scenes[1].bus.solo = true;
    bus.replaceProject(std::move(p));
    REQUIRE(router.command({"mixer.clearMuteSolo"}));
    REQUIRE(host.toasts.size() == 1);
    CHECK(host.toasts.back() == "MUTE / SOLO CLEARED");

    CHECK_FALSE(router.command({"mixer.clearMuteSolo"}));
    CHECK(host.toasts.size() == 1);
}

TEST_CASE("b4d-toast: FrameSceneManager copy, AFS bypassed, paste and unsaved take guard", "[b4d][toast]")
{
    edit::CommandBus bus;
    app::UiRouter router;
    b4d_toasts::RecordingHost host(router.values());
    host.ui.scene = 1;
    host.ui.focusedScene = 0;
    app::AppContext ctx;
    ctx.bus = &bus;
    ctx.host = &host;
    app::registerFrameArea(router, ctx);

    REQUIRE(router.command({"scene.copyTo", 0, 1, 0}));
    REQUIRE(! host.toasts.empty());
    CHECK(host.toasts.back() == "Copied R01 -> R02");

    REQUIRE(router.command({"track.copyTo", 0, 1, 1}));
    CHECK(host.toasts.back() == "Copied R01>T01 -> R01>T02");

    auto pAfs = std::make_unique<model::Project>(bus.project());
    pAfs->scenes[0].tracks[0].volume = 64;
    pAfs->settings.afs.enabled = true;
    pAfs->settings.afs.targetKind = model::AfsTargetKind::Track;
    pAfs->settings.afs.routeMode = model::AfsRouteMode::Post;
    pAfs->settings.afs.targetRack = 0;
    pAfs->settings.afs.sendTrack = 0;
    bus.replaceProject(std::move(pAfs));
    REQUIRE(router.command({"track.copyTo", 0, 1, 1}));
    CHECK(host.toasts.back() == "Copied R01>T01 -> R01>T02 (AFS bypassed)");

    REQUIRE(router.command({"track.copyToScenes", 0, (1 << 1), 1}));
    CHECK(host.toasts.back() == "Copied R01>T01 to 1 rack (AFS bypassed)");
    auto pNoAfs = std::make_unique<model::Project>(bus.project());
    pNoAfs->settings.afs.enabled = false;
    bus.replaceProject(std::move(pNoAfs));
    REQUIRE(router.command({"track.copyToScenes", 0, (1 << 1) | (1 << 2), 1}));
    CHECK(host.toasts.back() == "Copied R01>T01 to 2 racks");

    auto pPasteAfs = std::make_unique<model::Project>(bus.project());
    pPasteAfs->scenes[0].tracks[1].volume = 50;
    pPasteAfs->settings.afs.enabled = true;
    pPasteAfs->settings.afs.targetKind = model::AfsTargetKind::Track;
    pPasteAfs->settings.afs.routeMode = model::AfsRouteMode::Post;
    pPasteAfs->settings.afs.targetRack = 0;
    pPasteAfs->settings.afs.sendTrack = 0;
    bus.replaceProject(std::move(pPasteAfs));
    REQUIRE(router.command({"track.copy", 0, 1, 1}));
    REQUIRE(router.command({"track.paste", 0, 0, 1}));
    CHECK(host.toasts.back() == "AFS bypassed on destination track");

    host.ui.tracks[0].unsavedTake = true;
    host.toasts.clear();
    CHECK_FALSE(router.command({"scene.copyTo", 0, 1, 0}));
    REQUIRE(host.toasts.size() == 1);
    CHECK(host.toasts.back() == "Save temporary take before copying");
    CHECK_FALSE(router.command({"track.copyTo", 0, 1, 1}));
    REQUIRE(host.toasts.size() == 2);
    CHECK(host.toasts.back() == "Save temporary take before copying");
    CHECK_FALSE(router.command({"track.copyToScenes", 0, (1 << 1), 1}));
    REQUIRE(host.toasts.size() == 3);
    CHECK(host.toasts.back() == "Save temporary take before copying");
}

TEST_CASE("b4d-toast: Lfo touch-to-learn confirmation toast", "[b4d][toast]")
{
    edit::CommandBus bus;
    app::GuiHost gui{bus, nullptr, ""};
    gui::DrawList dl;
    double nowMs = 1000.0;

    REQUIRE(gui.shell().open("track.lfo"));
    gui.shell().frame(dl, nowMs);

    const std::uint16_t scope = gui.shell().state().trackScope();
    REQUIRE(gui.router().command({gui::cmd::kLfoToggleLearn, 0, 0, 1}));
    const int sendBBefore = bus.project().scenes[0].tracks[0].send.amountB;
    gui.shell().values().set("send.amountB", scope, 91.0f);
    CHECK(bus.project().scenes[0].tracks[0].send.amountB == sendBBefore);
    CHECK(bus.project().scenes[0].tracks[0].lfo.targets[0].destination == "send.amountB");

    dl.clear();
    gui.shell().frame(dl, nowMs += 100.0);
    CHECK(b4d_toasts::hasExactText(dl, "LFO T1 -> SEND B"));
}

TEST_CASE("b4d-toast: SurfaceHost USB STOP and exitToBootmenu plus BootstrapUi massStorage", "[b4d][toast]")
{
    b4d_toasts::TempDir tmp("surface-boot");
    auto created = hal::createPlatform({{"data_root", (tmp.dir / "root").string()}});
    REQUIRE(created.ok());
    b4d_toasts::FakePlatform platform(std::move(created.value()));

    // Part A: SurfaceHost ejectRemovableUsb & exitToBootmenu.
    {
        edit::CommandBus bus;
        b4d_toasts::ShellRig rig;
        app::SettingsValues settings{};
        app::SurfaceHost surface(*rig.shell, bus, nullptr, &settings, &platform);
        double now = 1000.0;

        auto holdControl = [&](hal::Control ctrl, bool withShift, double holdMs)
        {
            hal::ControlEvent e;
            e.kind = b4d_toasts::Kind::Press;
            e.value = 127;
            if (withShift)
            {
                e.control = hal::Control::Shift;
                surface.control(e, now);
            }
            e.control = ctrl;
            surface.control(e, now);
            now += holdMs;
            surface.frame(now, nullptr);
            e.kind = b4d_toasts::Kind::Release;
            e.value = 0;
            surface.control(e, now);
            if (withShift)
            {
                e.control = hal::Control::Shift;
                surface.control(e, now);
            }
            now += 20.0;
        };

        platform.storage_.vols.clear();
        holdControl(hal::Control::UsbStop, false, surface::InputRouter::kSafeEjectHoldMs + 50.0);
        CHECK(b4d_toasts::lastToastLog(rig.log) == "USB STOP: nothing to remove");

        platform.storage_.vols = {{"sys", "BOOT", "/mnt/boot", "vfat", true, false, true}};
        holdControl(hal::Control::UsbStop, false, surface::InputRouter::kSafeEjectHoldMs + 50.0);
        CHECK(b4d_toasts::lastToastLog(rig.log) == "USB STOP: the boot stick stays mounted");

        platform.storage_.vols = {{"usb1", "USB1", "/mnt/usb1", "vfat", true, false, false}};
        holdControl(hal::Control::UsbStop, false, surface::InputRouter::kSafeEjectHoldMs + 50.0);
        CHECK(b4d_toasts::lastToastLog(rig.log) == "USB STOP: the media can be removed");

        platform.storage_.vols = {{"sys", "BOOT", "/mnt/boot", "vfat", true, false, true},
                                  {"usb1", "USB1", "/mnt/usb1", "vfat", true, false, false}};
        holdControl(hal::Control::UsbStop, false, surface::InputRouter::kSafeEjectHoldMs + 50.0);
        CHECK(b4d_toasts::lastToastLog(rig.log) == "USB STOP: the media can be removed, the boot stick stays");

        platform.storage_.ejectError = "Device busy";
        holdControl(hal::Control::UsbStop, false, surface::InputRouter::kSafeEjectHoldMs + 50.0);
        CHECK(b4d_toasts::lastToastLog(rig.log) == "USB STOP: Device busy");
        platform.storage_.ejectError.reset();

        holdControl(hal::Control::UsbStop, true, surface::InputRouter::kBootmenuExitHoldMs + 50.0);
        CHECK(b4d_toasts::lastToastLog(rig.log) == "Boot menu not active");

        int bootExits = 0;
        surface.exitToBootmenu = [&bootExits] { ++bootExits; };
        holdControl(hal::Control::UsbStop, true, surface::InputRouter::kBootmenuExitHoldMs + 50.0);
        CHECK(bootExits == 1);
        CHECK(b4d_toasts::lastToastLog(rig.log) == "Returning to boot menu...");
    }

    // Part B: BootstrapUi system.massStorage.
    {
        b4d_toasts::ScopedEnv stickEnv("BOOTMENU_STICK");
        stickEnv.unset();

        hal::PlatformSettings psettings{{"gui", "1"}, {"document", "0"}};
        app::SettingsValues utility{};
        base::threads::ThreadMap map{};
        hal::StoragePaths paths = platform.storage().paths();
        std::filesystem::path settingsFile{};
        std::unique_ptr<hal::AudioDevice> audio;
        std::unique_ptr<app::EngineHost> engine;
        app::SampleHost samples(map, tmp.dir / "lib", [] { return b4d_toasts::fs::path{}; });
        std::unique_ptr<app::Document> document;
        edit::CommandBus bus;
        edit::CommandBus* busPtr = &bus;
        std::unique_ptr<app::ExtAudioHost> extAudio;
        std::unique_ptr<app::MidiHost> midi;
        app::ControllerHost controllers(nullptr, utility);
        hal::KeyBindings* keys = nullptr;
        std::uint64_t keysSaved = 0;
        std::unique_ptr<app::PluginHost> plugins;
        app::StripLive strip;
        app::StandbyHandoff standby("");
        app::SystemMonitor systemMonitor(&platform);
        app::PowerHost power(&platform, &utility, 0.0);
        app::DevConsole console;
        std::unique_ptr<app::GuiHost> gui;
        app::Loop loop(platform, {}, nullptr);
        app::EngineHost syncEngine(2, 0, 44100.0);
        app::UtilitySync utilitySync(syncEngine.bridge(), utility, &bus);
        std::function<base::Result<void>()> saveForStandby;
        std::atomic<const char*> activeScreenId{nullptr};
        char screenBuf[2][64]{};
        int screenSlot = 0;
        const char* prevScreenData = nullptr;
        double lastTelemetryMs = 0.0, lastLogSyncMs = 0.0, volumesAtMs = 0.0;
        int prevDspMode = -1;
        std::uint64_t prevWindowXruns = 0, prevWindowAuxDrops = 0, prevWindowCaptureGaps = 0;
        float lastSampledLoad = -1.0f;
        std::uint64_t lastSampledXruns = 0, prevSyncFailed = 0, prevRtDropped = 0, lastLimiterRev = 0;
        bool audioLostLogged = false, idleInhibited = false, standbyByKey = false;
        bool standbyWithoutWrites = false, skippedStandbyWrites = false;

        app::UiContext uctx{platform,
                            psettings,
                            utility,
                            map,
                            paths,
                            settingsFile,
                            audio,
                            engine,
                            samples,
                            document,
                            busPtr,
                            extAudio,
                            midi,
                            controllers,
                            keys,
                            keysSaved,
                            plugins,
                            strip,
                            standby,
                            systemMonitor,
                            power,
                            console,
                            gui,
                            loop,
                            utilitySync,
                            saveForStandby,
                            true,
                            0.0,
                            0,
                            activeScreenId,
                            screenBuf,
                            screenSlot,
                            prevScreenData,
                            lastTelemetryMs,
                            lastLogSyncMs,
                            prevDspMode,
                            prevWindowXruns,
                            prevWindowAuxDrops,
                            prevWindowCaptureGaps,
                            lastSampledLoad,
                            lastSampledXruns,
                            audioLostLogged,
                            prevSyncFailed,
                            prevRtDropped,
                            volumesAtMs,
                            idleInhibited,
                            lastLimiterRev,
                            false,
                            standbyByKey,
                            standbyWithoutWrites,
                            skippedStandbyWrites};
        app::bootstrapUi(uctx);
        REQUIRE(gui != nullptr);
        gui::DrawList dl;
        double nowMs = 5000.0;

        auto drawNow = [&]
        {
            dl.clear();
            gui->shell().frame(dl, nowMs += 10.0);
        };
        drawNow();

        stickEnv.set("/mnt/boot");
        CHECK_FALSE(gui->router().command({"system.massStorage"}));
        drawNow();
        CHECK(b4d_toasts::hasExactText(dl, "Eject blocked: running from USB stick"));
        stickEnv.unset();

        platform.midi_.mode = hal::UsbDeviceMode::Unavailable;
        CHECK_FALSE(gui->router().command({"system.massStorage"}));
        drawNow();
        CHECK(b4d_toasts::hasExactText(dl, "USB mass storage unavailable"));

        platform.midi_.mode = hal::UsbDeviceMode::Midi;
        REQUIRE(gui->router().command({"system.massStorage"}));
        CHECK(platform.midi_.mode == hal::UsbDeviceMode::MassStorage);
        drawNow();
        CHECK(b4d_toasts::hasExactText(dl, "USB MASS STORAGE MODE ON"));

        REQUIRE(gui->router().command({"system.massStorage"}));
        CHECK(platform.midi_.mode == hal::UsbDeviceMode::Midi);
        drawNow();
        CHECK(b4d_toasts::hasExactText(dl, "USB MASS STORAGE MODE OFF"));

        platform.midi_.setFailure = "USB gadget busy";
        CHECK_FALSE(gui->router().command({"system.massStorage"}));
        drawNow();
        CHECK(b4d_toasts::hasExactText(dl, "USB gadget busy"));
    }
}

TEST_CASE("b4d-toast: Sampling commands, edit, takes, errors, LiveSamplingScreen and SamplingEditScreen",
          "[b4d][toast]")
{
    b4d_toasts::TempDir tmp("sampling");
    const b4d_toasts::fs::path libDir = tmp.dir / "lib";
    b4d_toasts::fs::create_directories(libDir);

    app::SampleHost samples(base::threads::ThreadMap{}, libDir, [] { return b4d_toasts::fs::path{}; });
    app::EngineHost engine(2, 0, 44100.0);
    samples.attach(engine);
    edit::CommandBus bus;
    app::UiRouter router;
    b4d_toasts::RecordingHost host(router.values());
    app::AppContext ctx;
    ctx.bus = &bus;
    ctx.engine = &engine;
    ctx.samples = &samples;
    ctx.host = &host;
    app::registerTrackArea(router, ctx);

    CHECK_FALSE(router.command({"sample.normalize", 0, 0, 0}));
    REQUIRE(! host.toasts.empty());
    CHECK(host.toasts.back() == "No sample on this track");
    CHECK_FALSE(router.command({"sampling.normalize", 0, 0, 0}));
    CHECK(host.toasts.back() == "No sample on this track");

    samples.adoptAndInstallLiveBuffer(0, 0, b4d_toasts::makeTestSample(512));
    REQUIRE(router.command({"sampling.saveSelection.TestTake", 0, 0, 0}));
    CHECK(host.toasts.back() == "Saved to Recordings/");

    // Deterministic write failure: regular file at libDir/Recordings fails even as root.
    const b4d_toasts::fs::path recordingsPath = libDir / "Recordings";
    std::error_code ec;
    b4d_toasts::fs::remove_all(recordingsPath, ec);
    b4d_toasts::writeTextFile(recordingsPath, "not-a-directory");

    CHECK_FALSE(router.command({"sampling.saveSelection.Blocked", 0, 0, 0}));
    CHECK(host.toasts.back() == "The selection could not be saved");
    CHECK_FALSE(router.command({"sampling.normalize", 0, 0, 0}));
    CHECK(host.toasts.back() == "The edit could not be saved");
    CHECK_FALSE(router.command({"sample.normalize", 0, 0, 0}));
    CHECK(host.toasts.back() == "The edit could not be saved");

    REQUIRE(router.command({"sampling.record", 0, 0, 0}));
    b4d_toasts::pumpEngine(engine, 8);
    REQUIRE(router.command({"sampling.stop", 0, 0, 0}));
    b4d_toasts::pumpEngine(engine, 4);
    router.frame(2000.0);
    CHECK(host.toasts.back() == "The recording could not be saved");

    b4d_toasts::fs::remove(recordingsPath, ec);
    b4d_toasts::fs::create_directories(recordingsPath, ec);
    REQUIRE(router.command({"sampling.record", 0, 0, 0}));
    b4d_toasts::pumpEngine(engine, 8);
    REQUIRE(router.command({"sampling.stop", 0, 0, 0}));
    b4d_toasts::pumpEngine(engine, 4);
    router.frame(2100.0);
    REQUIRE(router.command({"sampling.keep", 0, 0, 0}));
    CHECK(host.toasts.back() == "Saved to Recordings/");

    samples.workers().drain();
    samples.frame();
    samples.detach();

    {
        gui::screens::SamplingView sv{};
        sv.liveTrack = 0;
        b4d_toasts::ShellRig rig;
        rig.views["sampling"] = &sv;
        REQUIRE(rig.shell->open("sampling.live"));
        rig.frame(1, 0.0);
        rig.tapRect(gui::layout::railItem(3, true));
        CHECK(b4d_toasts::lastToastLog(rig.log) == "Take unloaded");
    }
    {
        base::capture::CaptureHub hub;
        hub.status.takeScene.store(0, std::memory_order_relaxed);
        hub.status.takeTrack.store(0, std::memory_order_relaxed);
        hub.status.state.store(static_cast<std::int32_t>(base::capture::RecState::Standby), std::memory_order_release);
        gui::screens::SamplingView sv{};
        sv.hub = &hub;
        b4d_toasts::ShellRig rig;
        rig.views["sampling"] = &sv;
        REQUIRE(rig.shell->open("sampling.edit"));
        rig.frame(1, 0.0);
        rig.keyPress(hal::Control::Pad1);
        CHECK(b4d_toasts::lastToastLog(rig.log) == "Take dropped");
    }
}

TEST_CASE("b4d-toast: Browse and BrowseScreen unload, delete and delete error", "[b4d][toast]")
{
    {
        gui::screens::BrowseView bv{};
        bv.assignedEmpty = false;
        b4d_toasts::ShellRig rig;
        rig.views["browse"] = &bv;
        REQUIRE(rig.shell->open("track.browse"));
        rig.frame(1, 0.0);
        rig.tapRect({104.0f, 188.0f + 76.0f * 4.0f, 160.0f, 68.0f});
        CHECK(b4d_toasts::lastToastLog(rig.log) == "Unloaded");
    }

    b4d_toasts::TempDir tmp("browse");
    const b4d_toasts::fs::path libDir = tmp.dir / "lib";
    const b4d_toasts::fs::path kickFile = libDir / "Samples" / "Kick.wav";
    const b4d_toasts::fs::path kickSidecar = libDir / "Samples" / "Kick.wav.dat";
    const b4d_toasts::fs::path lockedFile = libDir / "Samples" / "Locked.wav";
    b4d_toasts::writeToneWav(kickFile, 256);
    b4d_toasts::writeTextFile(kickSidecar, "sidecar");
    b4d_toasts::writeToneWav(lockedFile, 256);

    app::SampleHost samples(base::threads::ThreadMap{}, libDir, [] { return b4d_toasts::fs::path{}; });
    edit::CommandBus bus;
    app::UiRouter router;
    b4d_toasts::RecordingHost host(router.values());
    app::AppContext ctx;
    ctx.bus = &bus;
    ctx.samples = &samples;
    ctx.host = &host;
    app::registerTrackArea(router, ctx);

    REQUIRE(router.command({"browse.search.Kick"}));
    REQUIRE(router.command({"browse.delete", 0, 0, 0}));
    REQUIRE(! host.messages.empty());
    REQUIRE(host.messages.back().onResult);
    host.messages.back().onResult(1);
    CHECK(host.toasts.back() == "Deleted Kick.wav");
    CHECK_FALSE(b4d_toasts::fs::exists(kickFile));
    CHECK_FALSE(b4d_toasts::fs::exists(kickSidecar));

    REQUIRE(router.command({"browse.search.Locked"}));
    REQUIRE(router.command({"browse.delete", 0, 0, 0}));
    std::error_code ec;
    b4d_toasts::fs::remove(lockedFile, ec);
    b4d_toasts::writeTextFile(lockedFile / "keep.txt", "blocked");
    REQUIRE(host.messages.size() >= 2);
    REQUIRE(host.messages.back().onResult);
    host.messages.back().onResult(1);
    CHECK(host.toasts.back() == "Can't delete Locked.wav");
    CHECK(host.messages.back().title == "Can't delete");
}

TEST_CASE("b4d-toast: PresetBrowser all toast paths and stepPreset", "[b4d][toast]")
{
    b4d_toasts::ShellRig rig;

    gui::openPresetBrowser(*rig.shell, nullptr);
    CHECK(b4d_toasts::lastToastLog(rig.log) == "Nothing here has presets");

    b4d_toasts::FakePresetSource emptySrc;
    CHECK_FALSE(gui::stepPreset(*rig.shell, emptySrc, 1));
    CHECK(b4d_toasts::lastToastLog(rig.log) == "No presets");

    b4d_toasts::FakePresetSource src;
    src.entries = {
        {"Warm Pad", gui::PresetKind::User, true},
        {"Bad Patch", gui::PresetKind::Factory, false},
    };
    src.failLoadName = "Bad Patch";
    CHECK_FALSE(gui::stepPreset(*rig.shell, src, 1));
    CHECK(b4d_toasts::lastToastLog(rig.log) == "Could not load the preset");

    src.failLoadName.reset();
    src.entries[0].current = false;
    src.entries[1].current = true;
    REQUIRE(gui::stepPreset(*rig.shell, src, 1));
    CHECK(b4d_toasts::lastToastLog(rig.log) == "Warm Pad");

    src.failLoadName = "Bad Patch";
    gui::openPresetBrowser(*rig.shell, &src);
    auto* browser = dynamic_cast<gui::PresetBrowser*>(rig.shell->topPopup());
    REQUIRE(browser != nullptr);

    browser->select(1);
    browser->act(gui::PresetBrowser::Action::Load);
    CHECK(b4d_toasts::lastToastLog(rig.log) == "Could not load the preset");

    browser->act(gui::PresetBrowser::Action::SaveAs);
    REQUIRE(rig.shell->typeText("Lead One"));
    REQUIRE(rig.shell->textKey(gui::TextKey::Return));
    CHECK(b4d_toasts::lastToastLog(rig.log) == "Saved Lead One");

    browser->act(gui::PresetBrowser::Action::Rename);
    REQUIRE(rig.shell->typeText("Warm Pad"));
    REQUIRE(rig.shell->textKey(gui::TextKey::Return));
    CHECK(b4d_toasts::lastToastLog(rig.log) == "A preset named Warm Pad exists");

    browser->act(gui::PresetBrowser::Action::Rename);
    REQUIRE(rig.shell->typeText("Lead Two"));
    REQUIRE(rig.shell->textKey(gui::TextKey::Return));
    CHECK(b4d_toasts::lastToastLog(rig.log) == "Renamed to Lead Two");

    browser->act(gui::PresetBrowser::Action::Delete);
    rig.turn(hal::Control::Selector, 1);
    rig.keyPress(hal::Control::SelectorPush);
    CHECK(b4d_toasts::lastToastLog(rig.log) == "Deleted Lead Two");
}

TEST_CASE("b4d-toast: SettingsBodyCore midi.resetChannels racks and tracks", "[b4d][toast]")
{
    b4d_toasts::ShellRig rig;
    const auto resetBtn = gui::screens::utility::kPaneResetBtn;

    REQUIRE(rig.shell->open("utility.channelMapIn"));
    rig.frame(1, 0.0);
    rig.tapRect(resetBtn);
    CHECK(b4d_toasts::lastToastLog(rig.log) == "MIDI IN R01 TRACKS RESET");
    REQUIRE(! rig.commands.empty());
    CHECK(rig.commands.back().id == "midi.resetChannels");
    CHECK(rig.commands.back().a == 0);
    CHECK(rig.commands.back().c == 0);

    rig.values.set("midi.in.mapMode", 0, 1.0f);
    rig.tapRect(resetBtn);
    CHECK(b4d_toasts::lastToastLog(rig.log) == "MIDI IN RACKS RESET");
    CHECK(rig.commands.back().a == 0);
    CHECK(rig.commands.back().c == -1);

    REQUIRE(rig.shell->open("utility.channelMapOut"));
    rig.frame(1, 0.0);
    rig.tapRect(resetBtn);
    CHECK(b4d_toasts::lastToastLog(rig.log) == "MIDI OUT R01 TRACKS RESET");
    CHECK(rig.commands.back().a == 1);
    CHECK(rig.commands.back().c == 0);

    rig.values.set("midi.out.mapMode", 0, 1.0f);
    rig.tapRect(resetBtn);
    CHECK(b4d_toasts::lastToastLog(rig.log) == "MIDI OUT RACKS RESET");
    CHECK(rig.commands.back().a == 1);
    CHECK(rig.commands.back().c == -1);
}

TEST_CASE("b4d-toast: MotionScreen MOTION CLEARED and EVERY PARAMETER HAS A LANE", "[b4d][toast]")
{
    std::array<gui::screens::MotionSlot, 1> slots{{{0, "track.volume", "MIXER", true, {}}}};
    gui::screens::MotionView mv{};
    mv.length = 16;
    mv.slots = slots;
    mv.lanes = 1ull << 0;
    b4d_toasts::ShellRig rig;
    rig.views["motion"] = &mv;

    REQUIRE(rig.shell->open("track.motion"));
    rig.frame(1, 0.0);

    rig.tapRect({880.0f, 128.0f, 112.0f, 40.0f});
    CHECK(b4d_toasts::lastToastLog(rig.log) == "MOTION CLEARED");

    rig.tapRect({596.0f, 128.0f, 140.0f, 40.0f});
    CHECK(b4d_toasts::lastToastLog(rig.log) == "EVERY PARAMETER HAS A LANE");
}

TEST_CASE("b4d-toast: SequenceScreen empty clear and singular/plural quantize", "[b4d][toast]")
{
    gui::screens::SequenceView sv{};
    sv.length = 16;
    b4d_toasts::ShellRig rig;
    rig.views["sequence"] = &sv;

    REQUIRE(rig.shell->open("track.sequence"));
    rig.frame(1, 0.0);

    const gui::RectF clearBtn{752.0f, gui::layout::contentBottom - 64.0f, 248.0f, 64.0f};
    const gui::RectF quantBtn{1016.0f, gui::layout::contentBottom - 64.0f, 248.0f, 64.0f};

    rig.tapRect(clearBtn);
    CHECK(b4d_toasts::lastToastLog(rig.log) == "No triggers to clear");

    sv.cells[0].kind = gui::StepKind::Full;
    sv.cells[0].offset24 = 6;
    rig.tapRect(quantBtn);
    CHECK(b4d_toasts::lastToastLog(rig.log) == "Quantized 1 trigger");

    sv.cells[4].kind = gui::StepKind::Full;
    sv.cells[4].offset24 = -4;
    rig.tapRect(quantBtn);
    CHECK(b4d_toasts::lastToastLog(rig.log) == "Quantized 2 triggers");
}

TEST_CASE("b4d-toast: RenderScreen unavailable, refused, cancelled, failed and summary", "[b4d][toast]")
{
    const gui::RectF renderBtn{1056.0f, 556.0f, 192.0f, 88.0f};

    {
        b4d_toasts::ShellRig rig;
        rig.shell->state().tracks[0].hasContent = true;
        REQUIRE(rig.shell->open("project.renderAudio"));
        rig.frame(1, 0.0);
        rig.tapRect(renderBtn);
        CHECK(b4d_toasts::lastToastLog(rig.log) == "Rendering is not available");
    }

    {
        b4d_toasts::FakeRenderHost rhost;
        gui::screens::RenderView rv{&rhost};
        b4d_toasts::ShellRig rig;
        rig.shell->state().tracks[0].hasContent = true;
        rig.views["render"] = &rv;
        REQUIRE(rig.shell->open("project.renderAudio"));
        rig.frame(1, 0.0);

        rhost.refuseStart = true;
        rig.tapRect(renderBtn);
        CHECK(b4d_toasts::lastToastLog(rig.log) == "Render refused");

        rhost.refuseStart = false;
        rig.tapRect(renderBtn);
        rhost.cancel();
        rig.frame(1, 16.0);
        CHECK(b4d_toasts::lastToastLog(rig.log) == "Render cancelled");

        rhost.finishError("Disk full");
        rig.frame(1, 16.0);
        CHECK(b4d_toasts::lastToastLog(rig.log) == "Render failed: Disk full");

        rhost.finishOk(1, -3.5, 2.0, 120.0);
        rig.frame(1, 16.0);
        CHECK(b4d_toasts::lastToastLog(rig.log) ==
              "1 file rendered \xC2\xB7 peak -3.5 dBFS \xC2\xB7 2.00 bars 120.0 BPM");

        rhost.finishOk(2, -1.0, 4.0, 128.0);
        rig.frame(1, 16.0);
        CHECK(b4d_toasts::lastToastLog(rig.log) ==
              "2 files rendered \xC2\xB7 peak -1.0 dBFS \xC2\xB7 4.00 bars 128.0 BPM");
    }
}

TEST_CASE("b4d-toast: ArrangerScreen, HomeScreen and ProjectScreen toasts", "[b4d][toast]")
{
    {
        std::array<viewmodel::ArrangerRow, 2> rows{{{0, 0, 1, 0.0f, 16, 0}, {1, 0, 2, 0.0f, 32, 0}}};
        viewmodel::ArrangerView av{};
        av.rows = rows;
        b4d_toasts::ShellRig rig;
        rig.views["arranger"] = &av;
        REQUIRE(rig.shell->open("arranger"));
        rig.frame(1, 0.0);
        rig.tapRect(gui::layout::railItemOf(1, 4));
        CHECK(b4d_toasts::lastToastLog(rig.log) == "Row copied");
        rig.tapRect(gui::layout::railItemOf(3, 4));
        CHECK(b4d_toasts::lastToastLog(rig.log) == "Row 1 deleted");
    }

    {
        b4d_toasts::ShellRig rig;
        REQUIRE(rig.shell->open("home"));
        rig.shell->state().shift = true;
        rig.shell->state().focusedScene = -1;
        rig.frame(1, 0.0);
        const gui::RectF shiftCopyBtn{148.0f, 604.0f, 176.0f, 48.0f};
        rig.tapRect(shiftCopyBtn);
        CHECK(b4d_toasts::lastToastLog(rig.log) == "Rack copied");

        rig.shell->state().focusedScene = 0;
        rig.tapRect(shiftCopyBtn);
        CHECK(b4d_toasts::lastToastLog(rig.log) == "Track copied");
    }

    {
        b4d_toasts::FakeProjectSource psrc;
        gui::screens::ProjectView pv{&psrc};
        b4d_toasts::ShellRig rig;
        rig.views["project"] = &pv;

        REQUIRE(rig.shell->open("project.open"));
        rig.frame(1, 0.0);
        rig.keyPress(hal::Control::SelectorPush);
        CHECK(b4d_toasts::lastToastLog(rig.log) == "No project to open");

        REQUIRE(rig.shell->open("project.delete"));
        rig.frame(1, 0.0);
        rig.keyPress(hal::Control::SelectorPush);
        CHECK(b4d_toasts::lastToastLog(rig.log) == "No project to delete");

        REQUIRE(rig.shell->open("project.importScene"));
        rig.frame(1, 0.0);
        rig.keyPress(hal::Control::SelectorPush);
        CHECK(b4d_toasts::lastToastLog(rig.log) == "No rack file to import");

        psrc.name = "CurrentOpen";
        psrc.projects = {{"OldSet", "Today", 10, 1, false, {}, "/tmp/old", false, false}};
        ++psrc.rev;
        REQUIRE(rig.shell->open("project.delete"));
        rig.frame(1, 0.0);
        rig.keyPress(hal::Control::SelectorPush);
        rig.turn(hal::Control::Selector, 1);
        rig.keyPress(hal::Control::SelectorPush);
        CHECK(b4d_toasts::lastToastLog(rig.log) == "OldSet moved to the Trash");

        REQUIRE(rig.shell->open("project"));
        rig.frame(1, 0.0);
        const gui::RectF saveCard{104.0f, 200.0f + 96.0f * 2.0f, 528.0f, 84.0f};
        rig.tapRect(saveCard);
        rig.turn(hal::Control::Selector, 1);
        rig.keyPress(hal::Control::SelectorPush);
        CHECK(b4d_toasts::lastToastLog(rig.log) == "Saved");
    }
}

TEST_CASE("b4d-toast: SendHint 4 priorities, 3000ms Caution styling and anti-spam throttling", "[b4d][toast][sendhint]")
{
    // Part A: Direct ToastRequest contract (hasGlyph, Caution, 3000 ms, 4-level precedence, anti-spam throttle).
    {
        struct HintHost final : gui::ScreenHost
        {
            explicit HintHost(gui::ParamSource& src) : values_(src) {}
            bool open(std::string_view) override { return true; }
            void back() override {}
            void home() override {}
            void selectTrack(int t) override { state_.selectedTrack = t; }
            void bindStrip(const gui::StripSpec*) override {}
            using gui::ScreenHost::showToast;
            void showToast(std::string_view text) override
            {
                gui::ToastRequest r{};
                r.text = std::string(text);
                requests.push_back(std::move(r));
            }
            gui::Toast* showToast(gui::ToastRequest r) override
            {
                requests.push_back(std::move(r));
                return nullptr;
            }
            void dragColumn(int) override {}
            bool command(const gui::UiCommand&) override { return true; }
            const void* view(std::string_view name) const override { return name == "mixer" ? &mv : nullptr; }
            gui::UiState& state() override { return state_; }
            const gui::EngineFeeds& feeds() const override { return feeds_; }
            gui::ParamSource& values() override { return values_; }
            const gui::ScreenSpec& current() const override { return page_; }

            gui::screens::MixerView mv{};
            std::vector<gui::ToastRequest> requests;

        private:
            gui::ParamSource& values_;
            gui::UiState state_{};
            gui::EngineFeeds feeds_{};
            gui::ScreenSpec page_{};
        };

        b4d_toasts::TableParamSource src;
        HintHost host(src);
        gui::screens::SendHintState st{};
        host.mv.rackMuted[0] = true;
        host.mv.sendReturnZero[0] = true;
        host.mv.sendChainEmpty[0] = true;
        host.mv.trackVolZero[0] = true;

        // 1. BOMB #1 Rack muted beats Return 0, Empty Send FX, and Post-fader Vol 0.
        REQUIRE(gui::screens::maybeShowSendHint(&host, false, 0, 0, 0, false, 32.0f, 100.0, st));
        REQUIRE(host.requests.size() == 1u);
        CHECK(host.requests.back().text == "Send muted: Rack R01 is muted");
        CHECK(host.requests.back().hasGlyph);
        CHECK(host.requests.back().glyph == gui::glyph::Kind::Caution);
        CHECK(host.requests.back().durationMs == Catch::Approx(3000.0));

        // Throttled on repeated turns with same (bus, reason, rack).
        CHECK_FALSE(gui::screens::maybeShowSendHint(&host, false, 0, 0, 0, false, 48.0f, 200.0, st));
        CHECK_FALSE(gui::screens::maybeShowSendHint(&host, false, 0, 0, 0, false, 64.0f, 5000.0, st));
        CHECK(host.requests.size() == 1u);

        // 2. Send Return 0 beats Empty Send FX and Post-fader Vol 0.
        host.mv.rackMuted[0] = false;
        REQUIRE(gui::screens::maybeShowSendHint(&host, false, 0, 0, 0, false, 64.0f, 5100.0, st));
        CHECK(host.requests.back().text == "Send A return is 0");
        CHECK(host.requests.back().hasGlyph);
        CHECK(host.requests.back().glyph == gui::glyph::Kind::Caution);
        CHECK(host.requests.back().durationMs == Catch::Approx(3000.0));

        // 3. Empty Send FX chain beats Post-fader Vol 0.
        host.mv.sendReturnZero[0] = false;
        REQUIRE(gui::screens::maybeShowSendHint(&host, false, 0, 0, 0, false, 64.0f, 5200.0, st));
        CHECK(host.requests.back().text == "No FX loaded on Send A");
        CHECK(host.requests.back().hasGlyph);
        CHECK(host.requests.back().glyph == gui::glyph::Kind::Caution);
        CHECK(host.requests.back().durationMs == Catch::Approx(3000.0));

        // 4. Post-fader with Vol 0 (suppressed when Pre-fader).
        host.mv.sendChainEmpty[0] = false;
        REQUIRE(gui::screens::maybeShowSendHint(&host, false, 0, 0, 0, false, 64.0f, 5300.0, st));
        CHECK(host.requests.back().text == "Send A is Post-fader (Vol is 0)");
        CHECK(host.requests.back().hasGlyph);
        CHECK(host.requests.back().glyph == gui::glyph::Kind::Caution);
        CHECK(host.requests.back().durationMs == Catch::Approx(3000.0));
        CHECK_FALSE(gui::screens::maybeShowSendHint(&host, false, 0, 0, 0, true, 64.0f, 5400.0, st));
    }

    // Part B: End-to-end Project -> FrameState -> MixerView -> MixerScreen -> Toast (3000 ms + pal.warn border/glyph).
    {
        const auto& pal = gui::theme::palette();
        edit::CommandBus bus;
        app::GuiHost gui{bus, nullptr, ""};
        gui::DrawList dl;
        double nowMs = 1000.0;

        auto drawFrame = [&](double dtMs = 0.0)
        {
            nowMs += dtMs;
            dl.clear();
            gui.shell().frame(dl, nowMs);
        };
        auto turnKnob = [&](hal::Control ctrl, int detents)
        {
            hal::ControlEvent e;
            e.kind = b4d_toasts::Kind::Turn;
            e.control = ctrl;
            e.value = static_cast<std::int16_t>(detents);
            gui.shell().dispatch(e, nowMs);
        };
        auto installProject = [&](auto&& editFn)
        {
            auto p = std::make_unique<model::Project>(bus.project());
            editFn(*p);
            bus.replaceProject(std::move(p));
            drawFrame(0.0);
        };
        auto hasWarnStrokeAndGlyph = [&](const gui::RectF& pill)
        {
            bool borderOk = false;
            bool glyphOk = false;
            for (const auto& cmd : dl.commands())
            {
                if (cmd.op == gui::DrawCmd::Op::Stroke && cmd.argb == pal.warn && cmd.rect.x == pill.x &&
                    cmd.rect.y == pill.y && cmd.rect.w == pill.w && cmd.rect.h == pill.h)
                    borderOk = true;
                if (cmd.op == gui::DrawCmd::Op::Fill && cmd.argb == pal.warn && cmd.rect.x >= pill.x &&
                    cmd.rect.x <= pill.x + 36.0f && cmd.rect.y >= pill.y && cmd.rect.y <= pill.bottom())
                    glyphOk = true;
            }
            return borderOk && glyphOk;
        };

        REQUIRE(gui.shell().open("mixer"));
        gui.shell().state().mixerLayer = 1; // TRACKS layer so Track volZero is tested live
        drawFrame(0.0);

        // Configure all 4 conditions simultaneously on Rack 1 / Track 1 / Send A & B.
        installProject(
            [](model::Project& p)
            {
                p.scenes[0].bus.mute = true;
                p.settings.sendTrackVolume = 0;
                p.settings.sendBReturnVolume = 0;
                p.sendChainSlot(0).type = model::EffectType::Off;
                p.sendBChainSlot(0).type = model::EffectType::Off;
                p.scenes[0].tracks[0].volume = 0;
                p.scenes[0].tracks[0].send.preFader = false;
                p.scenes[0].tracks[0].send.preFaderB = false;
            });

        // Priority 1: BOMB #1 Rack muted + 3000 ms Caution styling.
        turnKnob(hal::Control::Knob3, 4);
        drawFrame(0.0);
        CHECK(b4d_toasts::hasExactText(dl, "Send muted: Rack R01 is muted"));
        const auto p1 = b4d_toasts::findToastPill(dl);
        REQUIRE(p1.has_value());
        CHECK(hasWarnStrokeAndGlyph(*p1));
        drawFrame(gui::timing::toastMs + 100.0); // 2100 ms: still visible past default 2000 ms
        CHECK(b4d_toasts::hasExactText(dl, "Send muted: Rack R01 is muted"));
        drawFrame(800.0); // 2900 ms: still visible
        CHECK(b4d_toasts::hasExactText(dl, "Send muted: Rack R01 is muted"));
        drawFrame(100.0 + gui::tokens::motionFastMs + 10.0); // expired
        CHECK_FALSE(b4d_toasts::findToastPill(dl).has_value());

        // Anti-spam throttle: turning Knob3 again with same (bus, reason, rack) emits nothing.
        turnKnob(hal::Control::Knob3, 4);
        drawFrame(0.0);
        CHECK_FALSE(b4d_toasts::findToastPill(dl).has_value());

        // Priority 2: Send Return 0 (unmute Rack R01).
        installProject([](model::Project& p) { p.scenes[0].bus.mute = false; });
        turnKnob(hal::Control::Knob3, 2);
        drawFrame(0.0);
        CHECK(b4d_toasts::hasExactText(dl, "Send A return is 0"));
        turnKnob(hal::Control::Knob4, 2);
        drawFrame(0.0);
        CHECK(b4d_toasts::hasExactText(dl, "Send B return is 0"));

        // Priority 3: Empty Send FX chain (bypassed effect still counts as empty).
        installProject(
            [](model::Project& p)
            {
                p.settings.sendTrackVolume = 100;
                p.settings.sendBReturnVolume = 100;
                p.sendChainSlot(0).type = model::EffectType::Reverb;
                p.sendChainSlot(0).bypass = true;
            });
        turnKnob(hal::Control::Knob3, 2);
        drawFrame(0.0);
        CHECK(b4d_toasts::hasExactText(dl, "No FX loaded on Send A"));
        turnKnob(hal::Control::Knob4, 2);
        drawFrame(0.0);
        CHECK(b4d_toasts::hasExactText(dl, "No FX loaded on Send B"));

        // Priority 4: Post-fader Vol 0 (active non-bypassed Reverb loaded).
        installProject(
            [](model::Project& p)
            {
                p.sendChainSlot(0).bypass = false;
                p.sendBChainSlot(0).type = model::EffectType::Reverb;
                p.sendBChainSlot(0).bypass = false;
            });
        turnKnob(hal::Control::Knob3, 2);
        drawFrame(0.0);
        CHECK(b4d_toasts::hasExactText(dl, "Send A is Post-fader (Vol is 0)"));
        turnKnob(hal::Control::Knob4, 2);
        drawFrame(0.0);
        CHECK(b4d_toasts::hasExactText(dl, "Send B is Post-fader (Vol is 0)"));

        // Sending to 0 resets throttle so raising > 0 re-emits.
        turnKnob(hal::Control::Knob3, -64);
        drawFrame(0.0);
        drawFrame(3000.0 + gui::tokens::motionFastMs + 10.0);
        CHECK_FALSE(b4d_toasts::findToastPill(dl).has_value());
        turnKnob(hal::Control::Knob3, 4);
        drawFrame(0.0);
        CHECK(b4d_toasts::hasExactText(dl, "Send A is Post-fader (Vol is 0)"));
    }
}
