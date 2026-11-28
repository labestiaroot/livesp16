// Forensic Boundary Fuzzing & Disk-Immutability Suite for ZssImporter (.zss), ZynCatalog (pagesJsonText),
// and MidnamParser (.midnam XML).
// Covers JSON Type Juggling, prototype pollution (__proto__/constructor/prototype), NaN/1e309 Inf,
// oversized arrays/files, CWE-22 path traversal, Tier B/C DSP budget rejection, XML depth/entity/NUL/control-char
// hardening, and byte-identical disk immutability with zero .tmp residuals.
#include "services/interop/ZssImporter.h"
#include "services/plugin/MidnamParser.h"
#include "services/plugin/ZynCatalog.h"

#include <catch2/catch_test_macros.hpp>

#include <map>
#include <string>
#include <vector>

using namespace services::plugin;
using namespace services::interop;

namespace
{
std::map<std::string, std::string> snapshotFiles(const juce::File& dir)
{
    std::map<std::string, std::string> out;
    auto all = dir.findChildFiles(juce::File::findFiles, true, "*");
    for (const auto& f : all)
    {
        juce::MemoryBlock mb;
        if (f.loadFileAsData(mb))
            out[f.getRelativePathFrom(dir).toStdString()] =
                std::string(static_cast<const char*>(mb.getData()), mb.getSize());
    }
    return out;
}

std::string minimalValidCatalogJson()
{
    return R"({
      "schemaVersion": 1,
      "plugins": [
        {"uri": "urn:test:tier_s", "name": "SynthS", "backend": "lv2", "category": "Synth", "cpuTier": "S", "allowInRack64": true},
        {"uri": "urn:test:tier_b", "name": "HeavyB", "backend": "lv2", "category": "Synth", "cpuTier": "B", "allowInRack64": false}
      ]
    })";
}
} // namespace

TEST_CASE("plugin: ZssImporter rejects type-juggling, __proto__, NaN/Inf, >64 slots, >kMaxChains, traversal, "
          ">4MiB and enforces Tier B/C rules with disk immutability",
          "[plugin][fuzz][zss]")
{
    ZynCatalog catalog;
    REQUIRE(catalog.loadFromJson(minimalValidCatalogJson()).ok());
    ZssImporter importer(&catalog);

    // 1. Type-juggling schema_version (bool, string, float, out-of-range, null, array, object)
    for (const char* badVer : {
             R"({"schema_version":true,"chains":{}})",
             R"({"schema_version":false,"chains":{}})",
             R"({"schema_version":"1","chains":{}})",
             R"({"schema_version":0,"chains":{}})",
             R"({"schema_version":101,"chains":{}})",
             R"({"schema_version":1.5,"chains":{}})",
             R"({"schema_version":null,"chains":{}})",
             R"({"schema_version":[],"chains":{}})",
             R"({"schema_version":{},"chains":{}})",
             R"({"chains":{}})",
         })
    {
        CHECK_FALSE(importer.importFromJson(badVer).ok());
    }

    // 2. Prototype pollution (__proto__, constructor, prototype) inside root, chains, zs3, processors, controllers
    for (const char* key : {"__proto__", "constructor", "prototype"})
    {
        const std::string k(key);
        CHECK_FALSE(importer.importFromJson(R"({"schema_version":1,")" + k + R"(":{},"chains":{}})").ok());
        CHECK_FALSE(importer.importFromJson(R"({"schema_version":1,"chains":{")" + k + R"(":{}}})").ok());
        CHECK_FALSE(importer
                        .importFromJson(R"({"schema_version":1,"chains":{"1":{"slots":[{"0":"JV/SynthS"}]}},)"
                                        R"("zs3":{")" +
                                        k + R"(":{}}})")
                        .ok());
        CHECK_FALSE(importer
                        .importFromJson(R"({"schema_version":1,"chains":{"1":{"slots":[{"0":"JV/SynthS"}]}},)"
                                        R"("zs3":{"zs3-0":{")" +
                                        k + R"(":{}}}})")
                        .ok());
        CHECK_FALSE(importer
                        .importFromJson(R"({"schema_version":1,"chains":{"1":{"slots":[{"0":"JV/SynthS"}]}},)"
                                        R"("zs3":{"zs3-0":{"processors":{")" +
                                        k + R"(":{}}}}})")
                        .ok());
        CHECK_FALSE(importer
                        .importFromJson(R"({"schema_version":1,"chains":{"1":{"slots":[{"0":"JV/SynthS"}]}},)"
                                        R"("zs3":{"zs3-0":{"processors":{"0":{")" +
                                        k + R"(":{}}}}}})")
                        .ok());
        CHECK_FALSE(importer
                        .importFromJson(R"({"schema_version":1,"chains":{"1":{"slots":[{"0":"JV/SynthS"}]}},)"
                                        R"("zs3":{"zs3-0":{"processors":{"0":{"controllers":{")" +
                                        k + R"(":{"value":0.5}}}}}}})")
                        .ok());
        CHECK_FALSE(importer
                        .importFromJson(R"({"schema_version":1,"chains":{"1":{"slots":[{"0":"JV/SynthS"}]}},)"
                                        R"("zs3":{"zs3-0":{"processors":{"0":{"controllers":{"cut":{")" +
                                        k + R"(":{},"value":0.5}}}}}}})")
                        .ok());
    }

    // 3. NaN / 1e309 (Inf) / -1e309 / bool / string controller values
    for (const char* badVal : {"NaN", "1e309", "-1e309", "true", "\"0.5\"", "null", "[]", "{}"})
    {
        const std::string j = std::string(R"({"schema_version":1,"chains":{"1":{"slots":[{"0":"JV/SynthS"}]}},)") +
                              R"("zs3":{"zs3-0":{"processors":{"0":{"controllers":{"cutoff":{"value":)" + badVal +
                              "}}}}}}}";
        CHECK_FALSE(importer.importFromJson(j).ok());
    }

    // 4. slots > 64 rejected
    {
        std::string slots;
        for (int i = 0; i < 65; ++i)
        {
            if (i > 0)
                slots += ",";
            slots += R"({")" + std::to_string(i) + R"(":"JV/SynthS"})";
        }
        const std::string j = R"({"schema_version":1,"chains":{"1":{"slots":[)" + slots + "]}}}";
        CHECK_FALSE(importer.importFromJson(j).ok());
    }

    // 5. chains > kMaxChains (65 chains) rejected
    {
        std::string chains;
        for (std::size_t i = 0; i <= ZssImporter::kMaxChains; ++i)
        {
            if (i > 0)
                chains += ",";
            chains += R"(")" + std::to_string(i) + R"(":{"slots":[]})";
        }
        const std::string j = R"({"schema_version":1,"chains":{)" + chains + "}}";
        CHECK_FALSE(importer.importFromJson(j).ok());
    }

    // 6. preset_info path traversal (.., absolute POSIX/Windows paths, file:// outside /zynthian/)
    // Note: backslashes must be JSON-escaped (\\\\) so JSON decodes literal '\' into the path string.
    for (const char* badPreset : {"../../etc/passwd", R"(..\\..\\secret)", "/etc/passwd", R"(C:\\Windows\\win.ini)",
                                  "file:///etc/shadow", "/zynthian/../../etc/passwd"})
    {
        const std::string j = std::string(R"({"schema_version":1,"chains":{"1":{"slots":[{"0":"JV/SynthS"}]}},)") +
                              R"("zs3":{"zs3-0":{"processors":{"0":{"preset_info":[")" + badPreset +
                              R"(","","init"]}}}}})";
        CHECK_FALSE(importer.importFromJson(j).ok());
    }
    // Traversal in preset_info[2] (presetKey)
    CHECK_FALSE(
        importer
            .importFromJson(R"({"schema_version":1,"chains":{"1":{"slots":[{"0":"JV/SynthS"}]}},)"
                            R"("zs3":{"zs3-0":{"processors":{"0":{"preset_info":["urn:test:tier_s","","../bad"]}}}}})")
            .ok());

    // 7. Tier B catalog entry -> allowInRack64 forced false; Tier C rejected at ZynCatalog boundary
    {
        const std::string tierBZss = R"({"schema_version":1,"chains":{"1":{"slots":[{"0":"JV/HeavyB"}]}}})";
        const auto r = importer.importFromJson(tierBZss);
        REQUIRE(r.ok());
        REQUIRE(r.value().chains.size() == 1);
        CHECK(r.value().chains[0].instrument.cpuTier == "B");
        CHECK_FALSE(r.value().chains[0].instrument.allowInRack64);
    }
    {
        // ZynCatalog rejects Tier C and Tier B with allowInRack64=true
        ZynCatalog probe;
        CHECK_FALSE(
            probe
                .loadFromJson(
                    R"({"schemaVersion":1,"plugins":[{"uri":"urn:c","name":"HeavyC","backend":"lv2","cpuTier":"C","allowInRack64":false}]})")
                .ok());
        CHECK_FALSE(
            probe
                .loadFromJson(
                    R"({"schemaVersion":1,"plugins":[{"uri":"urn:b","name":"HeavyB","backend":"lv2","cpuTier":"B","allowInRack64":true}]})")
                .ok());
    }

    // 8. > 4 MiB file rejection on disk + disk immutability verification
    {
        const auto tmpDir =
            juce::File(APP_ARTIFACT_DIR)
                .getChildFile("zss-immut-test-" + juce::String(juce::Random::getSystemRandom().nextInt()));
        tmpDir.deleteRecursively();
        tmpDir.createDirectory();
        const auto validFile = tmpDir.getChildFile("valid.zss");
        REQUIRE(validFile.replaceWithText(R"({"schema_version":1,"chains":{"1":{"slots":[{"0":"JV/SynthS"}]}}})"));
        const auto hugeFile = tmpDir.getChildFile("huge.zss");
        std::string hugePayload(ZssImporter::kMaxBytes + 64, ' ');
        REQUIRE(hugeFile.replaceWithData(hugePayload.data(), hugePayload.size()));

        const auto beforeSnap = snapshotFiles(tmpDir);
        CHECK_FALSE(importer.importFromFile(hugeFile).ok());
        CHECK_FALSE(importer.importFromFile(tmpDir.getChildFile("missing.zss")).ok());
        const auto afterSnap = snapshotFiles(tmpDir);
        CHECK(afterSnap == beforeSnap);
        tmpDir.deleteRecursively();
    }
}

TEST_CASE("plugin: ZynCatalog pagesJsonText fuzzing rejects malformed JSON, wrong types, oversized arrays & __proto__",
          "[plugin][fuzz][zyncatalog]")
{
    const std::string validCat = minimalValidCatalogJson();

    const std::vector<std::string> badPages = {
        "{bad json",
        "[]",
        R"({"schemaVersion":true,"plugins":{}})",
        R"({"schemaVersion":0,"plugins":{}})",
        R"({"schemaVersion":1,"encodersPerPage":5,"plugins":{}})",
        R"({"schemaVersion":1,"encodersPerPage":true,"plugins":{}})",
        R"({"schemaVersion":1,"__proto__":{},"plugins":{}})",
        R"({"schemaVersion":1,"plugins":[]})",
        R"({"schemaVersion":1,"plugins":{"__proto__":{}}})",
        R"({"schemaVersion":1,"plugins":{"urn:../bad":{"pages":[]}}})",
        R"({"schemaVersion":1,"plugins":{"urn:test:tier_s":{"constructor":{},"pages":[]}}})",
        R"({"schemaVersion":1,"plugins":{"urn:test:tier_s":{"pages":{}}}})",
        R"({"schemaVersion":1,"plugins":{"urn:test:tier_s":{"pages":[{"pageIndex":0,"bank":0,"bar":1,"group":"M","__proto__":{},"encoders":[]}]}}})",
        R"({"schemaVersion":1,"plugins":{"urn:test:tier_s":{"pages":[{"pageIndex":0,"bank":0,"bar":1,"group":"M","encoders":[{"slot":6,"index":0,"symbol":"c","label":"CUT","default":0.5,"min":0.0,"max":1.0,"isLog":false,"isInt":false,"isToggle":false}]}]}}})",
        R"({"schemaVersion":1,"plugins":{"urn:test:tier_s":{"pages":[{"pageIndex":0,"bank":0,"bar":1,"group":"M","encoders":[{"slot":0,"index":0,"symbol":"c","label":"TOOLONGLABEL","default":0.5,"min":0.0,"max":1.0,"isLog":false,"isInt":false,"isToggle":false}]}]}}})",
        R"({"schemaVersion":1,"plugins":{"urn:test:tier_s":{"pages":[{"pageIndex":0,"bank":0,"bar":1,"group":"M","encoders":[{"slot":0,"index":0,"symbol":"c","label":"CUT","default":2.0,"min":0.0,"max":1.0,"isLog":false,"isInt":false,"isToggle":false}]}]}}})",
        R"({"schemaVersion":1,"plugins":{"urn:test:tier_s":{"pages":[{"pageIndex":0,"bank":0,"bar":1,"group":"M","encoders":[{"slot":0,"index":0,"symbol":"c","label":"CUT","default":1e309,"min":0.0,"max":1.0,"isLog":false,"isInt":false,"isToggle":false}]}]}}})",
        R"({"schemaVersion":1,"plugins":{"urn:test:tier_s":{"pages":[{"pageIndex":0,"bank":0,"bar":1,"group":"M","encoders":[{"slot":0,"index":0,"symbol":"c","label":"CUT","default":0.5,"min":0.0,"max":1.0,"isLog":"no","isInt":false,"isToggle":false}]}]}}})",
    };

    for (const auto& p : badPages)
    {
        ZynCatalog cat;
        CHECK_FALSE(cat.loadFromJson(validCat, p).ok());
    }

    // Oversized pages array (> 128 pages) rejected
    {
        std::string manyPages = R"({"schemaVersion":1,"encodersPerPage":6,"plugins":{"urn:test:tier_s":{"pages":[)";
        for (int i = 0; i < 129; ++i)
        {
            if (i > 0)
                manyPages += ",";
            manyPages += R"({"pageIndex":)" + std::to_string(i) + R"(,"bank":0,"bar":1,"group":"G","encoders":[]})";
        }
        manyPages += "]}}}";
        ZynCatalog cat;
        CHECK_FALSE(cat.loadFromJson(validCat, manyPages).ok());
    }

    // Oversized encoders array (> 6 encoders in a page) rejected
    {
        std::string encs;
        for (int i = 0; i < 7; ++i)
        {
            if (i > 0)
                encs += ",";
            encs +=
                R"({"slot":)" + std::to_string(i % 6) + R"(,"index":)" + std::to_string(i) +
                R"(,"symbol":"p","label":"P","default":0.5,"min":0.0,"max":1.0,"isLog":false,"isInt":false,"isToggle":false})";
        }
        const std::string j =
            R"({"schemaVersion":1,"encodersPerPage":6,"plugins":{"urn:test:tier_s":{"pages":[{"pageIndex":0,"bank":0,"bar":1,"group":"G","encoders":[)" +
            encs + "]}]}}}";
        ZynCatalog cat;
        CHECK_FALSE(cat.loadFromJson(validCat, j).ok());
    }
}

TEST_CASE("plugin: MidnamParser rejects out-of-range notes, depth > kMaxDepth, unclosed XML constructs, "
          "invalid entities, NUL bytes, multi-root XML & > 1 MiB files with disk immutability",
          "[plugin][fuzz][midnam]")
{
    // Valid entities & boundary notes 0 and 127
    {
        const std::string valid =
            R"(<?xml version="1.0"?><MIDINameDocument><MasterDeviceNames><Manufacturer>A&amp;B</Manufacturer>)"
            R"(<Model>&#65;&#x42;</Model><NoteNameList><Note Number="0" Name="Low &lt;C&gt;"/>)"
            R"(<Note Number="127" Name="High &quot;G&quot; &apos;9&apos;"/></NoteNameList>)"
            R"(</MasterDeviceNames></MIDINameDocument>)";
        const auto r = MidnamParser::parseXml(valid);
        REQUIRE(r.ok());
        CHECK(r.value().manufacturer == "A&B");
        CHECK(r.value().model == "AB");
        CHECK(r.value().padLabel(0) == "Low <C>");
        CHECK(r.value().padLabel(127) == "High \"G\" '9'");
        CHECK(r.value().padLabel(-1).empty());
        CHECK(r.value().padLabel(128).empty());
    }

    // 1. Notes < 0 / > 127 / non-numeric
    for (const char* badNote : {"-1", "128", "99999", "abc", "36x", ""})
    {
        const std::string xml =
            std::string(R"(<MIDINameDocument><Note Number=")") + badNote + R"(" Name="Bad"/></MIDINameDocument>)";
        CHECK_FALSE(MidnamParser::parseXml(xml).ok());
    }

    // 2. XML nesting depth > kMaxDepth (65 nested tags) rejected
    {
        std::string deep = "<MIDINameDocument>";
        for (int i = 0; i < MidnamParser::kMaxDepth; ++i)
            deep += "<N>";
        for (int i = 0; i < MidnamParser::kMaxDepth; ++i)
            deep += "</N>";
        deep += "</MIDINameDocument>";
        CHECK_FALSE(MidnamParser::parseXml(deep).ok());
    }

    // 3. Unclosed comments, CDATA, PI, DOCTYPE, tags
    for (const char* unclosed : {
             "<MIDINameDocument><!-- unclosed comment",
             "<MIDINameDocument><![CDATA[unclosed cdata",
             "<?xml version=\"1.0\" unclosed pi <MIDINameDocument/>",
             "<!DOCTYPE foo <MIDINameDocument/>",
             "<!DOCTYPE foo [ ]><MIDINameDocument/>",
             "<MIDINameDocument><Note Number=\"36\" Name=\"Kick\"",
             "<MIDINameDocument><MasterDeviceNames></MIDINameDocument>",
         })
    {
        CHECK_FALSE(MidnamParser::parseXml(unclosed).ok());
    }

    // 4. Invalid numeric entities (&#0;, &#x110000;, XML 1.0 control chars &#1;..&#x1F;, custom entities)
    for (const char* badEnt : {"&#0;", "&#x0;", "&#1;", "&#x1F;", "&#x110000;", "&#128;", "&#;", "&custom;", "&amp"})
    {
        const std::string xmlAttr =
            std::string(R"(<MIDINameDocument><Note Number="36" Name=")") + badEnt + R"("/></MIDINameDocument>)";
        CHECK_FALSE(MidnamParser::parseXml(xmlAttr).ok());

        const std::string xmlText =
            std::string("<MIDINameDocument><Manufacturer>") + badEnt + "</Manufacturer></MIDINameDocument>";
        CHECK_FALSE(MidnamParser::parseXml(xmlText).ok());
    }

    // 5. Embedded NUL byte rejected
    {
        std::string withNul = "<MIDINameDocument><Note Number=\"36\" Name=\"Kick\"/></MIDINameDocument>";
        withNul[25] = '\0';
        CHECK_FALSE(MidnamParser::parseXml(withNul).ok());
    }

    // 6. Multi-root XML and wrong root rejected
    CHECK_FALSE(MidnamParser::parseXml("<MIDINameDocument/><MIDINameDocument/>").ok());
    CHECK_FALSE(MidnamParser::parseXml("<OtherRoot/>").ok());

    // 7. > 1 MiB file rejected cleanly by parseFile + disk immutability verified
    {
        const auto tmpDir =
            juce::File(APP_ARTIFACT_DIR)
                .getChildFile("midnam-immut-test-" + juce::String(juce::Random::getSystemRandom().nextInt()));
        tmpDir.deleteRecursively();
        tmpDir.createDirectory();
        const auto hugeFile = tmpDir.getChildFile("huge.midnam");
        std::string huge = "<MIDINameDocument>";
        huge.append(MidnamParser::kMaxBytes + 128, ' ');
        huge += "</MIDINameDocument>";
        REQUIRE(hugeFile.replaceWithData(huge.data(), huge.size()));

        const auto beforeSnap = snapshotFiles(tmpDir);
        CHECK_FALSE(MidnamParser::parseFile(hugeFile).ok());
        CHECK_FALSE(MidnamParser::parseFile(tmpDir.getChildFile("missing.midnam")).ok());
        const auto afterSnap = snapshotFiles(tmpDir);
        CHECK(afterSnap == beforeSnap);
        tmpDir.deleteRecursively();
    }
}
