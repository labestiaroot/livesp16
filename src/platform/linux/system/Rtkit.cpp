#include "platform/linux/system/Rtkit.h"

#include "base/os/Thread.h"

#include <sys/resource.h>

namespace platform::linux_desktop
{
namespace
{
constexpr const char* kService = "org.freedesktop.RealtimeKit1";
constexpr const char* kPath = "/org/freedesktop/RealtimeKit1";
constexpr int kTimeoutMs = 1000;
} // namespace

RtkitBroker::RtkitBroker(const dbus::DBusApi* api) : api_(api)
{
    if (api_ == nullptr || ! api_->hasIterators())
        return;
    if (api_->threads_init_default != nullptr)
        api_->threads_init_default();
    dbus::Error error;
    api_->error_init(&error);
    connection_ = api_->bus_get_private(dbus::kSystemBus, &error);
    if (connection_ == nullptr)
    {
        api_->error_free(&error);
        return;
    }
    api_->connection_set_exit_on_disconnect(connection_, 0);
    std::int64_t max = 0, rttime = 0;
    if (getProperty("MaxRealtimePriority", max) && max > 0)
        maxPriority_ = static_cast<int>(max > 98 ? 98 : max);
    if (getProperty("RTTimeUSecMax", rttime) && rttime > 0)
        rttimeMaxUs_ = rttime;
}

RtkitBroker::~RtkitBroker()
{
    uninstall();
    if (connection_ != nullptr)
    {
        api_->connection_close(connection_);
        api_->connection_unref(connection_);
    }
}

bool RtkitBroker::getProperty(const char* name, std::int64_t& value)
{
    dbus::Message* m =
        api_->message_new_method_call(kService, kPath, "org.freedesktop.DBus.Properties", "Get");
    if (m == nullptr)
        return false;
    const char* iface = kService;
    api_->message_append_args(m, dbus::kTypeString, &iface, dbus::kTypeString, &name, dbus::kTypeInvalid);
    dbus::Error error;
    api_->error_init(&error);
    dbus::Message* reply = api_->connection_send_with_reply_and_block(connection_, m, kTimeoutMs, &error);
    api_->message_unref(m);
    bool ok = false;
    if (reply != nullptr)
    {
        dbus::Iter it {}, sub {};
        if (api_->message_iter_init(reply, &it) != 0 && api_->message_iter_get_arg_type(&it) == dbus::kTypeVariant)
        {
            api_->message_iter_recurse(&it, &sub);
            const int type = api_->message_iter_get_arg_type(&sub);
            if (type == dbus::kTypeInt32)
            {
                std::int32_t v = 0;
                api_->message_iter_get_basic(&sub, &v);
                value = v;
                ok = true;
            }
            else if (type == dbus::kTypeInt64)
            {
                std::int64_t v = 0;
                api_->message_iter_get_basic(&sub, &v);
                value = v;
                ok = true;
            }
        }
        api_->message_unref(reply);
    }
    if (api_->error_is_set(&error) != 0)
        api_->error_free(&error);
    return ok;
}

bool RtkitBroker::makeRealtime(std::uint64_t threadId, int priority)
{
    if (! available())
        return false;
    std::lock_guard lock(mutex_);
    dbus::Message* m = api_->message_new_method_call(kService, kPath, kService, "MakeThreadRealtime");
    if (m == nullptr)
        return false;
    std::uint64_t tid = threadId;
    auto prio = static_cast<std::uint32_t>(priority > maxPriority_ ? maxPriority_ : priority);
    api_->message_append_args(m, 't', &tid, dbus::kTypeUint32, &prio, dbus::kTypeInvalid);
    dbus::Error error;
    api_->error_init(&error);
    dbus::Message* reply = api_->connection_send_with_reply_and_block(connection_, m, kTimeoutMs, &error);
    api_->message_unref(m);
    const bool ok = reply != nullptr && api_->error_is_set(&error) == 0;
    if (reply != nullptr)
        api_->message_unref(reply);
    if (api_->error_is_set(&error) != 0)
        api_->error_free(&error);
    return ok;
}

bool RtkitBroker::thunk(std::uint64_t threadId, int priority, void* self)
{
    return static_cast<RtkitBroker*>(self)->makeRealtime(threadId, priority);
}

bool RtkitBroker::install()
{
    if (! available())
        return false;
    rlimit rl {};
    rl.rlim_cur = rl.rlim_max = static_cast<rlim_t>(rttimeMaxUs_);
    ::setrlimit(RLIMIT_RTTIME, &rl); // rtkit refuses processes that could hog a core without limit
    base::os::setRealtimeBroker(&RtkitBroker::thunk, this, maxPriority_);
    installed_ = true;
    return true;
}

void RtkitBroker::uninstall() noexcept
{
    if (installed_)
        base::os::setRealtimeBroker(nullptr, nullptr, 0);
    installed_ = false;
}
} // namespace platform::linux_desktop
