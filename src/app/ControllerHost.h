// The MIDI controllers of the application (control-surface.md §2.4 UI-130…136, UTILITY › CONTROLLERS; v1
// io/controllers/profiles/ControllerHub, reduced): which MIDI input ports are controllers, the profile and pad
// response of each, MIDI LEARN.
//
//   roles      ROLE AUTO = instrument (no built-in profile names a port; v1's rule), CONTROLLER / INSTRUMENT by the
//              user. A controller port's input is tapped (MidiHost::setTapped): it no longer reaches the engine's
//              MIDI IN; each frame its messages are mapped (app/ControllerProfiles) into hal::ControlEvents with the
//              port's source id (hal::kSourceMidi + slot) and handed to the sink — the same path as the panel.
//   settings   per port name, in the preferences (SettingsValues lists): "controllers.ports" = name | role |
//              profile | curve | threshold | sensitivity | fixed | trim × 16, "controllers.learned" = name | source
//              | number | channel | control. Remembered ports are listed while disconnected.
//   learn      startLearn(port) arms a connected controller port; its next learnable message is captured (and
//              consumed); assignLearned(control) binds it in the port's own bindings, saves, and keeps learning.
//
// Not ported: lamps, user profile files, the pad bank key. Message thread.
#pragma once

#include "app/ControllerProfiles.h"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace app
{
class MidiHost;
class SettingsValues;

class ControllerHost
{
public:
    enum class Role : std::uint8_t { Auto, Controller, Instrument };
    enum class Learn : std::uint8_t { Idle, Waiting, Captured };
    using Sink = std::function<void(const hal::ControlEvent&)>;

    struct Port
    {
        std::string name;
        int slot = -1; // the MIDI slot while connected, −1 = remembered
        bool controller = false;
        Role role = Role::Auto;
        std::string profile; // chosen profile id ("" = by port name)
        controllers::PadResponse response {};
        std::array<int, base::kPads> trim {};
        std::vector<controllers::Binding> learned;
        int lastVelocity = 0;
        bool connected() const noexcept { return slot >= 0; }
    };

    // `midi` null: no ports (the views stay empty).
    ControllerHost(MidiHost* midi, SettingsValues& settings);

    // The UI frame: the controller ports' taps, their messages → `sink`. Call before MidiHost::frame.
    void frame(const Sink& sink);

    // CONTROLLERS: connected input ports in slot order, then the remembered ones by name.
    std::vector<Port> ports() const;
    int connectedCount() const; // connected controller ports
    const controllers::Profile& profileOf(const Port& p) const;

    void setRole(const std::string& port, Role r);
    void setProfile(const std::string& port, std::string profileId); // "" = by port name
    void setResponse(const std::string& port, const controllers::PadResponse& r);
    void setTrim(const std::string& port, int pad0, int trim);

    bool startLearn(const std::string& port);
    void cancelLearn();
    Learn learnState() const noexcept { return learn_; }
    const std::string& learnPort() const noexcept { return learnPort_; }
    std::string learnedText() const;
    bool assignLearned(hal::Control c);

private:
    struct Saved
    {
        Role role = Role::Auto;
        std::string profile;
        controllers::PadResponse response {};
        std::array<int, base::kPads> trim {};
        std::vector<controllers::Binding> learned;
    };
    void load();
    void save();
    bool isController(const Saved& s) const noexcept { return s.role == Role::Controller; }
    Saved& saved(const std::string& port) { return saved_[port]; }
    void configure(const std::string& port, controllers::Mapper& m) const;
    std::vector<std::pair<int, std::string>> inputs() const; // (slot, name) of the connected input ports

    MidiHost* midi_;
    SettingsValues& settings_;
    std::map<std::string, Saved> saved_;
    std::map<std::string, controllers::Mapper> mappers_; // by port name (configured on change)
    std::map<std::string, int> lastVelocity_;
    std::uint64_t configured_ = ~std::uint64_t {0};
    std::uint64_t changes_ = 0;
    Learn learn_ = Learn::Idle;
    std::string learnPort_;
    controllers::Learned learned_ {};
};
} // namespace app
