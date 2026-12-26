// Wave 2B Regression Suite 2 (Plugin): P1-11, P1-12, P2-03, P2-04, P2-05, P2-08 —
// ElfCheck overflow-safe shoff / shentsize==0 / kShtVerneed budget cap, StateFiles kMaxState==64 MiB
// rejection & unique .tmp atomic write & symlink rejection, HostImpl kMaxTimers==64 cap,
// DsoRegistry quarantine safety, Instance settle/state/valueText invariants, and Presets safety.
#include "PluginTestUtil.h"
#include "plugin/clap/DsoRegistry.h"
#include "plugin/clap/Instance.h"
#include "plugin/clap/Presets.h"
#include "plugin/clap/StateFiles.h"
#include "plugin/scan/ElfCheck.h"

#include "base/os/File.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"

#include <clap/ext/timer-support.h>
#include <clap/factory/preset-discovery.h>

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <sys/mman.h>

namespace
{
namespace fs = std::filesystem;
using plugin::clap::BundledPresets;
using plugin::clap::DsoRegistry;
using plugin::clap::Instance;
using plugin::clap::Role;
using plugin::clap::StateStore;
using plugin::scan::readElf;

struct ScopedTempDir
{
    fs::path path;
    ScopedTempDir()
    {
        static std::atomic<unsigned> seq{0};
        const unsigned n = seq.fetch_add(1u);
        path = fs::path(base::os::tempDirectory()) /
               ("audit-v1-plugin-" + std::to_string(base::os::processId()) + "-" + std::to_string(n));
        std::error_code ec;
        fs::remove_all(path, ec);
        fs::create_directories(path, ec);
    }
    ~ScopedTempDir()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    ScopedTempDir(const ScopedTempDir&) = delete;
    ScopedTempDir& operator=(const ScopedTempDir&) = delete;
};

void putLe16(std::vector<std::byte>& b, std::size_t off, std::uint16_t v)
{
    if (off + 2u > b.size())
        return;
    b[off] = static_cast<std::byte>(v & 0xFFu);
    b[off + 1] = static_cast<std::byte>((v >> 8) & 0xFFu);
}

void putLe32(std::vector<std::byte>& b, std::size_t off, std::uint32_t v)
{
    if (off + 4u > b.size())
        return;
    for (int i = 0; i < 4; ++i)
        b[off + static_cast<std::size_t>(i)] = static_cast<std::byte>((v >> (8 * i)) & 0xFFu);
}

void putLe64(std::vector<std::byte>& b, std::size_t off, std::uint64_t v)
{
    if (off + 8u > b.size())
        return;
    for (int i = 0; i < 8; ++i)
        b[off + static_cast<std::size_t>(i)] = static_cast<std::byte>((v >> (8 * i)) & 0xFFu);
}

std::vector<std::byte> makeBaseElf64(std::size_t totalSize, std::uint64_t shoff, std::uint16_t shentsize,
                                     std::uint16_t shnum)
{
    const std::size_t allocSize = std::max<std::size_t>(totalSize, 64u);
    std::vector<std::byte> buf(allocSize, std::byte{0});
    if (buf.size() < 64u)
        return buf;
    buf[0] = std::byte{0x7F};
    buf[1] = std::byte{'E'};
    buf[2] = std::byte{'L'};
    buf[3] = std::byte{'F'};
    buf[4] = std::byte{2};     // ELFCLASS64
    buf[5] = std::byte{1};     // ELFDATA2LSB
    buf[6] = std::byte{1};     // EV_CURRENT
    putLe16(buf, 0x10, 3u);    // ET_DYN
    putLe16(buf, 0x12, 0x3Eu); // EM_X86_64
    putLe64(buf, 0x28, shoff);
    putLe16(buf, 0x3A, shentsize);
    putLe16(buf, 0x3C, shnum);
    return buf;
}

void writeShdr64(std::vector<std::byte>& buf, std::size_t at, std::uint32_t type, std::uint64_t offset,
                 std::uint64_t size, std::uint32_t link, std::uint64_t entsize = 0)
{
    putLe32(buf, at + 0x04, type);
    putLe64(buf, at + 0x18, offset);
    putLe64(buf, at + 0x20, size);
    putLe32(buf, at + 0x28, link);
    putLe64(buf, at + 0x38, entsize);
}

std::vector<std::byte> makeVerneedElf64(std::uint16_t vernauxCount, std::string_view versionString)
{
    constexpr std::size_t kEhdrSize = 64;
    constexpr std::size_t kShdrSize = 64;
    constexpr std::size_t kNumSections = 3; // 0: NULL, 1: .strtab, 2: .gnu.version_need
    const std::size_t shoff = kEhdrSize;
    const std::size_t strtabOff = shoff + kNumSections * kShdrSize;
    const std::size_t strtabSize = 1 + versionString.size() + 1; // leading NUL + string + NUL
    const std::size_t verneedOff = (strtabOff + strtabSize + 15u) & ~static_cast<std::size_t>(15u);
    const std::size_t verneedSize = 16u + static_cast<std::size_t>(vernauxCount) * 16u;
    const std::size_t totalSize = verneedOff + verneedSize;

    auto buf = makeBaseElf64(totalSize, shoff, static_cast<std::uint16_t>(kShdrSize),
                             static_cast<std::uint16_t>(kNumSections));
    // Section 1: SHT_STRTAB (3)
    writeShdr64(buf, shoff + 1u * kShdrSize, 3u, strtabOff, strtabSize, 0u);
    // Section 2: SHT_GNU_verneed (0x6ffffffe) linked to section 1
    writeShdr64(buf, shoff + 2u * kShdrSize, 0x6FFFFFFEu, verneedOff, verneedSize, 1u);

    // Populate .strtab at index 1.
    for (std::size_t i = 0; i < versionString.size(); ++i)
        buf[strtabOff + 1u + i] = static_cast<std::byte>(versionString[i]);

    // Single Elf64_Verneed header at verneedOff.
    putLe16(buf, verneedOff + 0u, 1u);           // vn_version
    putLe16(buf, verneedOff + 2u, vernauxCount); // vn_cnt
    putLe32(buf, verneedOff + 8u, 16u);          // vn_aux (immediately follows header)
    putLe32(buf, verneedOff + 12u, 0u);          // vn_next (end)

    for (std::uint16_t k = 0; k < vernauxCount; ++k)
    {
        const std::size_t aux = verneedOff + 16u + static_cast<std::size_t>(k) * 16u;
        putLe32(buf, aux + 8u, 1u);                                  // vna_name -> versionString
        putLe32(buf, aux + 12u, (k + 1u < vernauxCount) ? 16u : 0u); // vna_next
    }
    return buf;
}

std::span<const std::byte> bytesOf(std::string_view s) noexcept
{
    return {reinterpret_cast<const std::byte*>(s.data()), s.size()};
}
} // namespace

TEST_CASE("audit-v1 P1-12: ElfCheck handles shoff/shentsize overflow and enforces kShtVerneed vernaux cap",
          "[plugin][audit-v1][p1-12][elf]")
{
    ScopedTempDir tmp;

    SECTION("shoff near UINT64_MAX and shentsize == 0 terminate cleanly without overflow or OOB")
    {
        const fs::path pOverflow = tmp.path / "shoff_overflow.clap";
        const auto overflowElf = makeBaseElf64(128u, std::numeric_limits<std::uint64_t>::max() - 16u, 64u, 8u);
        REQUIRE(base::os::writeFileSynced(pOverflow.string(), overflowElf).ok());
        auto r1 = readElf(pOverflow.string());
        REQUIRE(r1.ok());
        CHECK(r1.value().bits == 64);
        CHECK(r1.value().sharedObject);
        CHECK(r1.value().exports.empty());

        const fs::path pZeroEnt = tmp.path / "zero_shentsize.clap";
        const auto zeroEntElf = makeBaseElf64(128u, 64u, 0u, 16u);
        REQUIRE(base::os::writeFileSynced(pZeroEnt.string(), zeroEntElf).ok());
        auto r2 = readElf(pZeroEnt.string());
        REQUIRE(r2.ok());
        CHECK(r2.value().exports.empty());
    }

    SECTION("kShtVerneed accepts valid GLIBC_2.13 entries and rejects vernauxTotal > 4096")
    {
        const fs::path pGood = tmp.path / "verneed_ok.clap";
        const auto goodElf = makeVerneedElf64(2u, "GLIBC_2.13");
        REQUIRE(base::os::writeFileSynced(pGood.string(), goodElf).ok());
        auto rGood = readElf(pGood.string());
        REQUIRE(rGood.ok());
        CHECK(rGood.value().glibcMajor == 2);
        CHECK(rGood.value().glibcMinor == 13);

        const fs::path pBomb = tmp.path / "verneed_cap.clap";
        const auto bombElf = makeVerneedElf64(4097u, "GLIBC_2.13");
        REQUIRE(base::os::writeFileSynced(pBomb.string(), bombElf).ok());
        auto rBomb = readElf(pBomb.string());
        REQUIRE_FALSE(rBomb.ok());
        CHECK(rBomb.error().detail.find("verneed auxiliary entry budget exceeded") != std::string::npos);
    }
}

TEST_CASE(
    "audit-v1 P1-11/P2-03: StateFiles enforces kMaxState == 64 MiB, unique .tmp atomic write, and no-symlink read",
    "[plugin][audit-v1][p1-11][p2-03][state]")
{
    static_assert(plugin::clap::kMaxState == 64u * 1024u * 1024u);
    CHECK(plugin::clap::kMaxState == 64u * 1024u * 1024u);

    ScopedTempDir tmp;
    const std::string storeDir = (tmp.path / "states").string();
    StateStore store(storeDir);

    SECTION("put() rejects state exceeding kMaxState without touching physical RAM or writing files")
    {
        const std::size_t oversize = plugin::clap::kMaxState + 1u;
        void* mapped = ::mmap(nullptr, oversize, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        REQUIRE(mapped != MAP_FAILED);

        auto r = store.put({static_cast<const std::byte*>(mapped), oversize});
        ::munmap(mapped, oversize);

        REQUIRE_FALSE(r.ok());
        CHECK(r.error().message == "The plug-in state is too large");
        CHECK(store.ids().empty());
    }

    SECTION("writeFileAtomically uses unique .tmp sibling and leaves pre-existing fixed .tmp untouched")
    {
        const fs::path target = tmp.path / "preset.clapstate";
        const fs::path decoyTmp = tmp.path / "preset.clapstate.tmp";
        REQUIRE(base::os::writeFileSynced(decoyTmp.string(), bytesOf("decoy")).ok());

        REQUIRE(plugin::clap::writeFileAtomically(target.string(), bytesOf("atomic-v1")).ok());
        auto readTarget = base::os::readFile(target.string());
        REQUIRE(readTarget.ok());
        CHECK(std::string(reinterpret_cast<const char*>(readTarget.value().data()), readTarget.value().size()) ==
              "atomic-v1");

        // Pre-existing fixed ".tmp" file was never overwritten or deleted (unique .tmp-<pid>-<hex> was used).
        auto readDecoy = base::os::readFile(decoyTmp.string());
        REQUIRE(readDecoy.ok());
        CHECK(std::string(reinterpret_cast<const char*>(readDecoy.value().data()), readDecoy.value().size()) ==
              "decoy");

        // Zero stray .tmp-* siblings remain.
        std::error_code ec;
        for (fs::directory_iterator it(tmp.path, ec), end; ! ec && it != end; it.increment(ec))
            CHECK(it->path().filename().string().find(".tmp-") == std::string::npos);
    }

    SECTION("StateStore round-trips valid state, detects tampering, and rejects symlinked .clapstate")
    {
        const std::string payload = "state-blob-payload-v1";
        auto putRes = store.put(bytesOf(payload));
        REQUIRE(putRes.ok());
        const std::string id = putRes.value();

        auto got = store.get(id);
        REQUIRE(got.ok());
        CHECK(std::string(reinterpret_cast<const char*>(got.value().data()), got.value().size()) == payload);

        // Tamper content -> hash mismatch error.
        const std::string blobPath = store.pathOf(id);
        REQUIRE(base::os::writeFileSynced(blobPath, bytesOf("tampered-payload-v1!!")).ok());
        auto tampered = store.get(id);
        REQUIRE_FALSE(tampered.ok());
        CHECK(tampered.error().message == "The plug-in state is damaged");

        // Replace blob with symlink to valid file outside store -> rejected by O_NOFOLLOW.
        const fs::path outside = tmp.path / "outside_valid.bin";
        REQUIRE(base::os::writeFileSynced(outside.string(), bytesOf(payload)).ok());
        std::error_code ec;
        fs::remove(blobPath, ec);
        fs::create_symlink(outside, blobPath, ec);
        REQUIRE_FALSE(ec);
        auto symRead = store.get(id);
        REQUIRE_FALSE(symRead.ok());
    }
}

TEST_CASE("audit-v1 P2-04: HostImpl timer_support enforces kMaxTimers == 64 cap and recovers after unregister",
          "[plugin][audit-v1][p2-04][host]")
{
    plugintest::Hosted h(plugintest::behaviourFixture(), "test.synth.clap");
    const auto* timers = static_cast<const clap_host_timer_support_t*>(
        h.inst->host()->get_extension(h.inst->host(), CLAP_EXT_TIMER_SUPPORT));
    REQUIRE(timers != nullptr);
    REQUIRE(timers->register_timer != nullptr);
    REQUIRE(timers->unregister_timer != nullptr);

    // BehaviourFixture already registers 1 timer during init(); register until the 64-timer cap hits.
    std::vector<clap_id> registered;
    registered.reserve(64);
    for (int i = 0; i < 64; ++i)
    {
        clap_id id = CLAP_INVALID_ID;
        if (! timers->register_timer(h.inst->host(), 50u, &id))
            break;
        CHECK(id != CLAP_INVALID_ID);
        registered.push_back(id);
    }
    REQUIRE(registered.size() == 63u); // 1 fixture timer + 63 host registrations == 64 max timers

    // 65th timer must be refused cleanly without mutating the caller's output id.
    clap_id overflowId = 0xDEADBEEFu;
    CHECK_FALSE(timers->register_timer(h.inst->host(), 50u, &overflowId));
    CHECK(overflowId == 0xDEADBEEFu);

    // Unregistering one timer frees a slot so a new timer succeeds.
    REQUIRE(timers->unregister_timer(h.inst->host(), registered.back()));
    registered.pop_back();
    clap_id replacementId = CLAP_INVALID_ID;
    REQUIRE(timers->register_timer(h.inst->host(), 50u, &replacementId));
    CHECK(replacementId != CLAP_INVALID_ID);
    registered.push_back(replacementId);

    for (const clap_id id : registered)
        CHECK(timers->unregister_timer(h.inst->host(), id));
}

TEST_CASE(
    "audit-v1 P2-05/P2-08: Instance state/valueText, DsoRegistry quarantine, and BundledPresets safety invariants",
    "[plugin][audit-v1][p2-05][p2-08][instance][presets]")
{
    SECTION("DsoRegistry::quarantineLeakedDso retains a real loaded DSO and tolerates nullptr; Instance "
            "saveSettledState/valueText/loadState stay safe")
    {
        DsoRegistry::quarantineLeakedDso(nullptr);

        // Real non-null CLAP fixture DSO quarantine on a disposable temp copy (distinct inode so the shared
        // effectFixture() DSO stays unquarantined for subsequent single-process tests like test_clap_host_rules).
        ScopedTempDir quarantineTmp;
        const fs::path copyPath = quarantineTmp.path / "quarantine_copy.clap";
        fs::copy_file(plugintest::effectFixture(), copyPath);

        std::weak_ptr<plugin::clap::Dso> quarantinedWeak;
        {
            DsoRegistry quarantineReg;
            auto dsoRes = quarantineReg.acquire(copyPath.string());
            REQUIRE(dsoRes.ok());
            REQUIRE(dsoRes.value() != nullptr);
            quarantinedWeak = dsoRes.value();
            DsoRegistry::quarantineLeakedDso(std::move(dsoRes.value()));
        }
        CHECK_FALSE(quarantinedWeak.expired());
        if (auto pinned = quarantinedWeak.lock())
        {
            CHECK(pinned->pluginFactory() != nullptr);
            CHECK_FALSE(pinned->path().empty());
        }

        DsoRegistry reg;
        auto instRes = Instance::create(reg, plugintest::effectFixture(), "test.stereo", Role::Effect);
        REQUIRE(instRes.ok());
        auto& inst = *instRes.value();
        REQUIRE(inst.activate(44100.0).ok());
        REQUIRE_FALSE(inst.params().empty());

        const clap_id paramId = inst.params().front().id;
        const std::string text = inst.valueText(paramId, inst.value(paramId));
        CHECK_FALSE(text.empty());

        // Malformed params-v1 state is rejected cleanly without crashing or corrupting state.
        const std::string badParamsState = "params-v1:[not-valid-json";
        CHECK_FALSE(inst.loadState(bytesOf(badParamsState)).ok());

        // saveSettledState clamps waitMs > kMaxSettleWaitMs and succeeds cleanly.
        auto settled = inst.saveSettledState(Instance::kMaxSettleWaitMs + 10000u);
        REQUIRE(settled.ok());
        CHECK(inst.loadState(settled.value()).ok());
    }

    SECTION(
        "BundledPresets::index handles fixture cleanly and presetRef/parsePresetRef escape and reject malformed refs")
    {
        DsoRegistry reg;
        auto idx = BundledPresets::index(reg, plugintest::behaviourFixture(), "test.synth.clap");
        REQUIRE(idx.ok());

        const std::string pRef = plugin::clap::presetRef(CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, {}, "bank#1%lead");
        std::uint32_t kind = 0;
        std::string loc;
        std::string key;
        REQUIRE(plugin::clap::parsePresetRef(pRef, kind, loc, key));
        CHECK(kind == CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN);
        CHECK(loc.empty());
        CHECK(key == "bank#1%lead");

        const std::string fRef =
            plugin::clap::presetRef(CLAP_PRESET_DISCOVERY_LOCATION_FILE, "/tmp/a#b%c.preset", "slot#2");
        REQUIRE(plugin::clap::parsePresetRef(fRef, kind, loc, key));
        CHECK(kind == CLAP_PRESET_DISCOVERY_LOCATION_FILE);
        CHECK(loc == "/tmp/a#b%c.preset");
        CHECK(key == "slot#2");

        // Malformed preset refs must be rejected cleanly.
        CHECK_FALSE(plugin::clap::parsePresetRef("", kind, loc, key));
        CHECK_FALSE(plugin::clap::parsePresetRef("unknown:foo", kind, loc, key));
        CHECK_FALSE(plugin::clap::parsePresetRef("file:", kind, loc, key));
    }
}
