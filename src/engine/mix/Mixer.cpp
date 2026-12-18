#include "engine/mix/Mixer.h"

#include <algorithm>
#include <bit>

#include "base/simd/F32x4.h"
#include "dsp/BlockOps.h"
#include "dsp/GainLaw.h"
#include "engine/afs/AnalogFilterSlot.h"
#include "engine/fx/FxSlotBank.h"
#include "engine/fx/SidechainGraph.h"
#include "engine/mix/TrackSlot.h"
#include "engine/parallel/ForkJoin.h"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

namespace engine::mix
{
namespace
{
constexpr int kN = kBlockFrames;

int roundIndex(float v) noexcept
{
    if (! (v == v)) // NaN
        return 0;
    return static_cast<int>(v < 0.0f ? v - 0.5f : v + 0.5f);
}

int clampi(int v, int lo, int hi) noexcept { return v < lo ? lo : (v > hi ? hi : v); }

// Linear balance (track_mix.pan_gains, F097): 0 dB in the centre, no cross-feed.
void panGains(int p, float& l, float& r) noexcept
{
    l = r = 1.0f;
    if (p < 0)
        r = static_cast<float>(p + 64) * 0.015625f;
    else if (p > 0)
        l = static_cast<float>(64 - p) * 0.015625f;
}

float faderGain(int index) noexcept { return dsp::GainLaw::masterGain(index); }
float sendGain(int index) noexcept { return dsp::GainLaw::sendGain(index); } // 127 → 1.0, 100 → 0.5

StripParams sanitise(StripParams p) noexcept
{
    p.volume = static_cast<std::uint8_t>(p.volume > 127 ? 127 : p.volume);
    p.send = static_cast<std::uint8_t>(p.send > 127 ? 127 : p.send);
    p.sendB = static_cast<std::uint8_t>(p.sendB > 127 ? 127 : p.sendB);
    p.pan = static_cast<std::int8_t>(clampi(p.pan, -64, 64));
    p.sendChannel = static_cast<std::uint8_t>(p.sendChannel > 1 ? 1 : p.sendChannel);
    return p;
}

RackBusParams sanitiseRack(RackBusParams p) noexcept
{
    p.volume = static_cast<std::uint8_t>(p.volume > 127 ? 127 : p.volume);
    p.send = static_cast<std::uint8_t>(p.send > 127 ? 127 : p.send);
    p.sendB = static_cast<std::uint8_t>(p.sendB > 127 ? 127 : p.sendB);
    p.pan = static_cast<std::int8_t>(clampi(p.pan, -64, 64));
    return p;
}

void sanitizeChannel(float* x, int n) noexcept
{
    using base::simd::F32x4;
    using base::simd::M32x4;
    const F32x4 lo = F32x4::splat(base::kDenormalThreshold);
    const F32x4 hi = F32x4::splat(std::numeric_limits<float>::max());
    const F32x4 zero = F32x4::zero();
    const int body = n - n % 4;
    for (int i = 0; i < body; i += 4)
    {
        const F32x4 v = F32x4::load(x + i);
        const F32x4 a = abs(v);
        const M32x4 ok = greaterEqual(a, lo) & lessEqual(a, hi);
        select(ok, v, zero).store(x + i);
    }
    for (int i = body; i < n; ++i)
    {
        const float v = x[i];
        const float a = v < 0.0f ? -v : v;
        x[i] = (a >= base::kDenormalThreshold && a <= std::numeric_limits<float>::max()) ? v : 0.0f;
    }
}

void sanitizeBlock(float* l, float* r, int n) noexcept
{
    sanitizeChannel(l, n);
    sanitizeChannel(r, n);
}

// dst = src × ramp (in place when dst == src); skips the multiply when the ramp is idle at exactly 1.
void applyGain(GainRamp& g, float* gainBuf, float* dstL, float* dstR, const float* srcL, const float* srcR) noexcept
{
    if (g.idle())
    {
        const float v = g.current();
        if (v == 1.0f)
        {
            if (dstL != srcL)
            {
                std::memcpy(dstL, srcL, sizeof(float) * kN);
                std::memcpy(dstR, srcR, sizeof(float) * kN);
            }
            return;
        }
        dsp::scale(dstL, srcL, v, kN);
        dsp::scale(dstR, srcR, v, kN);
        return;
    }
    g.fill(gainBuf, kN);
    if (dstL != srcL)
    {
        std::memcpy(dstL, srcL, sizeof(float) * kN);
        std::memcpy(dstR, srcR, sizeof(float) * kN);
    }
    dsp::multiply(dstL, gainBuf, kN);
    dsp::multiply(dstR, gainBuf, kN);
}

void storeMeter(MeterBlock& m, int index, const kernels::StereoMeter& v) noexcept
{
    m.peak[index][0] = v.peakL;
    m.peak[index][1] = v.peakR;
    m.sumSq[index][0] = v.sumL;
    m.sumSq[index][1] = v.sumR;
    if (v.peakL >= 1.0f || v.peakR >= 1.0f)
        m.clip |= 1u << index;
}

void computeSendBTap(const StereoBlock& src, StereoBlock& dst, const float* muteGain, bool rampPan,
                     const float* panLGain, const float* panRGain, float constPanL, float constPanR,
                     GainRamp& sendBRamp) noexcept
{
    alignas(16) float sbGain[kN];
    const bool sbRamp = ! sendBRamp.idle();
    if (sbRamp)
        sendBRamp.fill(sbGain, kN);
    const float sbConst = sendBRamp.current();

    using base::simd::F32x4;
    using base::simd::M32x4;
    const F32x4 lo = F32x4::splat(base::kDenormalThreshold);
    const F32x4 hi = F32x4::splat(std::numeric_limits<float>::max());
    const F32x4 zero = F32x4::zero();
    const F32x4 cpl = F32x4::splat(constPanL);
    const F32x4 cpr = F32x4::splat(constPanR);
    const F32x4 csb = F32x4::splat(sbConst);

    for (int i = 0; i < kN; i += 4)
    {
        F32x4 xl = F32x4::load(src.l + i);
        F32x4 xr = F32x4::load(src.r + i);
        const F32x4 al = abs(xl);
        const F32x4 ar = abs(xr);
        const M32x4 okl = (greaterEqual(al, lo) & lessEqual(al, hi)) | lessEqual(al, zero);
        const M32x4 okr = (greaterEqual(ar, lo) & lessEqual(ar, hi)) | lessEqual(ar, zero);
        xl = select(okl, xl, zero) * (rampPan ? F32x4::load(panLGain + i) : cpl);
        xr = select(okr, xr, zero) * (rampPan ? F32x4::load(panRGain + i) : cpr);
        if (muteGain != nullptr)
        {
            const F32x4 mg = F32x4::load(muteGain + i);
            xl = xl * mg;
            xr = xr * mg;
        }
        const F32x4 gs = sbRamp ? F32x4::load(sbGain + i) : csb;
        (xl * gs).store(dst.l + i);
        (xr * gs).store(dst.r + i);
    }
}
} // namespace

// ---- SoftLimiter ----

SoftLimiter::SoftLimiter() noexcept
{
    const double t = std::pow(10.0, -3.0 / 20.0);
    const double c = std::pow(10.0, -0.3 / 20.0);
    threshold_ = static_cast<float>(t);
    ceiling_ = static_cast<float>(c);
    if (static_cast<double>(ceiling_) > c)
        ceiling_ = std::nextafter(ceiling_, 0.0f); // the ceiling is never above −0.3 dBFS
    const double d = c - static_cast<double>(threshold_);
    scale_ = static_cast<float>(kTable / static_cast<double>(kRange) / d);
    for (int k = 0; k <= kTable; ++k)
    {
        const double u = k * static_cast<double>(kRange) / kTable;
        const float y = static_cast<float>(static_cast<double>(threshold_) + d * std::tanh(u));
        table_[k] = y < ceiling_ ? y : ceiling_;
    }
}

float SoftLimiter::shape(float x) const noexcept
{
    const float a = x < 0.0f ? -x : x;
    if (! (a > threshold_))
        return x;
    float u = (a - threshold_) * scale_;
    u = u < static_cast<float>(kTable) ? u : static_cast<float>(kTable);
    int i = static_cast<int>(u);
    i = i < kTable - 1 ? i : kTable - 1;
    const float f = u - static_cast<float>(i);
    const float t0 = table_[i], t1 = table_[i + 1];
    float y = t0 + f * (t1 - t0);
    y = y < ceiling_ ? y : ceiling_;
    return x < 0.0f ? -y : y;
}

void SoftLimiter::processChannel(float* x, int n) const noexcept
{
    if (dsp::peakAbs(x, n) <= threshold_)
        return; // transparent below −3 dBFS: nothing to do (the usual block)
    for (int i = 0; i < n; ++i)
        x[i] = shape(x[i]);
}

void SoftLimiter::process(float* l, float* r, int n) noexcept
{
    processChannel(l, n);
    processChannel(r, n);
}

// Precomputed IEEE-754 bit patterns for outputTrimGain(0..1023), matching
// static_cast<float>(std::pow(10.0, (-60.0 + (i - 1) * (60.0 / 1022.0)) / 20.0)) in .rodata with zero
// runtime initialization guards.
inline constexpr std::array<std::uint32_t, 1024> kOutputTrimBits {{
    0x00000000u, 0x3a83126fu, 0x3a83f5ffu, 0x3a84db1bu, 0x3a85c1c4u, 0x3a86a9feu, 0x3a8793cbu, 0x3a887f2eu,
    0x3a896c2au, 0x3a8a5ac1u, 0x3a8b4af6u, 0x3a8c3cccu, 0x3a8d3046u, 0x3a8e2567u, 0x3a8f1c32u, 0x3a9014a9u,
    0x3a910ecfu, 0x3a920aa8u, 0x3a930836u, 0x3a94077cu, 0x3a95087du, 0x3a960b3du, 0x3a970fbeu, 0x3a981603u,
    0x3a991e0fu, 0x3a9a27e6u, 0x3a9b338bu, 0x3a9c4100u, 0x3a9d5048u, 0x3a9e6168u, 0x3a9f7462u, 0x3aa0893au,
    0x3aa19ff2u, 0x3aa2b88eu, 0x3aa3d311u, 0x3aa4ef7fu, 0x3aa60ddbu, 0x3aa72e27u, 0x3aa85069u, 0x3aa974a2u,
    0x3aaa9ad6u, 0x3aabc30au, 0x3aaced3fu, 0x3aae197bu, 0x3aaf47bfu, 0x3ab07811u, 0x3ab1aa73u, 0x3ab2dee8u,
    0x3ab41575u, 0x3ab54e1eu, 0x3ab688e5u, 0x3ab7c5cfu, 0x3ab904dfu, 0x3aba4619u, 0x3abb8980u, 0x3abccf19u,
    0x3abe16e8u, 0x3abf60efu, 0x3ac0ad34u, 0x3ac1fbb9u, 0x3ac34c83u, 0x3ac49f96u, 0x3ac5f4f6u, 0x3ac74ca6u,
    0x3ac8a6abu, 0x3aca0309u, 0x3acb61c3u, 0x3accc2dfu, 0x3ace265fu, 0x3acf8c49u, 0x3ad0f4a0u, 0x3ad25f69u,
    0x3ad3cca8u, 0x3ad53c61u, 0x3ad6ae98u, 0x3ad82352u, 0x3ad99a93u, 0x3adb145fu, 0x3adc90bcu, 0x3ade0fadu,
    0x3adf9137u, 0x3ae1155eu, 0x3ae29c27u, 0x3ae42596u, 0x3ae5b1b1u, 0x3ae7407bu, 0x3ae8d1fau, 0x3aea6631u,
    0x3aebfd27u, 0x3aed96dfu, 0x3aef335eu, 0x3af0d2aau, 0x3af274c7u, 0x3af419b9u, 0x3af5c186u, 0x3af76c34u,
    0x3af919c6u, 0x3afaca41u, 0x3afc7dacu, 0x3afe340bu, 0x3affed62u, 0x3b00d4dcu, 0x3b01b489u, 0x3b0295bau,
    0x3b037872u, 0x3b045cb3u, 0x3b054281u, 0x3b0629deu, 0x3b0712cdu, 0x3b07fd50u, 0x3b08e96au, 0x3b09d71eu,
    0x3b0ac66fu, 0x3b0bb75fu, 0x3b0ca9f2u, 0x3b0d9e29u, 0x3b0e9409u, 0x3b0f8b94u, 0x3b1084ccu, 0x3b117fb5u,
    0x3b127c52u, 0x3b137aa5u, 0x3b147ab2u, 0x3b157c7bu, 0x3b168004u, 0x3b178550u, 0x3b188c61u, 0x3b19953bu,
    0x3b1a9fe1u, 0x3b1bac55u, 0x3b1cba9cu, 0x3b1dcab8u, 0x3b1edcadu, 0x3b1ff07du, 0x3b21062cu, 0x3b221dbdu,
    0x3b233733u, 0x3b245292u, 0x3b256fddu, 0x3b268f18u, 0x3b27b045u, 0x3b28d368u, 0x3b29f885u, 0x3b2b1f9eu,
    0x3b2c48b8u, 0x3b2d73d6u, 0x3b2ea0fbu, 0x3b2fd02bu, 0x3b310169u, 0x3b3234b9u, 0x3b336a1fu, 0x3b34a19eu,
    0x3b35db3au, 0x3b3716f6u, 0x3b3854d6u, 0x3b3994deu, 0x3b3ad712u, 0x3b3c1b76u, 0x3b3d620cu, 0x3b3eaadau,
    0x3b3ff5e2u, 0x3b414329u, 0x3b4292b3u, 0x3b43e483u, 0x3b45389eu, 0x3b468f07u, 0x3b47e7c3u, 0x3b4942d5u,
    0x3b4aa042u, 0x3b4c000eu, 0x3b4d623cu, 0x3b4ec6d1u, 0x3b502dd2u, 0x3b519741u, 0x3b530324u, 0x3b54717fu,
    0x3b55e256u, 0x3b5755aeu, 0x3b58cb8au, 0x3b5a43efu, 0x3b5bbee1u, 0x3b5d3c66u, 0x3b5ebc81u, 0x3b603f37u,
    0x3b61c48cu, 0x3b634c85u, 0x3b64d727u, 0x3b666476u, 0x3b67f476u, 0x3b69872du, 0x3b6b1ca0u, 0x3b6cb4d2u,
    0x3b6e4fc9u, 0x3b6fed89u, 0x3b718e18u, 0x3b73317au, 0x3b74d7b4u, 0x3b7680ccu, 0x3b782cc5u, 0x3b79dba5u,
    0x3b7b8d71u, 0x3b7d422fu, 0x3b7ef9e3u, 0x3b805a49u, 0x3b813921u, 0x3b82197cu, 0x3b82fb5cu, 0x3b83dec4u,
    0x3b84c3b8u, 0x3b85aa38u, 0x3b869249u, 0x3b877bedu, 0x3b886727u, 0x3b8953f9u, 0x3b8a4266u, 0x3b8b3271u,
    0x3b8c241cu, 0x3b8d176cu, 0x3b8e0c62u, 0x3b8f0301u, 0x3b8ffb4cu, 0x3b90f546u, 0x3b91f0f3u, 0x3b92ee54u,
    0x3b93ed6du, 0x3b94ee41u, 0x3b95f0d3u, 0x3b96f526u, 0x3b97fb3du, 0x3b99031bu, 0x3b9a0cc3u, 0x3b9b1838u,
    0x3b9c257eu, 0x3b9d3497u, 0x3b9e4587u, 0x3b9f5851u, 0x3ba06cf7u, 0x3ba1837fu, 0x3ba29be9u, 0x3ba3b63bu,
    0x3ba4d276u, 0x3ba5f0a0u, 0x3ba710b9u, 0x3ba832c8u, 0x3ba956cdu, 0x3baa7cceu, 0x3baba4cdu, 0x3baccecfu,
    0x3badfad5u, 0x3baf28e4u, 0x3bb05900u, 0x3bb18b2cu, 0x3bb2bf6bu, 0x3bb3f5c2u, 0x3bb52e33u, 0x3bb668c3u,
    0x3bb7a575u, 0x3bb8e44du, 0x3bba254eu, 0x3bbb687du, 0x3bbcadddu, 0x3bbdf571u, 0x3bbf3f3fu, 0x3bc08b49u,
    0x3bc1d993u, 0x3bc32a22u, 0x3bc47cf9u, 0x3bc5d21du, 0x3bc72991u, 0x3bc88359u, 0x3bc9df79u, 0x3bcb3df6u,
    0x3bcc9ed3u, 0x3bce0215u, 0x3bcf67c0u, 0x3bd0cfd8u, 0x3bd23a61u, 0x3bd3a75fu, 0x3bd516d7u, 0x3bd688cdu,
    0x3bd7fd46u, 0x3bd97445u, 0x3bdaedcfu, 0x3bdc69e8u, 0x3bdde896u, 0x3bdf69dcu, 0x3be0edbeu, 0x3be27443u,
    0x3be3fd6du, 0x3be58942u, 0x3be717c6u, 0x3be8a8feu, 0x3bea3ceeu, 0x3bebd39cu, 0x3bed6d0cu, 0x3bef0943u,
    0x3bf0a845u, 0x3bf24a18u, 0x3bf3eec1u, 0x3bf59644u, 0x3bf740a6u, 0x3bf8edecu, 0x3bfa9e1bu, 0x3bfc5139u,
    0x3bfe074bu, 0x3bffc055u, 0x3c00be2eu, 0x3c019db4u, 0x3c027ebdu, 0x3c03614du, 0x3c044566u, 0x3c052b0cu,
    0x3c061240u, 0x3c06fb06u, 0x3c07e55fu, 0x3c08d150u, 0x3c09bedau, 0x3c0aae01u, 0x3c0b9ec7u, 0x3c0c912fu,
    0x3c0d853bu, 0x3c0e7af0u, 0x3c0f724fu, 0x3c106b5bu, 0x3c116618u, 0x3c126288u, 0x3c1360afu, 0x3c14608fu,
    0x3c15622bu, 0x3c166586u, 0x3c176aa3u, 0x3c187186u, 0x3c197a32u, 0x3c1a84a8u, 0x3c1b90eeu, 0x3c1c9f05u,
    0x3c1daef1u, 0x3c1ec0b5u, 0x3c1fd455u, 0x3c20e9d3u, 0x3c220133u, 0x3c231a78u, 0x3c2435a5u, 0x3c2552beu,
    0x3c2671c6u, 0x3c2792c0u, 0x3c28b5b0u, 0x3c29da99u, 0x3c2b017fu, 0x3c2c2a64u, 0x3c2d554du, 0x3c2e823du,
    0x3c2fb138u, 0x3c30e240u, 0x3c32155au, 0x3c334a8au, 0x3c3481d2u, 0x3c35bb36u, 0x3c36f6bbu, 0x3c383463u,
    0x3c397433u, 0x3c3ab62eu, 0x3c3bfa59u, 0x3c3d40b6u, 0x3c3e8949u, 0x3c3fd417u, 0x3c412124u, 0x3c427073u,
    0x3c43c207u, 0x3c4515e6u, 0x3c466c13u, 0x3c47c492u, 0x3c491f68u, 0x3c4a7c97u, 0x3c4bdc25u, 0x3c4d3e15u,
    0x3c4ea26bu, 0x3c50092cu, 0x3c51725cu, 0x3c52ddffu, 0x3c544c1au, 0x3c55bcb0u, 0x3c572fc6u, 0x3c58a560u,
    0x3c5a1d83u, 0x3c5b9833u, 0x3c5d1574u, 0x3c5e954bu, 0x3c6017bdu, 0x3c619cceu, 0x3c632482u, 0x3c64aedeu,
    0x3c663be7u, 0x3c67cba1u, 0x3c695e12u, 0x3c6af33du, 0x3c6c8b27u, 0x3c6e25d5u, 0x3c6fc34du, 0x3c716393u,
    0x3c7306abu, 0x3c74ac9bu, 0x3c765567u, 0x3c780115u, 0x3c79afa9u, 0x3c7b6129u, 0x3c7d159au, 0x3c7ecd00u,
    0x3c8043b1u, 0x3c812261u, 0x3c820295u, 0x3c82e44du, 0x3c83c78eu, 0x3c84ac59u, 0x3c8592b1u, 0x3c867a99u,
    0x3c876414u, 0x3c884f24u, 0x3c893bccu, 0x3c8a2a0fu, 0x3c8b19f0u, 0x3c8c0b71u, 0x3c8cfe96u, 0x3c8df360u,
    0x3c8ee9d4u, 0x3c8fe1f3u, 0x3c90dbc2u, 0x3c91d742u, 0x3c92d477u, 0x3c93d363u, 0x3c94d40au, 0x3c95d66eu,
    0x3c96da93u, 0x3c97e07cu, 0x3c98e82cu, 0x3c99f1a5u, 0x3c9afcebu, 0x3c9c0a01u, 0x3c9d18ebu, 0x3c9e29abu,
    0x3c9f3c44u, 0x3ca050bau, 0x3ca16710u, 0x3ca27f49u, 0x3ca39969u, 0x3ca4b573u, 0x3ca5d369u, 0x3ca6f351u,
    0x3ca8152cu, 0x3ca938feu, 0x3caa5ecbu, 0x3cab8696u, 0x3cacb063u, 0x3caddc35u, 0x3caf0a0fu, 0x3cb039f5u,
    0x3cb16bebu, 0x3cb29ff4u, 0x3cb3d614u, 0x3cb50e4eu, 0x3cb648a7u, 0x3cb78521u, 0x3cb8c3c1u, 0x3cba048au,
    0x3cbb477fu, 0x3cbc8ca6u, 0x3cbdd401u, 0x3cbf1d94u, 0x3cc06964u, 0x3cc1b773u, 0x3cc307c7u, 0x3cc45a63u,
    0x3cc5af4au, 0x3cc70681u, 0x3cc8600du, 0x3cc9bbf0u, 0x3ccb1a2fu, 0x3ccc7aceu, 0x3ccdddd2u, 0x3ccf433du,
    0x3cd0ab16u, 0x3cd2155fu, 0x3cd3821du, 0x3cd4f154u, 0x3cd66309u, 0x3cd7d740u, 0x3cd94dfdu, 0x3cdac745u,
    0x3cdc431bu, 0x3cddc185u, 0x3cdf4288u, 0x3ce0c626u, 0x3ce24c65u, 0x3ce3d54bu, 0x3ce560dau, 0x3ce6ef18u,
    0x3ce88009u, 0x3cea13b2u, 0x3cebaa19u, 0x3ced4341u, 0x3ceedf2fu, 0x3cf07de8u, 0x3cf21f72u, 0x3cf3c3d0u,
    0x3cf56b08u, 0x3cf7151fu, 0x3cf8c21au, 0x3cfa71fdu, 0x3cfc24cfu, 0x3cfdda93u, 0x3cff934fu, 0x3d00a784u,
    0x3d0186e2u, 0x3d0267c4u, 0x3d034a2cu, 0x3d042e1eu, 0x3d05139bu, 0x3d05faa6u, 0x3d06e343u, 0x3d07cd73u,
    0x3d08b93au, 0x3d09a69bu, 0x3d0a9597u, 0x3d0b8633u, 0x3d0c7870u, 0x3d0d6c52u, 0x3d0e61dbu, 0x3d0f590eu,
    0x3d1051efu, 0x3d114c80u, 0x3d1248c4u, 0x3d1346bdu, 0x3d144670u, 0x3d1547dfu, 0x3d164b0cu, 0x3d174ffcu,
    0x3d1856b0u, 0x3d195f2du, 0x3d1a6975u, 0x3d1b758bu, 0x3d1c8373u, 0x3d1d932fu, 0x3d1ea4c3u, 0x3d1fb832u,
    0x3d20cd80u, 0x3d21e4aeu, 0x3d22fdc2u, 0x3d2418bdu, 0x3d2535a4u, 0x3d265479u, 0x3d277540u, 0x3d2897fdu,
    0x3d29bcb3u, 0x3d2ae364u, 0x3d2c0c16u, 0x3d2d36cau, 0x3d2e6385u, 0x3d2f924au, 0x3d30c31du, 0x3d31f601u,
    0x3d332afau, 0x3d34620bu, 0x3d359b39u, 0x3d36d686u, 0x3d3813f6u, 0x3d39538eu, 0x3d3a9550u, 0x3d3bd941u,
    0x3d3d1f65u, 0x3d3e67bfu, 0x3d3fb253u, 0x3d40ff24u, 0x3d424e38u, 0x3d439f92u, 0x3d44f335u, 0x3d464925u,
    0x3d47a168u, 0x3d48fc00u, 0x3d4a58f2u, 0x3d4bb842u, 0x3d4d19f3u, 0x3d4e7e0bu, 0x3d4fe48du, 0x3d514d7du,
    0x3d52b8e1u, 0x3d5426bau, 0x3d559710u, 0x3d5709e4u, 0x3d587f3du, 0x3d59f71du, 0x3d5b718bu, 0x3d5cee89u,
    0x3d5e6e1du, 0x3d5ff04au, 0x3d617517u, 0x3d62fc86u, 0x3d64869du, 0x3d661360u, 0x3d67a2d4u, 0x3d6934fdu,
    0x3d6ac9e1u, 0x3d6c6183u, 0x3d6dfbe9u, 0x3d6f9918u, 0x3d713914u, 0x3d72dbe3u, 0x3d748188u, 0x3d762a0au,
    0x3d77d56du, 0x3d7983b5u, 0x3d7b34e9u, 0x3d7ce90du, 0x3d7ea026u, 0x3d802d1du, 0x3d810ba6u, 0x3d81ebb2u,
    0x3d82cd43u, 0x3d83b05bu, 0x3d8494feu, 0x3d857b2du, 0x3d8662edu, 0x3d874c3eu, 0x3d883725u, 0x3d8923a4u,
    0x3d8a11bdu, 0x3d8b0173u, 0x3d8bf2cau, 0x3d8ce5c4u, 0x3d8dda63u, 0x3d8ed0abu, 0x3d8fc89fu, 0x3d90c242u,
    0x3d91bd96u, 0x3d92ba9eu, 0x3d93b95du, 0x3d94b9d7u, 0x3d95bc0eu, 0x3d96c005u, 0x3d97c5c0u, 0x3d98cd41u,
    0x3d99d68bu, 0x3d9ae1a3u, 0x3d9bee89u, 0x3d9cfd43u, 0x3d9e0dd3u, 0x3d9f203cu, 0x3da03481u, 0x3da14aa6u,
    0x3da262aeu, 0x3da37c9cu, 0x3da49874u, 0x3da5b639u, 0x3da6d5edu, 0x3da7f795u, 0x3da91b34u, 0x3daa40cdu,
    0x3dab6865u, 0x3dac91fdu, 0x3dadbd9au, 0x3daeeb3fu, 0x3db01af0u, 0x3db14cb0u, 0x3db28082u, 0x3db3b66cu,
    0x3db4ee6fu, 0x3db62890u, 0x3db764d3u, 0x3db8a33au, 0x3db9e3cbu, 0x3dbb2688u, 0x3dbc6b75u, 0x3dbdb296u,
    0x3dbefbf0u, 0x3dc04785u, 0x3dc1955au, 0x3dc2e572u, 0x3dc437d2u, 0x3dc58c7eu, 0x3dc6e378u, 0x3dc83cc7u,
    0x3dc9986du, 0x3dcaf66eu, 0x3dcc56cfu, 0x3dcdb994u, 0x3dcf1ec1u, 0x3dd0865au, 0x3dd1f063u, 0x3dd35ce1u,
    0x3dd4cbd8u, 0x3dd63d4cu, 0x3dd7b141u, 0x3dd927bcu, 0x3ddaa0c1u, 0x3ddc1c55u, 0x3ddd9a7cu, 0x3ddf1b3au,
    0x3de09e95u, 0x3de2248fu, 0x3de3ad2fu, 0x3de53879u, 0x3de6c671u, 0x3de8571bu, 0x3de9ea7eu, 0x3deb809cu,
    0x3ded197cu, 0x3deeb522u, 0x3df05392u, 0x3df1f4d2u, 0x3df398e7u, 0x3df53fd4u, 0x3df6e9a0u, 0x3df89650u,
    0x3dfa45e7u, 0x3dfbf86cu, 0x3dfdade3u, 0x3dff6652u, 0x3e0090dfu, 0x3e017015u, 0x3e0250d0u, 0x3e033310u,
    0x3e0416d9u, 0x3e04fc2eu, 0x3e05e310u, 0x3e06cb84u, 0x3e07b58bu, 0x3e08a129u, 0x3e098e60u, 0x3e0a7d32u,
    0x3e0b6da3u, 0x3e0c5fb6u, 0x3e0d536cu, 0x3e0e48cau, 0x3e0f3fd2u, 0x3e103887u, 0x3e1132ecu, 0x3e122f03u,
    0x3e132cd0u, 0x3e142c56u, 0x3e152d97u, 0x3e163097u, 0x3e173559u, 0x3e183bdfu, 0x3e19442du, 0x3e1a4e47u,
    0x3e1b5a2eu, 0x3e1c67e6u, 0x3e1d7772u, 0x3e1e88d6u, 0x3e1f9c15u, 0x3e20b131u, 0x3e21c82fu, 0x3e22e110u,
    0x3e23fbdau, 0x3e25188fu, 0x3e263731u, 0x3e2757c6u, 0x3e287a4fu, 0x3e299ed1u, 0x3e2ac54fu, 0x3e2bedccu,
    0x3e2d184cu, 0x3e2e44d2u, 0x3e2f7362u, 0x3e30a3ffu, 0x3e31d6adu, 0x3e330b70u, 0x3e34424au, 0x3e357b40u,
    0x3e36b656u, 0x3e37f38fu, 0x3e3932eeu, 0x3e3a7478u, 0x3e3bb830u, 0x3e3cfe1au, 0x3e3e463au, 0x3e3f9094u,
    0x3e40dd2bu, 0x3e422c04u, 0x3e437d22u, 0x3e44d089u, 0x3e46263eu, 0x3e477e44u, 0x3e48d89fu, 0x3e4a3553u,
    0x3e4b9465u, 0x3e4cf5d8u, 0x3e4e59b1u, 0x3e4fbff4u, 0x3e5128a5u, 0x3e5293c8u, 0x3e540162u, 0x3e557176u,
    0x3e56e40au, 0x3e585920u, 0x3e59d0bfu, 0x3e5b4aeau, 0x3e5cc7a5u, 0x3e5e46f5u, 0x3e5fc8dfu, 0x3e614d66u,
    0x3e62d491u, 0x3e645e62u, 0x3e65eadfu, 0x3e677a0du, 0x3e690befu, 0x3e6aa08cu, 0x3e6c37e7u, 0x3e6dd205u,
    0x3e6f6eebu, 0x3e710e9eu, 0x3e72b122u, 0x3e74567eu, 0x3e75feb5u, 0x3e77a9ccu, 0x3e7957c9u, 0x3e7b08b0u,
    0x3e7cbc87u, 0x3e7e7353u, 0x3e80168cu, 0x3e80f4efu, 0x3e81d4d3u, 0x3e82b63cu, 0x3e83992cu, 0x3e847da7u,
    0x3e8563aeu, 0x3e864b44u, 0x3e87346du, 0x3e881f2au, 0x3e890b7fu, 0x3e89f96fu, 0x3e8ae8fbu, 0x3e8bda27u,
    0x3e8cccf6u, 0x3e8dc16bu, 0x3e8eb788u, 0x3e8faf50u, 0x3e90a8c6u, 0x3e91a3eeu, 0x3e92a0c9u, 0x3e939f5cu,
    0x3e949fa8u, 0x3e95a1b2u, 0x3e96a57cu, 0x3e97ab08u, 0x3e98b25bu, 0x3e99bb77u, 0x3e9ac65fu, 0x3e9bd316u,
    0x3e9ce1a0u, 0x3e9df200u, 0x3e9f0439u, 0x3ea0184eu, 0x3ea12e42u, 0x3ea24618u, 0x3ea35fd5u, 0x3ea47b7bu,
    0x3ea5990du, 0x3ea6b88fu, 0x3ea7da04u, 0x3ea8fd6fu, 0x3eaa22d5u, 0x3eab4a38u, 0x3eac739cu, 0x3ead9f04u,
    0x3eaecc74u, 0x3eaffbefu, 0x3eb12d7au, 0x3eb26116u, 0x3eb396c9u, 0x3eb4ce96u, 0x3eb6087fu, 0x3eb7448au,
    0x3eb882bau, 0x3eb9c312u, 0x3ebb0596u, 0x3ebc4a4au, 0x3ebd9132u, 0x3ebeda51u, 0x3ec025acu, 0x3ec17346u,
    0x3ec2c323u, 0x3ec41548u, 0x3ec569b7u, 0x3ec6c076u, 0x3ec81987u, 0x3ec974f0u, 0x3ecad2b4u, 0x3ecc32d7u,
    0x3ecd955du, 0x3ecefa4bu, 0x3ed061a5u, 0x3ed1cb6fu, 0x3ed337acu, 0x3ed4a662u, 0x3ed61795u, 0x3ed78b49u,
    0x3ed90182u, 0x3eda7a45u, 0x3edbf596u, 0x3edd737au, 0x3edef3f4u, 0x3ee0770au, 0x3ee1fcc0u, 0x3ee3851bu,
    0x3ee5101fu, 0x3ee69dd1u, 0x3ee82e35u, 0x3ee9c150u, 0x3eeb5728u, 0x3eecefbfu, 0x3eee8b1du, 0x3ef02944u,
    0x3ef1ca3bu, 0x3ef36e05u, 0x3ef514a8u, 0x3ef6be29u, 0x3ef86a8du, 0x3efa19d9u, 0x3efbcc11u, 0x3efd813bu,
    0x3eff395cu, 0x3f007a3du, 0x3f01594cu, 0x3f0239dfu, 0x3f031bf7u, 0x3f03ff98u, 0x3f04e4c5u, 0x3f05cb7fu,
    0x3f06b3cau, 0x3f079da8u, 0x3f08891cu, 0x3f097629u, 0x3f0a64d1u, 0x3f0b5518u, 0x3f0c4700u, 0x3f0d3a8cu,
    0x3f0e2fbeu, 0x3f0f269bu, 0x3f101f24u, 0x3f11195du, 0x3f121548u, 0x3f1312e8u, 0x3f141241u, 0x3f151355u,
    0x3f161627u, 0x3f171abbu, 0x3f182113u, 0x3f192933u, 0x3f1a331du, 0x3f1b3ed5u, 0x3f1c4c5du, 0x3f1d5bbau,
    0x3f1e6ceeu, 0x3f1f7ffcu, 0x3f2094e7u, 0x3f21abb4u, 0x3f22c464u, 0x3f23defcu, 0x3f24fb7fu, 0x3f2619efu,
    0x3f273a51u, 0x3f285ca7u, 0x3f2980f5u, 0x3f2aa73fu, 0x3f2bcf88u, 0x3f2cf9d4u, 0x3f2e2625u, 0x3f2f547fu,
    0x3f3084e7u, 0x3f31b75fu, 0x3f32ebebu, 0x3f34228fu, 0x3f355b4eu, 0x3f36962cu, 0x3f37d32du, 0x3f391254u,
    0x3f3a53a5u, 0x3f3b9725u, 0x3f3cdcd5u, 0x3f3e24bcu, 0x3f3f6edbu, 0x3f40bb38u, 0x3f4209d5u, 0x3f435ab8u,
    0x3f44ade4u, 0x3f46035cu, 0x3f475b25u, 0x3f48b544u, 0x3f4a11bbu, 0x3f4b708fu, 0x3f4cd1c4u, 0x3f4e355eu,
    0x3f4f9b62u, 0x3f5103d4u, 0x3f526eb7u, 0x3f53dc10u, 0x3f554be3u, 0x3f56be36u, 0x3f58330bu, 0x3f59aa67u,
    0x3f5b244fu, 0x3f5ca0c7u, 0x3f5e1fd4u, 0x3f5fa17au, 0x3f6125bdu, 0x3f62aca3u, 0x3f64362fu, 0x3f65c266u,
    0x3f67514du, 0x3f68e2e9u, 0x3f6a773eu, 0x3f6c0e51u, 0x3f6da827u, 0x3f6f44c5u, 0x3f70e42fu, 0x3f72866au,
    0x3f742b7bu, 0x3f75d367u, 0x3f777e33u, 0x3f792be4u, 0x3f7adc7fu, 0x3f7c900au, 0x3f7e4688u, 0x3f800000u,
}};
static_assert(kOutputTrimBits.size() == 1024);
static_assert(kOutputTrimBits[0] == 0x00000000u);
static_assert(kOutputTrimBits[1] == 0x3a83126fu);
static_assert(kOutputTrimBits[1023] == 0x3f800000u);

float outputTrimGain(int index) noexcept
{
    return std::bit_cast<float>(kOutputTrimBits[static_cast<std::size_t>(clampi(index, 0, 1023))]);
}

// ---- Mixer ----

Mixer::Mixer() noexcept
{
    audible_.fill(0xFFFFu);
    for (auto& sc : trackRackBus_)
        sc.fill(-1);
    for (int s = 0; s < kScenes; ++s)
    {
        for (int t = 0; t < kTracks; ++t)
            retarget(s, t, 0);
        updateGates(s, 0);
    }
    for (int r = 0; r < kRackBuses; ++r)
        retargetRack(r, 0);
    updateRackGates(0);
    prepare(44100.0, kN);
}

void Mixer::prepare(double, int)
{
    // Every ramp lands on its target: the mixer starts settled at its parameters (our choice: no start-up ramps —
    // the research model's smoothers start at 1.0 and its mute fades in over the first 128 samples).
    for (int s = 0; s < kScenes; ++s)
    {
        const auto si = static_cast<std::size_t>(s);
        for (int t = 0; t < kTracks; ++t)
        {
            const auto ti = static_cast<std::size_t>(t);
            for (auto& r : ramps_[si][ti])
                r.reset(r.target());
            sendBRamps_[si][ti].reset(sendBRamps_[si][ti].target());
            mute_[si][ti].reset(((audible_[si] >> t) & 1u) == 0);
        }
    }
    for (int r = 0; r < kRackBuses; ++r)
    {
        for (auto& lane : rackRamps_[static_cast<std::size_t>(r)])
            lane.reset(lane.target());
        rackSendBRamps_[static_cast<std::size_t>(r)].reset(rackSendBRamps_[static_cast<std::size_t>(r)].target());
        rackMute_[static_cast<std::size_t>(r)].reset(((audibleRacks_ >> r) & 1u) == 0);
    }
    busyRamps_.fill(0);
    busySendBRamps_.fill(0);
    unsettledMutes_.fill(0);
    hardCut_.fill(0);
    busyRackTrackMask_ = 0;
    busyRackRamps_ = 0;
    busyRackSendBRamps_ = 0;
    unsettledRackMutes_ = 0;
    rackOut_ = 0;
    rackResult_.fill({});
    rackTrackSummary_.fill({});
    for (auto& row : trackPeak_)
        row.fill(0.0f);
    returnRamp_.reset(faderGain(global(GlobalParam::SendReturnVolume)));
    returnBRamp_.reset(faderGain(global(GlobalParam::SendBReturnVolume)));
    masterRamp_.reset(faderGain(global(GlobalParam::MasterVolume)));
    trimRamp_.reset(outputTrimGain(global(GlobalParam::OutputTrim)));
    return_.clear();
    returnB_.clear();
    returnActive_ = false;
    returnBActive_ = false;
    sendUsed_ = false;
    sendBUsed_ = false;
    sendAIdleBlocks_ = 0;
    sendASleeping_ = false;
    lastSendAFx_ = nullptr;
    sendBIdleBlocks_ = 0;
    sendBSleeping_ = false;
    lastSendBFx_ = nullptr;
    masterFxIdleBlocks_ = 0;
    masterFxSleeping_ = false;
    lastMasterFx_ = nullptr;
    meters_ = {};
    metersDirty_ = false;
    rackMetersDirty_ = false;
    mainBusDirty_ = true;
    lastMainBusBuffers_ = nullptr;
}

const StripParams& Mixer::strip(int scene, int track) const noexcept
{
    return params_[static_cast<std::size_t>(clampi(scene, 0, kScenes - 1))]
                  [static_cast<std::size_t>(clampi(track, 0, kTracks - 1))];
}

StripParams Mixer::applied(int rack, int track) const noexcept
{
    return effective(clampi(rack, 0, kScenes - 1), clampi(track, 0, kTracks - 1));
}

bool Mixer::stepsMuted(int rack, int track) const noexcept
{
    return rack >= 0 && rack < kScenes && track >= 0 && track < kTracks &&
           ((stepMuted_[static_cast<std::size_t>(rack)] >> track) & 1u) != 0;
}

std::uint16_t Mixer::audibleMask(int rack) const noexcept
{
    return (rack >= 0 && rack < kScenes) ? audible_[static_cast<std::size_t>(rack)] : 0u;
}

void Mixer::updateBusyRackTrackBit(int rack) noexcept
{
    const auto ri = static_cast<std::size_t>(rack);
    const bool busy =
        busyRamps_[ri] != 0u || busySendBRamps_[ri] != 0u || unsettledMutes_[ri] != 0u || hardCut_[ri] != 0u;
    if (busy)
        busyRackTrackMask_ = static_cast<std::uint16_t>(busyRackTrackMask_ | (1u << rack));
    else
        busyRackTrackMask_ = static_cast<std::uint16_t>(busyRackTrackMask_ & ~(1u << rack));
}

void Mixer::setTrackRackBus(int scene, int track, int rackBus) noexcept
{
    if (scene < 0 || scene >= kScenes || track < 0 || track >= kTracks)
        return;
    if (rackBus < -1 || rackBus >= kRackBuses)
        return;
    const auto si = static_cast<std::size_t>(scene);
    trackRackBus_[si][static_cast<std::size_t>(track)] = static_cast<std::int8_t>(rackBus);
    if (rackBus >= 0)
    {
        sceneHasRackBus_ = static_cast<std::uint16_t>(sceneHasRackBus_ | (1u << scene));
    }
    else
    {
        bool any = false;
        for (int t = 0; t < kTracks; ++t)
            if (trackRackBus_[si][static_cast<std::size_t>(t)] >= 0)
            {
                any = true;
                break;
            }
        if (any)
            sceneHasRackBus_ = static_cast<std::uint16_t>(sceneHasRackBus_ | (1u << scene));
        else
            sceneHasRackBus_ = static_cast<std::uint16_t>(sceneHasRackBus_ & ~(1u << scene));
    }
}

int Mixer::trackRackBus(int scene, int track) const noexcept
{
    if (scene < 0 || scene >= kScenes || track < 0 || track >= kTracks)
        return -1;
    return trackRackBus_[static_cast<std::size_t>(scene)][static_cast<std::size_t>(track)];
}

void Mixer::setRackBus(int /*scene*/, int rack, const RackBusParams& p, int frame) noexcept
{
    if (rack < 0 || rack >= kRackBuses)
        return;
    const auto ri = static_cast<std::size_t>(rack);
    const RackBusParams clean = sanitiseRack(p);
    const bool gateChanged = (rackParams_[ri].mute != clean.mute || rackParams_[ri].solo != clean.solo);
    rackParams_[ri] = clean;
    retargetRack(rack, frame);
    if (gateChanged)
        updateRackGates(frame);
}

const RackBusParams& Mixer::rackBus(int rack) const noexcept
{
    return rackParams_[static_cast<std::size_t>(clampi(rack, 0, kRackBuses - 1))];
}

StripParams Mixer::effective(int rack, int track) const noexcept
{
    const auto ri = static_cast<std::size_t>(rack);
    const auto ti = static_cast<std::size_t>(track);
    StripParams p = params_[ri][ti];
    const LockState& l = locks_[ri][ti];
    if (l.mask & 1u)
        p.volume = static_cast<std::uint8_t>(clampi(roundIndex(l.volume), 0, 127));
    if (l.mask & 2u)
        p.pan = static_cast<std::int8_t>(clampi(roundIndex(l.pan), -64, 64));
    if (l.mask & 4u)
        p.send = static_cast<std::uint8_t>(clampi(roundIndex(l.send), 0, 127));
    if (l.mask & 8u)
        p.mute = l.mute;
    // Modulation on top of the stored or locked value: an override replaces it, the offsets add, one clamp.
    const auto& m = mod_[ri][ti];
    const auto& o = override_[ri][ti];
    const std::uint8_t ov = overridden_[ri][ti];
    const auto modded = [&](int w, int base, int lo, int hi) noexcept {
        const auto wi = static_cast<std::size_t>(w);
        if ((ov >> w) & 1u)
            return clampi(roundIndex(o[wi] + m[wi]), lo, hi);
        return m[wi] != 0.0f ? clampi(base + roundIndex(m[wi]), lo, hi) : base;
    };
    p.volume = static_cast<std::uint8_t>(modded(0, p.volume, 0, 127));
    p.pan = static_cast<std::int8_t>(modded(1, p.pan, -64, 64));
    p.send = static_cast<std::uint8_t>(modded(2, p.send, 0, 127));
    return p;
}

void Mixer::setModulation(int rack, int track, StripMod which, float offset, bool hasOverride, float override) noexcept
{
    const auto w = static_cast<std::size_t>(which);
    if (rack < 0 || rack >= kScenes || track < 0 || track >= kTracks || w >= 3)
        return;
    const auto ri = static_cast<std::size_t>(rack);
    const auto ti = static_cast<std::size_t>(track);
    const auto bit = static_cast<std::uint8_t>(1u << w);
    const bool had = (overridden_[ri][ti] & bit) != 0;
    float& m = mod_[ri][ti][w];
    float& o = override_[ri][ti][w];
    if (m == offset && had == hasOverride && (! hasOverride || o == override))
        return;
    m = offset;
    o = hasOverride ? override : 0.0f;
    overridden_[ri][ti] = static_cast<std::uint8_t>(hasOverride ? overridden_[ri][ti] | bit : overridden_[ri][ti] & ~bit);
    retarget(rack, track, 0);
}

void Mixer::retarget(int rack, int track, int frame) noexcept
{
    const auto ri = static_cast<std::size_t>(rack);
    const auto ti = static_cast<std::size_t>(track);
    const StripParams p = effective(rack, track);
    float gl = 1.0f, gr = 1.0f;
    panGains(p.pan, gl, gr);
    auto& r = ramps_[ri][ti];
    r[kernels::PanL].setTarget(gl, frame);
    r[kernels::PanR].setTarget(gr, frame);
    r[kernels::Send].setTarget(sendGain(p.send), frame);
    r[kernels::Fader].setTarget(faderGain(p.volume), frame);
    auto& sb = sendBRamps_[ri][ti];
    sb.setTarget(sendGain(p.sendB), frame);
    if (! sb.idle())
        busySendBRamps_[ri] = static_cast<std::uint16_t>(busySendBRamps_[ri] | (1u << track));
    for (const auto& lane : r)
        if (! lane.idle())
        {
            busyRamps_[ri] = static_cast<std::uint16_t>(busyRamps_[ri] | (1u << track));
            break;
        }
    updateBusyRackTrackBit(rack);
}

void Mixer::updateGates(int rack, int frame) noexcept
{
    // MIX-003 / SCN-012 (OQ-11): a track feeds the buses only if it is muted at neither the track nor the pattern level
    // and, when any solo is set at either level, it is soloed at either level. Changes go through the mute ramp.
    const auto ri = static_cast<std::size_t>(rack);
    std::uint16_t mute = patternMute_[ri], solo = patternSolo_[ri], baseMute = patternMute_[ri], lockMute = 0, steps = 0;
    for (int t = 0; t < kTracks; ++t)
    {
        const StripParams p = effective(rack, t);
        const auto& own = params_[ri][static_cast<std::size_t>(t)];
        mute = static_cast<std::uint16_t>(mute | (p.mute ? 1u << t : 0u));
        solo = static_cast<std::uint16_t>(solo | (p.solo ? 1u << t : 0u));
        baseMute = static_cast<std::uint16_t>(baseMute | (own.mute ? 1u << t : 0u));
        steps = static_cast<std::uint16_t>(steps | (own.stopSteps ? 1u << t : 0u));
        if (p.mute && ! own.mute)
            lockMute = static_cast<std::uint16_t>(lockMute | 1u << t); // a step's MUTE lock (it silences its step)
    }
    const std::uint16_t soloMask = solo != 0 ? solo : 0xFFFFu;
    stepMuted_[ri] = static_cast<std::uint16_t>(steps & ~(~baseMute & soloMask));
    const auto audible = static_cast<std::uint16_t>((~mute & soloMask & ~steps) | (~lockMute & steps));
    std::uint32_t changed = static_cast<std::uint16_t>(audible ^ audible_[ri]);
    for (std::uint32_t t = 0; changed != 0; ++t, changed >>= 1)
        if (changed & 1u)
            mute_[ri][t].set(((audible >> t) & 1u) == 0, frame);
    audible_[ri] = audible;
    std::uint16_t unsettled = 0;
    for (int t = 0; t < kTracks; ++t)
        if (! mute_[ri][static_cast<std::size_t>(t)].settled())
            unsettled = static_cast<std::uint16_t>(unsettled | (1u << t));
    unsettledMutes_[ri] = unsettled;
    updateBusyRackTrackBit(rack);
    ++gatesRevision_;
}

void Mixer::setStrip(int rack, int track, const StripParams& p, int frame) noexcept
{
    if (rack < 0 || rack >= kScenes || track < 0 || track >= kTracks)
        return;
    const auto ri = static_cast<std::size_t>(rack);
    const auto ti = static_cast<std::size_t>(track);
    const StripParams clean = sanitise(p);
    const StripParams& old = params_[ri][ti];
    const bool gateChanged =
        (old.mute != clean.mute || old.solo != clean.solo || old.stopSteps != clean.stopSteps);
    params_[ri][ti] = clean;
    retarget(rack, track, frame);
    if (gateChanged)
        updateGates(rack, frame);
}

void Mixer::setGlobal(GlobalParam p, float value, int frame) noexcept
{
    const auto i = static_cast<std::size_t>(p);
    if (i >= globals_.size())
        return;
    const int v = roundIndex(value);
    switch (p)
    {
        case GlobalParam::MasterVolume:
            globals_[i] = clampi(v, 0, 127);
            masterRamp_.setTarget(faderGain(globals_[i]), frame);
            break;
        case GlobalParam::SendReturnVolume:
            globals_[i] = clampi(v, 0, 127);
            returnRamp_.setTarget(faderGain(globals_[i]), frame);
            break;
        case GlobalParam::SendBReturnVolume:
            globals_[i] = clampi(v, 0, 127);
            returnBRamp_.setTarget(faderGain(globals_[i]), frame);
            break;
        case GlobalParam::HeadphoneVolume: globals_[i] = clampi(v, 0, 127); break;
        case GlobalParam::SoftLimiter:
        case GlobalParam::MasterLimiter: globals_[i] = value >= 0.5f ? 1 : 0; break;
        case GlobalParam::OutputTrim:
            globals_[i] = clampi(v, 0, 1023);
            trimRamp_.setTarget(outputTrimGain(globals_[i]), frame);
            break;
    }
}

void Mixer::setPatternMuteSoloForRack(int rack, std::uint16_t mute, std::uint16_t solo, int frame) noexcept
{
    if (rack < 0 || rack >= kScenes)
        return;
    const auto ri = static_cast<std::size_t>(rack);
    if (patternMute_[ri] == mute && patternSolo_[ri] == solo)
        return;
    patternMute_[ri] = mute;
    patternSolo_[ri] = solo;
    updateGates(rack, frame);
}

void Mixer::setScene(int scene, int /*frame*/) noexcept
{
    // Non-destructive focus index update only (ADR-TWL-05): all 16 Racks remain concurrently armed and live.
    scene_ = scene & (kScenes - 1);
}

void Mixer::retargetRack(int rack, int frame) noexcept
{
    const auto ri = static_cast<std::size_t>(rack);
    const RackBusParams& p = rackParams_[ri];
    float gl = 1.0f, gr = 1.0f;
    panGains(p.pan, gl, gr);
    auto& r = rackRamps_[ri];
    r[kernels::PanL].setTarget(gl, frame);
    r[kernels::PanR].setTarget(gr, frame);
    r[kernels::Send].setTarget(sendGain(p.send), frame);
    r[kernels::Fader].setTarget(faderGain(p.volume), frame);
    auto& sb = rackSendBRamps_[ri];
    sb.setTarget(sendGain(p.sendB), frame);
    if (! sb.idle())
        busyRackSendBRamps_ |= 1u << rack;
    for (const auto& lane : r)
        if (! lane.idle())
        {
            busyRackRamps_ |= 1u << rack;
            break;
        }
}

void Mixer::updateRackGates(int frame) noexcept
{
    std::uint16_t mute = 0, solo = 0;
    for (int r = 0; r < kRackBuses; ++r)
    {
        const auto& p = rackParams_[static_cast<std::size_t>(r)];
        if (p.mute)
            mute = static_cast<std::uint16_t>(mute | (1u << r));
        if (p.solo)
            solo = static_cast<std::uint16_t>(solo | (1u << r));
    }
    const std::uint16_t soloMask = solo != 0 ? solo : 0xFFFFu;
    const auto audible = static_cast<std::uint16_t>(~mute & soloMask);
    std::uint32_t changed = static_cast<std::uint16_t>(audible ^ audibleRacks_);
    for (std::uint32_t r = 0; changed != 0; ++r, changed >>= 1)
        if ((changed & 1u) != 0)
            rackMute_[r].set(((audible >> r) & 1u) == 0, frame);
    audibleRacks_ = audible;
    std::uint16_t unsettled = 0;
    for (int r = 0; r < kRackBuses; ++r)
        if (! rackMute_[static_cast<std::size_t>(r)].settled())
            unsettled = static_cast<std::uint16_t>(unsettled | (1u << r));
    unsettledRackMutes_ = unsettled;
    ++gatesRevision_;
}

bool Mixer::finishRackLanes(int rack, const float* acc) noexcept
{
    auto& r = rackRamps_[static_cast<std::size_t>(rack)];
    bool busy = false;
    for (int k = 0; k < kernels::kLanes; ++k)
    {
        r[static_cast<std::size_t>(k)].finishBlock(acc[k], kN);
        busy = busy || ! r[static_cast<std::size_t>(k)].idle();
    }
    return ! busy;
}

void Mixer::applyLockValues(int rack, int track, std::uint8_t mask, std::uint8_t hold, const float* values,
                            int frame) noexcept
{
    const auto ri = static_cast<std::size_t>(rack);
    const auto ti = static_cast<std::size_t>(track);
    LockState& l = locks_[ri][ti];
    for (int k = 0; k < 4; ++k)
    {
        const auto bit = static_cast<std::uint8_t>(1u << k);
        if (mask & bit)
        {
            switch (k)
            {
                case 0: l.volume = values[0]; break;
                case 1: l.pan = values[1]; break;
                case 2: l.send = values[2]; break;
                default: l.mute = values[3] >= 0.5f; break;
            }
            l.mask = static_cast<std::uint8_t>(l.mask | bit);
            l.hold = static_cast<std::uint8_t>((l.hold & ~bit) | (hold & bit));
        }
        else if ((l.hold & bit) == 0)
            l.mask = static_cast<std::uint8_t>(l.mask & ~bit); // Revert: back to the strip's own value
    }
    retarget(rack, track, frame);
    updateGates(rack, frame);
}

void Mixer::hardMute(int rack, int track) noexcept
{
    if (rack < 0 || rack >= kScenes || track < 0 || track >= kTracks)
        return;
    const auto ri = static_cast<std::size_t>(rack);
    const auto ti = static_cast<std::size_t>(track);
    mute_[ri][ti].cut();
    hardCut_[ri] = static_cast<std::uint16_t>(hardCut_[ri] | (1u << track));
    updateBusyRackTrackBit(rack);
}

bool Mixer::finishLanes(int rack, int track, const float* acc) noexcept
{
    auto& r = ramps_[static_cast<std::size_t>(rack)][static_cast<std::size_t>(track)];
    bool busy = false;
    for (int k = 0; k < kernels::kLanes; ++k)
    {
        r[static_cast<std::size_t>(k)].finishBlock(acc[k], kN);
        busy = busy || ! r[static_cast<std::size_t>(k)].idle();
    }
    return ! busy;
}

void Mixer::beginTracks(BlockBuffers& b) noexcept
{
    if (mainBusDirty_ || lastMainBusBuffers_ != &b)
    {
        b.mainBus.clear();
        mainBusDirty_ = false;
        lastMainBusBuffers_ = &b;
    }
    b.activeRacksMask = 0;
    sendUsed_ = false;  // the Send A bus is cleared by its first tap (or by processSend): most blocks have no send
    sendBUsed_ = false; // the Send B bus is cleared by its first tap (or by processSend)
    stripOut_ = 0;
    rackOut_ = 0;
    if (metersDirty_)
    {
        std::memset(&meters_, 0, sizeof meters_);
        metersDirty_ = false;
        rackMetersDirty_ = false;
    }
}

void Mixer::clearRackMeters() noexcept
{
    if (rackMetersDirty_)
    {
        std::memset(meters_.rackPeak, 0, sizeof meters_.rackPeak);
        meters_.rackClip = 0;
        rackMetersDirty_ = false;
    }
}

void Mixer::stripTrackCell(int rack, int track, StereoBlock& blk, StereoBlock& sendTap, StereoBlock* sendTapB,
                           float* gainsScratch, float* muteGainScratch, fxbank::FxSlotBank* fx,
                           afs::AnalogFilterSlot* afs, BusInsert* legacyInsert, bool active, bool ghostKey,
                           TrackResult& res) noexcept
{
    res = {};
    const auto ri = static_cast<std::size_t>(rack & (kScenes - 1));
    const auto ti = static_cast<std::size_t>(track & (kTracks - 1));
    const bool busy = ((busyRamps_[ri] >> ti) & 1u) != 0;
    auto& sendBRamp = sendBRamps_[ri][ti];
    const bool busySB = ((busySendBRamps_[ri] >> ti) & 1u) != 0 || ! sendBRamp.idle();
    const bool scSub = sidechain_ != nullptr && sidechain_->hasSubscribedTrackTap(static_cast<int>(ri), static_cast<int>(ti));
    if (! active && ! busy && ! busySB && mute_[ri][ti].settled())
    {
        if (scSub)
        {
            sidechain_->publishTrackTap(static_cast<int>(ri), static_cast<int>(ti), model::SidechainTap::PreFader,
                                        nullptr, nullptr);
            sidechain_->publishTrackTap(static_cast<int>(ri), static_cast<int>(ti), model::SidechainTap::PostInsert,
                                        nullptr, nullptr);
            sidechain_->publishTrackTap(static_cast<int>(ri), static_cast<int>(ti), model::SidechainTap::PostFader,
                                        nullptr, nullptr);
        }
        return;
    }

    auto& r = ramps_[ri][ti];
    const MuteRamp::Kind mk = mute_[ri][ti].fill(active ? muteGainScratch : nullptr, kN);
    res.muteSettled = mute_[ri][ti].settled();

    kernels::Ramp4 lanes;
    alignas(16) float acc[kernels::kLanes];
    if (busy)
        for (int k = 0; k < kernels::kLanes; ++k)
        {
            const auto& g = r[static_cast<std::size_t>(k)];
            lanes.cur[k] = g.current();
            lanes.step[k] = g.step();
            lanes.target[k] = g.target();
            lanes.start[k] = g.startIn(kN);
            lanes.end[k] = g.endIn(kN);
        }

    const auto runTrackFxAndAfs = [&]() noexcept {
        if (legacyInsert != nullptr)
        {
            sanitizeBlock(blk.l, blk.r, kN);
            legacyInsert->process(blk.l, blk.r);
            return;
        }
        const bool needTrackFx = fx != nullptr && ! fx->insertIdle(static_cast<int>(ri), static_cast<int>(ti));
        const bool needAfs =
            afs != nullptr && ((afs->targetKind() == model::AfsTargetKind::Track &&
                                afs->targetRack() == static_cast<int>(ri) &&
                                afs->targetTrack() == static_cast<int>(ti)) ||
                               afs->dipping());
        if (needTrackFx || needAfs)
            sanitizeBlock(blk.l, blk.r, kN);
        if (needAfs)
            afs->processAt(afs::Route::TrackPreFx, static_cast<int>(ri), static_cast<int>(ti), blk.l, blk.r);
        if (needTrackFx)
            fx->processTrackChain(static_cast<int>(ri), static_cast<int>(ti), blk.l, blk.r);
        if (needAfs)
            afs->processAt(afs::Route::TrackPostFx, static_cast<int>(ri), static_cast<int>(ti), blk.l, blk.r);
    };

    if (! active || mk == MuteRamp::Kind::Closed)
    {
        if (busy)
        {
            kernels::rampFill(lanes, gainsScratch, acc, kN);
            res.rampsIdle = finishLanes(static_cast<int>(ri), static_cast<int>(ti), acc);
        }
        if (busySB)
        {
            sendBRamp.fill(nullptr, kN);
            res.sendBRampIdle = sendBRamp.idle();
        }
        if (active && ghostKey && sidechain_ != nullptr)
        {
            sidechain_->publishTrackTap(static_cast<int>(ri), static_cast<int>(ti), model::SidechainTap::PreFader,
                                        blk.l, blk.r);
            runTrackFxAndAfs();
            sidechain_->publishTrackTap(static_cast<int>(ri), static_cast<int>(ti), model::SidechainTap::PostInsert,
                                        blk.l, blk.r);
            sidechain_->publishTrackTap(static_cast<int>(ri), static_cast<int>(ti), model::SidechainTap::PostFader,
                                        nullptr, nullptr);
        }
        else if (scSub)
        {
            sidechain_->publishTrackTap(static_cast<int>(ri), static_cast<int>(ti), model::SidechainTap::PreFader,
                                        nullptr, nullptr);
            sidechain_->publishTrackTap(static_cast<int>(ri), static_cast<int>(ti), model::SidechainTap::PostInsert,
                                        nullptr, nullptr);
            sidechain_->publishTrackTap(static_cast<int>(ri), static_cast<int>(ti), model::SidechainTap::PostFader,
                                        nullptr, nullptr);
        }
        return;
    }

    if (! busy && ! busySB && ! scSub && ! ghostKey && legacyInsert == nullptr)
    {
        const bool needTrackFx = fx != nullptr && ! fx->insertIdle(static_cast<int>(ri), static_cast<int>(ti));
        const bool needAfs =
            afs != nullptr && ((afs->targetKind() == model::AfsTargetKind::Track &&
                                afs->targetRack() == static_cast<int>(ri) &&
                                afs->targetTrack() == static_cast<int>(ti)) ||
                               afs->dipping());
        if (! needTrackFx && ! needAfs &&
            trackVolumeSettledZeroNoSend(static_cast<int>(ri), static_cast<int>(ti)))
            return;
    }

    if (scSub)
        sidechain_->publishTrackTap(static_cast<int>(ri), static_cast<int>(ti), model::SidechainTap::PreFader, blk.l,
                                    blk.r);
    runTrackFxAndAfs();
    if (scSub)
        sidechain_->publishTrackTap(static_cast<int>(ri), static_cast<int>(ti), model::SidechainTap::PostInsert, blk.l,
                                    blk.r);

    kernels::StripArgs a;
    a.l = blk.l;
    a.r = blk.r;
    a.mute = mk == MuteRamp::Kind::Buffer ? muteGainScratch : nullptr;
    alignas(16) float constant[kernels::kLanes];
    const auto& sendLane = r[kernels::Send];
    const bool sendOn = sendLane.current() != 0.0f || sendLane.target() != 0.0f;
    const bool sendBOn = sendTapB != nullptr && (sendBRamp.current() != 0.0f || sendBRamp.target() != 0.0f);
    if (sendOn)
    {
        std::fill(std::begin(sendTap.l), std::end(sendTap.l), -0.0f); // −0 + y = y for every y: the tap is exact
        std::fill(std::begin(sendTap.r), std::end(sendTap.r), -0.0f);
        a.sendL = sendTap.l;
        a.sendR = sendTap.r;
        res.send = true;
    }
    if (busy)
    {
        kernels::rampFill(lanes, gainsScratch, acc, kN);
        res.rampsIdle = finishLanes(static_cast<int>(ri), static_cast<int>(ti), acc);
        if (sendBOn)
        {
            computeSendBTap(blk, *sendTapB, a.mute, true, gainsScratch + kernels::PanL * kN,
                            gainsScratch + kernels::PanR * kN, 1.0f, 1.0f, sendBRamp);
            res.sendB = true;
            res.sendBRampIdle = sendBRamp.idle();
        }
        else if (busySB)
        {
            sendBRamp.fill(nullptr, kN);
            res.sendBRampIdle = sendBRamp.idle();
        }
        a.gains = gainsScratch;
        a.rampGains = true;
        res.meter = kernels::strip(a, kN);
    }
    else
    {
        for (int k = 0; k < kernels::kLanes; ++k)
            constant[k] = r[static_cast<std::size_t>(k)].current();
        if (sendBOn)
        {
            computeSendBTap(blk, *sendTapB, a.mute, false, nullptr, nullptr, constant[kernels::PanL],
                            constant[kernels::PanR], sendBRamp);
            res.sendB = true;
            res.sendBRampIdle = sendBRamp.idle();
        }
        else if (busySB)
        {
            sendBRamp.fill(nullptr, kN);
            res.sendBRampIdle = sendBRamp.idle();
        }
        a.gains = constant;
        if (a.mute == nullptr && ! sendOn && constant[kernels::PanL] == 1.0f && constant[kernels::PanR] == 1.0f &&
            constant[kernels::Fader] == 1.0f)
            res.meter = kernels::sanitizeAndMeter(blk.l, blk.r, kN); // NFR-030: bit-transparent
        else
            res.meter = kernels::strip(a, kN);
    }
    if (scSub)
        sidechain_->publishTrackTap(static_cast<int>(ri), static_cast<int>(ti), model::SidechainTap::PostFader, blk.l,
                                    blk.r);
    res.out = true;
}

void Mixer::stripTrack(int t, BlockBuffers& b, const Hooks& h, bool active) noexcept
{
    const auto ti = static_cast<std::size_t>(t & (kTracks - 1));
    const bool ghostKey = sidechain_ != nullptr && sidechain_->hasGhostKey(scene_, static_cast<int>(ti));
    stripTrackCell(scene_, static_cast<int>(ti), b.track[ti], sendTap_[ti], &sendBTap_[ti], gains_[ti].data(),
                   muteGain_[ti].data(), nullptr, nullptr, h.insert[ti], active, ghostKey, result_[ti]);
}

void Mixer::endTracks(BlockBuffers& b) noexcept
{
    const auto si = static_cast<std::size_t>(scene_);
    std::uint16_t rackWritten = 0;
    for (int t = 0; t < kTracks; ++t)
    {
        const auto ti = static_cast<std::size_t>(t);
        const TrackResult& res = result_[ti];
        if (res.rampsIdle)
            busyRamps_[si] = static_cast<std::uint16_t>(busyRamps_[si] & ~(1u << t));
        if (res.sendBRampIdle)
            busySendBRamps_[si] = static_cast<std::uint16_t>(busySendBRamps_[si] & ~(1u << t));
        if (res.muteSettled)
            unsettledMutes_[si] = static_cast<std::uint16_t>(unsettledMutes_[si] & ~(1u << t));
        if (! res.out)
            continue;
        auto& blk = b.track[ti];
        const bool needSanitize = ! std::isfinite(res.meter.sumL + res.meter.sumR) ||
                                  (res.meter.peakL > 0.0f && res.meter.peakL < base::kDenormalThreshold) ||
                                  (res.meter.peakR > 0.0f && res.meter.peakR < base::kDenormalThreshold);
        if (needSanitize)
            sanitizeBlock(blk.l, blk.r, kN);
        const int rack = trackRackBus_[si][ti];
        if (rack >= 0 && rack < kRackBuses)
        {
            const auto ri = static_cast<std::size_t>(rack);
            if (((rackWritten >> rack) & 1u) == 0)
            {
                b.rackBus[ri].clear();
                rackWritten = static_cast<std::uint16_t>(rackWritten | (1u << rack));
            }
            dsp::add(b.rackBus[ri].l, blk.l, kN);
            dsp::add(b.rackBus[ri].r, blk.r, kN);
            b.activeRacksMask = static_cast<std::uint16_t>(b.activeRacksMask | (1u << rack));
        }
        else
        {
            dsp::add(b.mainBus.l, blk.l, kN);
            dsp::add(b.mainBus.r, blk.r, kN);
            mainBusDirty_ = true;
        }
        if (res.send)
        {
            if (needSanitize)
                sanitizeBlock(sendTap_[ti].l, sendTap_[ti].r, kN);
            if (! sendUsed_)
                b.sendBus.clear();
            sendUsed_ = true;
            dsp::add(b.sendBus.l, sendTap_[ti].l, kN);
            dsp::add(b.sendBus.r, sendTap_[ti].r, kN);
        }
        if (res.sendB)
        {
            if (needSanitize)
                sanitizeBlock(sendBTap_[ti].l, sendBTap_[ti].r, kN);
            if (! sendBUsed_)
                b.sendBusB.clear();
            sendBUsed_ = true;
            dsp::add(b.sendBusB.l, sendBTap_[ti].l, kN);
            dsp::add(b.sendBusB.r, sendBTap_[ti].r, kN);
        }
        storeMeter(meters_, t, res.meter);
        metersDirty_ = true;
        trackPeak_[si][ti] = std::max(res.meter.peakL, res.meter.peakR);
        stripOut_ = static_cast<std::uint16_t>(stripOut_ | 1u << t); // the assign feed is valid
    }
    // A hard-muted track that is still audible fades back in from the next block.
    for (std::uint32_t cut = hardCut_[si], t = 0; cut != 0; ++t, cut >>= 1)
        if ((cut & 1u) != 0 && ((audible_[si] >> t) & 1u) != 0)
        {
            mute_[si][t].set(false, 0);
            unsettledMutes_[si] = static_cast<std::uint16_t>(unsettledMutes_[si] | (1u << t));
        }
    hardCut_[si] = 0;
    updateBusyRackTrackBit(scene_);
}

void Mixer::endTracksSingleRack(int rack, BlockBuffers& b) noexcept
{
    const auto ri = static_cast<std::size_t>(rack & (kScenes - 1));
    const bool isFocused = static_cast<int>(ri) == scene_;
    bool rackWritten = false;
    for (int t = 0; t < kTracks; ++t)
    {
        const auto ti = static_cast<std::size_t>(t);
        const TrackResult& res = result_[ti];
        if (res.rampsIdle)
            busyRamps_[ri] = static_cast<std::uint16_t>(busyRamps_[ri] & ~(1u << t));
        if (res.sendBRampIdle)
            busySendBRamps_[ri] = static_cast<std::uint16_t>(busySendBRamps_[ri] & ~(1u << t));
        if (res.muteSettled)
            unsettledMutes_[ri] = static_cast<std::uint16_t>(unsettledMutes_[ri] & ~(1u << t));
        if (! res.out)
        {
            trackPeak_[ri][ti] = 0.0f;
            continue;
        }
        auto& blk = b.track[ti];
        const bool needSanitize = ! std::isfinite(res.meter.sumL + res.meter.sumR) ||
                                  (res.meter.peakL > 0.0f && res.meter.peakL < base::kDenormalThreshold) ||
                                  (res.meter.peakR > 0.0f && res.meter.peakR < base::kDenormalThreshold);
        if (needSanitize)
            sanitizeBlock(blk.l, blk.r, kN);
        if (! rackWritten)
        {
            std::memcpy(&b.rackBus[ri], &blk, sizeof(StereoBlock));
            rackWritten = true;
        }
        else
        {
            dsp::add(b.rackBus[ri].l, blk.l, kN);
            dsp::add(b.rackBus[ri].r, blk.r, kN);
        }
        b.activeRacksMask = static_cast<std::uint16_t>(b.activeRacksMask | (1u << ri));
        if (res.send)
        {
            if (needSanitize)
                sanitizeBlock(sendTap_[ti].l, sendTap_[ti].r, kN);
            if (! sendUsed_)
                b.sendBus.clear();
            sendUsed_ = true;
            dsp::add(b.sendBus.l, sendTap_[ti].l, kN);
            dsp::add(b.sendBus.r, sendTap_[ti].r, kN);
        }
        if (res.sendB)
        {
            if (needSanitize)
                sanitizeBlock(sendBTap_[ti].l, sendBTap_[ti].r, kN);
            if (! sendBUsed_)
                b.sendBusB.clear();
            sendBUsed_ = true;
            dsp::add(b.sendBusB.l, sendBTap_[ti].l, kN);
            dsp::add(b.sendBusB.r, sendBTap_[ti].r, kN);
        }
        trackPeak_[ri][ti] = std::max(res.meter.peakL, res.meter.peakR);
        if (isFocused)
        {
            storeMeter(meters_, t, res.meter);
            metersDirty_ = true;
            stripOut_ = static_cast<std::uint16_t>(stripOut_ | (1u << t));
        }
    }
    for (std::uint32_t cut = hardCut_[ri], t = 0; cut != 0; ++t, cut >>= 1)
        if ((cut & 1u) != 0 && ((audible_[ri] >> t) & 1u) != 0)
        {
            mute_[ri][t].set(false, 0);
            unsettledMutes_[ri] = static_cast<std::uint16_t>(unsettledMutes_[ri] | (1u << t));
        }
    hardCut_[ri] = 0;
    updateBusyRackTrackBit(static_cast<int>(ri));
}

void Mixer::recordRackTrackSummary(int rack, const RackTrackSummary& summary, const StereoBlock* rackSendTap,
                                   const StereoBlock* rackSendBTap,
                                   const std::array<kernels::StereoMeter, kTracks>* focusedMeters) noexcept
{
    const auto ri = static_cast<std::size_t>(rack & (kScenes - 1));
    rackTrackSummary_[ri] = summary;
    if (summary.sendUsed && rackSendTap != nullptr)
        std::memcpy(&rackTrackSendTap_[ri], rackSendTap, sizeof(StereoBlock));
    if (summary.sendBUsed && rackSendBTap != nullptr)
        std::memcpy(&rackTrackSendBTap_[ri], rackSendBTap, sizeof(StereoBlock));
    if (static_cast<int>(ri) == scene_ && focusedMeters != nullptr)
    {
        for (int t = 0; t < kTracks; ++t)
            if (((summary.focusedStripOut >> t) & 1u) != 0)
            {
                storeMeter(meters_, t, (*focusedMeters)[static_cast<std::size_t>(t)]);
                metersDirty_ = true;
            }
        stripOut_ = summary.focusedStripOut;
    }
}

void Mixer::endTracksMultiRack(BlockBuffers& b, std::uint16_t workRacksMask) noexcept
{
    b.activeTracks = 0;
    for (std::uint32_t rm = workRacksMask; rm != 0; rm &= rm - 1)
    {
        const int r = __builtin_ctz(rm);
        const auto ri = static_cast<std::size_t>(r);
        const RackTrackSummary& sum = rackTrackSummary_[ri];
        busyRamps_[ri] = static_cast<std::uint16_t>(busyRamps_[ri] & ~sum.rampsIdleMask);
        busySendBRamps_[ri] = static_cast<std::uint16_t>(busySendBRamps_[ri] & ~sum.sendBRampsIdleMask);
        unsettledMutes_[ri] = static_cast<std::uint16_t>(unsettledMutes_[ri] & ~sum.settledMuteMask);
        if (sum.rackHasOut)
            b.activeRacksMask = static_cast<std::uint16_t>(b.activeRacksMask | (1u << r));
        if (r == scene_)
            b.activeTracks = sum.focusedActiveTracks;
        if (sum.sendUsed)
        {
            if (! sendUsed_)
                b.sendBus.clear();
            sendUsed_ = true;
            dsp::add(b.sendBus.l, rackTrackSendTap_[ri].l, kN);
            dsp::add(b.sendBus.r, rackTrackSendTap_[ri].r, kN);
        }
        if (sum.sendBUsed)
        {
            if (! sendBUsed_)
                b.sendBusB.clear();
            sendBUsed_ = true;
            dsp::add(b.sendBusB.l, rackTrackSendBTap_[ri].l, kN);
            dsp::add(b.sendBusB.r, rackTrackSendBTap_[ri].r, kN);
        }
        for (std::uint32_t cut = hardCut_[ri], t = 0; cut != 0; ++t, cut >>= 1)
            if ((cut & 1u) != 0 && ((audible_[ri] >> t) & 1u) != 0)
            {
                mute_[ri][t].set(false, 0);
                unsettledMutes_[ri] = static_cast<std::uint16_t>(unsettledMutes_[ri] | (1u << t));
            }
        hardCut_[ri] = 0;
        updateBusyRackTrackBit(r);
    }
}

void Mixer::stripRack(int r, BlockBuffers& b, const Hooks& h, bool active) noexcept
{
    const auto ri = static_cast<std::size_t>(r & (kRackBuses - 1));
    auto& res = rackResult_[ri];
    res = {};
    const bool busy = ((busyRackRamps_ >> ri) & 1u) != 0;
    auto& sendBRamp = rackSendBRamps_[ri];
    const bool busySB = ((busyRackSendBRamps_ >> ri) & 1u) != 0 || ! sendBRamp.idle();
    const bool scSub = sidechain_ != nullptr && sidechain_->hasSubscribedRackTap(static_cast<int>(ri));
    if (! active && ! busy && ! busySB && rackMute_[ri].settled())
    {
        if (scSub)
        {
            sidechain_->publishRackTap(static_cast<int>(ri), model::SidechainTap::PreFader, nullptr, nullptr);
            sidechain_->publishRackTap(static_cast<int>(ri), model::SidechainTap::PostInsert, nullptr, nullptr);
            sidechain_->publishRackTap(static_cast<int>(ri), model::SidechainTap::PostFader, nullptr, nullptr);
        }
        return;
    }

    auto& blk = b.rackBus[ri];
    auto& ramps = rackRamps_[ri];
    float* gains = rackGains_[ri];
    float* muteGain = rackMuteGain_[ri];
    const MuteRamp::Kind mk = rackMute_[ri].fill(active ? muteGain : nullptr, kN);

    kernels::Ramp4 lanes;
    alignas(16) float acc[kernels::kLanes];
    if (busy)
        for (int k = 0; k < kernels::kLanes; ++k)
        {
            const auto& g = ramps[static_cast<std::size_t>(k)];
            lanes.cur[k] = g.current();
            lanes.step[k] = g.step();
            lanes.target[k] = g.target();
            lanes.start[k] = g.startIn(kN);
            lanes.end[k] = g.endIn(kN);
        }

    if (! active || mk == MuteRamp::Kind::Closed)
    {
        if (busy)
        {
            kernels::rampFill(lanes, gains, acc, kN);
            res.rampsIdle = finishRackLanes(static_cast<int>(ri), acc);
        }
        if (busySB)
        {
            sendBRamp.fill(nullptr, kN);
            res.sendBRampIdle = sendBRamp.idle();
        }
        if (scSub)
        {
            sidechain_->publishRackTap(static_cast<int>(ri), model::SidechainTap::PreFader, nullptr, nullptr);
            sidechain_->publishRackTap(static_cast<int>(ri), model::SidechainTap::PostInsert, nullptr, nullptr);
            sidechain_->publishRackTap(static_cast<int>(ri), model::SidechainTap::PostFader, nullptr, nullptr);
        }
        return;
    }

    if (scSub)
        sidechain_->publishRackTap(static_cast<int>(ri), model::SidechainTap::PreFader, blk.l, blk.r);
    if (h.rackFx[ri] != nullptr)
    {
        sanitizeBlock(blk.l, blk.r, kN);
        h.rackFx[ri]->process(blk.l, blk.r);
    }
    if (scSub)
        sidechain_->publishRackTap(static_cast<int>(ri), model::SidechainTap::PostInsert, blk.l, blk.r);

    kernels::StripArgs a;
    a.l = blk.l;
    a.r = blk.r;
    a.mute = mk == MuteRamp::Kind::Buffer ? muteGain : nullptr;
    alignas(16) float constant[kernels::kLanes];
    const auto& sendLane = ramps[kernels::Send];
    const bool sendOn = sendLane.current() != 0.0f || sendLane.target() != 0.0f;
    const bool sendBOn = sendBRamp.current() != 0.0f || sendBRamp.target() != 0.0f;
    if (sendOn)
    {
        auto& tap = rackSendTap_[ri];
        std::fill(std::begin(tap.l), std::end(tap.l), -0.0f);
        std::fill(std::begin(tap.r), std::end(tap.r), -0.0f);
        a.sendL = tap.l;
        a.sendR = tap.r;
        res.send = true;
    }
    if (busy)
    {
        kernels::rampFill(lanes, gains, acc, kN);
        res.rampsIdle = finishRackLanes(static_cast<int>(ri), acc);
        if (sendBOn)
        {
            computeSendBTap(blk, rackSendBTap_[ri], a.mute, true, gains + kernels::PanL * kN,
                            gains + kernels::PanR * kN, 1.0f, 1.0f, sendBRamp);
            res.sendB = true;
            res.sendBRampIdle = sendBRamp.idle();
        }
        else if (busySB)
        {
            sendBRamp.fill(nullptr, kN);
            res.sendBRampIdle = sendBRamp.idle();
        }
        a.gains = gains;
        a.rampGains = true;
        res.meter = kernels::strip(a, kN);
    }
    else
    {
        for (int k = 0; k < kernels::kLanes; ++k)
            constant[k] = ramps[static_cast<std::size_t>(k)].current();
        if (sendBOn)
        {
            computeSendBTap(blk, rackSendBTap_[ri], a.mute, false, nullptr, nullptr, constant[kernels::PanL],
                            constant[kernels::PanR], sendBRamp);
            res.sendB = true;
            res.sendBRampIdle = sendBRamp.idle();
        }
        else if (busySB)
        {
            sendBRamp.fill(nullptr, kN);
            res.sendBRampIdle = sendBRamp.idle();
        }
        a.gains = constant;
        if (a.mute == nullptr && ! sendOn && constant[kernels::PanL] == 1.0f && constant[kernels::PanR] == 1.0f &&
            constant[kernels::Fader] == 1.0f)
            res.meter = kernels::sanitizeAndMeter(blk.l, blk.r, kN); // bit-transparent unity
        else
            res.meter = kernels::strip(a, kN);
    }
    if (scSub)
        sidechain_->publishRackTap(static_cast<int>(ri), model::SidechainTap::PostFader, blk.l, blk.r);
    res.out = true;
}

void Mixer::rackJob(void* ctx, std::uint32_t mask) noexcept
{
    auto* c = static_cast<RackJobCtx*>(ctx);
    for (std::uint32_t m = mask; m != 0; m &= m - 1)
    {
        const int r = __builtin_ctz(m);
        c->mixer->stripRack(r, *c->b, *c->h, ((c->activeMask >> r) & 1u) != 0);
    }
}

void Mixer::endRacks(BlockBuffers& b, std::uint32_t workMask) noexcept
{
    for (std::uint32_t m = workMask; m != 0; m &= m - 1)
    {
        const int r = __builtin_ctz(m);
        const auto ri = static_cast<std::size_t>(r);
        const TrackResult& res = rackResult_[ri];
        if (res.rampsIdle)
            busyRackRamps_ &= ~(1u << r);
        if (res.sendBRampIdle)
            busyRackSendBRamps_ &= ~(1u << r);
        if (rackMute_[ri].settled())
            unsettledRackMutes_ = static_cast<std::uint16_t>(unsettledRackMutes_ & ~(1u << r));
        if (! res.out)
            continue;
        auto& blk = b.rackBus[ri];
        const bool needSanitize = ! std::isfinite(res.meter.sumL + res.meter.sumR) ||
                                  (res.meter.peakL > 0.0f && res.meter.peakL < base::kDenormalThreshold) ||
                                  (res.meter.peakR > 0.0f && res.meter.peakR < base::kDenormalThreshold);
        if (needSanitize)
            sanitizeBlock(blk.l, blk.r, kN);
        dsp::add(b.mainBus.l, blk.l, kN);
        dsp::add(b.mainBus.r, blk.r, kN);
        mainBusDirty_ = true;
        rackOut_ = static_cast<std::uint16_t>(rackOut_ | (1u << r));
        meters_.rackPeak[ri][0] = res.meter.peakL;
        meters_.rackPeak[ri][1] = res.meter.peakR;
        if (res.meter.peakL >= 1.0f || res.meter.peakR >= 1.0f)
            meters_.rackClip = static_cast<std::uint16_t>(meters_.rackClip | (1u << r));
        metersDirty_ = true;
        rackMetersDirty_ = true;
        if (res.send)
        {
            if (needSanitize)
                sanitizeBlock(rackSendTap_[ri].l, rackSendTap_[ri].r, kN);
            if (! sendUsed_)
                b.sendBus.clear();
            sendUsed_ = true;
            dsp::add(b.sendBus.l, rackSendTap_[ri].l, kN);
            dsp::add(b.sendBus.r, rackSendTap_[ri].r, kN);
        }
        if (res.sendB)
        {
            if (needSanitize)
                sanitizeBlock(rackSendBTap_[ri].l, rackSendBTap_[ri].r, kN);
            if (! sendBUsed_)
                b.sendBusB.clear();
            sendBUsed_ = true;
            dsp::add(b.sendBusB.l, rackSendBTap_[ri].l, kN);
            dsp::add(b.sendBusB.r, rackSendBTap_[ri].r, kN);
        }
    }
}

void Mixer::processRacks(BlockBuffers& b, const Hooks& h, parallel::ForkJoin* fj) noexcept
{
    rackOut_ = 0;
    clearRackMeters();
    std::uint16_t fxHookMask = 0;
    for (int r = 0; r < kRackBuses; ++r)
    {
        if (h.rackFx[static_cast<std::size_t>(r)] == nullptr)
            continue;
        if (rackMuteSettledClosed(r) && ! rackRampsBusy(r))
        {
            if (sidechain_ != nullptr && sidechain_->hasSubscribedRackTap(r))
            {
                sidechain_->publishRackTap(r, model::SidechainTap::PreFader, nullptr, nullptr);
                sidechain_->publishRackTap(r, model::SidechainTap::PostInsert, nullptr, nullptr);
                sidechain_->publishRackTap(r, model::SidechainTap::PostFader, nullptr, nullptr);
            }
            continue;
        }
        fxHookMask = static_cast<std::uint16_t>(fxHookMask | (1u << r));
    }
    for (std::uint32_t m = fxHookMask & ~b.activeRacksMask; m != 0; m &= m - 1)
        b.rackBus[static_cast<std::size_t>(__builtin_ctz(m))].clear();
    b.activeRacksMask = static_cast<std::uint16_t>(b.activeRacksMask | fxHookMask);

    if (b.activeRacksMask == 0 && busyRackRamps_ == 0 && busyRackSendBRamps_ == 0 && unsettledRackMutes_ == 0)
        return;

    std::array<std::uint16_t, kRackBuses> costs {};
    const std::uint32_t workMask =
        (static_cast<std::uint32_t>(b.activeRacksMask) | busyRackRamps_ | busyRackSendBRamps_ | unsettledRackMutes_) &
        ((1u << kRackBuses) - 1u);
    for (std::uint32_t m = workMask; m != 0; m &= m - 1)
    {
        const int r = __builtin_ctz(m);
        rackResult_[static_cast<std::size_t>(r)] = {};
        if (((b.activeRacksMask >> r) & 1u) != 0)
        {
            const auto& rp = rackParams_[static_cast<std::size_t>(r)];
            const std::uint16_t fxCost = h.rackFx[static_cast<std::size_t>(r)] != nullptr ? 2u : 0u;
            costs[static_cast<std::size_t>(r)] =
                static_cast<std::uint16_t>(1u + ((rp.send > 0 || rp.sendB > 0) ? 1u : 0u) + fxCost);
        }
    }

    RackJobCtx ctx {this, &b, &h, b.activeRacksMask};
    const bool hasWorker = fj != nullptr && fj->hasWorker();
    if (sidechain_ != nullptr && sidechain_->rackWaveCount() > 1)
    {
        for (int w = 0; w < sidechain_->rackWaveCount(); ++w)
        {
            const std::uint32_t waveMask = workMask & sidechain_->rackWave(w);
            if (waveMask == 0u)
                continue;
            const int waveActiveRackFx = std::popcount(static_cast<unsigned>(fxHookMask & waveMask));
            std::uint32_t helper = 0u;
            if (hasWorker && waveActiveRackFx >= 2)
            {
                std::array<std::uint16_t, kRackBuses> waveCosts {};
                for (std::uint32_t wm = waveMask; wm != 0; wm &= wm - 1)
                {
                    const int r = __builtin_ctz(wm);
                    waveCosts[static_cast<std::size_t>(r)] = costs[static_cast<std::size_t>(r)];
                }
                helper = computeRackHelperPartition(waveCosts);
            }
            const std::uint32_t core = waveMask & ~helper;
            if (hasWorker && helper != 0u && core != 0u)
                fj->run(&Mixer::rackJob, &ctx, core, helper);
            else
            {
                if (fj != nullptr)
                    fj->recordSkippedWorker();
                rackJob(&ctx, waveMask);
            }
        }
    }
    else
    {
        const int activeRackFx = std::popcount(static_cast<unsigned>(fxHookMask & workMask));
        const std::uint32_t helper = (hasWorker && activeRackFx >= 2) ? computeRackHelperPartition(costs) : 0u;
        const std::uint32_t core = workMask & ~helper;
        if (hasWorker && helper != 0u && core != 0u)
            fj->run(&Mixer::rackJob, &ctx, core, helper);
        else
        {
            if (fj != nullptr)
                fj->recordSkippedWorker();
            rackJob(&ctx, workMask);
        }
    }
    endRacks(b, workMask);
}

void Mixer::processSend(BlockBuffers& b, const Hooks& h) noexcept
{
    // Send A (with -90 dBFS idle-sleep / silent skip, symmetric with Send B)
    const bool scSubA = sidechain_ != nullptr && sidechain_->hasSubscribedSendTap(0);
    if (h.sendFx != lastSendAFx_)
    {
        lastSendAFx_ = h.sendFx;
        sendAIdleBlocks_ = 0;
        sendASleeping_ = false;
    }
    if (h.sendFx == nullptr || (! sendUsed_ && sendASleeping_))
    {
        // Send FX Off or idle-sleeping: the return is silence (audio-engine.md "Buses").
        returnRamp_.fill(nullptr, kN);
        if (returnActive_ || h.sendFx == nullptr)
        {
            storeMeter(meters_, kMeterSend, {});
            metersDirty_ = true;
        }
        returnActive_ = false;
        b.sendActive = false;
        if (scSubA)
        {
            sidechain_->publishSendTap(0, model::SidechainTap::PreFader, nullptr, nullptr);
            sidechain_->publishSendTap(0, model::SidechainTap::PostInsert, nullptr, nullptr);
            sidechain_->publishSendTap(0, model::SidechainTap::PostFader, nullptr, nullptr);
        }
    }
    else
    {
        if (sendUsed_)
        {
            sendAIdleBlocks_ = 0;
            sendASleeping_ = false;
        }
        else
        {
            b.sendBus.clear();
        }
        sendUsed_ = true;
        if (scSubA)
            sidechain_->publishSendTap(0, model::SidechainTap::PreFader, b.sendBus.l, b.sendBus.r);
        h.sendFx->process(b.sendBus.l, b.sendBus.r);
        if (scSubA)
            sidechain_->publishSendTap(0, model::SidechainTap::PostInsert, b.sendBus.l, b.sendBus.r);
        const bool silentA = dsp::isPairSilentBelow(b.sendBus.l, b.sendBus.r, kN, base::kIdleSleepThreshold);
        bool sendASleptNow = false;
        if (silentA)
        {
            if (sendAIdleBlocks_ < base::kIdleSleepHoldBlocks)
                ++sendAIdleBlocks_;
            if (sendAIdleBlocks_ >= base::kIdleSleepHoldBlocks && returnRamp_.idle())
            {
#if ! defined(NDEBUG) || defined(APP_RT_CHECKS)
                assert(! sendASleeping_ && "Send A sleep-edge cleanup invoked twice without wake");
#endif
                sendASleeping_ = true;
                sendASleptNow = true;
                returnRamp_.fill(nullptr, kN);
                returnActive_ = false;
                b.sendActive = false;
                storeMeter(meters_, kMeterSend, {});
                metersDirty_ = true;
                if (scSubA)
                {
                    sidechain_->publishSendTap(0, model::SidechainTap::PreFader, nullptr, nullptr);
                    sidechain_->publishSendTap(0, model::SidechainTap::PostInsert, nullptr, nullptr);
                    sidechain_->publishSendTap(0, model::SidechainTap::PostFader, nullptr, nullptr);
                }
            }
        }
        else
        {
            sendAIdleBlocks_ = 0;
            sendASleeping_ = false;
        }
        if (! sendASleptNow)
        {
            applyGain(returnRamp_, busGain_, return_.l, return_.r, b.sendBus.l, b.sendBus.r);
            if (scSubA)
                sidechain_->publishSendTap(0, model::SidechainTap::PostFader, return_.l, return_.r);
            returnActive_ = true;
            b.sendActive = true;
            storeMeter(meters_, kMeterSend, kernels::meter(return_.l, return_.r, kN));
            metersDirty_ = true;
        }
    }

    // Send B (with -90 dBFS idle-sleep / silent skip)
    const bool scSubB = sidechain_ != nullptr && sidechain_->hasSubscribedSendTap(1);
    if (h.sendBFx != lastSendBFx_)
    {
        lastSendBFx_ = h.sendBFx;
        sendBIdleBlocks_ = 0;
        sendBSleeping_ = false;
    }
    if (h.sendBFx == nullptr || (! sendBUsed_ && sendBSleeping_))
    {
        returnBRamp_.fill(nullptr, kN);
        returnBActive_ = false;
        b.sendBActive = false;
        if (scSubB)
        {
            sidechain_->publishSendTap(1, model::SidechainTap::PreFader, nullptr, nullptr);
            sidechain_->publishSendTap(1, model::SidechainTap::PostInsert, nullptr, nullptr);
            sidechain_->publishSendTap(1, model::SidechainTap::PostFader, nullptr, nullptr);
        }
        return;
    }
    if (sendBUsed_)
    {
        sendBIdleBlocks_ = 0;
        sendBSleeping_ = false;
    }
    else
    {
        b.sendBusB.clear();
    }
    sendBUsed_ = true;
    if (scSubB)
        sidechain_->publishSendTap(1, model::SidechainTap::PreFader, b.sendBusB.l, b.sendBusB.r);
    h.sendBFx->process(b.sendBusB.l, b.sendBusB.r);
    if (scSubB)
        sidechain_->publishSendTap(1, model::SidechainTap::PostInsert, b.sendBusB.l, b.sendBusB.r);
    const bool silentB = dsp::isPairSilentBelow(b.sendBusB.l, b.sendBusB.r, kN, base::kIdleSleepThreshold);
    if (silentB)
    {
        if (sendBIdleBlocks_ < base::kIdleSleepHoldBlocks)
            ++sendBIdleBlocks_;
        if (sendBIdleBlocks_ >= base::kIdleSleepHoldBlocks && returnBRamp_.idle())
        {
#if ! defined(NDEBUG) || defined(APP_RT_CHECKS)
            assert(! sendBSleeping_ && "Send B sleep-edge cleanup invoked twice without wake");
#endif
            sendBSleeping_ = true;
            returnBRamp_.fill(nullptr, kN);
            returnBActive_ = false;
            b.sendBActive = false;
            if (scSubB)
            {
                sidechain_->publishSendTap(1, model::SidechainTap::PreFader, nullptr, nullptr);
                sidechain_->publishSendTap(1, model::SidechainTap::PostInsert, nullptr, nullptr);
                sidechain_->publishSendTap(1, model::SidechainTap::PostFader, nullptr, nullptr);
            }
            return;
        }
    }
    else
    {
        sendBIdleBlocks_ = 0;
        sendBSleeping_ = false;
    }
    applyGain(returnBRamp_, busGain_, returnB_.l, returnB_.r, b.sendBusB.l, b.sendBusB.r);
    if (scSubB)
        sidechain_->publishSendTap(1, model::SidechainTap::PostFader, returnB_.l, returnB_.r);
    returnBActive_ = true;
    b.sendBActive = true;
}

// ---- Overshoot safety ceiling (MasterLimiter off; the law and rationale: Mixer.h) ----

float Mixer::shapeOvershoot(float x) noexcept
{
    constexpr float kHeadroom = 0.95f; // ceiling − knee: 1.0f + kHeadroom is the ±1.95f asymptote
    const float a = std::fabs(x);
    if (a <= 1.0f) [[likely]]
        return x; // finite and within ±1.0f: bit-exact identity, zero rounding (NFR-030)
    if (! std::isfinite(x)) // NaN or ±Inf never reaches the DAC
        return 0.0f;
    return std::copysign(1.0f + kHeadroom * std::tanh((a - 1.0f) * (1.0f / kHeadroom)), x);
}

void Mixer::processSafetyCeiling(float* l, float* r, int n) noexcept
{
    // The usual block lies strictly inside ±1.0f and is finite: both channels pass untouched (bit-exact). The
    // branchless IEEE predicate fails on NaN/±Inf and on anything ≥ 1.0f, so only such blocks pay the loop.
    if (dsp::isPairSilentBelow(l, r, n, 1.0f))
        return;
    for (int i = 0; i < n; ++i)
    {
        l[i] = shapeOvershoot(l[i]);
        r[i] = shapeOvershoot(r[i]);
    }
}

void Mixer::processMaster(BlockBuffers& b, const Hooks& h) noexcept
{
    const bool scSub = sidechain_ != nullptr && sidechain_->hasSubscribedMasterTap();
    if (h.masterFx != lastMasterFx_)
    {
        lastMasterFx_ = h.masterFx;
        masterFxIdleBlocks_ = 0;
        masterFxSleeping_ = false;
    }
    const bool hasMasterInput = stripOut_ != 0 || rackOut_ != 0 || returnActive_ || returnBActive_;
    const bool hasPostMasterAudio = (monitorL_ != nullptr && monitorR_ != nullptr) || b.auxActive || b.masterAuxActive;
    const bool masterFxAwake = h.masterFx != nullptr && (hasMasterInput || ! masterFxSleeping_);
    const bool xyFxAwake = h.xyFx != nullptr;
    const bool masterRampsIdle = masterRamp_.idle() && trimRamp_.idle();
    if (! hasMasterInput && ! hasPostMasterAudio && ! masterFxAwake && ! xyFxAwake && masterRampsIdle)
    {
        b.master.clear();
        if (masterActive_)
        {
            storeMeter(meters_, kMeterMaster, {});
            metersDirty_ = true;
        }
        masterActive_ = false;
        if (scSub)
        {
            sidechain_->publishMasterTap(model::SidechainTap::PreFader, nullptr, nullptr);
            sidechain_->publishMasterTap(model::SidechainTap::PostInsert, nullptr, nullptr);
            sidechain_->publishMasterTap(model::SidechainTap::PostFader, nullptr, nullptr);
        }
        return;
    }
    masterActive_ = true;
    // Sum Send A + Send B returns into mainBus PRE-MASTER (PR-MR-05) so Master FX processes the full mix + tails.
    if (returnActive_)
    {
        dsp::add(b.mainBus.l, return_.l, kN);
        dsp::add(b.mainBus.r, return_.r, kN);
        mainBusDirty_ = true;
    }
    if (returnBActive_)
    {
        dsp::add(b.mainBus.l, returnB_.l, kN);
        dsp::add(b.mainBus.r, returnB_.r, kN);
        mainBusDirty_ = true;
    }
    if (scSub)
        sidechain_->publishMasterTap(model::SidechainTap::PreFader, b.mainBus.l, b.mainBus.r);
    if (masterFxAwake)
    {
        if (hasMasterInput)
        {
            masterFxIdleBlocks_ = 0;
            masterFxSleeping_ = false;
        }
        h.masterFx->process(b.mainBus.l, b.mainBus.r);
        mainBusDirty_ = true;
        const bool silentM = dsp::isPairSilentBelow(b.mainBus.l, b.mainBus.r, kN, base::kIdleSleepThreshold);
        if (! hasMasterInput && silentM)
        {
            if (masterFxIdleBlocks_ < base::kIdleSleepHoldBlocks)
                ++masterFxIdleBlocks_;
            if (masterFxIdleBlocks_ >= base::kIdleSleepHoldBlocks && masterRampsIdle)
            {
#if ! defined(NDEBUG) || defined(APP_RT_CHECKS)
                assert(! masterFxSleeping_ && "Master sleep-edge cleanup invoked twice without wake");
#endif
                masterFxSleeping_ = true;
            }
        }
        else if (! silentM)
        {
            masterFxIdleBlocks_ = 0;
            masterFxSleeping_ = false;
        }
        if (! hasMasterInput && ! hasPostMasterAudio && ! xyFxAwake && masterFxSleeping_ && masterRampsIdle)
        {
            b.master.clear();
            storeMeter(meters_, kMeterMaster, {});
            metersDirty_ = true;
            masterActive_ = false;
            if (scSub)
            {
                sidechain_->publishMasterTap(model::SidechainTap::PreFader, nullptr, nullptr);
                sidechain_->publishMasterTap(model::SidechainTap::PostInsert, nullptr, nullptr);
                sidechain_->publishMasterTap(model::SidechainTap::PostFader, nullptr, nullptr);
            }
            return;
        }
    }
    if (scSub)
        sidechain_->publishMasterTap(model::SidechainTap::PostInsert, b.mainBus.l, b.mainBus.r);
    auto& m = b.master;
    std::memcpy(&m, &b.mainBus, sizeof(StereoBlock));
    if (monitorL_ != nullptr && monitorR_ != nullptr) // + input monitor, before the master fader
    {
        dsp::add(m.l, monitorL_, kN);
        dsp::add(m.r, monitorR_, kN);
    }
    if (h.xyFx != nullptr) // XY FX strictly BEFORE masterRamp_ & AFS (ADR-DSP-LIFECYCLE §6.1)
        h.xyFx->process(m.l, m.r);
    applyGain(masterRamp_, busGain_, m.l, m.r, m.l, m.r);
    if (b.auxActive) // post-master additions (preview, metronome)
    {
        dsp::add(m.l, b.aux.l, kN);
        dsp::add(m.r, b.aux.r, kN);
    }
    if (b.masterAuxActive) // master-only post-master additions (metronome monitor=Master only)
    {
        dsp::add(m.l, b.masterAux.l, kN);
        dsp::add(m.r, b.masterAux.r, kN);
    }
    if (globals_[static_cast<std::size_t>(GlobalParam::MasterLimiter)] != 0)
        limiter_.process(m.l, m.r, kN);
    else // off (default): |x| ≤ 1.0f stays bit-exact (NFR-030); the C1 ceiling folds any summed overshoot
        processSafetyCeiling(m.l, m.r, kN);
    if (scSub)
        sidechain_->publishMasterTap(model::SidechainTap::PostFader, m.l, m.r);
    storeMeter(meters_, kMeterMaster, kernels::meter(m.l, m.r, kN));
    metersDirty_ = true;
    if (trimInMaster_) // MIX-060 output trim (main); otherwise the output stage trims every output
        applyGain(trimRamp_, busGain2_, m.l, m.r, m.l, m.r);
    else
        trimRamp_.fill(nullptr, kN); // keep the ramp's state (global() / a later setTrimInMaster(true))
}
} // namespace engine::mix
