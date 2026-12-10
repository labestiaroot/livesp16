// The state of a plug-in without clap.state (plugin/clap/ParamsState.h): the params-v1 text of sp16plugins 7.2,
// written with up to 17 significant digits and read as 7.2 asks (malformed refused, fractional, out-of-range, unknown
// and read-only ids skipped, values clamped, a valid array with nothing to apply changing nothing; PR #16's own text
// reads too); applied by a main-thread flush before activation and as audio-thread edits while active; through the
// state store and the PLUGIN tracks' autosave and remount.
#include "PluginTestUtil.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "plugin/clap/ParamsState.h"
#include "plugin/clap/StateFiles.h"
#include "plugin/host/PluginTracks.h"

#include "fixtures/clap/Screen1Introspect.h"

#include <clap/ext/params.h>

#include <catch_amalgamated.hpp>

#include <bit>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <limits>
#include <string>
#include <vector>

using plugin::clap::DsoRegistry;
using plugin::clap::Instance;
using plugin::clap::ParamValue;
using plugin::clap::Role;

namespace
{
constexpr clap_id kGain = 42; // the effect fixture's instrument: no clap.state, Gain 0–100 stepped, 25

std::vector<std::byte> bytes(const std::string& s)
{
    const auto* b = reinterpret_cast<const std::byte*>(s.data());
    return {b, b + s.size()};
}
std::string text(const std::vector<std::byte>& b)
{
    return {reinterpret_cast<const char*>(b.data()), b.size()};
}

std::unique_ptr<Instance> make(DsoRegistry& reg, const std::string& path, const char* id)
{
    auto r = Instance::create(reg, path, id, Role::Instrument);
    REQUIRE(r);
    return std::move(r.value());
}

double pluginGain(const Instance& i)
{
    const auto* p = static_cast<const clap_plugin_params_t*>(i.extension(CLAP_EXT_PARAMS));
    double v = -1.0;
    REQUIRE(p->get_value(i.plugin(), kGain, &v));
    return v;
}

struct TempDir
{
    std::string path;
    TempDir()
    {
        path = (std::filesystem::temp_directory_path() /
                ("params-state-" + std::to_string(reinterpret_cast<std::uintptr_t>(this))))
                   .string();
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path);
    }
    ~TempDir() { std::filesystem::remove_all(path); }
};
} // namespace

TEST_CASE("params state: params-v1 text as JUCE wrote it, within 17 significant digits", "[plugin][state][params-v1]")
{
    using plugin::clap::encodeParamsState;
    const std::vector<ParamValue> v = {{42, 25.0},     {1, 0.5},  {2, 0.1},          {3, 0.0},
                                       {4, -0.75},     {5, 0.8},  {6, -3.0},         {7, 9.5367431640625e-07},
                                       {8, 2097152.0}, {9, -0.0}, {4294967294u, 1.0}};
    CHECK(encodeParamsState(v) ==
          "params-v1:[[42, 25.0], [1, 0.5], [2, 0.10000000000000001], [3, 0.0], [4, -0.75], [5, 0.80000000000000004], "
          "[6, -3.0], [7, 9.5367431640625e-7], [8, 2.097152e6], [9, -0.0], [4294967294, 1.0]]");
    // More of JUCE 9.0.6's (PR #16's) spelling, captured from juce::JSON::toString(values, true, 17), kept where it has
    // at most 17 significant digits and reads back as the same double (sp16plugins 7.2); %.17g where it does not.
    const std::vector<ParamValue> w = {{1, 123.456},  {2, 1e-6},     {3, 1e6},  {4, 3.14159265358979}, {5, -1e-300},
                                       {6, 999999.5}, {7, 0.000123}, {8, 1e20}, {9, 7.0e-5},           {10, 65535.0},
                                       {11, 1.2345678901234567e-5}};
    CHECK(encodeParamsState(w) ==
          "params-v1:[[1, 123.456], [2, 9.9999999999999995e-07], [3, 1.0e6], [4, 3.14159265358979], [5, -1e-300], "
          "[6, 999999.5], [7, 0.000123], [8, 1.0e20], [9, 0.00007], [10, 65535.0], [11, 1.2345678901234568e-05]]");
    CHECK(encodeParamsState({}) == "params-v1:[]"); // no writable parameter
    const std::vector<ParamValue> odd = {{1, std::numeric_limits<double>::quiet_NaN()},
                                         {2, 1.5},
                                         {3, std::numeric_limits<double>::infinity()}};
    CHECK(encodeParamsState(odd) == "params-v1:[[2, 1.5]]"); // non-finite values left out (PR #16 wrote null)

    // Every value reads back to the same double, and is written again as the same text.
    for (const auto* values : {&v, &w})
    {
        std::vector<ParamValue> back;
        REQUIRE(plugin::clap::decodeParamsState(encodeParamsState(*values), back));
        REQUIRE(back.size() == values->size());
        for (std::size_t k = 0; k < values->size(); ++k)
        {
            CHECK(back[k].id == (*values)[k].id);
            CHECK(std::memcmp(&back[k].value, &(*values)[k].value, sizeof(double)) == 0);
        }
        CHECK(encodeParamsState(back) == encodeParamsState(*values));
    }
}

TEST_CASE("params state: what is read, what is skipped, what is refused", "[plugin][state][params-v1]")
{
    using plugin::clap::decodeParamsState;
    std::vector<ParamValue> out;
    REQUIRE(decodeParamsState("params-v1:[ [7,1], [8 , -2.5e-3]\n,[9,1E2] ]  ", out));
    REQUIRE(out.size() == 3);
    CHECK((out[0].id == 7 && out[0].value == 1.0));
    CHECK((out[1].id == 8 && out[1].value == -2.5e-3));
    CHECK((out[2].id == 9 && out[2].value == 100.0));
    REQUIRE(decodeParamsState("params-v1:[]", out));
    CHECK(out.empty());
    // PR #16's (JUCE's) spelling reads the same.
    REQUIRE(decodeParamsState("params-v1:[[42, 25.0], [2, 9.99999999999999955e-7]]", out));
    REQUIRE(out.size() == 2);
    CHECK((out[0].id == 42 && out[1].value == 1e-6));

    // An id is named by its spelling: 1.0, 1e0, 10e-1 and -0 are ids; fractions and ids outside 0..4294967294 are
    // skipped, in array order.
    REQUIRE(decodeParamsState("params-v1:[[1.0,1],[1.5,2],[1e0,3],[10e-1,4],[15e-1,5],[2E+1,6],[-0,7],[-1,8],"
                              "[4294967295,9],[4294967294,10],[1e400,11],[1e-400,12],[0.0e5,13]]",
                              out));
    std::vector<clap_id> ids;
    std::vector<double> vals;
    for (const auto& p : out)
    {
        ids.push_back(p.id);
        vals.push_back(p.value);
    }
    CHECK(ids == std::vector<clap_id> {1, 1, 1, 20, 0, 4294967294u, 0});
    CHECK(vals == std::vector<double> {1, 3, 4, 6, 7, 10, 13});

    // A value beyond a double's range reads as an infinity (or zero), clamped by the host.
    REQUIRE(decodeParamsState("params-v1:[[1, 1e999], [2, -1e999], [3, 1e-999], [4, 100000000000000000000000000000"
                              "0000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
                              "0000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
                              "0000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
                              "000000000000000000000000000000000]]",
                              out));
    REQUIRE(out.size() == 4);
    CHECK(out[0].value == std::numeric_limits<double>::infinity());
    CHECK(out[1].value == -std::numeric_limits<double>::infinity());
    CHECK(out[2].value == 0.0);
    CHECK(out[3].value == std::numeric_limits<double>::infinity());

    for (const char* bad :
         {"", "params-v1:", "params-v2:[[1, 1.0]]", "[[1, 1.0]]", "params-v1:[[1, null]]", "params-v1:[[null, 1]]",
          "params-v1:[[1, 1.0, 2.0]]", "params-v1:[[1]]", "params-v1:[[1, 1.0]", "params-v1:[[1, 1.0]] x",
          "params-v1:[[1, \"1\"]]", "params-v1:[[1, true]]", "params-v1:[[1, +1]]", "params-v1:[[1, 1.0],]",
          "params-v1:[[1, 01]]", "params-v1:[[1, 1.]]", "params-v1:[[1, .5]]", "params-v1:[[1, 1e]]",
          "params-v1:[[1, NaN]]", "params-v1:[[1, Infinity]]", "params-v1:{}", "params-v1:[[1, 0x10]]"})
    {
        INFO(bad);
        CHECK_FALSE(decodeParamsState(bad, out));
        CHECK(out.empty());
    }
    CHECK(plugin::clap::isParamsState(bytes("params-v1:[]")));
    CHECK_FALSE(plugin::clap::isParamsState(bytes("params-v")));
}

TEST_CASE("params state: a plug-in without clap.state saves and loads its writable parameters",
          "[plugin][state][params-v1]")
{
    DsoRegistry reg;
    auto a = make(reg, plugintest::effectFixture(), "test.instrument");
    auto saved = a->saveState();
    REQUIRE(saved);
    CHECK(text(saved.value()) == "params-v1:[[42, 25.0]]");
    REQUIRE(a->setValue(kGain, 70.0)); // inactive: flushed on the main thread
    CHECK(a->stateDirty());
    saved = a->saveState();
    REQUIRE(saved);
    CHECK(text(saved.value()) == "params-v1:[[42, 70.0]]");
    CHECK_FALSE(a->stateDirty());

    SECTION("into an instance not yet active: one main-thread flush")
    {
        auto b = make(reg, plugintest::effectFixture(), "test.instrument");
        REQUIRE(b->loadState(saved.value()));
        CHECK(pluginGain(*b) == 70.0);
        CHECK(b->value(kGain) == 70.0);
        CHECK_FALSE(b->stateDirty());
        // What PR #16 wrote for it reads the same way; out-of-range values are clamped, unknown ids skipped.
        REQUIRE(b->loadState(bytes("params-v1:[[42, 64.0]]")));
        CHECK(pluginGain(*b) == 64.0);
        REQUIRE(b->loadState(bytes("params-v1:[[99, 1.0], [42, 1000]]")));
        CHECK(pluginGain(*b) == 100.0);
        REQUIRE(b->loadState(bytes("params-v1:[[42, -1e999]]"))); // beyond a double: clamped all the same
        CHECK(pluginGain(*b) == 0.0);
        REQUIRE(b->loadState(bytes("params-v1:[[42, 60], [42.0, 61]]"))); // in array order
        CHECK(pluginGain(*b) == 61.0);
        // sp16plugins 7.2: a valid array with no applicable id changes nothing (PR #16 refused it).
        REQUIRE(b->loadState(bytes("params-v1:[[99, 1.0], [42.5, 3]]")));
        REQUIRE(b->loadState(bytes("params-v1:[]")));
        CHECK(pluginGain(*b) == 61.0);
        CHECK_FALSE(b->loadState(bytes("params-v1:[[42, null]]")));
        CHECK_FALSE(b->loadState(bytes("params-v1:[[42, 2], [42, \"x\"]]")));
        CHECK(pluginGain(*b) == 61.0); // a refused state changes nothing, not even its valid pairs
        CHECK_FALSE(b->loadState(bytes("not a state")));
        CHECK(b->hostThreadViolations() == 0);
    }
    SECTION("into an active instance: edits the audio thread delivers")
    {
        plugintest::Hosted h(plugintest::effectFixture(), "test.instrument");
        REQUIRE(h.inst->loadState(saved.value()));
        CHECK(h.inst->value(kGain) == 70.0);
        CHECK(h.inst->editsPending());
        CHECK(pluginGain(*h.inst) == 25.0); // not before the plug-in's next block
        h.block();
        CHECK_FALSE(h.inst->editsPending());
        CHECK(pluginGain(*h.inst) == 70.0);
        CHECK(h.inst->hostThreadViolations() == 0);
    }
}

TEST_CASE("params state: the /1 fixture's parameters, read-only ones left out; a rescan marks it dirty",
          "[plugin][state][params-v1]")
{
    plugintest::Hosted h(plugintest::fixture("clap_screen1_fixture.clap"), "test.screen1");
    auto saved = h.inst->saveState();
    REQUIRE(saved);
    CHECK(text(saved.value()) == "params-v1:[[10, 0.5], [11, 0.25], [12, 1.0], [13, 0.0], [14, 0.80000000000000004], "
                                 "[15, 0.0], [16, 0.10000000000000001]]");
    CHECK_FALSE(h.inst->stateDirty());
    // The plug-in says its values moved (it has no state of its own to mark dirty): the host's copy is stale.
    const auto* host =
        static_cast<const clap_host_params_t*>(h.inst->host()->get_extension(h.inst->host(), CLAP_EXT_PARAMS));
    host->rescan(h.inst->host(), CLAP_PARAM_RESCAN_VALUES);
    h.inst->idle(0);
    CHECK(h.inst->stateDirty());
}

TEST_CASE("params state: through the state store, autosave and a remount of a PLUGIN track",
          "[plugin][state][params-v1][engine]")
{
    TempDir dir;
    const plugin::clap::StateStore store(dir.path);
    DsoRegistry reg;
    auto e = std::make_unique<engine::Engine>();
    e->prepare(engine::EngineConfig());
    engine::bridge::EngineBridge bridge(*e);
    {
        plugin::host::PluginTracks tracks(reg, bridge, 44100.0);
        REQUIRE(tracks.mount(0, 3, plugintest::effectFixture(), "test.instrument", bytes("params-v1:[[42, 40.0]]")));
        REQUIRE(tracks.live(0, 3));
        auto& inst = tracks.node(0, 3)->instance();
        CHECK(pluginGain(inst) == 40.0); // loaded before activation
        auto written = tracks.saveDirty(store);
        REQUIRE(written);
        CHECK(written.value() == 1); // the mounted state itself, not stored yet
        const auto first = tracks.ref(0, 3)->stateFile;
        REQUIRE(inst.setValue(kGain, 55.0));
        written = tracks.saveDirty(store);
        REQUIRE(written);
        CHECK(written.value() == 1);
        const auto ref = tracks.ref(0, 3);
        REQUIRE(ref);
        CHECK(ref->stateFile != first);
        auto blob = store.get(ref->stateFile);
        REQUIRE(blob);
        CHECK(text(blob.value()) == "params-v1:[[42, 55.0]]");
        tracks.unmount(0, 3); // never processed: down at once
        CHECK_FALSE(tracks.mounted(0, 3));

        // A project's reference: the store's blob, applied before the instance is activated.
        const auto stored = store.get(ref->stateFile);
        REQUIRE(stored);
        REQUIRE(tracks.mount(1, 3, plugintest::effectFixture(), "test.instrument", stored.value()));
        tracks.setScenes(1, -1);
        REQUIRE(tracks.live(1, 3));
        CHECK(pluginGain(tracks.node(1, 3)->instance()) == 55.0);
        CHECK(tracks.node(1, 3)->instance().hostThreadViolations() == 0);
    }
    bridge.collect();
}

TEST_CASE("StateStore: dual lookup (dir + readAlso) locates, verifies, and rejects malformed ids",
          "[plugin][state][d1.1]")
{
    TempDir primaryDir;
    TempDir fallbackDir;
    const plugin::clap::StateStore primaryOnly(primaryDir.path);
    const plugin::clap::StateStore fallbackOnly(fallbackDir.path);

    const auto onlyPrimary = primaryOnly.put(bytes("primary-state")).value();
    const auto onlyFallback = fallbackOnly.put(bytes("fallback-state")).value();

    const plugin::clap::StateStore layered(primaryDir.path, {fallbackDir.path});
    CHECK(plugin::clap::StateStore::fileNameOf(onlyPrimary).ends_with(".clapstate"));
    CHECK(plugin::clap::StateStore::fileNameOf("not-a-sha").empty());
    CHECK(plugin::clap::StateStore::fileNameOf("sha256:../escape").empty());
    CHECK(plugin::clap::StateStore::fileNameOf("sha256:deadbeef").empty()); // wrong hex length

    CHECK(layered.locate(onlyPrimary) == primaryOnly.pathOf(onlyPrimary));
    CHECK(layered.locate(onlyFallback) == fallbackOnly.pathOf(onlyFallback));
    CHECK(layered.locate("sha256:" + std::string(64, '0')).empty());
    CHECK(layered.locate("sha256:../bad").empty());

    const auto gotPrimary = layered.get(onlyPrimary);
    REQUIRE(gotPrimary);
    CHECK(text(gotPrimary.value()) == "primary-state");

    const auto gotFallback = layered.get(onlyFallback);
    REQUIRE(gotFallback);
    CHECK(text(gotFallback.value()) == "fallback-state");

    CHECK_FALSE(layered.get("sha256:../bad").ok());
    CHECK_FALSE(layered.get("sha256:" + std::string(64, 'f')).ok());

    // ids() enumerates only the primary directory, not readAlso fallback stores.
    const auto ids = layered.ids();
    REQUIRE(ids.size() == 1);
    CHECK(ids[0] == onlyPrimary);
}

TEST_CASE("params state: IEEE-754 -0.0 vs +0.0 bit-exact preservation and exponent zero reduction",
          "[plugin][state][params-v1]")
{
    using plugin::clap::decodeParamsState;
    using plugin::clap::encodeParamsState;

    const std::vector<ParamValue> pos {{1, +0.0}};
    const std::vector<ParamValue> neg {{1, -0.0}};
    const std::string encPos = encodeParamsState(pos);
    const std::string encNeg = encodeParamsState(neg);
    CHECK(encPos == "params-v1:[[1, 0.0]]");
    CHECK(encNeg == "params-v1:[[1, -0.0]]");
    CHECK(encPos != encNeg);

    const std::vector<ParamValue> edgeValues {
        {1, +0.0},
        {2, -0.0},
        {3, 1.0e-5},
        {4, 1.0e-10},
        {5, 1.0e10},
        {6, -1.0e-12},
    };
    const std::string encoded = encodeParamsState(edgeValues);
    std::vector<ParamValue> decoded;
    REQUIRE(decodeParamsState(encoded, decoded));
    REQUIRE(decoded.size() == edgeValues.size());
    for (std::size_t i = 0; i < edgeValues.size(); ++i)
    {
        CHECK(decoded[i].id == edgeValues[i].id);
        CHECK(std::bit_cast<std::uint64_t>(decoded[i].value) == std::bit_cast<std::uint64_t>(edgeValues[i].value));
    }
    CHECK_FALSE(std::signbit(decoded[0].value));
    CHECK(std::signbit(decoded[1].value));
    CHECK(std::bit_cast<std::uint64_t>(decoded[0].value) != std::bit_cast<std::uint64_t>(decoded[1].value));
}
