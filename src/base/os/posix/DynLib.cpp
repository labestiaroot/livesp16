#include "base/os/DynLib.h"

#include <dlfcn.h>

namespace base::os
{
Result<DynLib> DynLib::open(const std::string& path, bool stayLoaded)
{
    void* h = ::dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL | (stayLoaded ? RTLD_NODELETE : 0));
    if (h == nullptr)
    {
        const char* e = ::dlerror();
        return Result<DynLib>::failure("Could not load a library", e != nullptr ? e : path);
    }
    DynLib lib;
    lib.handle_ = h;
    return lib;
}

DynLib::~DynLib() { close(); }

DynLib::DynLib(DynLib&& o) noexcept : handle_(o.handle_) { o.handle_ = nullptr; }

DynLib& DynLib::operator= (DynLib&& o) noexcept
{
    if (this != &o)
    {
        close();
        handle_ = o.handle_;
        o.handle_ = nullptr;
    }
    return *this;
}

void* DynLib::symbol(const char* name) const noexcept { return handle_ != nullptr ? ::dlsym(handle_, name) : nullptr; }

void DynLib::close() noexcept
{
    if (handle_ != nullptr)
    {
        ::dlclose(handle_);
        handle_ = nullptr;
    }
}
} // namespace base::os
