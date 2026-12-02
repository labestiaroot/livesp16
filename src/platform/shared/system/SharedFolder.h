// The folder every app on the stick shares (Plugins/: the CLAP plug-ins), named after none of them. On the unit it
// is the stick's root when the boot menu started this app (BOOTMENU_STICK; /root/data is then the app's own
// <id>-data/ folder on the stick), else the data volume /root/data. Desktop builds keep the data folder.
#pragma once

#include <optional>
#include <string>

namespace platform::shared
{
inline std::string unitSharedFolder(const std::optional<std::string>& bootmenuStick)
{
    return bootmenuStick && ! bootmenuStick->empty() ? *bootmenuStick : std::string("/root/data");
}
} // namespace platform::shared
