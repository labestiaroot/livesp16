// Dynamic libraries: CLAP plugins, and optional system libraries loaded at run time so one binary runs without them
// (libjack, libdbus, libwayland-*, libEGL/libGLES through gldispatch).
#pragma once

#include "base/Result.h"

#include <string>

namespace base::os
{
class DynLib
{
public:
    DynLib() noexcept = default;
    ~DynLib();
    DynLib(const DynLib&) = delete;
    DynLib& operator= (const DynLib&) = delete;
    DynLib(DynLib&& o) noexcept;
    DynLib& operator= (DynLib&& o) noexcept;

    // `path` may be a file name searched the system's way ("libjack.so.0") or a path. `stayLoaded`: close() and the
    // destructor drop the handle but never unmap the library (for libraries whose global state must outlive us).
    static Result<DynLib> open(const std::string& path, bool stayLoaded = false);

    bool loaded() const noexcept { return handle_ != nullptr; }
    void* symbol(const char* name) const noexcept;
    template <typename Fn>
    Fn function(const char* name) const noexcept
    {
        return reinterpret_cast<Fn>(symbol(name));
    }
    // Unloads now (normally only at exit: CLAP binaries stay loaded for the whole run, plan §10.2).
    void close() noexcept;

private:
    void* handle_ = nullptr;
};
} // namespace base::os
