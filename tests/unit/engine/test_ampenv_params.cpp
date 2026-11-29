// The env.* catalogue rows (UID-200/201; ENV-005/010/011; CC 26–29), their lock slots and model scales (EnvTime's
// stored ↔ index conversion), and the engine's ParamId → field mapping and applyParam.
#include "engine/mod/AmpEnvelopeParams.h"
#include "model/EnvTime.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <string>

using params::ParamId;
using engine::mod::AmpEnvField;

TEST_CASE("ampenv.params: catalogue rows, defaults, CCs, locks and fields", "[ampenv]")
{
    struct Row
    {
        ParamId id;
        AmpEnvField field;
        double max, def;
        int cc, lock; // lock: model::LockSlot, −1 = not lockable
    };
    namespace m = engine::mod;
    const Row rows[] = {
        {ParamId::EnvVelocity, AmpEnvField::Velocity, 127, 127, 26, m::kLockSlotVelocity},
        {ParamId::EnvAttack, AmpEnvField::Attack, 127, 0, 27, m::kLockSlotAttack},
        {ParamId::EnvHold, AmpEnvField::Hold, 128, 128, 28, m::kLockSlotHold},
        {ParamId::EnvRelease, AmpEnvField::Release, 128, 0, 29, m::kLockSlotRelease},
        {ParamId::EnvSync, AmpEnvField::Sync, 1, 0, -1, -1},
        {ParamId::EnvAttackCurve, AmpEnvField::AttackCurve, 1, 0, -1, -1},
        {ParamId::EnvReleaseCurve, AmpEnvField::ReleaseCurve, 1, 0, -1, -1},
        {ParamId::EnvRetrigger, AmpEnvField::Retrigger, 1, 0, -1, -1},
        {ParamId::EnvBypass, AmpEnvField::Bypass, 1, 0, -1, -1},
        {ParamId::EnvVelocitySensitive, AmpEnvField::VelocitySensitive, 1, 1, -1, -1},
    };
    for (const auto& r : rows)
    {
        const auto& s = params::spec(r.id);
        INFO(std::string(s.key));
        CHECK(engine::mod::ampEnvFieldOf(r.id) == r.field);
        CHECK(s.maxValue == r.max);
        CHECK(s.defaultValue == r.def);
        CHECK(s.midiCc == r.cc);
        CHECK(s.scope == params::ParamScope::Track);
        CHECK(s.has(params::kLockable) == (r.lock >= 0));
        if (r.lock >= 0)
        {
            REQUIRE(s.lockSlot.has_value());
            CHECK(static_cast<int>(*s.lockSlot) == r.lock);
        }
    }
    CHECK(params::spec(ParamId::EnvVelocity).has(params::kStripTarget));
    CHECK(engine::mod::ampEnvFieldOf(ParamId::PlaybackPitch) == AmpEnvField::Count);
    // The defaults of the block are the catalogue's (ENV-011).
    const engine::mod::AmpEnvParams p;
    CHECK(p.velocity == 127);
    CHECK(p.attack == 0);
    CHECK(p.hold == 128);
    CHECK(p.release == 0);
    CHECK(p.velocitySensitive);
}

TEST_CASE("ampenv.params: the catalogue's model scales are EnvTime's stored values", "[ampenv]")
{
    using model::ampenv::EnvStage;
    const struct
    {
        ParamId id;
        EnvStage stage;
    } rows[] = {{ParamId::EnvAttack, EnvStage::Attack}, {ParamId::EnvHold, EnvStage::Hold},
                {ParamId::EnvRelease, EnvStage::Release}};
    for (const auto& r : rows)
    {
        const auto& s = params::spec(r.id);
        for (int i = 0; i <= static_cast<int>(s.maxValue); ++i)
            CHECK(static_cast<double>(i) * s.modelScale
                  == Catch::Approx(model::ampenv::storedFromIndex(r.stage, static_cast<std::uint8_t>(i))).margin(1e-12));
    }
}

TEST_CASE("ampenv.params: applyParam writes parameter values into the block", "[ampenv]")
{
    using namespace engine::mod;
    AmpEnvParams p;
    CHECK_FALSE(applyParam(p, AmpEnvField::Hold, 128));
    CHECK(applyParam(p, AmpEnvField::Hold, 40.4f));
    CHECK(p.hold == 40);
    CHECK(applyParam(p, AmpEnvField::Attack, 300));
    CHECK(p.attack == 127);
    CHECK(applyParam(p, AmpEnvField::Release, 999));
    CHECK(p.release == 128);
    CHECK(applyParam(p, AmpEnvField::Velocity, 64));
    CHECK(p.velocity == 64);
    CHECK(applyParam(p, AmpEnvField::ReleaseCurve, 1));
    CHECK(p.releaseCurve == EnvCurve::Curve);
    CHECK(applyParam(p, AmpEnvField::VelocitySensitive, 0));
    CHECK_FALSE(p.velocitySensitive);
    CHECK(applyParam(p, AmpEnvField::Sync, 1));
    CHECK(applyParam(p, AmpEnvField::Retrigger, 1));
    CHECK(applyParam(p, AmpEnvField::Bypass, 1));
    CHECK(p.sync);
    CHECK(p.retrigger);
    CHECK(p.bypass);
    CHECK_FALSE(applyParam(p, AmpEnvField::Count, 1));
}
