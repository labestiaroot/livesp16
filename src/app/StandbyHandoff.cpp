// The boot menu's standby handoff (see StandbyHandoff.h).
#include "app/StandbyHandoff.h"

#include "base/Log.h"
#include "base/os/File.h"

#include <filesystem>
#include <span>
#include <system_error>
#include <utility>

namespace app
{
namespace
{
base::Result<void> writeSyncedReceipt(const std::string& receipt)
{
    if (auto r = base::os::writeFileSynced(receipt, std::span<const std::byte> {}); ! r)
        return base::Result<void>::failure("Could not send the power-off request to Boot menu", r.error().detail);
    const auto parent = std::filesystem::path(receipt).parent_path();
    if (! parent.empty())
        if (auto dirSync = base::os::syncDirectory(parent.string()); ! dirSync)
        {
            std::error_code ec;
            std::filesystem::remove(receipt, ec);
            return base::Result<void>::failure("Could not send the power-off request to Boot menu",
                                               dirSync.error().detail);
        }
    return {};
}
} // namespace

StandbyHandoff::StandbyHandoff(std::string receipt)
    : receipt_(std::move(receipt)), offered_(! receipt_.empty() && std::filesystem::path(receipt_).is_absolute())
{
}

base::Result<void> StandbyHandoff::prepare(const Persist& persist)
{
    ready_ = false;
    if (! offered_) // nothing would release the stick before the power goes
        return base::Result<void>::failure("Update Boot menu to enable safe power-off",
                                           std::string(kVariable) + " not set by the launcher");
    if (persist)
        if (auto r = persist(); ! r)
            return r;
    if (auto r = writeSyncedReceipt(receipt_); ! r)
        return r;
    ready_ = true;
    APP_LOG_INFO("app", "standby: everything written and checked; the boot menu switches the unit off (%s)",
                 receipt_.c_str());
    return {};
}

base::Result<void> StandbyHandoff::prepareStandalone(const Persist& persist, const Persist& standaloneShutdown)
{
    if (offered_)
        return prepare(persist);
    ready_ = false;
    if (persist)
        if (auto r = persist(); ! r)
            return r;
    if (! standaloneShutdown)
        return base::Result<void>::failure("Update Boot menu to enable safe power-off",
                                           "No standalone standby handler available");
    if (auto r = standaloneShutdown(); ! r)
        return r;
    ready_ = true;
    return {};
}
} // namespace app
