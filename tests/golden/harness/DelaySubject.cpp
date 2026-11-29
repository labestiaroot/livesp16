// fx.delay: a registered effect (the Insert Delay "delay", the Send/Master Delay "delayBus") built from its
// EffectDescriptor and wrapped in fx::FxShell with the descriptor's shell policy, in a
// chosen slot kind and the Reference quirk profile (FX-052), with a tempo feed — against the research model run by
// tools/golden-gen/goldenlib/delayrun.py, which documents the case parameters:
//   {"effect": id, "slot": "insert"|"send"|"master", "fs": Hz, "bpm": BPM, "init": {"k": v}, "options": {"i": n},
//    "activate": bool,
//    "events": [{"block", "k", "v"} | {"block", "option", "value"} | {"block", "op": "activate"|"stop"} |
//               {"block", "bpm"}]}
// The knobs start at the descriptor's ParamSpec defaults of the slot kind (fx::effectParams), then "init". The
// tempo is ProcessContext::bpm (the processors' parameter-7 feed, F017), as given (the processor clamps to 1…999).
#include "Subject.h"

#include "fx/Knobs.h"
#include "fx/EffectRegistry.h"
#include "fx/FxShell.h"

#include <cstdlib>
#include <cstring>
#include <memory>

namespace golden
{
namespace
{
using namespace ::fx;

struct Event
{
    int block = 0, what = 0; // 0 knob, 1 option, 2 activate, 3 stop, 4 bpm
    int index = 0;
    float value = 0.0f;
    double bpm = 120.0;
};

class DelaySubject final : public Subject
{
public:
    std::string configure(const GoldenCase& c) override
    {
        const auto& p = c.params;
        const auto id = p["effect"].str();
        const auto* d = EffectRegistry::builtin().find(id);
        if (d == nullptr || d->create == nullptr)
            return "fx.delay: no registered effect '" + id + "'";
        if (c.inputNames.size() != 2 || c.outputNames.size() != 2)
            return "fx.delay needs 2 inputs and 2 outputs (L, R)";
        const auto slot = p["slot"].isNull() ? std::string("insert") : p["slot"].str();
        SlotKind kind = SlotKind::Insert;
        std::uint8_t slotBit = fx::kSlotInsert;
        if (slot == "send")
        {
            kind = SlotKind::Send;
            slotBit = fx::kSlotSend;
        }
        else if (slot == "master")
        {
            kind = SlotKind::Master;
            slotBit = fx::kSlotMaster;
        }
        else if (slot != "insert")
            return "fx.delay: slot must be insert, send or master";
        if (! allows(d->slots, kind))
            return "fx.delay: '" + id + "' is not allowed in slot " + slot;
        const double fs = p["fs"].isNull() ? c.sampleRate : static_cast<double>(p["fs"]);
        effect_ = d->create();
        effect_->prepare(fs, base::kBlockFrames);
        shell_.prepare(*effect_, d->shell, fs, kind, copyL_, copyR_);
        shell_.setQuirkProfile(kQuirkProfileReference);
        honourSkip_ = kind != SlotKind::Send; // the Send processor activates without the skip (reference)
        ctx_ = ProcessContext{fs, p["bpm"].isNull() ? 120.0 : static_cast<double>(p["bpm"]), false, 0u, {}, 0};
        ctx_.triggerOffset.fill(-1);
        float init[6]{};
        if (const auto* set = fx::effectParams(id))
            for (const auto& def : set->params)
                if (def.k >= 0 && def.k < 6)
                    init[def.k] = fx::defaultFor(def, slotBit);
        if (auto* o = p["init"].objectOrNull())
            for (const auto& kv : o->members())
                init[std::atoi(kv.first.c_str())] = static_cast<float>(static_cast<double>(kv.second));
        for (int k = 0; k < 6; ++k)
            shell_.setParam(k, init[k]);
        if (auto* o = p["options"].objectOrNull())
            for (const auto& kv : o->members())
                shell_.setOption(std::atoi(kv.first.c_str()), static_cast<int>(kv.second));
        events_.clear();
        if (auto* ev = p["events"].arrayOrNull())
            for (auto& e : *ev)
            {
                Event x;
                x.block = static_cast<int>(e["block"]);
                if (e.has("op"))
                    x.what = e["op"].str() == "activate" ? 2 : 3;
                else if (e.has("bpm"))
                {
                    x.what = 4;
                    x.bpm = static_cast<double>(e["bpm"]);
                }
                else if (e.has("k"))
                {
                    x.index = static_cast<int>(e["k"]);
                    x.value = static_cast<float>(static_cast<double>(e["v"]));
                }
                else
                {
                    x.what = 1;
                    x.index = static_cast<int>(e["option"]);
                    x.value = static_cast<float>(static_cast<int>(e["value"]));
                }
                events_.push_back(x);
            }
        if (p["activate"].isNull() || static_cast<bool>(p["activate"]))
            shell_.activate(honourSkip_);
        return {};
    }
    bool injectFault(Fault f) noexcept override
    {
        fault_ = f;
        return f == Fault::None || f == Fault::Gain;
    }
    void process(int block, const float* const* in, float* const* out) noexcept override
    {
        for (const auto& e : events_)
        {
            if (e.block != block)
                continue;
            switch (e.what)
            {
            case 0:
                shell_.setParam(e.index, e.value);
                break;
            case 1:
                shell_.setOption(e.index, static_cast<int>(e.value));
                break;
            case 2:
                shell_.activate(honourSkip_);
                break;
            case 3:
                shell_.stop();
                break;
            default:
                ctx_.bpm = e.bpm;
                break;
            }
        }
        std::memcpy(out[0], in[0], sizeof(float) * base::kBlockFrames);
        std::memcpy(out[1], in[1], sizeof(float) * base::kBlockFrames);
        shell_.process(out[0], out[1], ctx_);
        if (fault_ == Fault::Gain)
            for (int i = 0; i < base::kBlockFrames; ++i)
            {
                out[0][i] *= kFaultGainScale;
                out[1][i] *= kFaultGainScale;
            }
    }

private:
    std::unique_ptr<EffectBase> effect_;
    FxShell shell_;
    ProcessContext ctx_{};
    std::vector<Event> events_;
    bool honourSkip_ = true;
    Fault fault_ = Fault::None;
    alignas(16) float copyL_[base::kBlockFrames]{};
    alignas(16) float copyR_[base::kBlockFrames]{};
};
} // namespace

std::unique_ptr<Subject> makeDelaySubject()
{
    return std::make_unique<DelaySubject>();
}
} // namespace golden
