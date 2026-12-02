#include "platform/linux/system/DBus.h"

namespace platform::linux_desktop::dbus
{
bool DBusApi::complete() const noexcept
{
    return error_init && error_free && error_is_set && bus_get_private && connection_set_exit_on_disconnect &&
           connection_close && connection_unref && message_new_method_call && message_append_args &&
           connection_send_with_reply_and_block && message_get_args && message_unref;
}

base::Result<DBusApi> loadDBus(base::os::DynLib& library, const std::string& path)
{
    if (! library.loaded())
    {
        // Never unmapped: libdbus keeps global state (and may be the same copy ALSA's pulse/PipeWire plugins use, so
        // dbus_shutdown() is not ours to call); unmapped at exit, it shows up as leaks under ASan.
        auto lib = base::os::DynLib::open(path.empty() ? "libdbus-1.so.3" : path, true);
        if (! lib)
            return lib.error();
        library = std::move(lib.value());
    }
    DBusApi a;
    const auto get = [&](auto& fn, const char* name) { fn = library.function<std::remove_reference_t<decltype(fn)>>(name); };
    get(a.error_init, "dbus_error_init");
    get(a.error_free, "dbus_error_free");
    get(a.error_is_set, "dbus_error_is_set");
    get(a.bus_get_private, "dbus_bus_get_private");
    get(a.connection_set_exit_on_disconnect, "dbus_connection_set_exit_on_disconnect");
    get(a.connection_close, "dbus_connection_close");
    get(a.connection_unref, "dbus_connection_unref");
    get(a.message_new_method_call, "dbus_message_new_method_call");
    get(a.message_append_args, "dbus_message_append_args");
    get(a.connection_send_with_reply_and_block, "dbus_connection_send_with_reply_and_block");
    get(a.message_get_args, "dbus_message_get_args");
    get(a.message_unref, "dbus_message_unref");
    get(a.bus_add_match, "dbus_bus_add_match");
    get(a.connection_read_write, "dbus_connection_read_write");
    get(a.connection_pop_message, "dbus_connection_pop_message");
    get(a.message_is_signal, "dbus_message_is_signal");
    get(a.message_iter_init, "dbus_message_iter_init");
    get(a.message_iter_get_arg_type, "dbus_message_iter_get_arg_type");
    get(a.message_iter_recurse, "dbus_message_iter_recurse");
    get(a.message_iter_get_basic, "dbus_message_iter_get_basic");
    get(a.threads_init_default, "dbus_threads_init_default");
    if (! a.complete())
        return base::Result<DBusApi>::failure("libdbus-1 lacks functions the desktop needs", path);
    return a;
}
} // namespace platform::linux_desktop::dbus
