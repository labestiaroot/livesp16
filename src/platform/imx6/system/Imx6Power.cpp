// The unit's power (see Imx6Power.h).
#include "platform/imx6/system/Imx6Power.h"

#include "base/Log.h"
#include "platform/imx6/display/Imx6Display.h"
#include "platform/imx6/io/PanelLink.h"

namespace platform::imx6
{
void Imx6Power::muteOutputs(bool on) noexcept
{
    if (panel_ != nullptr)
        panel_->hardMute(on);
}

base::Result<void> Imx6Power::enterStandby()
{
    muteOutputs(true);
    storage_.syncAll();
    if (panel_ == nullptr || ! panel_->enterStandby())
        return base::Result<void>::failure("The panel is not running", "no frame carries the standby flag");
    APP_LOG_INFO("power", "standby: outputs muted, files synced, standby flag on the panel frames");
    return {};
}

void Imx6Power::setScreenDimmed(bool on)
{
    if (display_ != nullptr)
        display_->setDimmed(on);
}
} // namespace platform::imx6
