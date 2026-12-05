// Desktop storage, sensors and power (plan §13.2): mountinfo parsing and the removable volume list, the storage's
// change handle, sysfs sensors on fixture trees, the screensaver inhibitor through a fake libdbus (and the real
// session bus when there is one).
#include <catch_amalgamated.hpp>

#include "platform/linux/system/DesktopPower.h"
#include "platform/linux/system/Rtkit.h"
#include "platform/shared/linux/system/LinuxStorage.h"
#include "platform/shared/linux/system/SysfsSensors.h"
#include "platform/shared/system/BasicStorage.h"

#include <fcntl.h>
#include <poll.h>
#include <sched.h>
#include <sys/mount.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cstdarg>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace sys = platform::shared::linux_sys;
namespace pl = platform::linux_desktop;
namespace fs = std::filesystem;

namespace
{
const char* kMountInfo =
    "22 1 259:2 / / rw,relatime shared:1 - ext4 /dev/nvme0n1p2 rw,errors=remount-ro\n"
    "25 22 259:1 / /boot/efi rw,relatime shared:2 - vfat /dev/nvme0n1p1 rw,fmask=0077\n"
    "30 22 0:26 / /run rw,nosuid,nodev - tmpfs tmpfs rw,size=3264564k\n"
    "41 30 8:17 / /media/anna/MY\\040STICK rw,nosuid,nodev,relatime shared:300 - vfat /dev/sdb1 rw,uid=1000\n"
    "42 30 8:33 / /run/media/anna/CARD ro,nosuid,nodev shared:301 master:7 - exfat /dev/sdc1 ro\n"
    "43 22 0:50 / /mnt/share rw - cifs //nas/share rw\n"
    "44 22 8:49 / /mnt/backup rw - ext4 /dev/sdd1 rw\n"
    "45 22 7:3 / /snap/core/1 ro - squashfs /dev/loop3 ro\n"
    "garbage line\n";

void write(const fs::path& p, const std::string& text)
{
    fs::create_directories(p.parent_path());
    std::ofstream(p) << text << "\n";
}

fs::path tempTree(const char* name)
{
    const auto root = fs::temp_directory_path() / (std::string("livesp16-test-") + name + "-" + std::to_string(::getpid()));
    fs::remove_all(root);
    return root;
}
} // namespace

TEST_CASE("mountinfo lines are parsed, escapes decoded", "[platform_linux][storage]")
{
    const auto m = sys::parseMountInfo(kMountInfo);
    REQUIRE(m.size() == 8);
    CHECK(m[0].mountPoint == "/");
    CHECK(m[0].fileSystem == "ext4");
    CHECK(m[0].source == "/dev/nvme0n1p2");
    CHECK(m[3].mountPoint == "/media/anna/MY STICK");
    CHECK(m[3].major == 8);
    CHECK(m[3].minor == 17);
    CHECK(m[4].fileSystem == "exfat"); // after two optional fields
    CHECK(m[4].options == "ro,nosuid,nodev");
}

TEST_CASE("removable volumes: storage file systems under the media roots", "[platform_linux][storage]")
{
    const auto v = sys::removableVolumes(sys::parseMountInfo(kMountInfo));
    REQUIRE(v.size() == 3);
    CHECK(v[0].id == "media:/media/anna/MY STICK");
    CHECK(v[0].label == "MY STICK");
    CHECK(v[0].fileSystem == "vfat");
    CHECK(v[0].removable);
    CHECK_FALSE(v[0].readOnly);
    CHECK(v[1].label == "CARD");
    CHECK(v[1].readOnly);
    CHECK(v[2].mountPoint == "/mnt/backup"); // the network share and the snap are not volumes
    // A second mount on the same point replaces the first.
    const auto again = sys::removableVolumes(sys::parseMountInfo(
        std::string(kMountInfo) + "50 30 8:65 / /media/anna/MY\\040STICK rw - exfat /dev/sde1 rw\n"));
    REQUIRE(again.size() == 3);
    CHECK(again.back().fileSystem == "exfat");
}

TEST_CASE("the desktop storage: XDG paths, the data volume first, a quiet change handle", "[platform_linux][storage]")
{
    const auto root = tempTree("xdg");
    ::setenv("XDG_DATA_HOME", (root / "data").c_str(), 1);
    ::setenv("XDG_CONFIG_HOME", (root / "config").c_str(), 1);
    ::setenv("XDG_CACHE_HOME", (root / "cache").c_str(), 1);
    {
        sys::LinuxStorage storage(platform::shared::xdgPaths());
        CHECK(storage.paths().data == (root / "data/livesp16").string());
        CHECK(storage.paths().config == (root / "config/livesp16").string());
        CHECK(storage.paths().shared == storage.paths().data); // Plugins/ in the data folder on the desktop
        CHECK(fs::is_directory(storage.paths().cache));
        const auto v = storage.volumes();
        REQUIRE_FALSE(v.empty());
        CHECK(v.front().id == "data");
        CHECK(v.front().mountPoint == storage.paths().data);
        REQUIRE(storage.changeHandle() >= 0);
        pollfd fd {storage.changeHandle(), POLLIN, 0};
        CHECK(::poll(&fd, 1, 0) == 0); // nothing changed since it looked
        CHECK_FALSE(storage.eject("media:/nowhere").ok());
    }
    ::unsetenv("XDG_DATA_HOME");
    ::unsetenv("XDG_CONFIG_HOME");
    ::unsetenv("XDG_CACHE_HOME");
    fs::remove_all(root);
}

TEST_CASE("a mount makes the storage's change handle readable (private mount namespace)", "[platform_linux][storage]")
{
    const pid_t child = ::fork();
    REQUIRE(child >= 0);
    if (child == 0)
    {
        // 0 = readable after the mount, 1 = not readable, 77 = no namespaces here.
        if (::unshare(CLONE_NEWUSER | CLONE_NEWNS) != 0)
            ::_exit(77);
        ::mount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr);
        sys::LinuxStorage storage({});
        const auto dir = fs::temp_directory_path() / ("livesp16-mnt-" + std::to_string(::getpid()));
        fs::create_directories(dir);
        if (::mount("none", dir.c_str(), "tmpfs", 0, nullptr) != 0)
            ::_exit(77);
        pollfd fd {storage.changeHandle(), POLLIN, 0};
        const int r = ::poll(&fd, 1, 1000);
        ::umount(dir.c_str());
        fs::remove(dir);
        ::_exit(r == 1 ? 0 : 1);
    }
    int status = 0;
    ::waitpid(child, &status, 0);
    REQUIRE(WIFEXITED(status));
    if (WEXITSTATUS(status) == 77)
        SKIP("no unprivileged user/mount namespaces on this machine");
    CHECK(WEXITSTATUS(status) == 0);
}

TEST_CASE("sysfs sensors: the CPU's hwmon first, then a CPU thermal zone, cpufreq per core", "[platform_linux][sensors]")
{
    const auto root = tempTree("sysfs");
    write(root / "class/hwmon/hwmon0/name", "nvme");
    write(root / "class/hwmon/hwmon0/temp1_input", "38850");
    write(root / "class/hwmon/hwmon3/name", "k10temp");
    write(root / "class/hwmon/hwmon3/temp1_input", "45250");
    write(root / "class/thermal/thermal_zone0/type", "acpitz");
    write(root / "class/thermal/thermal_zone0/temp", "27800");
    write(root / "devices/system/cpu/cpu1/cpufreq/scaling_cur_freq", "3600000");
    {
        sys::SysfsSensors s(root.string());
        REQUIRE(s.socTemperatureC().has_value());
        CHECK(*s.socTemperatureC() == Catch::Approx(45.25f));
        CHECK(*s.cpuFrequencyMHz(1) == Catch::Approx(3600.0f));
        CHECK_FALSE(s.cpuFrequencyMHz(0).has_value());
        CHECK_FALSE(s.cpuFrequencyMHz(-1).has_value());
    }
    fs::remove_all(root / "class/hwmon/hwmon3");
    write(root / "class/thermal/thermal_zone1/type", "x86_pkg_temp");
    write(root / "class/thermal/thermal_zone1/temp", "51000");
    CHECK(*sys::SysfsSensors(root.string()).socTemperatureC() == Catch::Approx(51.0f));
    fs::remove_all(root / "class/thermal/thermal_zone1");
    CHECK(*sys::SysfsSensors(root.string()).socTemperatureC() == Catch::Approx(27.8f)); // thermal_zone0 at last
    fs::remove_all(root);
    CHECK_FALSE(sys::SysfsSensors(root.string()).socTemperatureC().has_value());

    sys::SysfsSensors real; // this machine: plausible when present
    if (const auto t = real.socTemperatureC())
    {
        CHECK(*t > 0.0f);
        CHECK(*t < 150.0f);
    }
}

TEST_CASE("sysfs sensors: thermal_zone0 fallback handles both kernel 3.0.101 degC integers and millidegC",
          "[platform_linux][sensors]")
{
    const auto rootDeg = tempTree("sysfs_zone0_degc");
    write(rootDeg / "class/thermal/thermal_zone0/temp", "34\n");
    {
        sys::SysfsSensors s(rootDeg.string());
        REQUIRE(s.socTemperatureC().has_value());
        CHECK(*s.socTemperatureC() == Catch::Approx(34.0f));
    }

    const auto rootMilli = tempTree("sysfs_zone0_millic");
    write(rootMilli / "class/thermal/thermal_zone0/temp", "42500\n");
    {
        sys::SysfsSensors s(rootMilli.string());
        REQUIRE(s.socTemperatureC().has_value());
        CHECK(*s.socTemperatureC() == Catch::Approx(42.5f));
    }

    const auto rootBoundary = tempTree("sysfs_zone0_bounds");
    write(rootBoundary / "class/thermal/thermal_zone0/temp", "-4500\n");
    CHECK(*sys::SysfsSensors(rootBoundary.string()).socTemperatureC() == Catch::Approx(-4.5f));
    write(rootBoundary / "class/thermal/thermal_zone0/temp", "999\n");
    CHECK(*sys::SysfsSensors(rootBoundary.string()).socTemperatureC() == Catch::Approx(999.0f));
    write(rootBoundary / "class/thermal/thermal_zone0/temp", "1000\n");
    CHECK(*sys::SysfsSensors(rootBoundary.string()).socTemperatureC() == Catch::Approx(1.0f));
}

TEST_CASE("sysfs sensors: passive USB-A overcurrent readout via debugfs/sysfs and missing-file safety",
          "[platform_linux][sensors]")
{
    const auto root = tempTree("sysfs_oc");
    // Missing debugfs and sysfs files return false passively without touching /dev/gpiodrv.
    CHECK_FALSE(sys::SysfsSensors(root.string()).usbOvercurrent());

    // Unrelated gpio-11 is ignored; missing gpio-110 falls through safely to false.
    write(root / "kernel/debug/gpio", " gpio-11  (OTHER ) in  lo\n");
    CHECK_FALSE(sys::SysfsSensors(root.string()).usbOvercurrent());

    // debugfs active-LOW "lo" -> fault, "hi" -> normal.
    write(root / "kernel/debug/gpio", " gpio-11  (OTHER ) in  hi\n gpio-110 (USB_H1_OC ) in  lo\n");
    CHECK(sys::SysfsSensors(root.string()).usbOvercurrent());
    write(root / "kernel/debug/gpio", " gpio-110 (USB_H1_OC ) in  hi\n");
    CHECK_FALSE(sys::SysfsSensors(root.string()).usbOvercurrent());

    // Without debugfs entry, falls back to /sys/class/gpio/gpio110/value ('0' -> fault, '1'/invalid -> normal).
    fs::remove(root / "kernel/debug/gpio");
    write(root / "class/gpio/gpio110/value", "0\n");
    CHECK(sys::SysfsSensors(root.string()).usbOvercurrent());
    write(root / "class/gpio/gpio110/value", "1\n");
    CHECK_FALSE(sys::SysfsSensors(root.string()).usbOvercurrent());
    write(root / "class/gpio/gpio110/value", "garbage\n");
    CHECK_FALSE(sys::SysfsSensors(root.string()).usbOvercurrent());
}

namespace
{
namespace db = pl::dbus;

struct FakeBus
{
    bool connects = true;
    std::vector<std::string> paths;   // object paths accepting calls
    std::vector<std::string> calls;   // "<path> <method> <args>"
    std::string pendingCall;
    std::uint32_t nextCookie = 42;
    int open = 0;
    std::vector<int> busTypes;
    std::vector<std::string> matches;
    std::vector<struct FakeMessage*> incoming; // signals waiting to be popped
    int inhibitFd = -1;
} * bus = nullptr;

struct FakeMessage
{
    std::string path, method, args;
    bool reply = false;
    std::uint32_t cookie = 0;
    std::string interface;
    db::Bool flag = 0;
};

db::Connection* const kConn = reinterpret_cast<db::Connection*>(0x10);
void fInit(db::Error* e) { *e = {}; }
void fFree(db::Error* e) { *e = {}; }
db::Bool fIsSet(const db::Error* e) { return e->name != nullptr ? 1 : 0; }
db::Connection* fGet(int type, db::Error* e)
{
    bus->busTypes.push_back(type);
    if (! bus->connects)
    {
        e->name = "org.freedesktop.DBus.Error.NoServer";
        return nullptr;
    }
    ++bus->open;
    return kConn;
}
void fExitOnDisconnect(db::Connection*, db::Bool b) { CHECK(b == 0); }
void fClose(db::Connection*) {}
void fUnref(db::Connection*) { --bus->open; }
db::Message* fNew(const char* dest, const char* path, const char* iface, const char* method)
{
    CHECK(std::string(iface).starts_with("org.freedesktop."));
    CHECK(std::string(dest).starts_with("org.freedesktop."));
    return reinterpret_cast<db::Message*>(new FakeMessage {path, method, {}, false, 0, {}, 0});
}
db::Bool fAppend(db::Message* m, int type, ...)
{
    auto* f = reinterpret_cast<FakeMessage*>(m);
    va_list ap;
    va_start(ap, type);
    for (; type != db::kTypeInvalid; type = va_arg(ap, int))
        if (type == db::kTypeString)
            f->args += std::string(" s:") + *va_arg(ap, const char**);
        else if (type == db::kTypeUint32)
            f->args += " u:" + std::to_string(*va_arg(ap, std::uint32_t*));
        else if (type == 't')
            f->args += " t:" + std::to_string(*va_arg(ap, std::uint64_t*));
    va_end(ap);
    return 1;
}
db::Message* fSend(db::Connection*, db::Message* m, int timeout, db::Error* e)
{
    CHECK(timeout > 0);
    auto* f = reinterpret_cast<FakeMessage*>(m);
    bus->calls.push_back(f->path + " " + f->method + f->args);
    if (std::find(bus->paths.begin(), bus->paths.end(), f->path) == bus->paths.end())
    {
        e->name = "org.freedesktop.DBus.Error.UnknownObject";
        return nullptr;
    }
    // A property Get answers with the property's name kept for the iterator.
    return reinterpret_cast<db::Message*>(new FakeMessage {f->path, "reply", f->args, true, bus->nextCookie, {}, 0});
}
db::Bool fGetArgs(db::Message* m, db::Error*, int type, ...)
{
    auto* f = reinterpret_cast<FakeMessage*>(m);
    va_list ap;
    va_start(ap, type);
    if (type == db::kTypeUint32)
        *va_arg(ap, std::uint32_t*) = f->cookie;
    else if (type == db::kTypeUnixFd)
        *va_arg(ap, int*) = bus->inhibitFd;
    else if (type == db::kTypeBoolean)
        *va_arg(ap, db::Bool*) = f->flag;
    va_end(ap);
    return 1;
}
void fAddMatch(db::Connection*, const char* rule, db::Error*) { bus->matches.emplace_back(rule); }
db::Bool fReadWrite(db::Connection*, int timeout)
{
    CHECK(timeout == 0); // never blocks the UI thread
    return 1;
}
db::Message* fPop(db::Connection*)
{
    if (bus->incoming.empty())
        return nullptr;
    auto* m = bus->incoming.front();
    bus->incoming.erase(bus->incoming.begin());
    return reinterpret_cast<db::Message*>(m);
}
db::Bool fIsSignal(db::Message* m, const char* iface, const char* name)
{
    auto* f = reinterpret_cast<FakeMessage*>(m);
    return f->interface == iface && f->method == name ? 1 : 0;
}
void fMsgUnref(db::Message* m) { delete reinterpret_cast<FakeMessage*>(m); }

struct FakeIter
{
    FakeMessage* message;
    int level;
};
db::Bool fIterInit(db::Message* m, db::Iter* it)
{
    *reinterpret_cast<FakeIter*>(it->storage) = {reinterpret_cast<FakeMessage*>(m), 0};
    return 1;
}
int fIterType(db::Iter* it)
{
    const auto& f = *reinterpret_cast<FakeIter*>(it->storage);
    if (f.level == 0)
        return db::kTypeVariant;
    return f.message->args.find("RTTimeUSecMax") != std::string::npos ? db::kTypeInt64 : db::kTypeInt32;
}
void fIterRecurse(db::Iter* it, db::Iter* sub)
{
    auto f = *reinterpret_cast<FakeIter*>(it->storage);
    f.level = 1;
    *reinterpret_cast<FakeIter*>(sub->storage) = f;
}
void fIterBasic(db::Iter* it, void* value)
{
    const auto& f = *reinterpret_cast<FakeIter*>(it->storage);
    if (f.message->args.find("RTTimeUSecMax") != std::string::npos)
        *static_cast<std::int64_t*>(value) = 150000;
    else
        *static_cast<std::int32_t*>(value) = 15;
}

db::DBusApi fakeDBus()
{
    db::DBusApi a;
    a.error_init = fInit;
    a.error_free = fFree;
    a.error_is_set = fIsSet;
    a.bus_get_private = fGet;
    a.connection_set_exit_on_disconnect = fExitOnDisconnect;
    a.connection_close = fClose;
    a.connection_unref = fUnref;
    a.message_new_method_call = fNew;
    a.message_append_args = fAppend;
    a.connection_send_with_reply_and_block = fSend;
    a.message_get_args = fGetArgs;
    a.message_unref = fMsgUnref;
    a.bus_add_match = fAddMatch;
    a.connection_read_write = fReadWrite;
    a.connection_pop_message = fPop;
    a.message_is_signal = fIsSignal;
    a.message_iter_init = fIterInit;
    a.message_iter_get_arg_type = fIterType;
    a.message_iter_recurse = fIterRecurse;
    a.message_iter_get_basic = fIterBasic;
    return a;
}
} // namespace

TEST_CASE("the idle inhibitor asks the screensaver service and gives its cookie back", "[platform_linux][power]")
{
    FakeBus fake;
    bus = &fake;
    const auto api = fakeDBus();
    REQUIRE(api.complete());
    {
        fake.paths = {"/ScreenSaver"}; // an older KDE: the second path answers
        pl::IdleInhibitor inhibitor(&api);
        CHECK(inhibitor.set(true));
        CHECK(inhibitor.active());
        CHECK(inhibitor.set(true)); // already held: no second call
        CHECK_FALSE(inhibitor.set(false));
        const std::vector<std::string> expected {
            "/org/freedesktop/ScreenSaver Inhibit s:livesp16 s:Playing",
            "/ScreenSaver Inhibit s:livesp16 s:Playing",
            "/ScreenSaver UnInhibit u:42",
        };
        CHECK(fake.calls == expected);
        fake.calls.clear();
        fake.nextCookie = 7;
        CHECK(inhibitor.set(true)); // the destructor releases what is held
    }
    CHECK(fake.calls.back() == "/ScreenSaver UnInhibit u:7");
    CHECK(fake.open == 0); // the private connection is closed with the inhibitor
    fake.connects = false;
    {
        pl::IdleInhibitor inhibitor(&api);
        CHECK_FALSE(inhibitor.set(true)); // no session bus: quietly nothing
    }
    pl::IdleInhibitor none(nullptr);
    CHECK_FALSE(none.set(true));
    bus = nullptr;
}

TEST_CASE("the logind delay inhibitor turns PrepareForShutdown into a termination request", "[platform_linux][power]")
{
    FakeBus fake;
    bus = &fake;
    const auto api = fakeDBus();
    REQUIRE(api.hasSignals());
    fake.paths = {"/org/freedesktop/login1"};
    fake.inhibitFd = ::dup(0);
    int shutdowns = 0;
    {
        pl::ShutdownInhibitor inhibitor(&api, [&] { ++shutdowns; });
        CHECK(inhibitor.held());
        REQUIRE(fake.busTypes == std::vector<int> {db::kSystemBus});
        REQUIRE(fake.matches.size() == 1);
        CHECK(fake.matches[0].find("member='PrepareForShutdown'") != std::string::npos);
        CHECK(fake.calls == std::vector<std::string> {
                                "/org/freedesktop/login1 Inhibit s:shutdown s:livesp16 s:Saving the project s:delay"});
        inhibitor.poll();
        CHECK(shutdowns == 0);
        // Another signal, a cancelled shutdown (false), then the real one.
        fake.incoming.push_back(new FakeMessage {"/", "PrepareForSleep", {}, false, 0, "org.freedesktop.login1.Manager", 1});
        fake.incoming.push_back(new FakeMessage {"/", "PrepareForShutdown", {}, false, 0, "org.freedesktop.login1.Manager", 0});
        fake.incoming.push_back(new FakeMessage {"/", "PrepareForShutdown", {}, false, 0, "org.freedesktop.login1.Manager", 1});
        inhibitor.poll();
        CHECK(shutdowns == 1);
        CHECK(fake.incoming.empty());
    }
    CHECK(fake.open == 0);
    CHECK(::fcntl(fake.inhibitFd, F_GETFD) == -1); // the lock fd was closed with the inhibitor
    pl::ShutdownInhibitor none(nullptr);
    CHECK_FALSE(none.held());
    none.poll();
    bus = nullptr;
}

TEST_CASE("the rtkit broker reads rtkit's limits and asks for each thread", "[platform_linux][power]")
{
    FakeBus fake;
    bus = &fake;
    const auto api = fakeDBus();
    REQUIRE(api.hasIterators());
    {
        fake.paths = {"/org/freedesktop/RealtimeKit1"};
        pl::RtkitBroker broker(&api);
        REQUIRE(broker.available());
        CHECK(broker.maxPriority() == 15);
        CHECK(broker.maxRealtimeUs() == 150000);
        CHECK(fake.busTypes == std::vector<int> {db::kSystemBus});
        CHECK(broker.makeRealtime(4711, 18));
        CHECK(fake.calls.back() == "/org/freedesktop/RealtimeKit1 MakeThreadRealtime t:4711 u:15"); // capped
    }
    CHECK(fake.open == 0);
    fake.paths.clear(); // no rtkit on the bus
    {
        pl::RtkitBroker broker(&api);
        CHECK_FALSE(broker.available());
        CHECK_FALSE(broker.install());
        CHECK_FALSE(broker.makeRealtime(1, 1));
    }
    pl::RtkitBroker none(nullptr);
    CHECK_FALSE(none.available());
    bus = nullptr;
}

TEST_CASE("desktop power with the real libdbus (or none) never fails", "[platform_linux][power]")
{
    pl::DesktopPower off("off", true);
    CHECK_FALSE(off.shutdownInhibited());
    off.inhibitIdle(true);
    CHECK_FALSE(off.idleInhibited());
    pl::DesktopPower power({}, false); // no logind lock from a test
    power.inhibitIdle(true); // with a session bus and a screensaver service this holds an inhibition
    power.inhibitIdle(false);
    CHECK_FALSE(power.idleInhibited());
}

// Manual (hidden; needs udisks2 and a block device the user may mount, e.g. a loop device of a FAT image:
//   truncate -s 8M stick.img && mkfs.vfat -n FSPTEST stick.img && udisksctl loop-setup -f stick.img
//   LIVESP16_TEST_BLOCK=/dev/loopN tests_platform_linux "[manual]"
TEST_CASE("udisks: a mounted stick appears in the volume list, USB STOP ejects it", "[.][manual][storage]")
{
    const char* block = std::getenv("LIVESP16_TEST_BLOCK");
    if (block == nullptr)
        SKIP("LIVESP16_TEST_BLOCK not set");
    sys::LinuxStorage storage(platform::shared::rootedPaths(tempTree("udisks").string()));
    REQUIRE(storage.canEject());
    const auto before = storage.volumes().size();
    REQUIRE(std::system((std::string("udisksctl mount --no-user-interaction -b ") + block + " > /dev/null").c_str()) == 0);
    pollfd fd {storage.changeHandle(), POLLIN, 0};
    CHECK(::poll(&fd, 1, 2000) == 1);
    const auto v = storage.volumes();
    REQUIRE(v.size() == before + 1);
    CHECK(v.back().removable);
    INFO(v.back().mountPoint);
    CHECK(::poll(&fd, 1, 0) == 0); // acknowledged by volumes()
    REQUIRE(storage.eject(v.back().id).ok());
    CHECK(storage.volumes().size() == before);
}
