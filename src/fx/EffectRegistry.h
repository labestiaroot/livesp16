// The effect registry (UID-215/216): every effect defines its EffectDescriptor in its own file (fx/effects/<Name>.cpp,
// declared in fx/effects/Effects.h); builtin() lists them explicitly (EffectRegistry.cpp: no static registration).
// The SELECT FX grid, panel, p-locks, LFO targets and MIDI CCs follow from it. Data only. Built on first use on the
// message thread; read-only afterwards and never touched by the audio thread (the FX bank builds every effect
// instance at start-up, threading.md "Effect types do not allocate on change"). Tests may build their own registry.
//
// This file provides registration and lookup; EffectRegistryOrder.h adds the reference slot orders (listFor).
#pragma once

#include "fx/EffectDescriptor.h"

#include <string_view>
#include <vector>

namespace fx
{
class EffectRegistry
{
public:
    static EffectRegistry& builtin(); // the built-in effects (EffectRegistry.cpp)

    // False on an empty or duplicate id (the descriptor is ignored; the error is listed by errors()).
    bool add(const EffectDescriptor& d)
    {
        if (d.id.empty() || find(d.id) != nullptr)
        {
            errors_.push_back(d.id); // rt-ok: start-up registration, main thread
            return false;
        }
        effects_.push_back(d); // rt-ok: start-up registration, main thread
        return true;
    }
    const EffectDescriptor* find(std::string_view id) const noexcept
    {
        for (const auto& e : effects_)
            if (e.id == id)
                return &e;
        return nullptr;
    }
    const std::vector<EffectDescriptor>& all() const noexcept { return effects_; } // registration order
    const std::vector<std::string_view>& errors() const noexcept { return errors_; }

private:
    std::vector<EffectDescriptor> effects_;
    std::vector<std::string_view> errors_;
};
} // namespace fx
