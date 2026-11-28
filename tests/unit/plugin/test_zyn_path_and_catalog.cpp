// SPEC-ZYN-02, SPEC-ZYN-03 & SPEC-ZYN-04:
//   - ZynthianPathResolver deterministic /zynthian rewriting without unshare -m + CWE-22 traversal blocking
//   - ZynCatalog 320+ plugin load < 200 ms + JSON Type Juggling / NaN / prototype pollution rejection
//   - MidnamParser 0..127 note mapping + XXE <!ENTITY> rejection
//   - ScalesCatalog & ZssImporter read-only snapshot import + traversal rejection
#include "services/interop/ZssImporter.h"
#include "services/plugin/MidnamParser.h"
#include "services/plugin/ScalesCatalog.h"
#include "services/plugin/ZynCatalog.h"
#include "services/plugin/ZynthianPathResolver.h"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <string>

using namespace services::plugin;

TEST_CASE("plugin: ZynthianPathResolver rewrites /zynthian paths without unshare and blocks CWE-22 traversal",
          "[plugin][fuzz][zyn03]")
{
    const auto tmpRoot = juce::File::getSpecialLocation(juce::File::tempDirectory)
                             .getChildFile("zyn-path-test-" + juce::String(::getpid()));
    tmpRoot.deleteRecursively();
    const auto dataDir = tmpRoot.getChildFile("zyn-data");
    const auto stateDir = tmpRoot.getChildFile("state");
    dataDir.getChildFile("sf2").createDirectory();
    stateDir.createDirectory();
    dataDir.getChildFile("sf2/piano.sf2").replaceWithText("sf2");

    ZynthianPathResolver resolver(
        {dataDir.getFullPathName().toStdString(), stateDir.getFullPathName().toStdString(), {}});

    const auto r1 = resolver.resolve("/zynthian/zynthian-data/sf2/piano.sf2");
    REQUIRE(r1.ok());
    CHECK(r1.value().find(dataDir.getFullPathName().toStdString()) == 0);

    const auto r2 = resolver.resolve("file:///zynthian/zynthian-data/sf2/piano.sf2");
    REQUIRE(r2.ok());
    CHECK(r2.value() == r1.value());

    const auto mk = resolver.makeStatePath("preset/patch.bin");
    REQUIRE(mk.ok());
    const auto abs = resolver.makeAbstractPath(mk.value());
    REQUIRE(abs.ok());
    const auto back = resolver.mapStatePath(abs.value());
    REQUIRE(back.ok());

    // CWE-22 traversal, outside absolute paths, NUL bytes rejected deterministically
    for (const char* bad : {"/zynthian/zynthian-data/../../etc/passwd", "../secret.sf2", "/etc/passwd"})
    {
        CHECK_FALSE(resolver.resolve(bad).ok());
        CHECK_FALSE(resolver.makeStatePath(bad).ok());
        CHECK_FALSE(resolver.mapStatePath(bad).ok());
    }
    const std::string_view nulPath("/zynthian/zynthian-data/sf2/a\0b", 31);
    CHECK_FALSE(resolver.resolve(nulPath).ok());
    CHECK_FALSE(resolver.mapStatePath(nulPath).ok());

    tmpRoot.deleteRecursively();
}

TEST_CASE("plugin: ZynCatalog loads 320 entries in < 200 ms and rejects Type Juggling / NaN / __proto__",
          "[plugin][fuzz][zyn02]")
{
    std::string catJson = R"({"schemaVersion":1,"plugins":[)";
    std::string pagesJson = R"({"schemaVersion":1,"encodersPerPage":6,"plugins":{)";
    for (int i = 0; i < 320; ++i)
    {
        if (i > 0)
        {
            catJson += ",";
            pagesJson += ",";
        }
        const std::string uri = "urn:test:plugin:" + std::to_string(i);
        catJson +=
            R"({"uri":")" + uri + R"(","name":"Plug)" + std::to_string(i) +
            R"(","backend":"lv2","cpuTier":"S","allowInRack64":true,"controlPorts":[{"index":0,"symbol":"cutoff","name":"Cutoff","default":0.5,"min":0.0,"max":1.0,"isLog":false,"isInt":false,"isToggle":false}]})";
        pagesJson +=
            R"(")" + uri +
            R"(":{"pages":[{"pageIndex":0,"bank":0,"bar":1,"group":"Main","encoders":[{"slot":0,"index":0,"symbol":"cutoff","label":"CUTOFF","default":0.5,"min":0.0,"max":1.0,"isLog":false,"isInt":false,"isToggle":false}]}]})";
    }
    catJson += "]}";
    pagesJson += "}}";

    ZynCatalog cat;
    const auto t0 = std::chrono::steady_clock::now();
    const auto res = cat.loadFromJson(catJson, pagesJson);
    const auto elapsedMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    REQUIRE(res.ok());
    CHECK(cat.plugins().size() == 320);
    CHECK(elapsedMs < 200.0);
    CHECK(cat.findByUri("urn:test:plugin:42") != nullptr);
    CHECK(cat.findByName("Plug42") != nullptr);

    // Adversarial JSON Type Juggling / prototype pollution / NaN fuzzing
    for (
        const char* bad : {
            "",
            "{bad json",
            R"({"schemaVersion":1,"plugins":123})",
            R"({"schemaVersion":true,"plugins":[]})",
            R"({"schemaVersion":1,"__proto__":{},"plugins":[]})",
            R"({"schemaVersion":1,"plugins":[{"uri":"urn:x","name":"X","backend":"lv2","cpuTier":"S","allowInRack64":"yes"}]})",
            R"({"schemaVersion":1,"plugins":[{"uri":"urn:../escape","name":"X","backend":"lv2","cpuTier":"S","allowInRack64":true}]})",
            R"({"schemaVersion":1,"plugins":[{"uri":"urn:x","name":"X","backend":"lv2","cpuTier":"S","allowInRack64":true,"controlPorts":[{"symbol":"c","defaultValue":NaN}]}]})",
        })
    {
        ZynCatalog probe;
        CHECK_FALSE(probe.loadFromJson(bad).ok());
    }
}

TEST_CASE("plugin: MidnamParser, ScalesCatalog and ZssImporter enforce XXE, traversal and Type Juggling guards",
          "[plugin][fuzz][zyn04]")
{
    // Valid .midnam
    const std::string xml = R"(<?xml version="1.0" encoding="UTF-8"?>
<MIDINameDocument>
  <Author>Test</Author>
  <MasterDeviceNames>
    <Manufacturer>TestMfg</Manufacturer>
    <Model>DrumKit</Model>
    <NoteNameList Name="GM">
      <Note Number="36" Name="Kick"/>
      <Note Number="38" Name="Snare"/>
      <Note Number="42" Name="ClosedHat"/>
    </NoteNameList>
  </MasterDeviceNames>
</MIDINameDocument>)";
    const auto mid = MidnamParser::parseXml(xml);
    REQUIRE(mid.ok());
    CHECK(mid.value().manufacturer == "TestMfg");
    CHECK(mid.value().padLabel(36) == "Kick");
    CHECK(mid.value().padLabel(38) == "Snare");
    CHECK(mid.value().padBankLabels(36)[0] == "Kick");

    // XXE / <!ENTITY> / <!DOCTYPE> rejection
    const std::string xxe = R"(<?xml version="1.0"?>
<!DOCTYPE foo [<!ENTITY xxe SYSTEM "file:///etc/passwd">]>
<MIDINameDocument><MasterDeviceNames><NoteNameList><Note Number="36" Name="&xxe;"/></NoteNameList></MasterDeviceNames></MIDINameDocument>)";
    CHECK_FALSE(MidnamParser::parseXml(xxe).ok());

    // ScalesCatalog built-in & fuzz rejection
    ScalesCatalog scales;
    CHECK_FALSE(scales.scales().empty());
    CHECK_FALSE(scales.loadScalesJson(R"({"scales":"bad"})").ok());
    CHECK_FALSE(scales.loadKeymapsJson(R"({"Drum":"../etc/passwd"})").ok());

    // ZssImporter valid + traversal rejection
    services::interop::ZssImporter importer;
    const std::string validZss = R"({
      "schema_version": 1,
      "last_snapshot_fpath": "MySet.zss",
      "chains": {
        "1": {"mixer_chan": 0, "midi_chan": 0, "title": "Bass", "slots": [{"0": "JV/Dexed"}]}
      },
      "zs3": {"zs3-0": {"processors": {"0": {"controllers": {"cutoff": {"value": 0.65}}}}}}
    })";
    const auto zss = importer.importFromJson(validZss);
    REQUIRE(zss.ok());
    REQUIRE(zss.value().chains.size() == 1);
    CHECK(zss.value().chains[0].trackIndex == 0);
    CHECK(zss.value().chains[0].instrument.name == "Dexed");

    const std::string badZss = R"({"last_snapshot_fpath":"../../etc/passwd","chains":{}})";
    CHECK_FALSE(importer.importFromJson(badZss).ok());
    CHECK_FALSE(importer.importFromJson(R"({"chains":[]})").ok());
}
