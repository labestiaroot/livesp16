// SeqLock / UiFeed chaos (PR-T3). A: a four-word SeqLock publishes derived fields that must always agree (no torn
// read), and the Engine's real UiFeed SeqLock is read by three threads while the audio side publishes 10,000
// snapshots through Engine::process(). B: three Log producers write while the main thread drains the real-time queue,
// syncs and closes the sink; the unique leaf directory under APP_ARTIFACT_DIR keeps concurrent ctest runs apart and
// only that leaf is ever removed.
#include "base/Log.h"
#include "base/rt/SeqLock.h"
#include "engine/Engine.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>

namespace
{
struct Snapshot
{
    std::uint64_t f1 = 0, f2 = 0, f3 = 0, f4 = 0;
};

constexpr std::uint64_t kMix = 0xA5A5A5A5A5A5A5A5ull;

Snapshot makeSnapshot(std::uint64_t seq)
{
    const std::uint64_t f2 = seq ^ kMix;
    const std::uint64_t f3 = seq * 3u + 1u;
    return {seq, f2, f3, seq + f2 + f3};
}

bool consistent(const Snapshot& s)
{
    return s.f2 == (s.f1 ^ kMix) && s.f3 == s.f1 * 3u + 1u && s.f4 == s.f1 + s.f2 + s.f3;
}

// A unique per-invocation leaf: <artifacts>/<area>/<counter>-<steady-clock stamp>. The shared parent is never removed.
class UniqueLeaf
{
public:
    explicit UniqueLeaf(const char* area)
    {
        static std::atomic<std::uint64_t> counter{0};
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        const auto id = counter.fetch_add(1, std::memory_order_relaxed);
        path_ = std::filesystem::path(APP_ARTIFACT_DIR) / area / (std::to_string(id) + "-" + std::to_string(stamp));
        std::error_code ec;
        std::filesystem::create_directories(path_, ec);
    }
    ~UniqueLeaf()
    {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec); // only this invocation's leaf
    }
    UniqueLeaf(const UniqueLeaf&) = delete;
    UniqueLeaf& operator=(const UniqueLeaf&) = delete;
    const std::filesystem::path& path() const noexcept { return path_; }

private:
    std::filesystem::path path_;
};
} // namespace

TEST_CASE("chaos.seqlock: SeqLock words and Engine UiFeed snapshots never tear", "[chaos][seqlock]")
{
    SECTION("multi-word SeqLock: 1 writer, 3 readers, 10,000 publications")
    {
        base::rt::SeqLock<Snapshot> lock(makeSnapshot(0));
        std::atomic<bool> done{false};
        std::atomic<int> ready{0};
        std::atomic<std::uint64_t> torn{0};
        std::atomic<std::uint64_t> backwards{0};
        std::array<std::atomic<std::uint64_t>, 3> reads{};
        std::array<std::thread, 3> readers;
        for (std::size_t r = 0; r < readers.size(); ++r)
            readers[r] = std::thread(
                [&lock, &done, &ready, &torn, &backwards, &reads, r]
                {
                    std::uint64_t last = 0;
                    ready.fetch_add(1, std::memory_order_release);
                    while (! done.load(std::memory_order_acquire))
                    {
                        const Snapshot s = lock.load();
                        reads[r].fetch_add(1, std::memory_order_relaxed);
                        if (! consistent(s))
                            torn.fetch_add(1, std::memory_order_relaxed);
                        if (s.f1 < last)
                            backwards.fetch_add(1, std::memory_order_relaxed);
                        last = s.f1;
                    }
                });
        for (int spin = 0; spin < 1'000'000 && ready.load(std::memory_order_acquire) < 3; ++spin)
            std::this_thread::yield();
        REQUIRE(ready.load(std::memory_order_acquire) == 3);
        for (std::uint64_t seq = 1; seq <= 10'000; ++seq)
            lock.store(makeSnapshot(seq));
        done.store(true, std::memory_order_release);
        for (auto& reader : readers)
            reader.join();
        CHECK(torn.load() == 0);
        CHECK(backwards.load() == 0);
        for (std::size_t r = 0; r < readers.size(); ++r)
        {
            CAPTURE(r);
            CHECK(reads[r].load() > 0);
        }
    }

    SECTION("Engine::UiFeed: 1 audio writer, 3 readers, 10,000 publications")
    {
        auto eng = std::make_unique<engine::Engine>();
        eng->prepare(engine::EngineConfig{});
        engine::AudioIO io;
        io.frames = engine::kBlockFrames; // no device buffers: the block still runs and publishes

        std::atomic<bool> done{false};
        std::atomic<int> ready{0};
        std::atomic<std::uint64_t> torn{0};
        std::atomic<std::uint64_t> backwards{0};
        std::array<std::atomic<std::uint64_t>, 3> reads{};
        std::array<std::thread, 3> readers;
        for (std::size_t r = 0; r < readers.size(); ++r)
            readers[r] = std::thread(
                [&eng, &done, &ready, &torn, &backwards, &reads, r]
                {
                    std::uint64_t lastBlocks = 0;
                    std::uint32_t lastTransport = 0;
                    ready.fetch_add(1, std::memory_order_release);
                    while (! done.load(std::memory_order_acquire))
                    {
                        const engine::UiFeed feed = eng->uiFeed();
                        reads[r].fetch_add(1, std::memory_order_relaxed);
                        if (feed.blocks < lastBlocks || feed.transportSeq < lastTransport)
                            backwards.fetch_add(1, std::memory_order_relaxed);
                        lastBlocks = feed.blocks;
                        lastTransport = feed.transportSeq;

                        bool ok = feed.activeVoices <= base::kGlobalVoices && feed.scene < base::kScenes &&
                                  feed.pattern < base::kPatterns && feed.focusedRack < base::kRacks;
                        ok = ok && std::isfinite(feed.ppq) && std::isfinite(feed.heardPpq) &&
                             std::isfinite(static_cast<double>(feed.bpm)) && feed.bpm >= 0.0f;
                        // The playhead is the render position less the output latency: it can never lead it.
                        ok = ok && feed.heardPpq <= feed.ppq + 1e-6;
                        for (const auto& meter : feed.peak)
                            for (const float peak : meter)
                                ok = ok && std::isfinite(peak) && peak >= 0.0f;
                        if (! ok)
                            torn.fetch_add(1, std::memory_order_relaxed);
                    }
                });
        for (int spin = 0; spin < 1'000'000 && ready.load(std::memory_order_acquire) < 3; ++spin)
            std::this_thread::yield();
        REQUIRE(ready.load(std::memory_order_acquire) == 3);
        for (int i = 0; i < 10'000; ++i)
            eng->process(io);
        done.store(true, std::memory_order_release);
        for (auto& reader : readers)
            reader.join();
        CHECK(torn.load() == 0);
        CHECK(backwards.load() == 0);
        for (std::size_t r = 0; r < readers.size(); ++r)
        {
            CAPTURE(r);
            CHECK(reads[r].load() > 0);
        }
    }

    SECTION("LogRing: 3 producers while the main thread drains, syncs and closes the sink")
    {
        UniqueLeaf leaf("chaos_log");
        const auto logPath = leaf.path() / "chaos.log";
        auto& log = base::Log::instance();
        log.setStderr(false);
        REQUIRE(log.openFile(logPath.string(), 1u << 20));
        std::atomic<int> written{0};
        std::array<std::thread, 3> producers;
        for (int p = 0; p < 3; ++p)
            producers[static_cast<std::size_t>(p)] = std::thread(
                [&log, &written, p]
                {
                    for (int i = 0; i < 400; ++i)
                    {
                        log.write(base::LogLevel::Info, "chaos", "producer %d line %d payload %u", p, i,
                                  static_cast<unsigned>(p * 1000 + i));
                        if ((i % 50) == 0)
                            log.realtime(base::LogLevel::Warn, "chaosrt", "rt %d %d", p, i);
                        written.fetch_add(1, std::memory_order_relaxed);
                        if ((i & 31) == 0)
                            std::this_thread::yield();
                    }
                });
        for (int step = 0; step < 20; ++step)
        {
            (void)log.drainRealtime();
            log.syncIfDirty();
            std::this_thread::yield();
        }
        for (int spin = 0; written.load(std::memory_order_relaxed) < 64 && spin < 1'000'000; ++spin)
            std::this_thread::yield();
        log.sync();
        log.closeFiles(); // concurrent with the producers: their next writes have no sink
        for (auto& producer : producers)
            producer.join();
        (void)log.drainRealtime();
        log.closeFiles();
        log.setStderr(true);
        CHECK(written.load() == 3 * 400);
        std::error_code ec;
        const auto size = std::filesystem::file_size(logPath, ec);
        CHECK_FALSE(ec);
        CHECK(size > 0);
    }
}
