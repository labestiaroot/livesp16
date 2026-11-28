// Test helpers for the CLAP host: a stand-in audio thread (a worker marked real-time, so the allocation hook of
// APP_RT_CHECKS aborts on any allocation in the audio path), the fixture paths, block rendering.
#pragma once

#include "base/rt/RealtimeContract.h"
#include "engine/BlockContext.h"
#include "plugin/clap/DsoRegistry.h"
#include "plugin/clap/Instance.h"
#include "plugin/scan/Scanner.h"

#include "fixtures/clap/FixtureIntrospect.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>

namespace plugintest
{
// The probe child the scanner runs. Under user-mode emulation (scripts/armel-check.sh sets LIVESP16_QEMU and
// LIVESP16_QEMU_SYSROOT) a child cannot exec an ARM binary by itself: it runs through the emulator.
inline void setProbe(plugin::scan::ScanOptions& o, const char* tool)
{
    o.probeExe = tool;
    const char* qemu = std::getenv("LIVESP16_QEMU");
    const char* sysroot = std::getenv("LIVESP16_QEMU_SYSROOT");
    if (qemu != nullptr && *qemu != 0 && sysroot != nullptr)
    {
        o.probeExe = qemu;
        o.probeArgs = {"-L", sysroot, tool, plugin::scan::kProbeFlag};
    }
}

inline std::string fixture(const char* name) { return std::string(CLAP_FIXTURE_DIR) + "/" + name; }
inline std::string effectFixture() { return fixture("clap_effect_fixture.clap"); }
inline std::string behaviourFixture() { return fixture("clap_behaviour_fixture.clap"); }

// Runs jobs one at a time on its own thread (the audio thread of the test), synchronously.
class AudioThread
{
public:
    AudioThread()
        : thread_([this] {
              base::rt::ScopedRealtimeThread rt;
              std::unique_lock lock(m_);
              for (;;)
              {
                  cv_.wait(lock, [this] { return job_ != nullptr || quit_; });
                  if (quit_)
                      return;
                  (*job_)();
                  job_ = nullptr;
                  cv_.notify_all();
              }
          })
    {
    }
    ~AudioThread()
    {
        {
            std::lock_guard lock(m_);
            quit_ = true;
        }
        cv_.notify_all();
        thread_.join();
    }
    void run(const std::function<void()>& fn)
    {
        std::unique_lock lock(m_);
        job_ = &fn;
        cv_.notify_all();
        cv_.wait(lock, [this] { return job_ == nullptr; });
    }

private:
    std::mutex m_;
    std::condition_variable cv_;
    const std::function<void()>* job_ = nullptr;
    bool quit_ = false;
    std::thread thread_;
};

struct Block
{
    alignas(16) std::array<float, engine::kBlockFrames> l {}, r {};
    bool wrote = false;
    float peak() const
    {
        float p = 0.0f;
        for (int i = 0; i < engine::kBlockFrames; ++i)
            p = std::max(p, std::max(std::fabs(l[static_cast<std::size_t>(i)]), std::fabs(r[static_cast<std::size_t>(i)])));
        return p;
    }
};

inline engine::notes::NoteEvent note(engine::notes::NoteKind kind, int frame, int key, int velocity,
                                     std::int32_t noteId)
{
    engine::notes::NoteEvent e;
    e.kind = kind;
    e.frame = static_cast<std::uint8_t>(frame);
    e.semitones = static_cast<std::int8_t>(key - 60);
    e.key = static_cast<std::uint8_t>(key);
    e.velocity = static_cast<std::uint8_t>(velocity);
    e.noteId = noteId;
    return e;
}

inline std::string exampleSynth() { return fixture("sp16_example_synth.clap"); }

// One instrument instance, activated at 44.1 kHz, rendered block by block on its own audio thread.
struct Hosted
{
    plugin::clap::DsoRegistry reg;
    AudioThread audio;
    std::unique_ptr<plugin::clap::Instance> inst;
    engine::BlockContext ctx {};

    Hosted(const std::string& path, const char* id)
    {
        auto r = plugin::clap::Instance::create(reg, path, id, plugin::clap::Role::Instrument);
        if (! r)
            throw std::runtime_error(r.error().message);
        inst = std::move(r.value());
        if (! inst->activate(44100.0))
            throw std::runtime_error("activate failed");
    }
    bool block(std::initializer_list<engine::notes::NoteEvent> events, Block& out)
    {
        out = Block {};
        audio.run([&] {
            for (const auto& e : events)
                inst->pushNote(e);
            out.wrote = inst->process(ctx, nullptr, nullptr, out.l.data(), out.r.data());
        });
        return out.wrote;
    }
    bool block()
    {
        Block scratch;
        return block({}, scratch);
    }
};

inline bool sameBlock(const Block& a, const Block& b)
{
    return std::memcmp(a.l.data(), b.l.data(), sizeof(float) * a.l.size()) == 0 &&
           std::memcmp(a.r.data(), b.r.data(), sizeof(float) * a.r.size()) == 0;
}

inline FixtureIntrospect& introspect(const plugin::clap::Instance& i)
{
    return *static_cast<FixtureIntrospect*>(const_cast<void*>(i.extension(FIXTURE_EXT_INTROSPECT)));
}
} // namespace plugintest
