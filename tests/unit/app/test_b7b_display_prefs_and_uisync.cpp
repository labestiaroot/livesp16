// PR-B7B forensic unit tests for display preferences (SettingId::WaveformStyle, SettingId::ScrollNames),
// MachinePrefsStore persistence/clamping/corruption handling, UiSync::toFocusedModSnapshot + supplyFeeds, and
// GuiHost preference sync, focused-track forwarding, and focusedModEqual redraw triggering while stopped.
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/MachinePrefsStore.h"
#include "app/SettingsValues.h"
#include "app/UiRouter.h"
#include "app/UiSync.h"
#include "base/Limits.h"
#include "base/os/Process.h"
#include "base/rt/RealtimeContract.h"
#include "edit/CommandBus.h"
#include "engine/Engine.h"
#include "engine/fx/FxSlotState.h"
#include "engine/mod/FocusedModFeed.h"
#include "engine/mod/ModMatrix.h"
#include "gui/core/Feeds.h"
#include "gui/core/Shell.h"
#include "gui/core/UiState.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "model/Project.h"
#include "params/Ids.h"
#include "params/Params.h"
#include "platform/shared/display/MemorySurface.h"
#include "viewmodel/FeedsView.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <vector>

namespace
{
namespace fs = std::filesystem;

class ScopedTempDir
{
public:
    explicit ScopedTempDir(const char* tag)
    {
        static std::atomic<std::uint64_t> counter{0};
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        const std::string name = std::string("livesp16-b7b-prefs-") + tag + "-" +
                                 std::to_string(base::os::processId()) + "-" + std::to_string(counter.fetch_add(1u)) +
                                 "-" + std::to_string(stamp);
        path_ = fs::temp_directory_path() / name;
        std::error_code ec;
        fs::remove_all(path_, ec);
        fs::create_directories(path_, ec);
    }

    ~ScopedTempDir()
    {
        std::error_code ec;
        fs::remove_all(path_, ec);
    }

    ScopedTempDir(const ScopedTempDir&) = delete;
    ScopedTempDir& operator=(const ScopedTempDir&) = delete;

    const fs::path& dir() const noexcept { return path_; }
    fs::path file(const char* name) const { return path_ / name; }

private:
    fs::path path_;
};

std::string formatCol(const gui::ColumnSpec& column, float value)
{
    char buf[32]{};
    const int len = column.formatValue(value, buf, static_cast<int>(sizeof(buf)));
    return len > 0 ? std::string(buf, static_cast<std::size_t>(len)) : std::string{};
}

std::string readAllText(const fs::path& file)
{
    std::ifstream in(file, std::ios::binary);
    std::string out;
    char buf[4096];
    while (in.read(buf, sizeof(buf)))
    {
        out.append(buf, static_cast<std::size_t>(in.gcount()));
    }
    if (in.gcount() > 0)
    {
        out.append(buf, static_cast<std::size_t>(in.gcount()));
    }
    return out;
}

void writeAllText(const fs::path& file, std::string_view text)
{
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    REQUIRE(out.good());
}

bool hasTmpResidual(const fs::path& dir)
{
    std::error_code ec;
    if (! fs::exists(dir, ec))
        return false;
    for (const auto& entry : fs::directory_iterator(dir, ec))
        if (entry.path().extension() == ".tmp")
            return true;
    return false;
}

void checkSnapshotFieldsEqual(const viewmodel::FocusedModSnapshot& dst, const engine::mod::FocusedModFeed& src)
{
    CHECK(dst.rack == src.rack);
    CHECK(dst.track == src.track);
    CHECK(dst.valid == src.valid);
    CHECK(dst.fxMask == src.fxMask);
    CHECK(dst.trackMask == src.trackMask);
    CHECK(dst.rackMask == src.rackMask);
    CHECK(dst.pad_ == src.pad_);
    CHECK(dst.fxSlot == src.fxSlot);
    CHECK(std::memcmp(dst.trackVal01.data(), src.trackVal01.data(), sizeof(src.trackVal01)) == 0);
    CHECK(std::memcmp(dst.rackVal01.data(), src.rackVal01.data(), sizeof(src.rackVal01)) == 0);
    CHECK(std::memcmp(dst.fxVal01.data(), src.fxVal01.data(), sizeof(src.fxVal01)) == 0);
}

void processSilentBlocks(app::EngineHost& host, int blocks)
{
    std::vector<std::vector<float>> outBufs(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames, 0.0f));
    std::array<float*, engine::Engine::kOutputs> outPtrs{};
    for (int c = 0; c < engine::Engine::kOutputs; ++c)
        outPtrs[static_cast<std::size_t>(c)] = outBufs[static_cast<std::size_t>(c)].data();
    std::vector<float> zeroIn(engine::kBlockFrames, 0.0f);
    std::array<const float*, engine::Engine::kInputs> inPtrs{};
    inPtrs.fill(zeroIn.data());

    for (int b = 0; b < blocks; ++b)
    {
        engine::AudioIO io{};
        io.in = inPtrs.data();
        io.numIn = engine::Engine::kInputs;
        io.out = outPtrs.data();
        io.numOut = engine::Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        base::rt::ScopedRealtimeThread rt;
        host.engine().process(io);
    }
}

void settleIdle(app::GuiHost& gui, hal::RenderSurface& surface, double& nowMs)
{
    // Advance in 40 ms steps (up to 1.2 s, matching test_device_view.cpp) so Shell::dirty()
    // clears the initial screen-enter transition (tk::motionSlowMs + 20 = 260 ms).
    bool idled = false;
    for (int i = 0; i < 30; ++i)
    {
        nowMs += 40.0;
        if (! gui.frame(surface, nowMs))
        {
            idled = true;
            break;
        }
    }
    REQUIRE(idled);
    REQUIRE(gui.idle());
}

const viewmodel::FocusedModSnapshot* focusedModView(app::GuiHost& gui)
{
    return static_cast<const viewmodel::FocusedModSnapshot*>(gui.router().view(viewmodel::kFocusedModView));
}
} // namespace

TEST_CASE("b7b display prefs: SettingId::WaveformStyle and ScrollNames metadata, round-trip and bounds",
          "[app][b7b][prefs][ids]")
{
    using params::SettingId;

    CHECK(params::toString(SettingId::WaveformStyle) == "display.waveformStyle");
    CHECK(params::settingLabel(SettingId::WaveformStyle) == "WAVEFORM STYLE");
    CHECK(params::settingIdFromString("display.waveformStyle") == SettingId::WaveformStyle);
    CHECK(params::fromString<SettingId>("display.waveformStyle") == SettingId::WaveformStyle);

    CHECK(params::toString(SettingId::ScrollNames) == "display.scrollNames");
    CHECK(params::settingLabel(SettingId::ScrollNames) == "SCROLL NAMES");
    CHECK(params::settingIdFromString("display.scrollNames") == SettingId::ScrollNames);
    CHECK(params::fromString<SettingId>("display.scrollNames") == SettingId::ScrollNames);

    for (const std::string_view bad :
         {"", "display.unknown", "display.waveformstyle", "display.scrollnames", "display.waveformStyle ",
          " display.scrollNames", "__proto__", "../display.scrollNames"})
    {
        CAPTURE(bad);
        CHECK_FALSE(params::settingIdFromString(bad).has_value());
        CHECK_FALSE(params::fromString<SettingId>(bad).has_value());
        CHECK(gui::screens::utility::findSetting(bad) == nullptr);
    }

    CHECK(params::toString(SettingId::Count_).empty());
    CHECK(params::settingLabel(SettingId::Count_).empty());
    CHECK(app::MachinePrefsStore::resolveSetting(SettingId::Count_) == nullptr);
    const auto oob = static_cast<SettingId>(0xFFFFu);
    CHECK(params::toString(oob).empty());
    CHECK(params::settingLabel(oob).empty());
    CHECK(app::MachinePrefsStore::resolveSetting(oob) == nullptr);

    const auto* wf = app::MachinePrefsStore::resolveSetting(SettingId::WaveformStyle);
    REQUIRE(wf != nullptr);
    CHECK(wf == gui::screens::utility::findSetting(SettingId::WaveformStyle));
    CHECK(wf == gui::screens::utility::findSetting("display.waveformStyle"));
    CHECK(wf->id == SettingId::WaveformStyle);
    CHECK(wf->key == "display.waveformStyle");
    CHECK(wf->column.label == "WAVEFORM STYLE");
    CHECK(wf->column.kind == gui::ColumnSpec::Kind::Enum);
    CHECK(wf->column.minValue == 0.0f);
    CHECK(wf->column.maxValue == 1.0f);
    CHECK(wf->defaultValue == 0.0f);
    CHECK(wf->column.clamp(-1.0f) == 0.0f);
    CHECK(wf->column.clamp(2.0f) == 1.0f);
    CHECK(formatCol(wf->column, 0.0f) == "TWO TONE");
    CHECK(formatCol(wf->column, 1.0f) == "STANDARD");

    const auto* sc = app::MachinePrefsStore::resolveSetting(SettingId::ScrollNames);
    REQUIRE(sc != nullptr);
    CHECK(sc == gui::screens::utility::findSetting(SettingId::ScrollNames));
    CHECK(sc == gui::screens::utility::findSetting("display.scrollNames"));
    CHECK(sc->id == SettingId::ScrollNames);
    CHECK(sc->key == "display.scrollNames");
    CHECK(sc->column.label == "SCROLL NAMES");
    CHECK(sc->column.kind == gui::ColumnSpec::Kind::Bool);
    CHECK(sc->column.minValue == 0.0f);
    CHECK(sc->column.maxValue == 1.0f);
    CHECK(sc->defaultValue == 1.0f);
    CHECK(sc->column.clamp(-1.0f) == 0.0f);
    CHECK(sc->column.clamp(2.0f) == 1.0f);
    CHECK(formatCol(sc->column, 0.0f) == "OFF");
    CHECK(formatCol(sc->column, 1.0f) == "ON");
}

TEST_CASE("b7b display prefs: SettingsValues defaults, accessors, mutators and type/boundary fuzzing",
          "[app][b7b][prefs][fuzz]")
{
    using params::SettingId;

    app::SettingsValues values;
    CHECK(values.waveformStyle() == 0);
    CHECK(values.get(SettingId::WaveformStyle, 0) == 0.0f);
    CHECK(values.get("display.waveformStyle", 0) == 0.0f);
    CHECK(values.scrollNames());
    CHECK(values.get(SettingId::ScrollNames, 0) == 1.0f);
    CHECK(values.get("display.scrollNames", 0) == 1.0f);
    CHECK(values.spec(SettingId::WaveformStyle) == values.spec("display.waveformStyle"));
    CHECK(values.spec(SettingId::ScrollNames) == values.spec("display.scrollNames"));

    const std::uint64_t revStart = values.revision();
    values.setWaveformStyle(0);
    values.setScrollNames(true);
    CHECK(values.revision() == revStart);

    values.setWaveformStyle(1);
    CHECK(values.waveformStyle() == 1);
    CHECK(values.get(SettingId::WaveformStyle, 0) == 1.0f);
    CHECK(values.revision() == revStart + 1u);
    values.setWaveformStyle(1);
    CHECK(values.revision() == revStart + 1u);

    values.setWaveformStyle(2);
    CHECK(values.waveformStyle() == 1);
    values.setWaveformStyle(999);
    CHECK(values.waveformStyle() == 1);
    values.setWaveformStyle(std::numeric_limits<int>::max());
    CHECK(values.waveformStyle() == 1);
    CHECK(values.revision() == revStart + 1u);

    values.setWaveformStyle(-1);
    CHECK(values.waveformStyle() == 0);
    values.setWaveformStyle(-100);
    CHECK(values.waveformStyle() == 0);
    values.setWaveformStyle(std::numeric_limits<int>::min());
    CHECK(values.waveformStyle() == 0);
    CHECK(values.revision() == revStart + 2u);

    const float nanVal = std::numeric_limits<float>::quiet_NaN();
    const float infVal = std::numeric_limits<float>::infinity();
    const float negInfVal = -std::numeric_limits<float>::infinity();

    SECTION("raw float boundary and non-finite fuzzing on WaveformStyle")
    {
        values.set("display.waveformStyle", 0, -1.0f);
        CHECK(values.waveformStyle() == 0);
        CHECK(values.get(SettingId::WaveformStyle, 0) == 0.0f);
        values.set("display.waveformStyle", 0, 0.4f);
        CHECK(values.waveformStyle() == 0);
        CHECK(values.get(SettingId::WaveformStyle, 0) == Catch::Approx(0.4f));
        values.set("display.waveformStyle", 0, 0.499f);
        CHECK(values.waveformStyle() == 0);
        values.set("display.waveformStyle", 0, 0.5f);
        CHECK(values.waveformStyle() == 1);
        values.set("display.waveformStyle", 0, 2.0f);
        CHECK(values.waveformStyle() == 1);
        CHECK(values.get(SettingId::WaveformStyle, 0) == 1.0f);

        const std::uint64_t revAtOne = values.revision();
        for (const float bad : {nanVal, infVal, negInfVal})
        {
            values.set("display.waveformStyle", 0, bad);
            values.set(SettingId::WaveformStyle, 0, bad);
            CHECK(values.waveformStyle() == 1);
            CHECK(values.get(SettingId::WaveformStyle, 0) == 1.0f);
            CHECK(values.revision() == revAtOne);
        }

        values.set("display.waveformStyle", 0, 0.0f);
        const std::uint64_t revAtZero = values.revision();
        for (const float bad : {nanVal, infVal, negInfVal})
        {
            values.set("display.waveformStyle", 0, bad);
            values.set(SettingId::WaveformStyle, 0, bad);
            CHECK(values.waveformStyle() == 0);
            CHECK(values.get(SettingId::WaveformStyle, 0) == 0.0f);
            CHECK(values.revision() == revAtZero);
        }
    }

    SECTION("ScrollNames toggles and raw float boundary/non-finite fuzzing")
    {
        const std::uint64_t rev0 = values.revision();
        values.setScrollNames(false);
        CHECK_FALSE(values.scrollNames());
        CHECK(values.get(SettingId::ScrollNames, 0) == 0.0f);
        CHECK(values.revision() == rev0 + 1u);
        values.setScrollNames(false);
        CHECK(values.revision() == rev0 + 1u);

        const std::uint64_t revAtOff = values.revision();
        for (const float bad : {nanVal, infVal, negInfVal})
        {
            values.set("display.scrollNames", 0, bad);
            values.set(SettingId::ScrollNames, 0, bad);
            CHECK_FALSE(values.scrollNames());
            CHECK(values.get(SettingId::ScrollNames, 0) == 0.0f);
            CHECK(values.revision() == revAtOff);
        }

        values.set("display.scrollNames", 0, -1.0f);
        CHECK_FALSE(values.scrollNames());
        CHECK(values.get(SettingId::ScrollNames, 0) == 0.0f);
        values.set("display.scrollNames", 0, 0.4f);
        CHECK_FALSE(values.scrollNames());
        values.set("display.scrollNames", 0, 0.499f);
        CHECK_FALSE(values.scrollNames());
        values.set("display.scrollNames", 0, 0.5f);
        CHECK(values.scrollNames());
        values.set("display.scrollNames", 0, 1.0f);
        CHECK(values.scrollNames());
        values.set("display.scrollNames", 0, 2.0f);
        CHECK(values.scrollNames());
        CHECK(values.get(SettingId::ScrollNames, 0) == 1.0f);

        const std::uint64_t revAtOn = values.revision();
        for (const float bad : {nanVal, infVal, negInfVal})
        {
            values.set("display.scrollNames", 0, bad);
            values.set(SettingId::ScrollNames, 0, bad);
            CHECK(values.scrollNames());
            CHECK(values.get(SettingId::ScrollNames, 0) == 1.0f);
            CHECK(values.revision() == revAtOn);
        }

        values.setScrollNames(false);
        CHECK_FALSE(values.scrollNames());
        values.setScrollNames(true);
        CHECK(values.scrollNames());
    }
}

TEST_CASE("b7b display prefs: MachinePrefsStore round-trip persistence, missing keys and corrupt disk fuzzing",
          "[app][b7b][prefs][store]")
{
    ScopedTempDir tmp("store");
    const fs::path prefsFile = tmp.file("prefs.txt");

    SECTION("missing file falls back to defaults without creating residuals")
    {
        app::SettingsValues missing(prefsFile);
        CHECK(missing.waveformStyle() == 0);
        CHECK(missing.scrollNames());
        CHECK_FALSE(missing.dirty());
        CHECK(missing.save());
        CHECK_FALSE(fs::exists(prefsFile));
        CHECK_FALSE(hasTmpResidual(tmp.dir()));
    }

    SECTION("save and reload both display preferences across both states")
    {
        {
            app::SettingsValues writer(prefsFile, /*deferWrites=*/true);
            writer.setWaveformStyle(1);
            writer.setScrollNames(false);
            CHECK(writer.dirty());
            REQUIRE(writer.save());
            CHECK_FALSE(writer.dirty());
            CHECK_FALSE(hasTmpResidual(tmp.dir()));
        }
        {
            app::SettingsValues reloaded(prefsFile);
            CHECK(reloaded.waveformStyle() == 1);
            CHECK_FALSE(reloaded.scrollNames());
            CHECK(reloaded.get(params::SettingId::WaveformStyle, 0) == 1.0f);
            CHECK(reloaded.get(params::SettingId::ScrollNames, 0) == 0.0f);

            reloaded.setWaveformStyle(0);
            reloaded.setScrollNames(true);
            REQUIRE(reloaded.save());
            CHECK_FALSE(hasTmpResidual(tmp.dir()));
        }
        {
            app::SettingsValues reloaded2(prefsFile);
            CHECK(reloaded2.waveformStyle() == 0);
            CHECK(reloaded2.scrollNames());
            CHECK(reloaded2.get(params::SettingId::WaveformStyle, 0) == 0.0f);
            CHECK(reloaded2.get(params::SettingId::ScrollNames, 0) == 1.0f);
        }
    }

    SECTION("out-of-range and boolean token values clamp cleanly on reload")
    {
        writeAllText(prefsFile, "display.waveformStyle 0 9\ndisplay.scrollNames 0 FALSE\n");
        {
            app::SettingsValues v(prefsFile);
            CHECK(v.waveformStyle() == 1);
            CHECK_FALSE(v.scrollNames());
        }
        writeAllText(prefsFile, "display.waveformStyle 0 -3\ndisplay.scrollNames 0 on\n");
        {
            app::SettingsValues v(prefsFile);
            CHECK(v.waveformStyle() == 0);
            CHECK(v.scrollNames());
        }
        writeAllText(prefsFile, "display.waveformStyle 0 0.4\ndisplay.scrollNames 0 2.5\n");
        {
            app::SettingsValues v(prefsFile);
            CHECK(v.waveformStyle() == 0);
            CHECK(v.scrollNames());
        }
        writeAllText(prefsFile, "display.waveformStyle 0 0.5\ndisplay.scrollNames 0 -1.5\n");
        {
            app::SettingsValues v(prefsFile);
            CHECK(v.waveformStyle() == 1);
            CHECK_FALSE(v.scrollNames());
        }
        writeAllText(prefsFile, "display.scrollNames 0 0.4\n");
        {
            app::SettingsValues v(prefsFile);
            CHECK_FALSE(v.scrollNames());
        }
        writeAllText(prefsFile, "display.scrollNames 0 oFf\n");
        {
            app::SettingsValues v(prefsFile);
            CHECK_FALSE(v.scrollNames());
        }
    }

    SECTION("corrupt lines and invalid scopes are ignored safely without modifying disk bytes")
    {
        const std::string corrupt = "display.waveformStyle 0 nan\n"
                                    "display.waveformStyle 0 inf\n"
                                    "display.waveformStyle 0 -inf\n"
                                    "display.waveformStyle 0 bogus\n"
                                    "display.waveformStyle 70000 1\n"
                                    "display.scrollNames 0 maybe\n"
                                    "display.scrollNames 0 nan\n"
                                    "display.scrollNames 0 inf\n"
                                    "display.scrollNames 0 -inf\n"
                                    "display.scrollNames\n"
                                    "display.unknown 0 1\n"
                                    "__proto__ 0 1\n";
        writeAllText(prefsFile, corrupt);

        app::SettingsValues loaded(prefsFile);
        CHECK(loaded.waveformStyle() == 0);
        CHECK(loaded.scrollNames());
        CHECK(loaded.size() == 0u);
        CHECK_FALSE(loaded.dirty());
        CHECK(loaded.save());
        CHECK(readAllText(prefsFile) == corrupt);
        CHECK_FALSE(hasTmpResidual(tmp.dir()));
    }
}

TEST_CASE("b7b UiSync: toFocusedModSnapshot and supplyFeeds contract and boundary handling", "[app][b7b][uisync][mod]")
{
    static_assert(viewmodel::kFocusedModView == "mod.focused");
    static_assert(std::is_trivially_copyable_v<viewmodel::FocusedModSnapshot>);
    static_assert(sizeof(viewmodel::FocusedModSnapshot) <= 128);
    static_assert(static_cast<std::size_t>(engine::mod::ModTickSlot::Count) ==
                  static_cast<std::size_t>(viewmodel::ModTickSlot::Count));
    static_assert(static_cast<std::size_t>(engine::mod::RackModTickSlot::Count) ==
                  static_cast<std::size_t>(viewmodel::RackModTickSlot::Count));

    SECTION("empty/idle FocusedModFeed converts to default invalid snapshot")
    {
        const engine::mod::FocusedModFeed empty{};
        const viewmodel::FocusedModSnapshot snap = app::toFocusedModSnapshot(empty);
        checkSnapshotFieldsEqual(snap, empty);
        CHECK(snap.valid == 0u);
        CHECK(snap.fxSlot == 0xFFFFu);
        CHECK(snap.trackMask == 0u);
        CHECK(snap.rackMask == 0u);
        CHECK(snap.fxMask == 0u);
        CHECK_FALSE(snap.trackActive(viewmodel::ModTickSlot::Level));
        CHECK_FALSE(snap.rackActive(viewmodel::RackModTickSlot::Volume));
        CHECK_FALSE(snap.fxKnobActive(0));
    }

    SECTION("populated FocusedModFeed copies every field and accessor bounds behave strictly")
    {
        engine::mod::FocusedModFeed src{};
        src.rack = 7u;
        src.track = 13u;
        src.valid = 1u;
        src.fxMask = 0x2Bu;
        src.trackMask = (std::uint32_t{1} << static_cast<unsigned>(engine::mod::ModTickSlot::Level)) |
                        (std::uint32_t{1} << static_cast<unsigned>(engine::mod::ModTickSlot::FilterCutoff)) |
                        (std::uint32_t{1} << static_cast<unsigned>(engine::mod::ModTickSlot::StepMute)) |
                        (std::uint32_t{1} << static_cast<unsigned>(engine::mod::ModTickSlot::AmpVelocity));
        src.rackMask = (1u << static_cast<unsigned>(engine::mod::RackModTickSlot::Volume)) |
                       (1u << static_cast<unsigned>(engine::mod::RackModTickSlot::SendB));
        src.pad_ = 0x5Au;
        src.fxSlot = 42u;
        for (std::size_t i = 0; i < src.trackVal01.size(); ++i)
            src.trackVal01[i] = 0.05f * static_cast<float>(i + 1u);
        for (std::size_t i = 0; i < src.rackVal01.size(); ++i)
            src.rackVal01[i] = 0.2f * static_cast<float>(i + 1u);
        for (std::size_t i = 0; i < src.fxVal01.size(); ++i)
            src.fxVal01[i] = 0.15f * static_cast<float>(i + 1u);

        const viewmodel::FocusedModSnapshot dst = app::toFocusedModSnapshot(src);
        checkSnapshotFieldsEqual(dst, src);

        CHECK(dst.trackActive(viewmodel::ModTickSlot::Level));
        CHECK_FALSE(dst.trackActive(viewmodel::ModTickSlot::Pan));
        CHECK(dst.trackActive(viewmodel::ModTickSlot::AmpVelocity));
        CHECK_FALSE(dst.trackActive(viewmodel::ModTickSlot::Count));
        CHECK(dst.trackValue(viewmodel::ModTickSlot::Level) == Catch::Approx(0.05f));
        CHECK(dst.trackValue(viewmodel::ModTickSlot::AmpVelocity) == Catch::Approx(0.90f));
        CHECK(dst.trackValue(viewmodel::ModTickSlot::Count) == 0.0f);

        CHECK(dst.rackActive(viewmodel::RackModTickSlot::Volume));
        CHECK_FALSE(dst.rackActive(viewmodel::RackModTickSlot::Pan));
        CHECK(dst.rackActive(viewmodel::RackModTickSlot::SendB));
        CHECK_FALSE(dst.rackActive(viewmodel::RackModTickSlot::Count));
        CHECK(dst.rackValue(viewmodel::RackModTickSlot::SendB) == Catch::Approx(0.80f));
        CHECK(dst.rackValue(viewmodel::RackModTickSlot::Count) == 0.0f);

        CHECK(dst.fxKnobActive(0));
        CHECK(dst.fxKnobActive(1));
        CHECK_FALSE(dst.fxKnobActive(2));
        CHECK(dst.fxKnobActive(3));
        CHECK_FALSE(dst.fxKnobActive(4));
        CHECK(dst.fxKnobActive(5));
        CHECK_FALSE(dst.fxKnobActive(-1));
        CHECK_FALSE(dst.fxKnobActive(6));
        CHECK(dst.fxKnobValue(5) == Catch::Approx(0.90f));
        CHECK(dst.fxKnobValue(-1) == 0.0f);
        CHECK(dst.fxKnobValue(6) == 0.0f);

        // valid == 0 gates active accessors even when mask bits are set, while values remain readable.
        viewmodel::FocusedModSnapshot gated = dst;
        gated.valid = 0u;
        CHECK_FALSE(gated.trackActive(viewmodel::ModTickSlot::Level));
        CHECK(gated.trackValue(viewmodel::ModTickSlot::Level) == Catch::Approx(0.05f));
        CHECK_FALSE(gated.rackActive(viewmodel::RackModTickSlot::Volume));
        CHECK(gated.rackValue(viewmodel::RackModTickSlot::Volume) == Catch::Approx(0.20f));
        CHECK_FALSE(gated.fxKnobActive(0));
        CHECK(gated.fxKnobValue(0) == Catch::Approx(0.15f));
    }

    SECTION("toFocusedModSnapshot preserves extreme POD bit patterns verbatim")
    {
        engine::mod::FocusedModFeed src{};
        src.rack = 15u;
        src.track = 15u;
        src.valid = 1u;
        src.fxMask = 0x3Fu;
        src.trackMask = 0x3FFFFu;
        src.rackMask = 0x0Fu;
        src.fxSlot = 102u;
        src.trackVal01[0] = std::numeric_limits<float>::max();
        src.trackVal01[1] = std::numeric_limits<float>::lowest();
        src.trackVal01[2] = std::numeric_limits<float>::denorm_min();
        src.trackVal01[3] = -0.0f;
        src.trackVal01[4] = std::numeric_limits<float>::quiet_NaN();
        src.trackVal01[5] = std::numeric_limits<float>::infinity();
        src.trackVal01[17] = 1.5f;
        src.rackVal01[0] = std::numeric_limits<float>::quiet_NaN();
        src.rackVal01[1] = -std::numeric_limits<float>::infinity();
        src.rackVal01[2] = -0.25f;
        src.rackVal01[3] = 1.0f;
        src.fxVal01[0] = 0.0f;
        src.fxVal01[1] = std::numeric_limits<float>::denorm_min();
        src.fxVal01[2] = std::numeric_limits<float>::quiet_NaN();
        src.fxVal01[5] = 1.25f;

        const viewmodel::FocusedModSnapshot dst = app::toFocusedModSnapshot(src);
        checkSnapshotFieldsEqual(dst, src);
    }

    SECTION("supplyFeeds handles null output pointer, populates meters/playhead/mod, and clears back to idle")
    {
        gui::EngineFeeds feeds;
        engine::UiFeed feed{};
        feed.peak[0][0] = 0.5f;
        feed.peak[0][1] = 0.25f;
        feed.peak[base::kTracks][0] = 0.4f;
        feed.peak[base::kTracks + 1][1] = 0.3f;
        feed.peak[base::kTracks + 2][0] = 0.8f;
        feed.headphonePeak[1] = 0.6f;
        feed.rackPeak[2][0] = 0.5f;
        feed.rackGrDb[0] = -3.5f;
        feed.rackGrDb[1] = std::numeric_limits<float>::quiet_NaN();
        feed.rackGrDb[2] = std::numeric_limits<float>::infinity();
        feed.rackGrDb[3] = -std::numeric_limits<float>::infinity();
        feed.position[0] = 0.75f;
        feed.focusedMod.rack = 2u;
        feed.focusedMod.track = 5u;
        feed.focusedMod.valid = 1u;
        feed.focusedMod.fxSlot = 12u;
        feed.focusedMod.trackMask = 1u;
        feed.focusedMod.trackVal01[0] = 0.6f;
        feed.focusedMod.rackMask = 2u;
        feed.focusedMod.rackVal01[1] = 0.4f;
        feed.focusedMod.fxMask = 4u;
        feed.focusedMod.fxVal01[2] = 0.8f;

        viewmodel::FocusedModSnapshot untouched{};
        untouched.valid = 1u;
        untouched.fxSlot = 17u;

        // Default nullptr overload does not touch caller snapshot and still supplies meters/playhead.
        app::supplyFeeds(feeds, feed);
        CHECK(untouched.valid == 1u);
        CHECK(untouched.fxSlot == 17u);
        feeds.poll(100.0, nullptr);
        CHECK(feeds.live());
        CHECK(feeds.track(1).db[0] == Catch::Approx(gui::toDb(0.5f)));
        CHECK(feeds.track(1).db[1] == Catch::Approx(gui::toDb(0.25f)));
        CHECK(feeds.send().db[0] == Catch::Approx(gui::toDb(0.4f)));
        CHECK(feeds.sendB().db[1] == Catch::Approx(gui::toDb(0.3f)));
        CHECK(feeds.master().db[0] == Catch::Approx(gui::toDb(0.8f)));
        CHECK(feeds.headphone().db[1] == Catch::Approx(gui::toDb(0.6f)));
        CHECK(feeds.rack(3).db[0] == Catch::Approx(gui::toDb(0.5f)));
        CHECK(feeds.rackGrDb(1) == Catch::Approx(-3.5f));
        CHECK(feeds.rackGrDb(2) == 0.0f);
        CHECK(feeds.rackGrDb(3) == 0.0f);
        CHECK(feeds.rackGrDb(4) == 0.0f);
        CHECK(feeds.position(1) == Catch::Approx(0.75f));

        viewmodel::FocusedModSnapshot out{};
        app::supplyFeeds(feeds, feed, &out);
        checkSnapshotFieldsEqual(out, feed.focusedMod);

        const engine::UiFeed idle{};
        app::supplyFeeds(feeds, idle, &out);
        checkSnapshotFieldsEqual(out, idle.focusedMod);
        CHECK(out.valid == 0u);
        CHECK(out.fxSlot == 0xFFFFu);
    }
}

TEST_CASE("b7b GuiHost: syncs display prefs from SettingsValues and zeroes focused mod view without engine",
          "[app][b7b][guihost][prefs]")
{
    ScopedTempDir tmp("guihost_prefs");
    const std::string atlasDir = std::string(APP_SOURCE_DIR) + "/resources/atlas";
    platform::shared::MemorySurface surface({1280, 768});
    double now = 1000.0;

    SECTION("external SettingsValues updates propagate to UiState on frame")
    {
        edit::CommandBus bus;
        app::SettingsValues settings(tmp.file("external.txt"));
        app::AppContext ctx;
        ctx.settings = &settings;
        app::GuiHost gui(bus, nullptr, atlasDir, {}, ctx);

        const auto* snap = focusedModView(gui);
        REQUIRE(snap != nullptr);
        REQUIRE(gui.frame(surface, now += 16.0));
        CHECK(gui.shell().state().waveformStyle == 0);
        CHECK(gui.shell().state().scrollNames);
        CHECK(snap->valid == 0u);
        CHECK(snap->rack == 0u);
        CHECK(snap->track == 0u);
        CHECK(snap->fxSlot == 0xFFFFu);
        CHECK(snap->trackMask == 0u);
        CHECK(snap->rackMask == 0u);
        CHECK(snap->fxMask == 0u);

        settings.setWaveformStyle(1);
        settings.setScrollNames(false);
        gui.frame(surface, now += 16.0);
        CHECK(gui.shell().state().waveformStyle == 1);
        CHECK_FALSE(gui.shell().state().scrollNames);

        settings.setWaveformStyle(0);
        settings.setScrollNames(true);
        gui.frame(surface, now += 16.0);
        CHECK(gui.shell().state().waveformStyle == 0);
        CHECK(gui.shell().state().scrollNames);

        // ParamSource string boundary also feeds GuiHost::frame.
        gui.shell().values().set("display.waveformStyle", 0, 1.0f);
        gui.shell().values().set("display.scrollNames", 0, 0.0f);
        gui.frame(surface, now += 16.0);
        CHECK(gui.shell().state().waveformStyle == 1);
        CHECK_FALSE(gui.shell().state().scrollNames);
    }

    SECTION("GuiHost internal settings file loads saved display prefs")
    {
        const fs::path settingsFile = tmp.file("internal.txt");
        writeAllText(settingsFile, "display.waveformStyle 0 1\ndisplay.scrollNames 0 0\n");
        edit::CommandBus bus;
        app::GuiHost gui(bus, nullptr, atlasDir, settingsFile);
        REQUIRE(gui.frame(surface, now += 16.0));
        CHECK(gui.shell().state().waveformStyle == 1);
        CHECK_FALSE(gui.shell().state().scrollNames);
    }
}

TEST_CASE("b7b GuiHost: forwards focused track changes and redraws on every FocusedModSnapshot field change while "
          "stopped",
          "[app][b7b][guihost][mod]")
{
    using engine::mod::ModKind;
    using engine::mod::ModSource;
    using params::ParamId;

    const std::string atlasDir = std::string(APP_SOURCE_DIR) + "/resources/atlas";
    platform::shared::MemorySurface surface({1280, 768});

    app::EngineHost engine(2, 2, 44100.0);
    edit::CommandBus bus;
    bus.setApplyHook([&engine](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
    auto proj = model::newProject();
    {
        auto& sc = proj->scenes[0];
        sc.bus.volume = 0;
        auto& tr0 = sc.tracks[0];
        tr0.type = model::TrackType::Thru;
        tr0.inputSource = model::input::kCodeLine;
        tr0.volume = 0;
        tr0.chainSlot(0).type = model::EffectType::StudioEq;
    }
    bus.replaceProject(std::move(proj));
    engine.sync().installProject(bus.project());

    app::SettingsValues settings;
    settings.setScrollNames(false); // keep idle frames free of marquee ticks
    app::AppContext ctx;
    ctx.settings = &settings;
    app::GuiHost gui(bus, &engine, atlasDir, {}, ctx);
    const auto* snap = focusedModView(gui);
    REQUIRE(snap != nullptr);
    double now = 1000.0;

    auto expectRedrawThenIdle = [&](const char* label)
    {
        CAPTURE(label);
        REQUIRE_FALSE(engine.feed().playing);
        REQUIRE_FALSE(gui.shell().dirty(now + 1.0));
        const std::string prevCpu(gui.shell().state().cpu.view());
        const bool prevCpuHigh = gui.shell().state().cpuHigh;
        const std::uint64_t before = gui.framesDrawn();

        const bool redrawn = gui.frame(surface, now += 1.0);
        CHECK(std::string(gui.shell().state().cpu.view()) == prevCpu);
        CHECK(gui.shell().state().cpuHigh == prevCpuHigh);
        REQUIRE(redrawn);
        CHECK_FALSE(gui.idle());
        CHECK(gui.framesDrawn() == before + 1u);

        // Identical snapshot on next frame must NOT spuriously redraw.
        CHECK_FALSE(gui.frame(surface, now += 1.0));
        CHECK(gui.idle());
        CHECK(gui.framesDrawn() == before + 1u);
    };

    // 1. Initial idle snapshot before any audio block, then (a) valid: 0 -> 1.
    settleIdle(gui, surface, now);
    CHECK(engine.engine().focusedTrack() == 0);
    CHECK(snap->valid == 0u);
    CHECK(snap->fxSlot == 0xFFFFu);
    REQUIRE_FALSE(engine.feed().playing);

    // (a) valid: 0 -> 1
    processSilentBlocks(engine, 2);
    expectRedrawThenIdle("valid");
    CHECK(snap->valid == 1u);
    CHECK(snap->rack == 0u);
    CHECK(snap->track == 0u);
    CHECK(snap->fxSlot == 0xFFFFu);

    // Drain any remaining installProject() messages so single-block SelectedTrack messages apply immediately.
    for (int i = 0; i < 16 && engine.bridge().queuedApprox() > 0; ++i)
    {
        engine.collect();
        processSilentBlocks(engine, 1);
    }
    settleIdle(gui, surface, now);

    // 2. W6-P1-1: Focused-track forwarding via ControlId::SelectedTrack, wrap masking, and unchanged-skip behavior.
    gui.shell().state().selectedTrack = 5;
    gui.frame(surface, now += 1.0);
    processSilentBlocks(engine, 1);
    CHECK(engine.engine().focusedTrack() == 4);

    gui.shell().state().selectedTrack = 17; // (17 - 1) & 15 == 0
    gui.frame(surface, now += 1.0);
    processSilentBlocks(engine, 1);
    CHECK(engine.engine().focusedTrack() == 0);

    gui.shell().state().selectedTrack = 0; // (0 - 1) & 15 == 15
    gui.frame(surface, now += 1.0);
    processSilentBlocks(engine, 1);
    CHECK(engine.engine().focusedTrack() == 15);

    // Unchanged selectedTrack (track0 == lastPostedFocusedTrack_ == 15) must not overwrite focusedTrack again.
    engine.engine().setFocusedTrack(7);
    gui.frame(surface, now += 1.0);
    processSilentBlocks(engine, 1);
    CHECK(engine.engine().focusedTrack() == 7);

    // Restore track 1 (0-based 0) and settle before testing remaining focusedModEqual clauses in isolation.
    gui.shell().state().selectedTrack = 1;
    gui.frame(surface, now += 1.0);
    processSilentBlocks(engine, 1);
    settleIdle(gui, surface, now);
    CHECK(engine.engine().focusedTrack() == 0);
    CHECK(snap->track == 0u);
    REQUIRE_FALSE(engine.feed().playing);

    // (b) rack: 0 -> 2
    engine.engine().setFocusedRack(2);
    processSilentBlocks(engine, 1);
    expectRedrawThenIdle("rack");
    CHECK(snap->rack == 2u);
    CHECK(snap->track == 0u);

    engine.engine().setFocusedRack(0);
    processSilentBlocks(engine, 1);
    settleIdle(gui, surface, now);
    CHECK(snap->rack == 0u);

    // (c) track: 0 -> 3 (settle after GuiHost posts ControlId::SelectedTrack, then audio block drains + publishes feed)
    gui.shell().state().selectedTrack = 4;
    settleIdle(gui, surface, now);
    CHECK(snap->track == 0u);
    processSilentBlocks(engine, 1);
    CHECK(engine.engine().focusedTrack() == 3);
    expectRedrawThenIdle("track");
    CHECK(snap->track == 3u);

    gui.shell().state().selectedTrack = 1;
    gui.frame(surface, now += 1.0);
    processSilentBlocks(engine, 1);
    settleIdle(gui, surface, now);
    engine.collect();
    processSilentBlocks(engine, 8);
    engine.collect();
    processSilentBlocks(engine, 2);
    settleIdle(gui, surface, now);
    CHECK(snap->track == 0u);
    CHECK(snap->rack == 0u);
    CHECK(snap->fxSlot == 0xFFFFu);

    // (d) fxSlot: 0xFFFF -> 0 (fxMask stays 0)
    engine.engine().fx().setMeteredSlot(0);
    processSilentBlocks(engine, 1);
    expectRedrawThenIdle("fxSlot");
    CHECK(snap->fxSlot == 0u);
    CHECK(snap->fxMask == 0u);

    // (e) trackMask: 0 -> AmpAttack bit while all trackVal01 remain 0.0f
    REQUIRE(engine.engine().matrix().set(0, ParamId::EnvAttack, ModSource::PitchBend, ModKind::Override, 0.0f));
    processSilentBlocks(engine, 1);
    expectRedrawThenIdle("trackMask");
    const std::uint32_t expectedTrackMask = std::uint32_t{1}
                                            << static_cast<unsigned>(viewmodel::ModTickSlot::AmpAttack);
    CHECK(snap->trackMask == expectedTrackMask);
    for (float v : snap->trackVal01)
        CHECK(v == 0.0f);

    // (f) trackVal01: unchanged trackMask, AmpAttack moves 0.0f -> 0.65f
    REQUIRE(engine.engine().matrix().set(0, ParamId::EnvAttack, ModSource::PitchBend, ModKind::Override, 0.65f));
    processSilentBlocks(engine, 1);
    expectRedrawThenIdle("trackVal01");
    CHECK(snap->trackMask == expectedTrackMask);
    CHECK(snap->trackVal01[static_cast<std::size_t>(viewmodel::ModTickSlot::AmpAttack)] == Catch::Approx(0.65f));

    // (g) rackMask: 0 -> Volume bit while all rackVal01 remain 0.0f
    REQUIRE(engine.engine().matrix().set(0, ParamId::RackVolume, ModSource::PitchBend, ModKind::Override, 0.0f));
    processSilentBlocks(engine, 1);
    expectRedrawThenIdle("rackMask");
    const auto expectedRackMask =
        static_cast<std::uint8_t>(1u << static_cast<unsigned>(viewmodel::RackModTickSlot::Volume));
    CHECK(snap->rackMask == expectedRackMask);
    for (float v : snap->rackVal01)
        CHECK(v == 0.0f);

    // (h) rackVal01: unchanged rackMask, Volume rises above 0.7f
    REQUIRE(engine.engine().matrix().set(0, ParamId::RackVolume, ModSource::PitchBend, ModKind::Override, 0.75f));
    processSilentBlocks(engine, 1);
    expectRedrawThenIdle("rackVal01");
    CHECK(snap->rackMask == expectedRackMask);
    CHECK(snap->rackVal01[static_cast<std::size_t>(viewmodel::RackModTickSlot::Volume)] > 0.7f);

    // (i) fxMask: 0 -> knob 0 bit while all fxVal01 remain 0.0f
    REQUIRE(engine.engine().matrix().set(0, ParamId::Fx1P1, ModSource::PitchBend, ModKind::Override, 0.0f));
    processSilentBlocks(engine, 2);
    REQUIRE_FALSE(engine.engine().matrix().stale(0, ParamId::Fx1P1));
    expectRedrawThenIdle("fxMask");
    CHECK(snap->fxMask == 1u);
    for (float v : snap->fxVal01)
        CHECK(v == 0.0f);

    // (j) fxVal01: unchanged fxMask, knob 0 moves 0.0f -> 0.8f
    REQUIRE(engine.engine().matrix().set(0, ParamId::Fx1P1, ModSource::PitchBend, ModKind::Override, 0.8f));
    processSilentBlocks(engine, 2);
    expectRedrawThenIdle("fxVal01");
    CHECK(snap->fxMask == 1u);
    CHECK(snap->fxVal01[0] == Catch::Approx(0.8f));
}
