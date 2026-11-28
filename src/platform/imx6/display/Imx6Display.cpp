#include "platform/imx6/display/Imx6Display.h"

#ifndef APP_LINK_X11
#define APP_LINK_X11 1
#endif

#if APP_LINK_X11
#include "platform/common/display/X11Window.h"
#endif
#include "platform/common/display/gldispatch/GlDispatch.h"

#include <fcntl.h>
#include <linux/fb.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

#ifndef FBIO_WAITFORVSYNC
#define FBIO_WAITFORVSYNC _IOW('F', 0x20, __u32)
#endif

// Vivante's fb window-system entry points (libEGL-fb), bound through gldispatch like every EGL/GLES symbol.
extern "C"
{
    void* fbGetDisplayByIndex(int);
    void fbGetDisplayGeometry(void*, int*, int*);
    void* fbCreateWindow(void*, int, int, int, int);
    void fbDestroyWindow(void*);
    void fbDestroyDisplay(void*);
}

namespace platform::imx6
{
#if APP_LINK_X11
using common::makeX11Presenter;
using common::openX11Window;
using common::x11Display;
using common::x11Drawable;
using common::x11ScreenSize;
using common::x11Size;
using common::X11Window;
#endif

namespace
{
// Two framebuffers (vsynced flips) only when video memory already has room.
bool fbHasTwoBuffers(int index, std::string& line)
{
    char path[32];
    std::snprintf(path, sizeof path, "/dev/fb%d", index);
    const int fd = ::open(path, O_RDONLY);
    if (fd < 0)
    {
        line = std::string("cannot open ") + path;
        return false;
    }
    fb_var_screeninfo v{};
    fb_fix_screeninfo f{};
    const bool ok = ioctl(fd, FBIOGET_VSCREENINFO, &v) == 0 && ioctl(fd, FBIOGET_FSCREENINFO, &f) == 0;
    ::close(fd);
    if (! ok)
        return false;
    char buf[160];
    std::snprintf(buf, sizeof buf, "fb%d %ux%u %ubpp virtual %ux%u", index, v.xres, v.yres, v.bits_per_pixel,
                  v.xres_virtual, v.yres_virtual);
    line = buf;
    return v.yres_virtual >= 2 * v.yres && f.smem_len >= 2u * f.line_length * v.yres;
}

int fbIndex()
{
    const char* idx = std::getenv("SP16_GL_FB"); // framebuffer index override (device bring-up)
    return idx != nullptr && *idx != 0 ? std::atoi(idx) : 0;
}

struct FbSurfaceState
{
    std::mutex mutex;
    void* display = nullptr;
    void* window = nullptr;
    int index = 0;

    void destroyHandles() noexcept
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (window != nullptr)
        {
            fbDestroyWindow(window);
            window = nullptr;
        }
        if (display != nullptr)
        {
            fbDestroyDisplay(display);
            display = nullptr;
        }
    }

    ~FbSurfaceState()
    {
        if (window != nullptr || display != nullptr)
        {
            destroyHandles();
            (void)resetHardwareFramebuffer(index);
        }
    }
};

class Imx6Display final : public DisplayDevice
{
public:
    Imx6Display()
    {
#if APP_LINK_X11
        sizeKnown_ = x11ScreenSize(w_, h_);
#endif
        if (! sizeKnown_)
            w_ = 800, h_ = 480;
    }

    int width() const noexcept override { return w_; }
    int height() const noexcept override { return h_; }
    bool sizeKnown() const noexcept override { return sizeKnown_; }
    std::vector<std::string> rendererOrder() const override
    {
#if APP_LINK_X11
        return {"gl-fb", "gl-x11", "juce-gl", "soft"};
#else
        return {"gl-fb"};
#endif
    }

    void setBacklight(float normalized) override { (void)setHardwareBacklight(normalized); }

    bool resetFramebuffer() override
    {
        if (fbState_)
            fbState_->destroyHandles();
        return resetHardwareFramebuffer(fbIndex());
    }

    ui::RendererEnv rendererEnv() override
    {
        ui::RendererEnv env;
        env.width = w_;
        env.height = h_;
        auto fbLine = std::make_shared<std::string>();
        env.loadGl = [fbLine](std::string_view flavour, std::string& error)
        {
            if (flavour == "fb")
                // A user value wins (setenv overwrite = 0).
                setenv("FB_MULTI_BUFFER", fbHasTwoBuffers(fbIndex(), *fbLine) ? "2" : "1", 0);
            return gldispatch::load(std::string(flavour).c_str(), error);
        };
        env.glReport = [] { return gldispatch::report(); };
        // The X window is opened lazily and shared by soft, juce and gl-x11 within one process (a probe child opens
        // its own, the parent never opens X before the GL probes ran).
        auto fbState = fbState_;
#if APP_LINK_X11
        auto window = window_;
        env.nativeWindow = [window, fbState, fbLine](std::string_view kind,
                                                     std::string& error) -> std::optional<ui::NativeWindow>
        {
#else
        env.nativeWindow = [fbState, fbLine](std::string_view kind,
                                             std::string& error) -> std::optional<ui::NativeWindow>
        {
#endif
            ui::NativeWindow nw;
            if (kind == "fb")
            {
                const int idx = fbIndex();
                void* display = fbGetDisplayByIndex(idx);
                if (display == nullptr)
                    return error = "fbGetDisplayByIndex failed", std::nullopt;
                int w = 0, h = 0;
                fbGetDisplayGeometry(display, &w, &h);
                void* win = fbCreateWindow(display, 0, 0, w, h);
                if (win == nullptr)
                {
                    fbDestroyDisplay(display);
                    return error = "fbCreateWindow failed", std::nullopt;
                }
                {
                    std::lock_guard<std::mutex> lock(fbState->mutex);
                    fbState->display = display;
                    fbState->window = win;
                    fbState->index = idx;
                }
                nw.display = display;
                nw.window = reinterpret_cast<std::uintptr_t>(win);
                nw.width = w;
                nw.height = h;
                nw.info = *fbLine;
                nw.owner = fbState;
                return nw;
            }
            if (kind != "x11" && kind != "x11-input")
                return error = "imx6: no native window of kind " + std::string(kind), std::nullopt;
#if APP_LINK_X11
            if (! window->x)
                window->x = openX11Window(kind == "x11-input", error);
            if (! window->x)
                return std::nullopt;
            nw.display = x11Display(*window->x);
            nw.window = x11Drawable(*window->x);
            x11Size(*window->x, nw.width, nw.height);
            nw.owner = window->x;
            return nw;
#else
            return error = "X11 fallback disabled in gl-fb production build", std::nullopt;
#endif
        };
#if APP_LINK_X11
        env.windowPresenter = [window](std::string& error) -> std::unique_ptr<ui::PixelPresenter>
        {
            if (! window->x)
                window->x = openX11Window(false, error);
            if (! window->x)
                return nullptr;
            return makeX11Presenter(window->x, error);
        };
#else
        env.windowPresenter = [](std::string& error) -> std::unique_ptr<ui::PixelPresenter>
        {
            error = "X11 fallback disabled in gl-fb production build";
            return nullptr;
        };
#endif
        return env;
    }

private:
#if APP_LINK_X11
    struct SharedWindow
    {
        std::shared_ptr<X11Window> x;
    };
    std::shared_ptr<SharedWindow> window_ = std::make_shared<SharedWindow>();
#endif
    std::shared_ptr<FbSurfaceState> fbState_ = std::make_shared<FbSurfaceState>();
    int w_ = 800, h_ = 480;
    bool sizeKnown_ = false;
};
} // namespace

bool setHardwareBacklight(float normalized) noexcept
{
    static constexpr const char* kBacklightDevice = "/dev/backlight";
    static constexpr unsigned long kIoctlSetBacklight = 0x40047000UL;
    static constexpr std::uint32_t kLevels[5] = {0x13, 0x2c, 0x5b, 0x9e, 0xf8};
    const float clamped = std::clamp(normalized, 0.0f, 1.0f);
    const int idx = std::clamp(static_cast<int>(std::lround(clamped * 4.0f)), 0, 4);
    std::uint32_t level = kLevels[idx];
    const int fd = ::open(kBacklightDevice, O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return false;
    const bool ok = ::ioctl(fd, kIoctlSetBacklight, &level) == 0;
    ::close(fd);
    return ok;
}

bool resetHardwareFramebuffer(int index) noexcept
{
    const int idx = index >= 0 ? index : fbIndex();
    char path[32];
    std::snprintf(path, sizeof path, "/dev/fb%d", idx);
    const int fd = ::open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return false;
    fb_var_screeninfo v{};
    fb_fix_screeninfo f{};
    bool ok = ::ioctl(fd, FBIOGET_VSCREENINFO, &v) == 0 && ::ioctl(fd, FBIOGET_FSCREENINFO, &f) == 0;
    if (ok && f.smem_len > 0)
    {
        void* map = ::mmap(nullptr, f.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (map != MAP_FAILED)
        {
            std::memset(map, 0, f.smem_len);
            ::munmap(map, f.smem_len);
        }
        v.xoffset = 0;
        v.yoffset = 0;
        ok = ::ioctl(fd, FBIOPAN_DISPLAY, &v) == 0;
        std::uint32_t dummy = 0;
        (void)::ioctl(fd, FBIO_WAITFORVSYNC, &dummy);
    }
    ::close(fd);
    return ok;
}

std::unique_ptr<DisplayDevice> makeDisplay(std::string&)
{
    return std::make_unique<Imx6Display>();
}
} // namespace platform::imx6
