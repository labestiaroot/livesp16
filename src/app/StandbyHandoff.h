// The unit's standby (the POWER key, AUTO STANDBY) through the boot menu that started the program (its standby
// handoff, github.com/freesp16/bootmenu docs/apps.md): the menu passes a fresh receipt path in BOOTMENU_STANDBY_READY.
// The program writes everything to storage and checks each write, creates the receipt, quits and exits with status
// 76. The launcher needs both: it then releases the program's storage, syncs and unmounts the stick, and only then
// sends the panel the standby that cuts the power. The program never cuts the power itself, with the stick mounted.
//
// A request is refused, and the program stays on with the reason in the log and on the screen, when the launcher
// offers no handoff (an older boot menu, or none), when a write fails (the project stays open and unsaved; the next
// request writes again) or when the receipt cannot be created. Message thread.
#pragma once

#include "base/Result.h"

#include <functional>
#include <string>
#include <utility>

namespace app
{
class StandbyHandoff
{
public:
    static constexpr const char* kVariable = "BOOTMENU_STANDBY_READY";
    static constexpr int kExitCode = 76; // saved and the receipt written: the launcher switches the unit off
    // Every write the standby needs, each one checked; the first failure is what the screen shows.
    using Persist = std::function<base::Result<void>()>;

    // `receipt`: the variable's value; empty or relative = the launcher offers no handoff.
    explicit StandbyHandoff(std::string receipt);

    bool offered() const noexcept { return offered_; }
    // The POWER key or AUTO STANDBY asked; the next frame takes it (several asks before it are one).
    void request() noexcept { requested_ = true; }
    bool takeRequest() noexcept { return std::exchange(requested_, false); }
    // Runs `persist`, then creates and fsyncs the receipt. Ok: quit and exit with kExitCode. A failure leaves no receipt.
    base::Result<void> prepare(const Persist& persist);
    // Uses bootmenu 1.3.0 handoff when offered; otherwise runs `persist` and then `standaloneShutdown` (Trap C fallback).
    base::Result<void> prepareStandalone(const Persist& persist, const Persist& standaloneShutdown);
    bool ready() const noexcept { return ready_; }

private:
    std::string receipt_;
    bool offered_ = false;
    bool requested_ = false, ready_ = false;
};
} // namespace app
