#include "services/store/ModelCodec.h"

#include <catch_amalgamated.hpp>

using namespace services::store;
namespace cbor = services::store::cbor;

namespace
{
template <typename S>
int tagOf(std::string_view fieldName)
{
    int tag = -1;
    model::forEachField<S>([&](const auto& f)
                           {
                               if (f.name == fieldName)
                                   tag = f.tag;
                           });
    return tag;
}

void setMapInt(cbor::Value& map, int tag, std::int64_t value)
{
    REQUIRE(map.isMap());
    for (auto& [k, v] : map.map())
    {
        if (k.isInt() && k.asInt() == tag)
        {
            v = cbor::Value(static_cast<long long>(value));
            return;
        }
    }
    map.map().emplace_back(static_cast<long long>(tag), cbor::Value(static_cast<long long>(value)));
}
} // namespace

TEST_CASE("model codec: sanitizeProject clamps afs.sendMode to 0..1 (BL-W5-01)", "[services][codec][pr_c2]")
{
    auto p = model::newProject();
    DecodeReport report;

    p->settings.afs.sendMode = -7;
    sanitizeProject(*p, report);
    CHECK(p->settings.afs.sendMode == 0);

    p->settings.afs.sendMode = 99;
    sanitizeProject(*p, report);
    CHECK(p->settings.afs.sendMode == 1);

    p->settings.afs.sendMode = 1;
    sanitizeProject(*p, report);
    CHECK(p->settings.afs.sendMode == 1);
    CHECK_FALSE(report.warnings.empty());
}

TEST_CASE("model codec: invalid QuantizeUnit/PatternScope enums are rejected on decode (BL-06)", "[services][codec][pr_c2]")
{
    model::ProjectSettings s;
    s.patternScope = model::PatternScope::Track;
    s.padQuantize = model::QuantizeUnit::Bar;
    s.patternQuantize = model::QuantizeUnit::Beat;

    auto v = toCbor(s);
    const int scopeTag = tagOf<model::ProjectSettings>("patternScope");
    const int padQTag = tagOf<model::ProjectSettings>("padQuantize");
    const int patQTag = tagOf<model::ProjectSettings>("patternQuantize");
    REQUIRE(scopeTag > 0);
    REQUIRE(padQTag > 0);
    REQUIRE(patQTag > 0);

    setMapInt(v, scopeTag, 77);
    setMapInt(v, padQTag, -1);
    setMapInt(v, patQTag, 42);

    model::ProjectSettings out;
    out.patternScope = model::PatternScope::Global;
    out.padQuantize = model::QuantizeUnit::Step;
    out.patternQuantize = model::QuantizeUnit::Pattern;
    DecodeReport report;
    fromCbor(v, out, report, "settings");

    CHECK(out.patternScope == model::PatternScope::Global);
    CHECK(out.padQuantize == model::QuantizeUnit::Step);
    CHECK(out.patternQuantize == model::QuantizeUnit::Pattern);
    CHECK(report.warnings.size() >= 3);
}

TEST_CASE("model codec: invalid LockSlot enum is rejected on decode (BL-06)", "[services][codec][pr_c2]")
{
    model::StepLock lock;
    lock.step = 3;
    lock.track = 2;
    lock.slot = model::LockSlot::Volume;
    lock.value = 0.5;
    lock.change = model::LockChange::Hold;

    auto v = toCbor(lock);
    const int slotTag = tagOf<model::StepLock>("slot");
    REQUIRE(slotTag > 0);
    setMapInt(v, slotTag, 999);

    model::StepLock out;
    out.slot = model::LockSlot::Pan;
    DecodeReport report;
    fromCbor(v, out, report, "lock");

    CHECK(out.slot == model::LockSlot::Pan);
    CHECK(out.step == 3);
    CHECK(out.track == 2);
    CHECK_FALSE(report.warnings.empty());
}

#include "base/os/File.h"
#include "services/store/Bundle.h"

#include <filesystem>
#include <fstream>

namespace
{
std::filesystem::path scratchDir(const std::string& name)
{
    const auto dir = std::filesystem::path(APP_ARTIFACT_DIR) / "services" / ("pr-c2-" + name);
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    return dir;
}

void corruptKeepSize(const std::filesystem::path& file)
{
    std::fstream f(file, std::ios::in | std::ios::out | std::ios::binary);
    REQUIRE(f.good());
    char c = 0;
    f.read(&c, 1);
    REQUIRE(f.good());
    f.seekp(0);
    const char flipped = static_cast<char>(c ^ 0x01);
    f.write(&flipped, 1);
    f.flush();
    REQUIRE(f.good());
}
} // namespace

TEST_CASE("bundle: carried chunk with bad CRC is not silently reused (BL-W5-02)", "[services][bundle][pr_c2]")
{
    const auto dir = scratchDir("crc-carried");
    const auto bundle = dir / "Song.sixteen";
    auto p = model::newProject();
    p->settings.tempo = 131.0;
    p->scenes[2].name = "CorruptMe";
    p->scenes[2].tracks[1].volume = 77;

    REQUIRE(saveBundle(*p, bundle).ok());
    const auto chunk = bundle / sceneChunkName(2);
    const auto goodBytes = base::os::readFile(chunk.string(), 1 << 20);
    REQUIRE(goodBytes.ok());

    corruptKeepSize(chunk);
    const auto badBytes = base::os::readFile(chunk.string(), 1 << 20);
    REQUIRE(badBytes.ok());
    REQUIRE(badBytes.value() != goodBytes.value());
    REQUIRE(badBytes.value().size() == goodBytes.value().size());

    SaveOptions opts;
    opts.dirty = Dirty::none(); // force carried() path
    REQUIRE(saveBundle(*p, bundle, opts).ok());

    const auto repaired = base::os::readFile(chunk.string(), 1 << 20);
    REQUIRE(repaired.ok());
    CHECK(repaired.value() == goodBytes.value());

    auto opened = openBundle(bundle);
    REQUIRE(opened.ok());
    CHECK_FALSE(opened.value().readOnly);
    CHECK(opened.value().project->scenes[2].name == "CorruptMe");
    CHECK(opened.value().project->scenes[2].tracks[1].volume == 77);
    CHECK(opened.value().report.warnings.empty());
}

