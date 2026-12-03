// The UTILITY pages' popups opened by id (gui/screens/utility/Commands.md, touchstrip/Commands.md; v1 built them
// inline as Message / Dialog / List requests):
//
//   utility.channelMapReset.in / .out   "Reset the MIDI IN (OUT) channel mapping?" CANCEL / RESET → midi.resetChannels
//   utility.confirm.massStorage         "USB MASS STORAGE MODE" CANCEL (default) / SWITCH → system.massStorage
//   utility.library.add                 ADD LOCATION: a folder (Dialog) → UtilityView::addLocation
//   utility.library.remove              "Remove <path> from the library locations?" CANCEL / REMOVE →
//                                       library.removeLocation (the location of the last library.selectLocation)
//   utility.touchStrip.select           SELECT PARAMETER: NONE, then the strip targets grouped by module, the current
//                                       one marked (NONE on an empty place) → ribbon.assignItem (c = the target) /
//                                       ribbon.deleteItem
//   utility.touchStrip.delete           "Remove <MODULE › NAME> from USER<n>?" CANCEL / DELETE → ribbon.deleteItem
//   utility.controllers.profile         PROFILE: "AUTO (by port name)", then the profiles, the port's marked →
//                                       controllers.setProfile (a = the port of the last controllers.selectPort)
//   utility.controllers.learnControl    LOGICAL CONTROL: every logical control → controllers.assignLearned (a = it)
//
// The place and the location are the ones the page named just before (ribbon.selectPlace, library.selectLocation),
// as the views report them.
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/screens/controllers/ControllersView.h"
#include "gui/popups/Popups.h"
#include "gui/screens/touchstrip/TouchStripView.h"
#include "gui/screens/utility/UtilityView.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/Dialog.h"
#include "gui/widgets/ListPopup.h"
#include "gui/widgets/Message.h"

#include <memory>
#include <string>

namespace gui::popups
{
namespace
{
using screens::controllers::ControllersView;
using screens::controllers::kControllersView;
using screens::touchstrip::kTouchStripView;
using screens::touchstrip::TouchStripView;
using screens::utility::kUtilityView;
using screens::utility::UtilityView;

std::unique_ptr<PopupWidget> confirm(std::string title, std::vector<std::string> lines, std::string action,
                                     bool destructive, std::function<void()> onYes)
{
    MessageRequest r;
    r.icon = glyph::Kind::Caution;
    r.title = std::move(title);
    r.lines = std::move(lines);
    r.buttons = {{"CANCEL", ButtonStyle::Plain},
                 {std::move(action), destructive ? ButtonStyle::Destructive : ButtonStyle::Primary}};
    r.onResult = [yes = std::move(onYes)](int button) {
        if (button == 1 && yes)
            yes();
    };
    return std::make_unique<Message>(std::move(r));
}

// What opens when the subject is missing (no provider, nothing selected): a null factory result would open the
// spec's empty generic popup instead.
std::unique_ptr<PopupWidget> unavailable(std::string_view title)
{
    MessageRequest r;
    r.title = std::string(title);
    r.lines = {"Not available here."};
    r.buttons = {{"OK", ButtonStyle::Primary}};
    return std::make_unique<Message>(std::move(r));
}

std::unique_ptr<PopupWidget> makeChannelReset(const PopupSpec& spec, ScreenHost& h)
{
    const bool in = spec.id.ends_with(".in");
    return confirm("CHANNEL MAPPING RESET",
                   {in ? "Reset the MIDI IN channel mapping?" : "Reset the MIDI OUT channel mapping?",
                    in ? "Track n will receive on channel n." : "Track n will send on channel n."},
                   "RESET", false, [&h, in] { h.command({"midi.resetChannels", in ? 0 : 1}); });
}

std::unique_ptr<PopupWidget> makeLibraryAdd(const PopupSpec& spec, ScreenHost& h)
{
    const auto* v = h.viewAs<UtilityView>(kUtilityView);
    if (v == nullptr || ! v->addLocation)
        return unavailable(spec.title);
    DialogRequest r;
    r.title = "ADD LOCATION";
    r.prompt = "Folder to add to the library";
    r.hint = "/media/usb/Samples";
    r.buttons = {{"CANCEL", ButtonStyle::Plain}, {"ADD", ButtonStyle::Primary}};
    r.validate = [](std::string_view t) -> std::string { return t.empty() ? "Enter a folder" : std::string(); };
    r.onResult = [&h](int button, std::string_view text) {
        const auto* view = h.viewAs<UtilityView>(kUtilityView);
        if (button == 1 && view != nullptr && view->addLocation)
            view->addLocation(text);
    };
    return std::make_unique<Dialog>(std::move(r));
}

std::unique_ptr<PopupWidget> makeLibraryRemove(const PopupSpec& spec, ScreenHost& h)
{
    const auto* v = h.viewAs<UtilityView>(kUtilityView);
    if (v == nullptr || v->selectedLocation < 0 || v->selectedLocation >= static_cast<int>(v->savedLocations.size()))
        return unavailable(spec.title);
    const int index = v->selectedLocation;
    return confirm("LIBRARY LOCATIONS",
                   {"Remove " + v->savedLocations[static_cast<std::size_t>(index)] + " from the library locations?",
                    "The files stay where they are."},
                   "REMOVE", true, [&h, index] { h.command({"library.removeLocation", index}); });
}

std::unique_ptr<PopupWidget> makeStripSelect(const PopupSpec& spec, ScreenHost& h)
{
    const auto* v = h.viewAs<TouchStripView>(kTouchStripView);
    if (v == nullptr)
        return unavailable(spec.title);
    const int set = v->selectedSet & 1, place = v->selectedPlace & (screens::touchstrip::kPlaces - 1);
    const auto& current = v->user[static_cast<std::size_t>(set)][static_cast<std::size_t>(place)].target;
    ListRequest r;
    r.title = spec.title;
    r.grouped = true;
    r.items.push_back({"NONE", {}, {}, -1});
    r.current = -1; // the place's target; an empty place opens on the first PLAYBACK row (else NONE)
    int playback = -1;
    for (std::size_t i = 0; i < v->targets.size(); ++i)
    {
        const auto& t = v->targets[i];
        r.items.push_back({t.label, t.group, {}, static_cast<int>(i)});
        if (! current.empty() && t.key == current)
            r.current = static_cast<int>(r.items.size()) - 1;
        if (playback < 0 && t.group == "PLAYBACK")
            playback = static_cast<int>(r.items.size()) - 1;
    }
    if (r.current < 0)
        r.current = current.empty() && playback >= 0 ? playback : 0;
    r.onChoose = [&h, set, place](int, const ListItem& it) {
        if (it.value < 0)
            h.command({"ribbon.deleteItem", set, place});
        else
            h.command({"ribbon.assignItem", set, place, it.value});
    };
    return std::make_unique<ListPopup>(std::move(r));
}

std::unique_ptr<PopupWidget> makeStripDelete(const PopupSpec& spec, ScreenHost& h)
{
    const auto* v = h.viewAs<TouchStripView>(kTouchStripView);
    if (v == nullptr)
        return unavailable(spec.title);
    const int set = v->selectedSet & 1, place = v->selectedPlace & (screens::touchstrip::kPlaces - 1);
    const auto& p = v->user[static_cast<std::size_t>(set)][static_cast<std::size_t>(place)];
    if (p.target.empty())
        return unavailable(spec.title);
    return confirm("DELETE",
                   {"Remove " + (p.path.empty() ? p.target : p.path) + " from USER" + std::to_string(set + 1) + "?"},
                   "DELETE", true, [&h, set, place] { h.command({"ribbon.deleteItem", set, place}); });
}
std::unique_ptr<PopupWidget> makeControllerProfile(const PopupSpec& spec, ScreenHost& h)
{
    const auto* v = h.viewAs<ControllersView>(kControllersView);
    if (v == nullptr || v->selectedPort < 0 || v->selectedPort >= static_cast<int>(v->ports.size()))
        return unavailable(spec.title);
    const int port = v->selectedPort;
    const auto& pt = v->ports[static_cast<std::size_t>(port)];
    ListRequest r;
    r.title = spec.title;
    r.items.push_back({"AUTO (by port name)", {}, {}, 0});
    r.current = 0;
    for (std::size_t i = 0; i < v->profiles.size(); ++i)
    {
        r.items.push_back({v->profiles[i], {}, {}, static_cast<int>(i) + 1});
        if (! pt.profileAuto && pt.profileName.starts_with(v->profiles[i]))
            r.current = static_cast<int>(i) + 1;
    }
    r.onChoose = [&h, port](int, const ListItem& it) { h.command({"controllers.setProfile", port, it.value}); };
    return std::make_unique<ListPopup>(std::move(r));
}

std::unique_ptr<PopupWidget> makeLearnControl(const PopupSpec& spec, ScreenHost& h)
{
    const auto* v = h.viewAs<ControllersView>(kControllersView);
    if (v == nullptr || v->logicalControls.empty())
        return unavailable(spec.title);
    ListRequest r;
    r.title = spec.title;
    for (std::size_t i = 0; i < v->logicalControls.size(); ++i)
        r.items.push_back({v->logicalControls[i], {}, {}, static_cast<int>(i)}); // static names (hal)
    r.onChoose = [&h](int, const ListItem& it) { h.command({"controllers.assignLearned", it.value}); };
    return std::make_unique<ListPopup>(std::move(r));
}

std::unique_ptr<PopupWidget> makeMassStorageConfirm(const PopupSpec&, ScreenHost& h)
{
    MessageRequest r;
    r.icon = glyph::Kind::Caution;
    r.title = "USB MASS STORAGE MODE";
    r.lines = {"Switch USB mode? Settings and project will be saved.",
               "USB MIDI disconnects until you safely eject and exit."};
    r.buttons = {{"CANCEL", ButtonStyle::Plain}, {"SWITCH", ButtonStyle::Primary}};
    r.defaultButton = 0; // safe default: CANCEL focused unless SWITCH is explicitly chosen
    r.cancelButton = 0;
    r.onResult = [&h](int button) {
        if (button == 1)
            h.command({"system.massStorage", 0});
    };
    return std::make_unique<Message>(std::move(r));
}
} // namespace

void registerUtilityPopups(PopupRegistry& r)
{
    r.add({.kind = PopupSpec::Kind::Message, .id = "utility.channelMapReset.in", .title = "CHANNEL MAPPING RESET",
           .create = &makeChannelReset});
    r.add({.kind = PopupSpec::Kind::Message, .id = "utility.channelMapReset.out", .title = "CHANNEL MAPPING RESET",
           .create = &makeChannelReset});
    r.add({.kind = PopupSpec::Kind::Message, .id = "utility.confirm.massStorage", .title = "USB MASS STORAGE MODE",
           .create = &makeMassStorageConfirm});
    r.add({.kind = PopupSpec::Kind::Dialog, .id = "utility.library.add", .title = "ADD LOCATION",
           .create = &makeLibraryAdd});
    r.add({.kind = PopupSpec::Kind::Message, .id = "utility.library.remove", .title = "LIBRARY LOCATIONS",
           .create = &makeLibraryRemove});
    r.add({.kind = PopupSpec::Kind::List, .id = "utility.touchStrip.select", .title = "SELECT PARAMETER",
           .create = &makeStripSelect});
    r.add({.kind = PopupSpec::Kind::Message, .id = "utility.touchStrip.delete", .title = "DELETE",
           .create = &makeStripDelete});
    r.add({.kind = PopupSpec::Kind::List, .id = "utility.controllers.profile", .title = "PROFILE",
           .create = &makeControllerProfile});
    r.add({.kind = PopupSpec::Kind::List, .id = "utility.controllers.learnControl", .title = "LOGICAL CONTROL",
           .create = &makeLearnControl});
}
} // namespace gui::popups
