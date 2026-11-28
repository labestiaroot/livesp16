// L2 NestedRack64 Screen (Track Machine #0: 16x4 = 64 Sub-Cells, ADR-024 §3.2 & INV-LTG-09).
// Features:
//   - Registered as id = "track.nestedRack" (parent "track.menu", body "NestedRackGrid").
//   - 5-axis L1 vs L2 visual disambiguation:
//       1) Distinct top banner accent ("L2 RACK · BANK X · CELL 01..64")
//       2) Dedicated perimeter border tint per active Bank (A=Amber, B=Cyan, C=Magenta, D=Emerald)
//       3) Hardware Pad LED mode badge ("LED: AMBER/CYAN/MAGENTA/EMERALD")
//       4) Explicit breadcrumb ("HOME > TRACK > L2 RACK")
//       5) Visible 1-tap Panic Exit button (>= 44 lpx) + HOME/SCENE/double-tap TRACK exit
//   - 16x4 (64-cell) matrix & focused 4x4 bank view with SHIFT + BAR 1..4 bank pagination.
//   - Real .midnam / ZynCatalog / RackCell names, Idle-Sleep indicator, VoicePool48 readout, cpuTier badge,
//     and deterministic ERR_CELL_MACHINE_EXCEEDS_DSP_BUDGET banner + toast (INV-LTG-09).
//   - Zero heap allocations in build() and hot touch/encoder paths; all targets >= 44 lpx on 4-lpx grid.
#include "core/commands/Command.h"
#include "core/model/NestedRack.h"
#include "core/model/Project.h"
#include "ui/descriptors/ScreenSpec.h"
#include "ui/screens/home/TrackInfo.h"
#include "ui/screens/rack/NestedRackAccess.h"
#include "ui/screens/sequence/M2Session.h"
#include "ui/shell/Layout.h"
#include "ui/shell/Popup.h"
#include "ui/shell/ShellApi.h"
#include "ui/theme/Draw.h"
#include "ui/widgets/Button.h"
#include "ui/widgets/Widget.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>

namespace ui
{
namespace
{
namespace tk = ::theme::tokens;
namespace L = layout;
using Kind = io::ControlEvent::Kind;

// Bank A = Amber, B = Cyan, C = Magenta, D = Emerald (ADR-024 §3.2 Axis 1 & 4)
constexpr std::uint32_t kBankColors[4] = {0xFFEA9602u, 0xFF00C7D2u, 0xFFD787E9u, 0xFF51C672u};
constexpr std::string_view kBankLetters[4] = {"A", "B", "C", "D"};
constexpr std::string_view kBankButtonLabels[4] = {"A 01-16", "B 17-32", "C 33-48", "D 49-64"};
constexpr std::string_view kLedModeBadges[4] = {
    "LED: AMBER [BANK A]",
    "LED: CYAN [BANK B]",
    "LED: MAGENTA [BANK C]",
    "LED: EMERALD [BANK D]",
};

constexpr RectF kFrameRect{16, 152, 1248, 456};
constexpr RectF kBannerRect{16, 152, 1248, 56};
constexpr RectF kLedBadgeRect{696, 166, 200, 28};
constexpr RectF kPanicExitRect{1080, 158, 176, 44};
constexpr RectF kViewToggleRect{492, 212, 144, 44};
constexpr RectF kMachineBtnRect{644, 212, 172, 44};
constexpr RectF kPoolBadgeRect{824, 212, 216, 44};
constexpr RectF kTierBadgeRect{1048, 212, 208, 44};
constexpr RectF kErrorBannerRect{24, 260, 1232, 44};
constexpr RectF kErrorDismissRect{1120, 260, 136, 44};

constexpr RectF bankButtonRect(int bank) noexcept
{
    return {24.0f + static_cast<float>(bank) * 116.0f, 212.0f, 108.0f, 44.0f};
}

constexpr RectF cellRect16x4(int col, int row) noexcept
{
    return {20.0f + static_cast<float>(col) * 76.0f, 268.0f + static_cast<float>(row) * 84.0f, 72.0f, 76.0f};
}

constexpr RectF cellRect4x4(int pad0) noexcept
{
    const int rowFromBottom = pad0 / 4;
    const int col = pad0 % 4;
    return {24.0f + static_cast<float>(col) * 308.0f, 268.0f + static_cast<float>(3 - rowFromBottom) * 84.0f, 300.0f,
            76.0f};
}

constexpr std::string_view tierText(engine::PluginCpuTier tier) noexcept
{
    switch (tier)
    {
    case engine::PluginCpuTier::S:
        return "S";
    case engine::PluginCpuTier::A:
        return "A";
    case engine::PluginCpuTier::B:
        return "B";
    case engine::PluginCpuTier::C:
        return "C";
    }
    return "S";
}

constexpr std::string_view machineShortLabel(core::model::CellMachineKind kind) noexcept
{
    switch (kind)
    {
    case core::model::CellMachineKind::CellSampler:
        return "SMPL";
    case core::model::CellMachineKind::CellDrumSynth:
        return "DRUM";
    case core::model::CellMachineKind::CellMidiLane:
        return "MIDI";
    }
    return "SMPL";
}

class RackCellEditCmd final : public core::Command
{
public:
    RackCellEditCmd(int scene0, int track0, int cell0, core::model::RackCell next)
        : scene_(scene0), track_(track0), cell_(cell0), next_(std::move(next))
    {
    }
    std::string_view label() const override { return "RACK CELL"; }
    void apply(core::model::Project& p) override
    {
        auto& tr = p.scenes[static_cast<std::size_t>(scene_ & 15)].tracks[static_cast<std::size_t>(track_ & 15)];
        const core::model::NestedRack current =
            tr.nestedRack.hasValue() ? *tr.nestedRack.get() : core::model::NestedRack{};
        if (auto res = current.withCell(cell_, next_); res.ok())
            tr.nestedRack = core::model::NestedRackPtr(res.value());
    }
    std::unique_ptr<core::Command> inverse(const core::model::Project& before) const override
    {
        const auto& tr =
            before.scenes[static_cast<std::size_t>(scene_ & 15)].tracks[static_cast<std::size_t>(track_ & 15)];
        const core::model::RackCell prev =
            tr.nestedRack.hasValue() ? tr.nestedRack.get()->cell(cell_) : core::model::RackCell{};
        return std::make_unique<RackCellEditCmd>(scene_, track_, cell_, prev);
    }
    void collectChanges(core::ChangeSet& c) const override
    {
        char buf[64];
        std::snprintf(buf, sizeof buf, "scene[%d].track[%d].nestedRack", scene_, track_);
        c.add(buf);
    }
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    int scene_, track_, cell_;
    core::model::RackCell next_;
};

class NestedRackBody final : public Widget
{
public:
    explicit NestedRackBody(const WidgetArgs& a) noexcept : shell_(a.shell), state_(a.state) { syncViewState(); }

    RectF bounds() const noexcept override { return kFrameRect; }

    const rack::RackTelemetrySnapshot& telemetry(int scene0, int track0) const
    {
        const auto& env = rack::environment();
        if (env.telemetryProvider)
            snapshot_ = env.telemetryProvider(scene0, track0);
        else
            snapshot_ = {};
        return snapshot_;
    }

    const rack::NestedRackViewState& viewState() const noexcept
    {
        syncViewState();
        return view_;
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (shell_ == nullptr || state_ == nullptr)
            return;
        syncViewState();
        const auto& p = ctx.palette;
        const int scene0 = (state_->scene - 1) & 15;
        const int track0 = (state_->selectedTrack - 1) & 15;
        const int bank = bank_ & 3;
        const std::uint32_t bankCol = kBankColors[bank];
        const auto& tel = telemetry(scene0, track0);

        const auto& proj = m2::Session::instance().project();
        const auto& tr = proj.scenes[static_cast<std::size_t>(scene0)].tracks[static_cast<std::size_t>(track0)];
        const core::model::NestedRack* rackPtr = tr.nestedRack.hasValue() ? tr.nestedRack.get() : nullptr;

        const auto& env = rack::environment();
        const services::plugin::MidnamDocument* midnam =
            env.midnamProvider ? env.midnamProvider(scene0, track0) : nullptr;
        const services::plugin::ZynCatalog* catalog = env.catalogProvider ? env.catalogProvider() : nullptr;

        // Base surface + Axis 2: Dedicated perimeter border tint
        dl.fill(kFrameRect, p.surface1, tk::radiusM);
        dl.stroke(kFrameRect, bankCol, tk::borderTrackFrame, tk::radiusM);

        // Axis 1: Distinct top banner accent
        dl.fill(kBannerRect, theme::withOpacity(bankCol, 0.22f), tk::radiusM);
        draw::hline(dl, kFrameRect.x + 2, kFrameRect.right() - 2, kBannerRect.bottom(), bankCol);

        const bool dev = state_ != nullptr && state_->devMode;

        // Axis 4: Explicit breadcrumb + L2 banner context
        dl.text(28, 168, Align::Left, TextStyleId::Caption, bankCol, view_.breadcrumbText);
        dl.text(28, 190, Align::Left, TextStyleId::Title, p.text1, view_.bannerText);

        // Axis 3: Hardware Pad LED mode badge
        dl.fill(kLedBadgeRect, theme::withOpacity(bankCol, 0.25f), tk::radiusS);
        dl.stroke(kLedBadgeRect, bankCol, 1.0f, tk::radiusS);
        dl.text(kLedBadgeRect.x + kLedBadgeRect.w / 2.0f, kLedBadgeRect.y + 15.0f, Align::Centre, TextStyleId::Caption,
                p.text1, view_.ledModeBadge);

        // Axis 5: Visible 1-tap Exit button (>= 44 lpx)
        Button::draw(dl, ctx, kPanicExitRect,
                     {dev ? "PANIC EXIT -> L1" : "EXIT RACK", ButtonStyle::Destructive, false, false, false});

        // Bank selector tabs (SHIFT + BAR 1..4) + View mode + Cell machine + VoicePool48 / Idle-Sleep status
        for (int b = 0; b < rack::kBanks; ++b)
        {
            const auto r = bankButtonRect(b);
            const bool active = (b == bank);
            dl.fill(r, active ? theme::withOpacity(kBankColors[b], 0.28f) : p.surface2, tk::radiusS);
            dl.stroke(r, active ? kBankColors[b] : p.border, active ? 2.0f : 1.0f, tk::radiusS);
            dl.text(r.x + r.w / 2.0f, r.y + 23.0f, Align::Centre, TextStyleId::Label, active ? p.text1 : p.text2,
                    kBankButtonLabels[b]);
        }

        Button::draw(dl, ctx, kViewToggleRect,
                     {panorama_ ? (dev ? "VIEW: 16x4 ALL" : "64 PADS") : (dev ? "VIEW: 4x4 BANK" : "16 PADS"),
                      ButtonStyle::Plain, false, false, false});
        Button::draw(dl, ctx, kMachineBtnRect,
                     {dev ? "CELL MACHINE" : "PAD ENGINE", ButtonStyle::Primary, false, false, false});

        // VoicePool48 & Idle-Sleep count pill
        int idleCount = 0;
        for (int i = 0; i < rack::kCells; ++i)
            if (tel.cells[static_cast<std::size_t>(i)].idleSleeping)
                ++idleCount;
        view_.idleSleepCells = idleCount;
        view_.activeVoices = tel.activeVoices;

        if (dev)
            poolBadge_.format("POOL %02d/48 · SLP %02d", std::clamp(tel.activeVoices, 0, rack::kMaxPoolVoices),
                              idleCount);
        else
            poolBadge_.format("VOICES %02d/48", std::clamp(tel.activeVoices, 0, rack::kMaxPoolVoices));
        dl.fill(kPoolBadgeRect, p.surface2, tk::radiusS);
        dl.stroke(kPoolBadgeRect, tel.activeVoices >= 44 ? p.warn : p.border, 1.0f, tk::radiusS);
        dl.text(kPoolBadgeRect.x + kPoolBadgeRect.w / 2.0f, kPoolBadgeRect.y + 23.0f, Align::Centre,
                TextStyleId::Caption, tel.activeVoices >= 44 ? p.warn : p.text1, poolBadge_.view());

        const auto& selTel = tel.cells[static_cast<std::size_t>(selectedCell_ & 63)];
        const core::model::RackCell selModel =
            rackPtr != nullptr ? rackPtr->cell(selectedCell_) : core::model::RackCell{};
        if (dev)
            tierBadge_.format("C%02d · %.*s · TIER %.*s", selectedCell_ + 1,
                              static_cast<int>(machineShortLabel(selModel.machineKind).size()),
                              machineShortLabel(selModel.machineKind).data(),
                              static_cast<int>(tierText(selTel.cpuTier).size()), tierText(selTel.cpuTier).data());
        else
            tierBadge_.format("PAD %02d · %.*s", selectedCell_ + 1,
                              static_cast<int>(machineShortLabel(selModel.machineKind).size()),
                              machineShortLabel(selModel.machineKind).data());
        dl.fill(kTierBadgeRect, p.surface2, tk::radiusS);
        dl.stroke(kTierBadgeRect, (! dev || selTel.allowInRack64) ? p.border : p.rec, 1.0f, tk::radiusS);
        dl.text(kTierBadgeRect.x + kTierBadgeRect.w / 2.0f, kTierBadgeRect.y + 23.0f, Align::Centre,
                TextStyleId::Caption, (! dev || selTel.allowInRack64) ? p.text1 : p.rec, tierBadge_.view());

        // Matrix: 16x4 (64 cells) or 4x4 active bank
        if (panorama_)
        {
            for (int row = 0; row < rack::kBanks; ++row)
            {
                for (int col = 0; col < rack::kPadsPerBank; ++col)
                {
                    const int cellIdx = row * rack::kPadsPerBank + col;
                    drawCell(dl, ctx, cellRect16x4(col, row), cellIdx, row == bank,
                             rackPtr != nullptr ? rackPtr->cell(cellIdx) : core::model::RackCell{},
                             tel.cells[static_cast<std::size_t>(cellIdx)], midnam, catalog, true, dev);
                }
            }
        }
        else
        {
            for (int pad = 0; pad < rack::kPadsPerBank; ++pad)
            {
                const int cellIdx = bank * rack::kPadsPerBank + pad;
                drawCell(dl, ctx, cellRect4x4(pad), cellIdx, true,
                         rackPtr != nullptr ? rackPtr->cell(cellIdx) : core::model::RackCell{},
                         tel.cells[static_cast<std::size_t>(cellIdx)], midnam, catalog, false, dev);
            }
        }

        // Deterministic INV-LTG-09 error banner if a heavy machine was rejected
        if (lastError_ != engine::DspBudgetError::Ok)
        {
            dl.fill(kErrorBannerRect, p.rec, tk::radiusS);
            dl.stroke(kErrorBannerRect, p.text1, 1.0f, tk::radiusS);
            if (dev)
            {
                const auto code = engine::dspBudgetErrorCode(lastError_);
                errText_.format("%.*s: heavy machine disallowed inside Rack64", static_cast<int>(code.size()),
                                code.data());
            }
            else
            {
                errText_.set("Not available in Drum Rack (DSP limit)");
            }
            dl.text(kErrorBannerRect.x + 16.0f, kErrorBannerRect.y + 23.0f, Align::Left, TextStyleId::Label, p.onAccent,
                    errText_.view());
            Button::draw(dl, ctx, kErrorDismissRect, {"DISMISS", ButtonStyle::Plain, false, false, false});
        }
    }

    bool dirty(double) const override { return state_ != nullptr && state_->playing; }

    bool handle(const io::ControlEvent& e, UiContext&) override
    {
        if (shell_ == nullptr || state_ == nullptr)
            return false;

        // Axis 5: 1-tap Panic Exit via HOME, SCENE, or double-tap TRACK
        if (e.kind == Kind::Press && (e.control == io::Control::Home || e.control == io::Control::Scene))
        {
            panicExitToL1();
            return true;
        }
        if (e.kind == Kind::Press && e.control == io::Control::PadModeTrack)
        {
            if (e.timeMs - lastTrackTapMs_ <= 450.0)
            {
                lastTrackTapMs_ = -1e9;
                panicExitToL1();
                return true;
            }
            lastTrackTapMs_ = e.timeMs;
        }

        // Axis 2: SHIFT + BAR 1..4 switches Bank A..D; plain BAR 1..4 stays on step paging (never switches bank!)
        if (e.kind == Kind::Press && e.control >= io::Control::Bar1 && e.control <= io::Control::Bar4)
        {
            const int barIdx = static_cast<int>(e.control) - static_cast<int>(io::Control::Bar1);
            if (state_->shift)
            {
                selectBank(barIdx);
                return true;
            }
            ToastRequest notice;
            notice.text = "BAR 1..4 pages steps; hold SHIFT + BAR 1..4 for Rack Banks A..D";
            shell_->showToast(std::move(notice));
            return true;
        }

        // Physical pads 1..16 select & preview cell within active bank
        if (io::isPad(e.control) && e.kind == Kind::Press)
        {
            const int pad0 = io::indexOf(e.control) - 1;
            selectCell(bank_ * rack::kPadsPerBank + pad0, true);
            return true;
        }

        if (e.control == io::Control::Selector && e.kind == Kind::Turn)
        {
            const int next = ((selectedCell_ + e.value) % rack::kCells + rack::kCells) % rack::kCells;
            selectCell(next, false);
            return true;
        }
        if (e.control == io::Control::SelectorPush && e.kind == Kind::Press)
        {
            openCellMachinePicker();
            return true;
        }

        if (! touch::isTouch(e) || e.value != touch::kDown)
            return false;

        const float x = touch::x(e), y = touch::y(e);
        if (lastError_ != engine::DspBudgetError::Ok && contains(kErrorBannerRect, x, y))
        {
            lastError_ = engine::DspBudgetError::Ok;
            return true;
        }
        if (contains(kPanicExitRect, x, y))
        {
            panicExitToL1();
            return true;
        }
        for (int b = 0; b < rack::kBanks; ++b)
        {
            if (contains(bankButtonRect(b), x, y))
            {
                selectBank(b);
                return true;
            }
        }
        if (contains(kViewToggleRect, x, y))
        {
            panorama_ = ! panorama_;
            return true;
        }
        if (contains(kMachineBtnRect, x, y))
        {
            openCellMachinePicker();
            return true;
        }

        if (panorama_)
        {
            for (int row = 0; row < rack::kBanks; ++row)
                for (int col = 0; col < rack::kPadsPerBank; ++col)
                    if (contains(cellRect16x4(col, row), x, y))
                    {
                        const int cellIdx = row * rack::kPadsPerBank + col;
                        if (cellIdx == selectedCell_)
                            openCellMachinePicker();
                        else
                            selectCell(cellIdx, true);
                        return true;
                    }
        }
        else
        {
            for (int pad = 0; pad < rack::kPadsPerBank; ++pad)
                if (contains(cellRect4x4(pad), x, y))
                {
                    const int cellIdx = bank_ * rack::kPadsPerBank + pad;
                    if (cellIdx == selectedCell_)
                        openCellMachinePicker();
                    else
                        selectCell(cellIdx, true);
                    return true;
                }
        }

        return contains(kFrameRect, x, y);
    }

private:
    void panicExitToL1()
    {
        if (shell_ != nullptr)
            shell_->home();
    }

    void selectBank(int b)
    {
        bank_ = b & 3;
        selectedCell_ = bank_ * rack::kPadsPerBank + (selectedCell_ % rack::kPadsPerBank);
        syncViewState();
    }

    void selectCell(int cellIdx, bool preview)
    {
        selectedCell_ = std::clamp(cellIdx, 0, rack::kCells - 1);
        bank_ = selectedCell_ / rack::kPadsPerBank;
        if (preview)
        {
            const auto& env = rack::environment();
            if (env.previewCell && state_ != nullptr)
                env.previewCell((state_->scene - 1) & 15, (state_->selectedTrack - 1) & 15, selectedCell_, 110);
        }
        syncViewState();
    }

    void attemptAssignMachine(engine::TrackMachine machine, bool isPolyphonic, engine::PluginCpuTier tier,
                              bool allowInRack64, core::model::CellMachineKind kind)
    {
        if (shell_ == nullptr || state_ == nullptr)
            return;
        const int scene0 = (state_->scene - 1) & 15;
        const int track0 = (state_->selectedTrack - 1) & 15;
        const auto& env = rack::environment();

        engine::DspBudgetError err = engine::validateRackCellMachine(machine, isPolyphonic, tier, allowInRack64);
        if (err == engine::DspBudgetError::Ok && env.assignCellMachine)
            err = env.assignCellMachine(scene0, track0, selectedCell_, machine, isPolyphonic, tier, allowInRack64);

        if (err != engine::DspBudgetError::Ok)
        {
            const bool dev = state_->devMode;
            lastError_ = err;
            const auto code = engine::dspBudgetErrorCode(err);
            if (dev)
                errText_.format("%.*s", static_cast<int>(code.size()), code.data());
            else
                errText_.set("Not available in Drum Rack");
            ToastRequest toast;
            toast.text = dev ? std::string(code) : std::string("Not available in Drum Rack");
            shell_->showToast(std::move(toast));
            syncViewState();
            return;
        }

        lastError_ = engine::DspBudgetError::Ok;
        auto& session = m2::Session::instance();
        const auto& tr =
            session.project().scenes[static_cast<std::size_t>(scene0)].tracks[static_cast<std::size_t>(track0)];
        core::model::RackCell cell =
            tr.nestedRack.hasValue() ? tr.nestedRack.get()->cell(selectedCell_) : core::model::RackCell{};
        cell.machineKind = kind;
        session.execute(std::make_unique<RackCellEditCmd>(scene0, track0, selectedCell_, std::move(cell)));
        syncViewState();
    }

    void openCellMachinePicker()
    {
        if (shell_ == nullptr)
            return;
        const bool dev = state_ != nullptr && state_->devMode;
        ListRequest r;
        r.title = dev ? "CELL MACHINE" : "PAD ENGINE";
        if (dev)
        {
            r.items = {
                {"CellSampler (Tier S)", "ALLOWED IN RACK64", {}, 0},
                {"CellDrumSynth (Tier S)", "ALLOWED IN RACK64", {}, 1},
                {"CellMidiLane (Tier S)", "ALLOWED IN RACK64", {}, 2},
                {"WarpedStem (#3)", "GUARDED (INV-LTG-09)", {}, 3},
                {"LiveLooper (#4)", "GUARDED (INV-LTG-09)", {}, 4},
                {"Poly Synth / Tier B", "GUARDED (INV-LTG-09)", {}, 5},
            };
        }
        else
        {
            r.items = {
                {"Sampler", "Audio sample pad", {}, 0},
                {"Drum Synth", "Built-in drum engine", {}, 1},
                {"MIDI Out", "External MIDI note", {}, 2},
            };
        }
        r.onChoose = [this](int, const ListItem& item)
        {
            switch (item.value)
            {
            case 0:
                attemptAssignMachine(engine::TrackMachine::Sampler, false, engine::PluginCpuTier::S, true,
                                     core::model::CellMachineKind::CellSampler);
                break;
            case 1:
                attemptAssignMachine(engine::TrackMachine::SynthPlugin, false, engine::PluginCpuTier::S, true,
                                     core::model::CellMachineKind::CellDrumSynth);
                break;
            case 2:
                attemptAssignMachine(engine::TrackMachine::ExternalMidi, false, engine::PluginCpuTier::S, true,
                                     core::model::CellMachineKind::CellMidiLane);
                break;
            case 3:
                attemptAssignMachine(engine::TrackMachine::WarpedStem, false, engine::PluginCpuTier::A, false,
                                     core::model::CellMachineKind::CellSampler);
                break;
            case 4:
                attemptAssignMachine(engine::TrackMachine::LiveLooper, false, engine::PluginCpuTier::A, false,
                                     core::model::CellMachineKind::CellSampler);
                break;
            default:
                attemptAssignMachine(engine::TrackMachine::SynthPlugin, true, engine::PluginCpuTier::B, false,
                                     core::model::CellMachineKind::CellDrumSynth);
                break;
            }
        };
        shell_->showList(std::move(r));
    }

    void drawCell(DrawList& dl, const UiContext& ctx, RectF r, int cellIdx, bool inActiveBank,
                  const core::model::RackCell& modelCell, const rack::RackCellTelemetry& tel,
                  const services::plugin::MidnamDocument* midnam, const services::plugin::ZynCatalog* catalog,
                  bool compact, bool dev) const
    {
        const auto& p = ctx.palette;
        const int cellBank = (cellIdx / rack::kPadsPerBank) & 3;
        const std::uint32_t bankCol = kBankColors[cellBank];
        const bool selected = (cellIdx == selectedCell_);

        std::string_view label = tel.midnamName;
        if (label.empty() && midnam != nullptr)
            label = midnam->padLabel(modelCell.cellMidiNote);
        if (label.empty())
            label = tel.catalogName;
        if (label.empty() && catalog != nullptr && ! modelCell.sampleId.empty())
            if (const auto* entry = catalog->findByName(modelCell.sampleId))
                label = entry->name;
        if (label.empty())
            label = ! modelCell.name.empty() ? std::string_view(modelCell.name) : std::string_view(modelCell.sampleId);
        if (label.empty())
            label = "EMPTY";

        const bool populated = ! modelCell.name.empty() || ! modelCell.sampleId.empty() || ! tel.midnamName.empty() ||
                               ! tel.catalogName.empty() || tel.activeVoice;

        dl.fill(r, selected ? p.surface3 : (inActiveBank ? p.surface2 : p.surface1), tk::radiusS);
        dl.stroke(r, selected ? p.accent : (inActiveBank ? theme::withOpacity(bankCol, 0.75f) : p.border),
                  selected ? 2.0f : 1.0f, tk::radiusS);

        // Top cell number & optional dev tier badge
        char idBuf[8];
        std::snprintf(idBuf, sizeof idBuf, "%s%02d", kBankLetters[cellBank].data(), (cellIdx % 16) + 1);
        dl.text(r.x + 6.0f, r.y + 13.0f, Align::Left, TextStyleId::Caption, inActiveBank ? bankCol : p.text3, idBuf);

        if (dev)
        {
            const auto tStr = tierText(tel.cpuTier);
            dl.text(r.right() - 6.0f, r.y + 13.0f, Align::Right, TextStyleId::Caption,
                    tel.allowInRack64 ? p.text3 : p.rec, tStr);
        }

        // Cell label (truncated safely inside fixed stack buffer)
        char nameBuf[24];
        const std::size_t maxChars = compact ? 7u : 20u;
        const std::size_t copyLen = std::min(label.size(), maxChars);
        for (std::size_t i = 0; i < copyLen; ++i)
            nameBuf[i] = label[i];
        nameBuf[copyLen] = '\0';
        dl.text(r.x + 6.0f, r.y + 38.0f, Align::Left, compact ? TextStyleId::Caption : TextStyleId::BodyStrong,
                populated ? p.text1 : p.text3, std::string_view(nameBuf, copyLen));

        // Bottom status: Idle vs active + machine kind
        if (compact)
        {
            dl.text(r.x + 6.0f, r.bottom() - 10.0f, Align::Left, TextStyleId::Caption,
                    tel.activeVoice ? p.play : (tel.idleSleeping ? p.text3 : p.text2),
                    tel.activeVoice
                        ? "ACT"
                        : (tel.idleSleeping ? (dev ? "SLP" : "IDLE") : machineShortLabel(modelCell.machineKind)));
        }
        else
        {
            char subBuf[48];
            std::snprintf(subBuf, sizeof subBuf, "%.*s · %s · %s%.*s",
                          static_cast<int>(machineShortLabel(modelCell.machineKind).size()),
                          machineShortLabel(modelCell.machineKind).data(),
                          tel.activeVoice ? (dev ? "VOICE ACTIVE" : "ACTIVE")
                                          : (tel.idleSleeping ? (dev ? "IDLE-SLEEP" : "IDLE") : "ARMED"),
                          dev ? "OUT:" : "",
                          static_cast<int>(core::model::outputPairName(modelCell.outputOverride).size()),
                          core::model::outputPairName(modelCell.outputOverride).data());
            dl.text(r.x + 6.0f, r.bottom() - 12.0f, Align::Left, TextStyleId::Caption,
                    tel.activeVoice ? p.play : p.text2, subBuf);
        }

        if (selected)
            draw::focusRing(dl, p, r, tk::radiusS);
    }

    void syncViewState() const noexcept
    {
        const int t = state_ != nullptr ? state_->selectedTrack : 1;
        const int b = bank_ & 3;
        const bool dev = state_ != nullptr && state_->devMode;
        view_.track = t;
        view_.bank = b;
        view_.selectedCell = selectedCell_;
        view_.panorama16x4 = panorama_;
        view_.lastError = lastError_;
        if (dev)
        {
            view_.ledModeBadge = kLedModeBadges[b];
            breadcrumb_.set("HOME > TRACK > L2 RACK");
            banner_.format("L2 RACK · T%02d · BANK %s · CELL %02d/64", t, kBankLetters[b].data(), selectedCell_ + 1);
        }
        else
        {
            ledBadge_.format("BANK %s · PADS %02d-%02d", kBankLetters[b].data(), b * 16 + 1, b * 16 + 16);
            view_.ledModeBadge = ledBadge_.view();
            breadcrumb_.set("HOME > TRACK > DRUM RACK");
            banner_.format("DRUM RACK · T%02d · BANK %s · PAD %02d", t, kBankLetters[b].data(), selectedCell_ + 1);
        }
        view_.breadcrumbText = breadcrumb_.view();
        view_.bannerText = banner_.view();
    }

    ShellApi* shell_;
    UiState* state_;
    int bank_ = 0;
    int selectedCell_ = 0;
    bool panorama_ = true;
    double lastTrackTapMs_ = -1e9;
    engine::DspBudgetError lastError_ = engine::DspBudgetError::Ok;
    mutable rack::RackTelemetrySnapshot snapshot_{};
    mutable rack::NestedRackViewState view_{};
    mutable FixedText<48> breadcrumb_{};
    mutable FixedText<64> banner_{};
    mutable FixedText<32> ledBadge_{};
    mutable FixedText<32> poolBadge_{};
    mutable FixedText<32> tierBadge_{};
    mutable FixedText<96> errText_{};
};

std::unique_ptr<Widget> makeNestedRackBody(const ScreenSpec&, const WidgetArgs& a)
{
    return std::make_unique<NestedRackBody>(a);
}
} // namespace

namespace rack
{
const NestedRackViewState* nestedRackViewState(const Widget* body) noexcept
{
    const auto* b = dynamic_cast<const NestedRackBody*>(body);
    return b != nullptr ? &b->viewState() : nullptr;
}
} // namespace rack
} // namespace ui

APP_REGISTER_WIDGET("NestedRackGrid", &ui::makeNestedRackBody)
APP_REGISTER_SCREEN((ui::ScreenSpec{
    .id = "track.nestedRack",
    .title = "DRUM RACK",
    .parent = "track.menu",
    .body = ui::BodyTemplate::Full,
    .contextBar = ui::ContextBarKind::TrackContext,
    .rail = {},
    .bodyComponent = "NestedRackGrid",
    .strip = {"DRUM RACK", {"track.volume", "track.pan", "track.chokeGroup", "track.triggerMode", "", ""}}}))
