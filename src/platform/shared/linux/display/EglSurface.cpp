#include "platform/shared/linux/display/EglSurface.h"

#include "base/os/DynLib.h"

#include <EGL/egl.h>

#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <type_traits>
#include <utility>

namespace platform::shared::linux_gl
{
namespace
{
// The process's one driver: loaded once, never unloaded (drivers do not survive dlclose reliably).
struct Driver
{
    std::mutex lock;
    std::string flavour;
    base::os::DynLib gal;
    base::os::DynLib egl;
    base::os::DynLib gles;
};
Driver& driver()
{
    static Driver d;
    return d;
}

base::Result<void> loadDriver(const GlDriver& want)
{
    auto& d = driver();
    std::lock_guard g(d.lock);
    if (! d.flavour.empty())
    {
        if (d.flavour == want.flavour)
            return {};
        return base::Result<void>::failure("Another graphics driver is already loaded",
                                           d.flavour + " is loaded, " + want.flavour + " was asked for");
    }
    if (want.egl == nullptr || want.gles == nullptr)
        return base::Result<void>::failure("The graphics driver is missing", "missing EGL or GLES library name");
    base::os::DynLib gal;
    if (want.gal != nullptr)
    {
        auto lib = base::os::DynLib::open(want.gal);
        if (! lib)
            return base::Result<void>::failure("The graphics driver is missing", lib.error().detail);
        gal = std::move(lib.value());
    }
    auto egl = base::os::DynLib::open(want.egl);
    if (! egl)
        return base::Result<void>::failure("The graphics driver is missing", egl.error().detail);
    auto gles = base::os::DynLib::open(want.gles);
    if (! gles)
        return base::Result<void>::failure("The graphics driver is missing", gles.error().detail);
    d.gal = std::move(gal);
    d.egl = std::move(egl.value());
    d.gles = std::move(gles.value());
    d.flavour = want.flavour;
    return {};
}

const base::os::DynLib& eglLib() { return driver().egl; }
const base::os::DynLib& glesLib() { return driver().gles; }

template <typename T, typename V>
T nativeCast(V v) noexcept
{
    if constexpr (std::is_pointer_v<T>)
        return reinterpret_cast<T>(v);
    else
        return static_cast<T>(v);
}

struct Egl
{
#define APP_EGL(X)                                                                                                     \
    X(getDisplay, eglGetDisplay, EGLDisplay(EGLNativeDisplayType))                                                     \
    X(initialize, eglInitialize, EGLBoolean(EGLDisplay, EGLint*, EGLint*))                                             \
    X(terminate, eglTerminate, EGLBoolean(EGLDisplay))                                                                 \
    X(bindApi, eglBindAPI, EGLBoolean(EGLenum))                                                                        \
    X(chooseConfig, eglChooseConfig, EGLBoolean(EGLDisplay, const EGLint*, EGLConfig*, EGLint, EGLint*))               \
    X(createWindowSurface, eglCreateWindowSurface, EGLSurface(EGLDisplay, EGLConfig, EGLNativeWindowType,              \
                                                              const EGLint*))                                          \
    X(createContext, eglCreateContext, EGLContext(EGLDisplay, EGLConfig, EGLContext, const EGLint*))                   \
    X(destroySurface, eglDestroySurface, EGLBoolean(EGLDisplay, EGLSurface))                                           \
    X(destroyContext, eglDestroyContext, EGLBoolean(EGLDisplay, EGLContext))                                           \
    X(makeCurrent, eglMakeCurrent, EGLBoolean(EGLDisplay, EGLSurface, EGLSurface, EGLContext))                         \
    X(swapBuffers, eglSwapBuffers, EGLBoolean(EGLDisplay, EGLSurface))                                                 \
    X(swapInterval, eglSwapInterval, EGLBoolean(EGLDisplay, EGLint))                                                   \
    X(getError, eglGetError, EGLint())                                                                                 \
    X(queryString, eglQueryString, const char*(EGLDisplay, EGLint))                                                    \
    X(getProcAddress, eglGetProcAddress, void*(const char*))
#define APP_EGL_MEMBER(member, name, sig) std::add_pointer_t<sig> member = nullptr;
    APP_EGL(APP_EGL_MEMBER)
#undef APP_EGL_MEMBER

    bool load(const base::os::DynLib& lib)
    {
        bool ok = true;
#define APP_EGL_LOAD(member, name, sig)                                                                                \
    {                                                                                                                  \
        using Fn = std::add_pointer_t<sig>;                                                                            \
        (member) = lib.function<Fn>(#name);                                                                            \
        ok = ok && ((member) != nullptr);                                                                              \
    }
        APP_EGL(APP_EGL_LOAD)
#undef APP_EGL_LOAD
        return ok;
    }
};

std::string eglError(const Egl& egl, const char* what)
{
    char text[64];
    std::snprintf(text, sizeof text, "%s failed (EGL error 0x%04X)", what, static_cast<unsigned>(egl.getError()));
    return text;
}

class EglSurface final : public hal::RenderSurface
{
public:
    explicit EglSurface(EglTarget target) : target_(std::move(target)) {}
    ~EglSurface() override
    {
        if (display_ != EGL_NO_DISPLAY)
        {
            egl_.makeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            if (surface_ != EGL_NO_SURFACE)
                egl_.destroySurface(display_, surface_);
            if (context_ != EGL_NO_CONTEXT)
                egl_.destroyContext(display_, context_);
            egl_.terminate(display_);
        }
    }

    base::Result<void> init()
    {
        using R = base::Result<void>;
        if (! egl_.load(eglLib()))
            return R::failure("The graphics driver lacks EGL entry points", driver().flavour);
        using GetPlatformDisplay = EGLDisplay (*)(EGLenum, void*, const EGLint*);
        constexpr EGLenum kPlatformWayland = 0x31D8; // EGL_PLATFORM_WAYLAND_KHR
        if (target_.wayland)
        {
            if (auto* get = reinterpret_cast<GetPlatformDisplay>(egl_.getProcAddress("eglGetPlatformDisplayEXT")))
                display_ = get(kPlatformWayland, target_.nativeDisplay, nullptr);
        }
        if (display_ == EGL_NO_DISPLAY) // X11, or an EGL without the platform extension (it guesses the platform)
            display_ = egl_.getDisplay(nativeCast<EGLNativeDisplayType>(target_.nativeDisplay));
        EGLint major = 0, minor = 0;
        if (display_ == EGL_NO_DISPLAY || ! egl_.initialize(display_, &major, &minor))
            return R::failure("Cannot start EGL", eglError(egl_, "eglInitialize"));
        egl_.bindApi(EGL_OPENGL_ES_API);
        const EGLint rb = target_.rgb565 ? 5 : 8, g = target_.rgb565 ? 6 : 8;
        const EGLint attribs[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                                  EGL_RED_SIZE,     rb,             EGL_GREEN_SIZE,      g,
                                  EGL_BLUE_SIZE,    rb,             EGL_NONE};
        EGLConfig config = nullptr;
        EGLint count = 0;
        if (! egl_.chooseConfig(display_, attribs, &config, 1, &count) || count < 1)
            return R::failure("No GLES2 configuration on this display", eglError(egl_, "eglChooseConfig"));
        surface_ = egl_.createWindowSurface(display_, config, nativeCast<EGLNativeWindowType>(target_.nativeWindow),
                                            nullptr);
        if (surface_ == EGL_NO_SURFACE)
            return R::failure("Cannot draw on the window with GLES2", eglError(egl_, "eglCreateWindowSurface"));
        const EGLint contextAttribs[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
        context_ = egl_.createContext(display_, config, EGL_NO_CONTEXT, contextAttribs);
        if (context_ == EGL_NO_CONTEXT)
            return R::failure("Cannot create the GLES2 context", eglError(egl_, "eglCreateContext"));
        if (! makeCurrent())
            return R::failure("Cannot use the GLES2 context", eglError(egl_, "eglMakeCurrent"));
        egl_.swapInterval(display_, target_.wayland ? 0 : 1);

        const auto& gles = glesLib();
#define APP_GLES_LOAD(member, name, sig)                                                                               \
    {                                                                                                                  \
        using Fn = std::add_pointer_t<sig>;                                                                            \
        api_.member = gles.function<Fn>(name);                                                                         \
        if (api_.member == nullptr)                                                                                    \
            api_.member = reinterpret_cast<Fn>(egl_.getProcAddress(name));                                             \
    }
        APP_HAL_GLES2(APP_GLES_LOAD)
#undef APP_GLES_LOAD
        if (! api_.complete())
            return R::failure("The graphics driver lacks GLES2 entry points", driver().flavour);
        return {};
    }

    hal::RenderBackend backend() const noexcept override { return hal::RenderBackend::Gles2; }
    hal::Size size() const noexcept override { return target_.size ? target_.size() : hal::Size {}; }
    bool makeCurrent() noexcept override { return egl_.makeCurrent(display_, surface_, surface_, context_) != 0; }
    const hal::Gles2Api* gles() const noexcept override { return &api_; }
    void present(std::span<const hal::Rect>) override { egl_.swapBuffers(display_, surface_); }

private:
    EglTarget target_;
    Egl egl_;
    hal::Gles2Api api_;
    EGLDisplay display_ = EGL_NO_DISPLAY;
    EGLSurface surface_ = EGL_NO_SURFACE;
    EGLContext context_ = EGL_NO_CONTEXT;
};
} // namespace

const char* loadedFlavour() noexcept
{
    auto& d = driver();
    std::lock_guard g(d.lock);
    return d.flavour.empty() ? nullptr : d.flavour.c_str();
}

base::Result<std::unique_ptr<hal::RenderSurface>> makeEglSurface(linux_x11::X11Window& window, const GlDriver& want)
{
    EglTarget t;
    t.nativeDisplay = window.nativeDisplay();
    t.nativeWindow = static_cast<std::uintptr_t>(window.nativeWindow());
    t.size = [&window] { return window.size(); };
    return makeEglSurface(t, want);
}

base::Result<std::unique_ptr<hal::RenderSurface>> makeEglSurface(const EglTarget& target, const GlDriver& want)
{
    if (auto r = loadDriver(want); ! r)
        return r.error();
    auto s = std::make_unique<EglSurface>(target);
    if (auto r = s->init(); ! r)
        return r.error();
    return std::unique_ptr<hal::RenderSurface>(std::move(s));
}
} // namespace platform::shared::linux_gl
