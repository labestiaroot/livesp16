// SYSTEM STATUS & Service Test Mode Diagnostics (`utility.status`, Ola 5).
// 3 sub-views navigable via BAR 1..3, touch tabs, or Selector (SHIFT+Selector on Tab 3):
//   1. SYSTEM & AUDIO: OS/DSP CPU, LoadMeter overruns, DDR RSS/Peak, thermal, audio device/SR/period/xruns,
//      AFS loopLive / send+return peak / polarity+latency (+ afs.ping trigger), CLAP+LV2+Tier S plugins,
//      NestedRack64 active voices & cell mask, Pro DJ Link (LS_L_250_1) + Ableton Link peers.
//   2. PAD, TOUCH & HAL (H-05 RO): 16 pads raw ADC (GGF1685 valid range 48..504), touch RX[0x2c..0x2f],
//      pots (MASTER/DRIVE/HPF) + TouchStrip, GPIO134 (LMT) & GPIO133 (SEL) [RAM SHADOW RO], PanelStats.
//   3. LED & ENCODER TEST: Live P1..P6 + Selector deltas, last button/note/control received, and
//      safe LED SWEEP (0..74) action via LampBus.
#include "ui/screens/diag/SystemStatusAccess.h"

#include "core/util/CpuUsage.h"
#include "io/controllers/ControlNames.h"
#include "io/controllers/LampRules.h"
#include "ui/descriptors/ScreenSpec.h"
#include "ui/shell/LampModel.h"
#include "ui/shell/Layout.h"
#include "ui/shell/ParamAccess.h"
#include "ui/shell/ShellApi.h"
#include "ui/shell/StripOwner.h"
#include "ui/shell/UiState.h"
#include "ui/theme/Draw.h"
#include "ui/theme/Theme.h"
#include "ui/widgets/Button.h"
#include "ui/widgets/Segmented.h"
#include "ui/widgets/Widget.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>

namespace ui::diag
{
namespace
{
namespace tk = ::theme::tokens;
namespace L = layout;
using Kind = io::ControlEvent::Kind;

constexpr double kRefreshIntervalMs = 100.0;
constexpr double kCpuSampleIntervalMs = 1000.0;
constexpr int kGgfPadMin = 48;
constexpr int kGgfPadMax = 504;

constexpr std::array<std::string_view, 3> kTabLabels{
    "1: SYSTEM & AUDIO",
    "2: PAD, TOUCH & HAL",
    "3: LED & ENCODER",
};

constexpr RectF kBodyRect{16.0f, L::contentTop, 1248.0f, L::contentH};
constexpr RectF kTabSegRect{16.0f, 152.0f, 880.0f, 44.0f};
constexpr RectF kHintBadgeRect{904.0f, 152.0f, 360.0f, 44.0f};

// Sub-view 0 (SYSTEM & AUDIO)
constexpr RectF kSysCpuCard{16.0f, 204.0f, 616.0f, 196.0f};
constexpr RectF kSysAudioCard{16.0f, 408.0f, 616.0f, 200.0f};
constexpr RectF kSysPluginCard{648.0f, 204.0f, 616.0f, 196.0f};
constexpr RectF kSysNetCard{648.0f, 408.0f, 616.0f, 200.0f};
constexpr RectF kAfsPingBtn{488.0f, 566.0f, 128.0f, 34.0f};

// Sub-view 1 (PAD, TOUCH & HAL)
constexpr RectF kPadPanelRect{16.0f, 204.0f, 676.0f, 404.0f};
constexpr RectF kTouchPotCard{708.0f, 204.0f, 556.0f, 196.0f};
constexpr RectF kHalShadowCard{708.0f, 408.0f, 556.0f, 200.0f};

// Sub-view 2 (LED & ENCODER TEST)
constexpr RectF kEncCard{16.0f, 204.0f, 1248.0f, 224.0f};
constexpr RectF kLastInputCard{16.0f, 436.0f, 720.0f, 172.0f};
constexpr RectF kLedSweepCard{748.0f, 436.0f, 516.0f, 172.0f};
constexpr RectF kSweepBtn{768.0f, 544.0f, 272.0f, 48.0f};
constexpr RectF kResetBtn{1052.0f, 544.0f, 192.0f, 48.0f};

float toDbSafe(float lin) noexcept
{
    return lin > 1.0e-6f ? 20.0f * std::log10(lin) : -120.0f;
}

const char* sourceName(std::uint8_t src, char* buf, std::size_t n) noexcept
{
    switch (src)
    {
    case io::kSourcePanel:
        return "panel";
    case io::kSourceKeyboard:
        return "keyboard";
    case io::kSourceVirtual:
        return "virtual";
    case io::kSourceStrip:
        return "strip";
    default:
        if (src >= io::kSourceMidi)
        {
            std::snprintf(buf, n, "midi:%u", static_cast<unsigned>(src - io::kSourceMidi));
            return buf;
        }
        std::snprintf(buf, n, "src:%u", static_cast<unsigned>(src));
        return buf;
    }
}

void drawCard(DrawList& dl, const tk::Palette& p, RectF r, std::string_view title, std::string_view badge = {},
              std::uint32_t badgeCol = 0)
{
    dl.fill(r, p.surface2, tk::radiusM);
    dl.stroke(r, p.border, 1.0f, tk::radiusM);
    draw::hline(dl, r.x + 12.0f, r.x + r.w - 12.0f, r.y + 36.0f, p.border);
    dl.text(r.x + 16.0f, r.y + 20.0f, Align::Left, TextStyleId::Label, p.text2, title);
    if (! badge.empty())
        dl.text(r.x + r.w - 16.0f, r.y + 20.0f, Align::Right, TextStyleId::Caption, badgeCol != 0 ? badgeCol : p.text2,
                badge);
}

void drawKvRow(DrawList& dl, const tk::Palette& p, float x, float y, float w, std::string_view key,
               std::string_view val, std::uint32_t valCol = 0)
{
    dl.text(x, y, Align::Left, TextStyleId::Caption, p.text2, key);
    dl.text(x + w, y, Align::Right, TextStyleId::BodyStrong, valCol != 0 ? valCol : p.text1, val);
}

void drawBar(DrawList& dl, const tk::Palette& p, RectF r, float frac01, std::uint32_t fillCol)
{
    dl.fill(r, p.surface1, 2.0f);
    const float f = std::clamp(frac01, 0.0f, 1.0f);
    if (f > 0.0f)
        dl.fill({r.x, r.y, r.w * f, r.h}, fillCol, 2.0f);
}

class SystemStatusView final : public Widget, public StripOwner, public LampSource
{
public:
    explicit SystemStatusView(const WidgetArgs& a) noexcept : shell_(a.shell)
    {
        if (a.params != nullptr)
        {
            afsProcessor_ = a.params->find("afs.processor");
            afsLatency_ = a.params->find("afs.latency");
            afsPolarity_ = a.params->find("afs.polarity");
            afsInvertReturn_ = a.params->find("afs.invertReturn");
            afsPing_ = a.params->find("afs.ping");
        }
        seenGlobalSeq_ = inputTelemetry().seq;
        (void)cpu_.sample();
        lastCpuSampleMs_ = 0.0;
        refreshSnapshot(0.0);
    }

    ~SystemStatusView() override
    {
        if (ledSweepActive_)
        {
            std::string ignored;
            if (systemStatusEnv().setLedSweep)
                (void)systemStatusEnv().setLedSweep(false, ignored);
            ledSweepActive_ = false;
        }
    }

    RectF bounds() const noexcept override { return kBodyRect; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        if (! hasSnapshot_)
            refreshSnapshot(ctx.nowMs);

        // Top sub-view segmented tabs + navigation hint.
        SegmentedModel seg;
        seg.items = kTabLabels;
        seg.selected = tab_;
        Segmented::draw(dl, ctx, kTabSegRect, seg);

        dl.fill(kHintBadgeRect, p.surface1, tk::radiusS);
        dl.stroke(kHintBadgeRect, p.border, 1.0f, tk::radiusS);
        dl.text(kHintBadgeRect.x + kHintBadgeRect.w * 0.5f, kHintBadgeRect.y + kHintBadgeRect.h * 0.5f, Align::Centre,
                TextStyleId::Caption, p.text2,
                tab_ == 2 ? "BAR 1-3  |  SHIFT+SEL  |  TAP TAB" : "BAR 1-3  |  SEL  |  TAP TAB");

        if (tab_ == 0)
            buildSystemAndAudio(dl, ctx);
        else if (tab_ == 1)
            buildPadTouchAndHal(dl, ctx);
        else
            buildLedAndEncoder(dl, ctx);
    }

    bool handle(const io::ControlEvent& e, UiContext& ctx) override
    {
        recordLocalOrSync(e);

        if (e.kind == Kind::Press)
        {
            if (e.control == io::Control::Bar1)
                return selectTab(0);
            if (e.control == io::Control::Bar2)
                return selectTab(1);
            if (e.control == io::Control::Bar3)
                return selectTab(2);
            if (e.control == io::Control::SelectorPush && tab_ == 2)
            {
                toggleLedSweep();
                return true;
            }
        }

        if (e.kind == Kind::Turn && e.control == io::Control::Selector)
        {
            const bool shift = shell_ != nullptr && shell_->state().shift;
            if (tab_ < 2 || shift)
            {
                const int step = e.value > 0 ? 1 : (e.value < 0 ? -1 : 0);
                if (step != 0)
                    return selectTab(std::clamp(tab_ + step, 0, 2));
            }
            return true;
        }

        if (! touch::isTouch(e) || e.value != touch::kDown)
            return false;

        const float tx = touch::x(e), ty = touch::y(e);
        if (contains(kTabSegRect, tx, ty))
        {
            const Segmented seg(kTabSegRect, {kTabLabels, tab_});
            const int idx = seg.segmentAt(tx, ty);
            if (idx >= 0 && idx < 3)
                return selectTab(idx);
        }

        if (tab_ == 0 && contains(kAfsPingBtn, tx, ty) && afsPing_ != nullptr && shell_ != nullptr)
        {
            const float next = shell_->values().get(*afsPing_, 0) + 1.0f;
            shell_->values().set(*afsPing_, 0, next > afsPing_->maxValue ? 0.0f : next);
            refreshSnapshot(ctx.nowMs);
            return true;
        }

        if (tab_ == 2)
        {
            if (contains(kSweepBtn, tx, ty))
            {
                toggleLedSweep();
                return true;
            }
            if (contains(kResetBtn, tx, ty))
            {
                resetInputTelemetry();
                localInput_ = {};
                seenGlobalSeq_ = inputTelemetry().seq;
                return true;
            }
        }
        return contains(kBodyRect, tx, ty);
    }

    bool dirty(double nowMs) const override
    {
        bool changed = tabChanged_;
        tabChanged_ = false;
        if (nowMs - lastRefreshMs_ >= kRefreshIntervalMs)
        {
            refreshSnapshot(nowMs);
            changed = true;
        }
        if (inputTelemetry().seq != seenGlobalSeq_)
        {
            syncGlobalInput();
            changed = true;
        }
        return changed || ledSweepActive_;
    }

    // StripOwner: monitor P1..P6 encoder turns on Tab 2 (and allow encoder test everywhere).
    bool stripTurnUnbound(int column0, int detents, bool /*fine*/) override
    {
        if (column0 < 0 || column0 >= 6 || detents == 0)
            return false;
        const io::ControlEvent synthetic{Kind::Turn, io::knob(column0 + 1), static_cast<std::int16_t>(detents),
                                         io::kSourcePanel, lastRefreshMs_};
        recordLocalOrSync(synthetic);
        return true;
    }

    // LampSource: paint BAR 1..3 for active tab + LED sweep preview on LampFrame.
    void lamps(io::LampFrame& frame, double nowMs) const override
    {
        frame[io::Control::Bar1] = {tab_ == 0 ? io::LampMode::On : io::LampMode::Dim, io::lampcolour::white, 0};
        frame[io::Control::Bar2] = {tab_ == 1 ? io::LampMode::On : io::LampMode::Dim, io::lampcolour::white, 0};
        frame[io::Control::Bar3] = {tab_ == 2 ? io::LampMode::On : io::LampMode::Dim, io::lampcolour::white, 0};
        if (ledSweepActive_)
        {
            const int step = static_cast<int>(nowMs / 80.0) & 63;
            const int phase = (step / 16) & 3;
            const int pos = step & 15;
            constexpr std::array<std::uint32_t, 4> kPhaseColours{
                io::lampcolour::red,
                io::lampcolour::green,
                io::lampcolour::blue,
                io::lampcolour::white,
            };
            const std::uint32_t col = kPhaseColours[static_cast<std::size_t>(phase)];
            for (int i = 0; i < 16; ++i)
            {
                const auto mode = (i == pos) ? io::LampMode::On : io::LampMode::Dim;
                frame[io::pad(i + 1)] = {mode, col, 0};
                frame[io::step(i + 1)] = {mode, col, 0};
            }
        }
    }

private:
    bool selectTab(int idx) noexcept
    {
        if (idx < 0 || idx > 2 || idx == tab_)
            return true;
        tab_ = idx;
        tabChanged_ = true;
        return true;
    }

    void toggleLedSweep()
    {
        const bool next = ! ledSweepActive_;
        std::string msg;
        bool hwOk = false;
        if (systemStatusEnv().setLedSweep)
            hwOk = systemStatusEnv().setLedSweep(next, msg);
        ledSweepActive_ = next;
        if (msg.empty())
            sweepStatus_.set(next ? "SWEEP ACTIVE (0..74 VIRTUAL)" : "IDLE");
        else
            sweepStatus_.set(msg);
        if (shell_ != nullptr)
        {
            ToastRequest toast;
            toast.hasGlyph = true;
            toast.glyph =
                (! next || hwOk || ! systemStatusEnv().setLedSweep) ? glyph::Kind::Check : glyph::Kind::Caution;
            toast.text = msg.empty() ? (next ? "LED sweep started (0..74)" : "LED sweep stopped") : msg;
            shell_->showToast(std::move(toast));
        }
        tabChanged_ = true;
    }

    void syncGlobalInput() const noexcept
    {
        const auto& g = inputTelemetry();
        localInput_ = g;
        seenGlobalSeq_ = g.seq;
    }

    void recordLocalOrSync(const io::ControlEvent& e) noexcept
    {
        if (inputTelemetry().seq != seenGlobalSeq_)
        {
            syncGlobalInput();
            return;
        }
        ++localInput_.eventCount;
        if (e.kind == Kind::Turn)
        {
            if (io::isKnob(e.control))
            {
                const int idx = io::indexOf(e.control) - 1;
                if (idx >= 0 && idx < 6)
                {
                    localInput_.encoderLastDelta[static_cast<std::size_t>(idx)] = e.value;
                    localInput_.encoderTotal[static_cast<std::size_t>(idx)] += e.value;
                }
            }
            else if (e.control == io::Control::Selector)
            {
                localInput_.selectorLastDelta = e.value;
                localInput_.selectorTotal += e.value;
            }
        }
        if (e.control != io::Control::Screen)
        {
            localInput_.hasLast = true;
            localInput_.lastControl = e.control;
            localInput_.lastKind = e.kind;
            localInput_.lastValue = e.value;
            localInput_.lastSource = e.source;
        }
        tabChanged_ = true;
    }

    void refreshSnapshot(double nowMs) const noexcept
    {
        hasSnapshot_ = true;
        lastRefreshMs_ = nowMs;
        if (nowMs - lastCpuSampleMs_ >= kCpuSampleIntervalMs || lastCpuSampleMs_ == 0.0)
        {
            lastCpuSampleMs_ = nowMs;
            (void)cpu_.sample();
        }
        if (systemStatusEnv().snapshot)
            snap_ = systemStatusEnv().snapshot();
        else
            snap_ = {};

        if (snap_.systemCpuPercent < 0.0f && cpu_.percent() >= 0.0f)
            snap_.systemCpuPercent = cpu_.percent();

        if (shell_ != nullptr && shell_->feeds().live())
        {
            const auto& ph = shell_->feeds().playhead();
            if (snap_.rackActiveVoices == 0 && ph.rackActiveVoices > 0)
                snap_.rackActiveVoices = ph.rackActiveVoices;
            if (snap_.rackActiveCellMask == 0 && ph.rackActiveCellMask != 0)
                snap_.rackActiveCellMask = ph.rackActiveCellMask;
        }
        if (inputTelemetry().seq != seenGlobalSeq_)
            syncGlobalInput();
    }

    float paramVal(const core::ParamSpec* s) const noexcept
    {
        return (s != nullptr && shell_ != nullptr) ? shell_->values().get(*s, 0) : 0.0f;
    }

    void buildSystemAndAudio(DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        FixedText<96> buf;

        // 1. COMPUTE & MEMORY
        drawCard(dl, p, kSysCpuCard, "COMPUTE & MEMORY", snap_.thermalC > -100.0f ? "LINUX SYSFS" : "HOST");
        const float x0 = kSysCpuCard.x + 16.0f;
        const float w0 = kSysCpuCard.w - 32.0f;

        if (snap_.systemCpuPercent >= 0.0f && snap_.cpuFreqKhz > 0)
            buf.format("%.1f%%  @ %ld MHz", static_cast<double>(snap_.systemCpuPercent), snap_.cpuFreqKhz / 1000L);
        else if (snap_.systemCpuPercent >= 0.0f)
            buf.format("%.1f%%", static_cast<double>(snap_.systemCpuPercent));
        else
            buf.set("--");
        drawKvRow(dl, p, x0, 260.0f, w0, "OS CPU USAGE", buf.view(),
                  snap_.systemCpuPercent >= 85.0f ? p.warn : p.text1);

        buf.format("%.1f%%  (avg %.0fk / p95 %.0fk / max %.0fk cyc)", snap_.engineLoadPercent,
                   snap_.engineAvgCycles / 1000.0, snap_.engineP95Cycles / 1000.0, snap_.engineMaxCycles / 1000.0);
        drawKvRow(dl, p, x0, 290.0f, w0, "DSP LOADMETER", buf.view(),
                  snap_.engineLoadPercent >= 80.0 ? p.warn : p.text1);

        buf.format("%llu  (blocks %llu)", static_cast<unsigned long long>(snap_.engineOverruns),
                   static_cast<unsigned long long>(snap_.engineBlocks));
        drawKvRow(dl, p, x0, 320.0f, w0, "DSP OVERRUNS", buf.view(), snap_.engineOverruns > 0 ? p.rec : p.play);

        if (snap_.rssKb >= 0 && snap_.peakRssKb >= 0)
            buf.format("%.1f / %.1f MB", static_cast<double>(snap_.rssKb) / 1024.0,
                       static_cast<double>(snap_.peakRssKb) / 1024.0);
        else
            buf.set("N/A");
        drawKvRow(dl, p, x0, 350.0f, w0, "DDR RSS / PEAK", buf.view());

        if (snap_.thermalC > -100.0f && snap_.memTotalKb > 0)
            buf.format("%.1f C  |  FREE %ld / %ld MB", static_cast<double>(snap_.thermalC), snap_.memAvailKb / 1024L,
                       snap_.memTotalKb / 1024L);
        else if (snap_.thermalC > -100.0f)
            buf.format("%.1f C", static_cast<double>(snap_.thermalC));
        else if (snap_.memTotalKb > 0)
            buf.format("N/A  |  FREE %ld / %ld MB", snap_.memAvailKb / 1024L, snap_.memTotalKb / 1024L);
        else
            buf.set("N/A");
        drawKvRow(dl, p, x0, 380.0f, w0, "THERMAL / RAM", buf.view(),
                  snap_.thermalC >= 85.0f ? p.rec : (snap_.thermalC >= 75.0f ? p.warn : p.text1));

        // 2. AUDIO & AFS LOOP
        const bool externalAfs = afsProcessor_ != nullptr && paramVal(afsProcessor_) >= 0.5f;
        drawCard(dl, p, kSysAudioCard, "AUDIO & AFS LOOP", snap_.audioRealtime ? "SCHED_FIFO" : "NON-RT",
                 snap_.audioRealtime ? p.play : p.text2);
        const float ax = kSysAudioCard.x + 16.0f;
        const float aw = kSysAudioCard.w - 32.0f;

        if (! snap_.audioDevice.empty())
            buf.format("%s  %.1f kHz / %u frm", snap_.audioDevice.c_str(),
                       static_cast<double>(snap_.sampleRate) / 1000.0, snap_.periodFrames);
        else
            buf.set("NO AUDIO DEVICE");
        drawKvRow(dl, p, ax, 464.0f, aw, "DEVICE / SR / PERIOD", buf.view());

        buf.format("%llu  (periods %llu)", static_cast<unsigned long long>(snap_.audioXruns),
                   static_cast<unsigned long long>(snap_.audioPeriods));
        drawKvRow(dl, p, ax, 492.0f, aw, "AUDIO XRUNS", buf.view(), snap_.audioXruns > 0 ? p.rec : p.play);

        if (snap_.afsLoopFrames >= 0)
            buf.format("%s  (frm %lld  drops %llu)", snap_.afsLoopLive ? "LIVE" : "SILENT",
                       static_cast<long long>(snap_.afsLoopFrames),
                       static_cast<unsigned long long>(snap_.afsLoopDrops));
        else
            buf.format("%s (NO LOOP)", externalAfs ? "EXTERNAL" : "MODEL");
        drawKvRow(dl, p, ax, 520.0f, aw, "AFS LOOP", buf.view(),
                  snap_.afsLoopLive ? p.play : (snap_.afsLoopFrames >= 0 ? p.warn : p.text2));

        buf.format("SND %.1f dB  /  RTN %.1f dB", static_cast<double>(toDbSafe(snap_.afsSendPeak)),
                   static_cast<double>(toDbSafe(snap_.afsReturnPeak)));
        drawKvRow(dl, p, ax, 548.0f, aw, "SEND / RETURN PEAK", buf.view());

        const long lat = afsLatency_ != nullptr ? std::lround(paramVal(afsLatency_)) : 0;
        const long pol = afsPolarity_ != nullptr ? std::lround(paramVal(afsPolarity_)) : 0;
        const bool inv = afsInvertReturn_ != nullptr && paramVal(afsInvertReturn_) >= 0.5f;
        if (lat < 0)
            buf.format("FAILED  |  %s", inv ? "INV 180" : "NORM 0");
        else if (lat > 0)
            buf.format("%ld smp  |  %s", lat, pol < 0 ? "INV -180" : (inv ? "INV ON" : "OK 0"));
        else
            buf.format("--  |  %s", inv ? "INV 180" : "NORM 0");
        dl.text(ax, 583.0f, Align::Left, TextStyleId::Caption, p.text2, "POLARITY / LATENCY");
        dl.text(kAfsPingBtn.x - 16.0f, 583.0f, Align::Right, TextStyleId::BodyStrong,
                lat < 0 ? p.rec : (pol < 0 ? p.warn : p.text1), buf.view());
        Button::draw(dl, ctx, kAfsPingBtn, {"PING LOOP", ButtonStyle::Plain, afsPing_ == nullptr, false, false});

        // 3. PLUGINS & NESTEDRACK64
        const int totalActive = snap_.activeClapPlugins + snap_.activeLv2Plugins + snap_.activeTierSPlugins;
        drawCard(dl, p, kSysPluginCard, "PLUGINS & NESTEDRACK64", totalActive > 0 ? "ACTIVE" : "IDLE",
                 totalActive > 0 ? p.accent : p.text2);
        const float px = kSysPluginCard.x + 16.0f;
        const float pw = kSysPluginCard.w - 32.0f;

        buf.format("TOTAL %d  (CLAP %d  |  LV2 %d  |  TIER-S %d)", totalActive, snap_.activeClapPlugins,
                   snap_.activeLv2Plugins, snap_.activeTierSPlugins);
        drawKvRow(dl, p, px, 260.0f, pw, "HOSTED INSTANCES", buf.view());

        buf.format("%d entries", snap_.totalCataloguePlugins);
        drawKvRow(dl, p, px, 290.0f, pw, "UNIFIED CATALOGUE", buf.view());

        buf.format("%d / 48", snap_.rackActiveVoices);
        drawKvRow(dl, p, px, 320.0f, pw, "RACK64 VOICES", buf.view(), snap_.rackActiveVoices > 0 ? p.play : p.text1);

        buf.format("0x%016llX", static_cast<unsigned long long>(snap_.rackActiveCellMask));
        drawKvRow(dl, p, px, 350.0f, pw, "RACK64 CELL MASK", buf.view());

        // 16-bit compressed cell mask indicator strip (4 banks OR'd into 16 indicators).
        dl.text(px, 380.0f, Align::Left, TextStyleId::Caption, p.text2, "CELL ACTIVITY (16x4)");
        for (int b = 0; b < 16; ++b)
        {
            const std::uint64_t bankSlice = (snap_.rackActiveCellMask >> (b * 4)) & 0xFULL;
            const RectF dot{px + 260.0f + static_cast<float>(b) * 20.0f, 372.0f, 14.0f, 14.0f};
            dl.fill(dot, bankSlice != 0 ? p.play : p.surface1, 3.0f);
            dl.stroke(dot, bankSlice != 0 ? p.play : p.border, 1.0f, 3.0f);
        }

        // 4. NETWORK & SYNC (PRO DJ LINK LS_L_250_1 + ABLETON LINK)
        drawCard(dl, p, kSysNetCard, "NETWORK & SYNC (LS_L_250_1)",
                 snap_.proDjLinkRunning ? (snap_.ethUp ? "ETH UP" : "ETH DOWN") : "STOPPED",
                 snap_.proDjLinkRunning && snap_.ethUp ? p.play : p.text2);
        const float nx = kSysNetCard.x + 16.0f;
        const float nw = kSysNetCard.w - 32.0f;

        if (snap_.proDjLinkRunning)
            buf.format("%zu peer%s  |  %.1f BPM%s", snap_.proDjPeers, snap_.proDjPeers == 1 ? "" : "s",
                       snap_.proDjMasterBpm, snap_.autoIp ? "  [AutoIP]" : "");
        else
            buf.set("DISABLED");
        drawKvRow(dl, p, nx, 464.0f, nw, "PRO DJ LINK", buf.view(), snap_.proDjPeers > 0 ? p.play : p.text1);

        if (snap_.abletonLinkActive)
            buf.format("ACTIVE (%d peer%s)", snap_.abletonLinkPeers, snap_.abletonLinkPeers == 1 ? "" : "s");
        else
            buf.format("OFF (%d peers)", snap_.abletonLinkPeers);
        drawKvRow(dl, p, nx, 494.0f, nw, "ABLETON LINK", buf.view(), snap_.abletonLinkActive ? p.accent : p.text2);

        if (! snap_.netInterface.empty())
            buf.format("%s  |  %s", snap_.netInterface.c_str(), snap_.netIp.empty() ? "no IPv4" : snap_.netIp.c_str());
        else
            buf.set("N/A");
        drawKvRow(dl, p, nx, 524.0f, nw, "INTERFACE / IP", buf.view());

        buf.set(snap_.netMac.empty() ? "N/A" : snap_.netMac);
        drawKvRow(dl, p, nx, 554.0f, nw, "MAC ADDRESS (RO)", buf.view());

        buf.set(snap_.halAvailable ? "IMX6 HARDWARE" : "HOST / DESKTOP");
        drawKvRow(dl, p, nx, 584.0f, nw, "PLATFORM TARGET", buf.view(), p.text2);
    }

    void buildPadTouchAndHal(DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        FixedText<96> buf;

        // 1. 16 PADS RAW ADC (4x4 physical layout: top row P13..16, bottom row P1..4)
        drawCard(dl, p, kPadPanelRect, "16 PADS RAW ADC", "GGF1685 VALID: 48..504", p.accent);
        constexpr float cellW = 152.0f, cellH = 78.0f, gapX = 12.0f, gapY = 10.0f;
        constexpr float gridX0 = 32.0f, gridY0 = 248.0f;
        for (int row = 0; row < 4; ++row)
        {
            for (int col = 0; col < 4; ++col)
            {
                const int padIdx0 = (3 - row) * 4 + col; // P13..16 top, P1..4 bottom
                const RectF cell{gridX0 + static_cast<float>(col) * (cellW + gapX),
                                 gridY0 + static_cast<float>(row) * (cellH + gapY), cellW, cellH};
                const int raw = snap_.padAdcRaw[static_cast<std::size_t>(padIdx0)];
                const bool validWindow = raw >= kGgfPadMin && raw <= kGgfPadMax;
                const bool highHit = raw > kGgfPadMax;
                const std::uint32_t borderCol = highHit ? p.accent : (validWindow ? p.play : p.border);
                const std::uint32_t valCol =
                    raw < 0 ? p.text3 : (highHit ? p.accent : (validWindow ? p.play : p.text1));

                dl.fill(cell, p.surface1, tk::radiusS);
                dl.stroke(cell, borderCol, (validWindow || highHit) ? 1.5f : 1.0f, tk::radiusS);

                buf.format("P%d", padIdx0 + 1);
                dl.text(cell.x + 10.0f, cell.y + 18.0f, Align::Left, TextStyleId::Caption, p.text2, buf.view());

                if (raw < 0)
                    buf.set("N/A");
                else
                    buf.format("%d", raw);
                dl.text(cell.x + cell.w * 0.5f, cell.y + 44.0f, Align::Centre, TextStyleId::Value, valCol, buf.view());

                const float frac = raw >= 0 ? static_cast<float>(raw) / 1023.0f : 0.0f;
                drawBar(dl, p, {cell.x + 10.0f, cell.y + cell.h - 12.0f, cell.w - 20.0f, 4.0f}, frac, valCol);
            }
        }

        // 2. TOUCH RX[0x2c..0x2f] & POTS + TOUCH STRIP
        drawCard(dl, p, kTouchPotCard, "TOUCH RX[0x2C..0x2F] & POTS", snap_.touchPressed ? "TOUCH DOWN" : "TOUCH UP",
                 snap_.touchPressed ? p.accent : p.text2);
        const float tx = kTouchPotCard.x + 16.0f;
        const float tw = kTouchPotCard.w - 32.0f;

        if (snap_.touchRawX >= 0 && snap_.touchRawY >= 0)
            buf.format("X=%d  Y=%d  (%s)", snap_.touchRawX, snap_.touchRawY, snap_.touchPressed ? "DOWN" : "UP");
        else
            buf.set("N/A (NO SPI PANEL)");
        drawKvRow(dl, p, tx, 260.0f, tw, "LCD TOUCH RAW", buf.view(), snap_.touchPressed ? p.accent : p.text1);

        auto formatPot = [&buf](float v)
        {
            if (v < 0.0f)
                buf.set("N/A");
            else
                buf.format("%.2f  (%d%%)", static_cast<double>(v), static_cast<int>(std::lround(v * 100.0f)));
        };
        formatPot(snap_.potMaster);
        drawKvRow(dl, p, tx, 290.0f, tw, "POT: MASTER", buf.view());
        formatPot(snap_.potDrive);
        drawKvRow(dl, p, tx, 320.0f, tw, "POT: AFS DRIVE", buf.view());
        formatPot(snap_.potHpf);
        drawKvRow(dl, p, tx, 350.0f, tw, "POT: AFS HPF", buf.view());

        if (snap_.stripPos >= 0.0f)
            buf.format("%.2f  (%s)", static_cast<double>(snap_.stripPos), snap_.stripTouched ? "CONTACT" : "IDLE");
        else
            buf.set("N/A");
        drawKvRow(dl, p, tx, 380.0f, tw, "TOUCH STRIP", buf.view(), snap_.stripTouched ? p.play : p.text1);

        // 3. HAL SHADOW (H-05 RO) & PANEL SPI
        drawCard(dl, p, kHalShadowCard, "HAL SHADOW (H-05 RO) & SPI", snap_.panelRunning ? "SPI RUNNING" : "OFFLINE",
                 snap_.panelRunning ? p.play : p.text2);
        const float hx = kHalShadowCard.x + 16.0f;
        const float hw = kHalShadowCard.w - 32.0f;

        auto formatShadow = [&buf](int v, const char* lo, const char* hi)
        {
            if (v < 0)
                buf.set("[RAM SHADOW RO] UNWRITTEN (-1)");
            else
                buf.format("[RAM SHADOW RO] %s (%d)", v != 0 ? hi : lo, v != 0 ? 1 : 0);
        };
        formatShadow(snap_.gpio134LmtShadow, "OFF", "ON");
        drawKvRow(dl, p, hx, 464.0f, hw, "GPIO134 (LMT)", buf.view(), snap_.gpio134LmtShadow >= 0 ? p.play : p.text2);

        formatShadow(snap_.gpio133SelShadow, "FILTER", "THRU");
        drawKvRow(dl, p, hx, 494.0f, hw, "GPIO133 (SEL)", buf.view(), snap_.gpio133SelShadow >= 0 ? p.accent : p.text2);

        buf.format("%ld", snap_.panelFrames);
        drawKvRow(dl, p, hx, 524.0f, hw, "PANEL RX FRAMES", buf.view());

        buf.format("CRC %ld  |  DROP %ld", snap_.panelBadCrc, snap_.panelDropped);
        drawKvRow(dl, p, hx, 554.0f, hw, "SPI CRC / DROPPED", buf.view(),
                  (snap_.panelBadCrc > 0 || snap_.panelDropped > 0) ? p.rec : p.play);

        drawKvRow(dl, p, hx, 584.0f, hw, "SAFETY GUARD", "H-05 NO GPIO READ()", p.play);
    }

    void buildLedAndEncoder(DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        FixedText<96> buf;

        // 1. ENCODERS P1..P6 + SELECTOR
        drawCard(dl, p, kEncCard, "ENCODER DELTAS (P1..P6 + SELECTOR)", "TURN KNOBS OR SELECTOR");
        constexpr float encW = 164.0f, encH = 156.0f, encGap = 12.0f, encX0 = 28.0f, encY0 = 252.0f;
        for (int i = 0; i < 7; ++i)
        {
            const RectF cell{encX0 + static_cast<float>(i) * (encW + encGap), encY0, encW, encH};
            const bool isSel = (i == 6);
            const int delta =
                isSel ? localInput_.selectorLastDelta : localInput_.encoderLastDelta[static_cast<std::size_t>(i)];
            const long total =
                isSel ? localInput_.selectorTotal : localInput_.encoderTotal[static_cast<std::size_t>(i)];
            const bool active = delta != 0 || total != 0;

            dl.fill(cell, p.surface1, tk::radiusS);
            dl.stroke(cell, active ? p.accent : p.border, active ? 1.5f : 1.0f, tk::radiusS);

            if (isSel)
                buf.set("SEL");
            else
                buf.format("P%d", i + 1);
            dl.text(cell.x + cell.w * 0.5f, cell.y + 26.0f, Align::Centre, TextStyleId::Label, p.text2, buf.view());

            if (delta > 0)
                buf.format("+%d", delta);
            else
                buf.format("%d", delta);
            dl.text(cell.x + cell.w * 0.5f, cell.y + 78.0f, Align::Centre, TextStyleId::ValueL,
                    delta != 0 ? p.accent : p.text1, buf.view());

            buf.format("TOT %+ld", total);
            dl.text(cell.x + cell.w * 0.5f, cell.y + 126.0f, Align::Centre, TextStyleId::Caption, p.text2, buf.view());
        }

        // 2. LAST BUTTON / NOTE / CONTROL RECEIVED
        drawCard(dl, p, kLastInputCard, "LAST BUTTON / NOTE / CONTROL", "LIVE INPUT MONITOR");
        const float lx = kLastInputCard.x + 16.0f;
        const float lw = kLastInputCard.w - 32.0f;
        if (localInput_.hasLast)
        {
            const auto cname = io::nameOf(localInput_.lastControl);
            buf.format("%.*s", static_cast<int>(cname.size()), cname.data());
            drawKvRow(dl, p, lx, 492.0f, lw, "CONTROL", buf.view(), p.accent);

            const auto kname = io::kindName(localInput_.lastKind);
            buf.format("%.*s  (val %d)", static_cast<int>(kname.size()), kname.data(),
                       static_cast<int>(localInput_.lastValue));
            drawKvRow(dl, p, lx, 524.0f, lw, "EVENT / VALUE", buf.view());

            char srcBuf[24]{};
            buf.format("%s  |  TOTAL %llu", sourceName(localInput_.lastSource, srcBuf, sizeof srcBuf),
                       static_cast<unsigned long long>(localInput_.eventCount));
            drawKvRow(dl, p, lx, 556.0f, lw, "SOURCE / COUNT", buf.view());
        }
        else
        {
            drawKvRow(dl, p, lx, 492.0f, lw, "CONTROL", "WAITING FOR INPUT", p.text3);
            drawKvRow(dl, p, lx, 524.0f, lw, "EVENT / VALUE", "--", p.text3);
            drawKvRow(dl, p, lx, 556.0f, lw, "SOURCE / COUNT", "0", p.text3);
        }

        // 3. LED SWEEP DIAGNOSTIC (0..74)
        drawCard(dl, p, kLedSweepCard, "LED SWEEP (0..74)", ledSweepActive_ ? "ACTIVE" : "IDLE",
                 ledSweepActive_ ? p.play : p.text2);
        dl.text(kLedSweepCard.x + 16.0f, 492.0f, Align::Left, TextStyleId::Body, ledSweepActive_ ? p.play : p.text2,
                sweepStatus_.view());
        dl.text(kLedSweepCard.x + 16.0f, 522.0f, Align::Left, TextStyleId::Caption, p.text3,
                "RGB bounded 0..74 via LampBus (no watchdog/backlight)");
        Button::draw(dl, ctx, kSweepBtn,
                     {ledSweepActive_ ? "STOP LED SWEEP" : "LED SWEEP (0..74)",
                      ledSweepActive_ ? ButtonStyle::Destructive : ButtonStyle::Primary, false, false, false});
        Button::draw(dl, ctx, kResetBtn, {"RESET COUNTS", ButtonStyle::Plain, false, false, false});
    }

    ShellApi* shell_ = nullptr;
    const core::ParamSpec* afsProcessor_ = nullptr;
    const core::ParamSpec* afsLatency_ = nullptr;
    const core::ParamSpec* afsPolarity_ = nullptr;
    const core::ParamSpec* afsInvertReturn_ = nullptr;
    const core::ParamSpec* afsPing_ = nullptr;

    int tab_ = 0;
    mutable bool tabChanged_ = false;
    bool ledSweepActive_ = false;
    FixedText<64> sweepStatus_{"Ready (press to sweep pads & steps)"};

    mutable core::CpuUsage cpu_;
    mutable double lastCpuSampleMs_ = 0.0;
    mutable double lastRefreshMs_ = -1e12;
    mutable bool hasSnapshot_ = false;
    mutable SystemStatusSnapshot snap_{};

    mutable std::uint64_t seenGlobalSeq_ = 0;
    mutable InputTelemetry localInput_{};
};

std::unique_ptr<Widget> makeSystemStatusView(const ScreenSpec&, const WidgetArgs& a)
{
    return std::make_unique<SystemStatusView>(a);
}
} // namespace
} // namespace ui::diag

APP_REGISTER_WIDGET("SystemStatusView", &ui::diag::makeSystemStatusView)
APP_REGISTER_SCREEN((ui::ScreenSpec{.id = "utility.status",
                                    .title = "SYSTEM STATUS",
                                    .parent = "utility",
                                    .body = ui::BodyTemplate::Full,
                                    .contextBar = ui::ContextBarKind::Menu,
                                    .rail = {},
                                    .bodyComponent = "SystemStatusView",
                                    .strip = {"SYSTEM STATUS", {}}}))
