// The native model codec: round trips of random projects, sparse defaults, unknown fields kept, damaged values
// reported with their paths.
#include "services/store/ModelCodec.h"

#include <catch_amalgamated.hpp>

#include <random>

using namespace services::store;
namespace cbor = services::store::cbor;

namespace
{
// Sets random values in a share of the fields of the whole tree (reflection-driven, so every field is covered).
struct Randomizer
{
    std::mt19937 rng;
    double density;

    bool pick() { return std::uniform_real_distribution<double>(0, 1)(rng) < density; }
    int number(int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); }

    template <typename T>
    void fill(T& v)
    {
        if constexpr (std::is_same_v<T, bool>)
            v = number(0, 1) == 1;
        else if constexpr (std::is_enum_v<T>)
            v = static_cast<T>(number(0, 3));
        else if constexpr (std::is_integral_v<T>)
            v = static_cast<T>(number(std::is_signed_v<T> ? -100 : 0, 120));
        else if constexpr (std::is_floating_point_v<T>)
            v = static_cast<T>(number(-1000, 1000)) / static_cast<T>(number(1, 64));
        else if constexpr (std::is_same_v<T, std::string>)
            v = "s" + std::to_string(number(0, 99999));
        else if constexpr (codec::IsOptional<T>::value)
        {
            if (number(0, 2) == 0)
                v.reset();
            else
                fill(v.emplace());
        }
        else if constexpr (codec::IsStdArray<T>::value)
        {
            for (auto& e : v)
                if (pick())
                    fill(e);
        }
        else if constexpr (codec::IsVector<T>::value)
        {
            v.resize(static_cast<std::size_t>(number(0, 3)));
            for (auto& e : v)
                fill(e);
        }
        else
            model::forEachField<T>([&](const auto& f) { if (pick()) fill(v.*(f.member)); });
    }
};

std::unique_ptr<model::Project> randomProject(unsigned seed, double density)
{
    auto p = model::newProject();
    Randomizer r {std::mt19937(seed), density};
    r.fill(*p);
    for (auto& s : p->scenes)
        for (auto& pattern : s.patterns)
            for (auto& track : pattern.cells)
                for (auto& cell : track)
                    if (r.number(0, 40) == 0)
                        cell = {model::Trig::Full, static_cast<std::uint8_t>(r.number(1, 127)), 0, 0};
    return p;
}

std::unique_ptr<model::Project> roundTrip(const model::Project& p, DecodeReport& report)
{
    const auto bytes = cbor::encode(toCbor(p));
    auto decoded = cbor::decode(bytes);
    REQUIRE(decoded.ok());
    auto out = std::make_unique<model::Project>();
    fromCbor(decoded.value(), *out, report);
    return out;
}
} // namespace

TEST_CASE("model codec: a new project is almost empty on disk", "[services][codec]")
{
    // Every value at its member's default: an empty map.
    const auto empty = std::make_unique<model::Project>();
    CHECK(cbor::encode(toCbor(*empty)).size() == 1);
    // A new project differs only by the palette colours of its 16 scenes and 256 tracks.
    const auto p = model::newProject();
    const auto bytes = cbor::encode(toCbor(*p));
    CHECK(bytes.size() < 1200);
    auto back = std::make_unique<model::Project>();
    DecodeReport report;
    fromCbor(cbor::decode(bytes).value(), *back, report, "project");
    CHECK(report.warnings.empty());
    CHECK(*back == *p);
}

TEST_CASE("model codec: random projects round-trip exactly and deterministically", "[services][codec]")
{
    for (unsigned seed = 1; seed <= 6; ++seed)
    {
        INFO("seed " << seed);
        const auto p = randomProject(seed, seed <= 3 ? 0.05 : 0.4);
        DecodeReport report;
        const auto back = roundTrip(*p, report);
        CHECK(report.warnings.empty());
        CHECK(report.unknownFields == 0);
        CHECK(*back == *p);
        CHECK(cbor::encode(toCbor(*back)) == cbor::encode(toCbor(*p)));
    }
}

TEST_CASE("model codec: a PLUGIN FX slot's plug-in round-trips (EffectSlot tag 9)", "[services][codec][plugin]")
{
    auto p = model::newProject();
    auto& fx = p->scenes[3].tracks[7].insertFx[1];
    fx.type = model::EffectType::Plugin;
    fx.params[5] = 0.4;
    fx.bypass = true;
    fx.plugin = {"org.example.gain", "Gain", "/media/usb/Plugins/gain.clap", "sha256:0123", {}, {}};
    p->scenes[0].masterFx.type = model::EffectType::Chorus; // a PLUGIN kept while the slot holds another type
    p->scenes[0].masterFx.plugin.id = "org.example.verb";
    DecodeReport report;
    const auto back = roundTrip(*p, report);
    CHECK(report.warnings.empty());
    CHECK(back->scenes[3].tracks[7].insertFx[1] == fx);
    CHECK(back->scenes[3].tracks[7].insertFx[1].type == model::EffectType::Plugin);
    CHECK(back->scenes[3].tracks[7].insertFx[1].plugin.path == "/media/usb/Plugins/gain.clap");
    CHECK(back->scenes[0].masterFx.plugin.id == "org.example.verb");
    CHECK(*back == *p);
    const auto slot = toCbor(fx);
    REQUIRE(slot.find(9) != nullptr);
    CHECK(slot.find(9)->find(4)->asText() == "sha256:0123");
}

TEST_CASE("model codec: a PLUGIN FX slot's preset reference round-trips (PluginFx tag 5), left out when empty",
          "[services][codec][plugin]")
{
    auto p = model::newProject();
    auto& fx = p->scenes[2].sendFx;
    fx.type = model::EffectType::Plugin;
    fx.plugin.id = "org.example.verb";
    fx.plugin.state = "sha256:89ab";
    fx.plugin.preset = "file:/usr/share/verb/Hall.vstpreset#hall";
    CHECK(toCbor(fx).find(9)->find(5)->asText() == "file:/usr/share/verb/Hall.vstpreset#hall");
    DecodeReport report;
    const auto back = roundTrip(*p, report);
    CHECK(report.warnings.empty());
    CHECK(back->scenes[2].sendFx.plugin.preset == fx.plugin.preset);
    CHECK(*back == *p);
    fx.plugin.preset.clear(); // a user preset, INIT or none: not on disk
    REQUIRE(toCbor(fx).find(9) != nullptr);
    CHECK(toCbor(fx).find(9)->find(5) == nullptr);
    CHECK(toCbor(fx).find(9)->find(4) != nullptr);
}

TEST_CASE("model codec: a value equal to its own default is left out, not the type's default", "[services][codec]")
{
    model::MidiTrack m;
    CHECK(cbor::encode(toCbor(m)).size() == 1);
    m.cc1[0].cc = 0; // the default is CC 7: 0 must be written
    const auto v = toCbor(m);
    REQUIRE(v.find(9) != nullptr);
    CHECK(v.find(9)->find(0)->find(1)->asInt() == 0);
    DecodeReport report;
    model::MidiTrack back;
    fromCbor(v, back, report);
    CHECK(back == m);
}

TEST_CASE("model codec: fields of a newer build are kept and written back", "[services][codec]")
{
    auto v = toCbor(model::Track {});
    v.set(4, 90);                                       // volume
    v.set(200, cbor::Map {{1, "future"}, {2, 3.5}});    // an unknown member
    v.set(16, cbor::Map {{1, 1000}, {99, true}});       // playback with an unknown member
    DecodeReport report;
    model::Track t;
    fromCbor(v, t, report);
    CHECK(t.volume == 90);
    CHECK(t.playback.start == 1000);
    CHECK(report.unknownFields == 2);
    CHECK(t.unknown.fields.size() == 1);
    CHECK(t.playback.unknown.fields.size() == 1);
    CHECK(toCbor(t) == v); // written back as read
}

TEST_CASE("model codec: damaged values keep their defaults and are reported by path", "[services][codec]")
{
    cbor::Value scene(cbor::Map {});
    scene.set(1, 42);                                         // name: not text
    scene.set(4, cbor::Map {{2, cbor::Map {{4, "loud"}}},    // tracks[2].volume: not an integer
                            {99, cbor::Map {}}});             // track 99: no such track
    scene.set(5, cbor::Map {{0, cbor::Map {{2, cbor::Array {true, false}}}}}); // mutes: 2 of 16
    scene.set(2, 1LL << 40);                                  // colour: out of int range
    DecodeReport report;
    model::Scene s;
    fromCbor(scene, s, report, "scenes[3]");
    CHECK(s.name.empty());
    CHECK(s.tracks[2].volume == 100);
    CHECK(s.colour == -1);
    CHECK(s.patterns[0].trackMutes[0]);
    REQUIRE(report.warnings.size() == 5);
    CHECK(report.warnings[0] == "scenes[3].name: not text");
    bool sawVolume = false;
    for (const auto& w : report.warnings)
        sawVolume = sawVolume || w == "scenes[3].tracks[2].volume: not an integer";
    CHECK(sawVolume);
}

TEST_CASE("model codec: SliceSettings::colours and LockSlot::Slice round-trip cleanly", "[services][codec]")
{
    auto p = model::newProject();
    p->scenes[1].tracks[4].slices.gridCount = 8;
    p->scenes[1].tracks[4].slices.colours = {-1, 12, -1, 7};
    p->scenes[1].patterns[2].cells[4][5].trig = model::Trig::Full;
    p->scenes[1].patterns[2].setLock(
        {.step = 5, .track = 4, .slot = model::LockSlot::Slice, .value = 3.0});

    DecodeReport report;
    const auto back = roundTrip(*p, report);
    CHECK(report.warnings.empty());
    CHECK(report.unknownFields == 0);
    CHECK(*back == *p);
    CHECK(back->scenes[1].tracks[4].slices.colours == std::vector<std::int64_t> {-1, 12, -1, 7});
    const auto* lock = back->scenes[1].patterns[2].lock(5, 4, model::LockSlot::Slice);
    REQUIRE(lock != nullptr);
    CHECK(lock->value == Catch::Approx(3.0));
}

TEST_CASE("model codec: a PLUGIN track's BYPASS is written as plugin field 4 and read back; older files read OFF",
          "[services][codec][plugin]")
{
    model::Track t;
    t.type = model::TrackType::Plugin;
    t.plugin.id = "org.example.synth";
    t.plugin.bypass = true;
    const auto v = toCbor(t);
    const auto* plugin = v.find(26); // Track::plugin
    REQUIRE(plugin != nullptr);
    REQUIRE(plugin->find(4) != nullptr);
    CHECK(plugin->find(4)->asBool());
    DecodeReport report;
    model::Track back;
    fromCbor(v, back, report);
    CHECK(report.warnings.empty());
    CHECK(back.plugin.bypass);
    CHECK(back == t);

    t.plugin.bypass = false; // the default: left out, so a file of a build before BYPASS reads the same
    const auto off = toCbor(t);
    CHECK(off.find(26)->find(4) == nullptr);
    model::Track older;
    fromCbor(off, older, report);
    CHECK_FALSE(older.plugin.bypass);
}

TEST_CASE("model codec: a PLUGIN track's preset reference is plugin field 5; none is left out",
          "[services][codec][plugin]")
{
    model::Track t;
    t.type = model::TrackType::Plugin;
    t.plugin.id = "org.example.synth";
    t.plugin.state = "sha256:abc";
    t.plugin.preset = "plugin:pad";
    const auto v = toCbor(t);
    const auto* plugin = v.find(26); // Track::plugin
    REQUIRE(plugin != nullptr);
    REQUIRE(plugin->find(5) != nullptr);
    CHECK(plugin->find(5)->asText() == "plugin:pad");
    DecodeReport report;
    model::Track back;
    fromCbor(v, back, report);
    CHECK(report.warnings.empty());
    CHECK(back == t);
    t.plugin.preset.clear();
    CHECK(toCbor(t).find(26)->find(5) == nullptr); // a file of a build before presets reads the same
}
