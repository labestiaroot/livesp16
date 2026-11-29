#include "platform/linux/audio/JackApi.h"

namespace platform::linux_desktop::jack
{
namespace
{
void quiet(const char*) {}

template <typename Fn>
void resolve(const base::os::DynLib& lib, Fn& fn, const char* name)
{
    fn = lib.function<Fn>(name);
}
} // namespace

bool JackApi::complete() const noexcept
{
    return client_open && client_close && get_client_name && get_sample_rate && get_buffer_size && port_register &&
           port_get_buffer && port_name && set_process_callback && set_buffer_size_callback &&
           set_sample_rate_callback && set_xrun_callback && on_shutdown && activate && deactivate && get_ports &&
           connect && free;
}

bool JackApi::hasMidi() const noexcept
{
    return midi_get_event_count && midi_event_get && midi_clear_buffer && midi_event_write;
}

void JackApi::silence() const noexcept
{
    if (set_error_function)
        set_error_function(quiet);
    if (set_info_function)
        set_info_function(quiet);
}

base::Result<JackApi> loadJack(base::os::DynLib& library, const std::string& path)
{
    if (! library.loaded())
    {
        auto lib = base::os::DynLib::open(path.empty() ? "libjack.so.0" : path);
        if (! lib)
            return lib.error();
        library = std::move(lib.value());
    }
    JackApi a;
    resolve(library, a.client_open, "jack_client_open");
    resolve(library, a.client_close, "jack_client_close");
    resolve(library, a.get_client_name, "jack_get_client_name");
    resolve(library, a.get_sample_rate, "jack_get_sample_rate");
    resolve(library, a.get_buffer_size, "jack_get_buffer_size");
    resolve(library, a.port_register, "jack_port_register");
    resolve(library, a.port_get_buffer, "jack_port_get_buffer");
    resolve(library, a.port_name, "jack_port_name");
    resolve(library, a.set_process_callback, "jack_set_process_callback");
    resolve(library, a.set_buffer_size_callback, "jack_set_buffer_size_callback");
    resolve(library, a.set_sample_rate_callback, "jack_set_sample_rate_callback");
    resolve(library, a.set_xrun_callback, "jack_set_xrun_callback");
    resolve(library, a.on_shutdown, "jack_on_shutdown");
    resolve(library, a.activate, "jack_activate");
    resolve(library, a.deactivate, "jack_deactivate");
    resolve(library, a.get_ports, "jack_get_ports");
    resolve(library, a.connect, "jack_connect");
    resolve(library, a.free, "jack_free");
    resolve(library, a.port_get_latency_range, "jack_port_get_latency_range");
    resolve(library, a.set_error_function, "jack_set_error_function");
    resolve(library, a.set_info_function, "jack_set_info_function");
    resolve(library, a.midi_get_event_count, "jack_midi_get_event_count");
    resolve(library, a.midi_event_get, "jack_midi_event_get");
    resolve(library, a.midi_clear_buffer, "jack_midi_clear_buffer");
    resolve(library, a.midi_event_write, "jack_midi_event_write");
    if (! a.complete())
        return base::Result<JackApi>::failure("libjack lacks functions the JACK backend needs", path);
    return a;
}
} // namespace platform::linux_desktop::jack
