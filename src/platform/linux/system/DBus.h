// The part of libdbus-1 the desktop uses (plan §15: optional system libraries are loaded with dlopen): blocking method
// calls on the session or system bus. Own declarations of libdbus's stable C ABI, no headers or link dependency.
// Tests fill a DBusApi with fakes.
#pragma once

#include "base/Result.h"
#include "base/os/DynLib.h"

#include <cstdint>
#include <string>

namespace platform::linux_desktop::dbus
{
struct Connection;
struct Message;
using Bool = std::uint32_t;

// DBusError's layout: two strings, five one-bit flags in an unsigned int, one pointer.
struct Error
{
    const char* name = nullptr;
    const char* message = nullptr;
    unsigned int bits = 0;
    void* padding = nullptr;
};

inline constexpr int kSessionBus = 0;
inline constexpr int kSystemBus = 1;
inline constexpr int kTypeInvalid = 0;
inline constexpr int kTypeString = 's';
inline constexpr int kTypeUint32 = 'u';
inline constexpr int kTypeBoolean = 'b';
inline constexpr int kTypeInt32 = 'i';
inline constexpr int kTypeInt64 = 'x';
inline constexpr int kTypeVariant = 'v';

// DBusMessageIter: opaque, about 72 bytes on 64-bit; generous storage.
struct Iter
{
    alignas(8) unsigned char storage[128];
};
inline constexpr int kTypeUnixFd = 'h';

struct DBusApi
{
    void (*error_init)(Error*) = nullptr;
    void (*error_free)(Error*) = nullptr;
    Bool (*error_is_set)(const Error*) = nullptr;
    Connection* (*bus_get_private)(int type, Error*) = nullptr;
    void (*connection_set_exit_on_disconnect)(Connection*, Bool) = nullptr;
    void (*connection_close)(Connection*) = nullptr;
    void (*connection_unref)(Connection*) = nullptr;
    Message* (*message_new_method_call)(const char* destination, const char* path, const char* interface,
                                        const char* method) = nullptr;
    Bool (*message_append_args)(Message*, int firstType, ...) = nullptr;
    Message* (*connection_send_with_reply_and_block)(Connection*, Message*, int timeoutMs, Error*) = nullptr;
    Bool (*message_get_args)(Message*, Error*, int firstType, ...) = nullptr;
    void (*message_unref)(Message*) = nullptr;
    // Signals (the logind inhibitor); optional: without them only method calls are possible.
    void (*bus_add_match)(Connection*, const char* rule, Error*) = nullptr;
    Bool (*connection_read_write)(Connection*, int timeoutMs) = nullptr;
    Message* (*connection_pop_message)(Connection*) = nullptr;
    Bool (*message_is_signal)(Message*, const char* interface, const char* name) = nullptr;
    // Reading a variant reply (properties); optional.
    Bool (*message_iter_init)(Message*, Iter*) = nullptr;
    int (*message_iter_get_arg_type)(Iter*) = nullptr;
    void (*message_iter_recurse)(Iter*, Iter*) = nullptr;
    void (*message_iter_get_basic)(Iter*, void* value) = nullptr;
    Bool (*threads_init_default)() = nullptr; // libdbus's own locking, for calls from several threads

    bool complete() const noexcept;
    bool hasIterators() const noexcept
    {
        return message_iter_init && message_iter_get_arg_type && message_iter_recurse && message_iter_get_basic;
    }
    bool hasSignals() const noexcept { return bus_add_match && connection_read_write && connection_pop_message && message_is_signal; }
};

base::Result<DBusApi> loadDBus(base::os::DynLib& library, const std::string& path = {});
} // namespace platform::linux_desktop::dbus
