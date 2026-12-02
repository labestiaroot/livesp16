// The unit's screen (see Imx6Display.h).
#include "platform/imx6/display/Imx6Display.h"

#include "base/Log.h"
#include "base/os/DynLib.h"
#include "platform/imx6/io/ScreenMath.h"
#include "platform/shared/Settings.h"
#include "platform/shared/linux/display/EglSurface.h"

#include <fcntl.h>
#include <linux/fb.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string_view>
#include <vector>

namespace platform::imx6
{
namespace gl = shared::linux_gl;

namespace
{
constexpr gl::GlDriver kVivanteFb {"vivante-fb", "libGAL-fb.so", "libEGL-fb.so", "libGLESv2-fb.so.2.0.0"};

int readInt(const std::string& path, int fallback)
{
    std::ifstream in(path);
    int v = fallback;
    if (in >> v)
        return v;
    return fallback;
}

bool isUnsafeBacklightPath(std::string_view dir) noexcept
{
    while (! dir.empty() && dir.back() == '/')
        dir.remove_suffix(1);
    if (dir == "/dev/backlight")
        return false;
    const auto slash = dir.rfind('/');
    const auto base = slash == std::string_view::npos ? dir : dir.substr(slash + 1);
    return base.starts_with("backlight");
}

void writeBacklightLevel(const std::string& backlightDir, int backlightMax, float effectiveLevel)
{
    if (backlightDir == "/dev/backlight")
    {
        constexpr int kSteps[5] = {0x13, 0x2c, 0x5b, 0x9e, 0xf8};
        int val = 0;
        if (effectiveLevel > 0.0f)
        {
            const float clamped = std::clamp(effectiveLevel, 0.0f, 1.0f);
            const int idx = std::clamp(static_cast<int>(std::lround(clamped * 5.0f)) - 1, 0, 4);
            val = kSteps[idx];
        }
        const int fd = ::open("/dev/backlight", O_RDWR | O_CLOEXEC);
        if (fd < 0)
        {
            APP_LOG_WARN("display", "backlight: cannot open /dev/backlight: %s", std::strerror(errno));
            return;
        }
        struct stat st {};
        if (::fstat(fd, &st) == 0 && S_ISCHR(st.st_mode) && major(st.st_rdev) == 156 && minor(st.st_rdev) == 0)
        {
            if (::ioctl(fd, 0x40047000UL, &val) != 0)
                APP_LOG_WARN("display", "backlight: ioctl /dev/backlight failed: %s", std::strerror(errno));
        }
        else
            APP_LOG_WARN("display", "backlight: /dev/backlight major:minor mismatch, refusing ioctl");
        ::close(fd);
        return;
    }
    std::ofstream out(backlightDir + "/brightness");
    out << io::backlightValue(effectiveLevel, backlightMax) << '\n';
    if (! out)
        APP_LOG_WARN("display", "backlight: cannot write %s/brightness", backlightDir.c_str());
}

// The -fb flavour's window system: a display per frame buffer, a window on it.
struct FbApi
{
    base::os::DynLib gal, egl; // the -fb flavour, kept loaded (makeEglSurface opens the same libraries again)
    void* (*getDisplayByIndex)(int) = nullptr;
    void (*getDisplayGeometry)(void*, int*, int*) = nullptr;
    void* (*createWindow)(void*, int, int, int, int) = nullptr;
};

FbApi& fbApi()
{
    static FbApi api;
    return api;
}

// The soft surface: the GUI's XRGB8888 back buffer, converted into the mapped RGB565 frame buffer on present().
class FbSoftSurface final : public hal::RenderSurface
{
public:
    FbSoftSurface(int fd, void* map, std::size_t mapBytes, int strideBytes, hal::Size size)
        : fd_(fd), map_(static_cast<std::uint16_t*>(map)), mapBytes_(mapBytes), stridePixels_(strideBytes / 2), size_(size),
          pixels_(static_cast<std::size_t>(size.width) * static_cast<std::size_t>(size.height))
    {
        back_.pixels = pixels_.data();
        back_.strideBytes = size.width * 4;
        back_.size = size;
        back_.format = hal::PixelFormat::Xrgb8888;
    }
    ~FbSoftSurface() override { ::munmap(map_, mapBytes_); }

    hal::RenderBackend backend() const noexcept override { return hal::RenderBackend::Soft; }
    hal::Size size() const noexcept override { return size_; }
    hal::FrameBuffer* backBuffer() noexcept override { return &back_; }
    void present(std::span<const hal::Rect> damage) override
    {
        const hal::Rect whole {0, 0, size_.width, size_.height};
        const std::span<const hal::Rect> rects = damage.empty() ? std::span<const hal::Rect>(&whole, 1) : damage;
        int arg = 0;
        (void) ::ioctl(fd_, FBIO_WAITFORVSYNC, &arg); // best effort: copy right after the vertical blank
        for (const auto& r : rects)
        {
            const int x0 = std::clamp(r.x, 0, size_.width), x1 = std::clamp(r.x + r.width, 0, size_.width);
            const int y0 = std::clamp(r.y, 0, size_.height), y1 = std::clamp(r.y + r.height, 0, size_.height);
            for (int y = y0; y < y1; ++y)
                io::toRgb565(pixels_.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(size_.width) +
                             static_cast<std::size_t>(x0),
                         map_ + static_cast<std::size_t>(y) * static_cast<std::size_t>(stridePixels_) + x0,
                         x1 - x0);
        }
    }

private:
    int fd_;
    std::uint16_t* map_; // the frame buffer: RGB565, line_length / 2 pixels per row
    std::size_t mapBytes_;
    int stridePixels_;
    hal::Size size_;
    std::vector<std::uint32_t> pixels_;
    hal::FrameBuffer back_;
};
} // namespace

Imx6Display::Imx6Display(const hal::PlatformSettings& settings)
    : fbDevice_(shared::setting(settings, "fb_device", "/dev/fb0")),
      backlightDir_(shared::setting(settings, "backlight", "/sys/class/backlight/pwm-backlight.1"))
{
    fb_ = ::open(fbDevice_.c_str(), O_RDWR | O_CLOEXEC);
    const auto which = shared::setting(settings, "display");
    if (which == "x11" || (which.empty() && fb_ < 0 && std::getenv("DISPLAY") != nullptr))
    {
        shared::linux_x11::X11WindowOptions o; // unmanaged: borderless, covering the screen, no cursor
        o.threads = true; // the emulator's shim sends the touches from a thread of its own
        auto w = shared::linux_x11::X11Window::open(o);
        if (w)
        {
            window_ = std::move(w.value());
            size_ = window_->size();
            note_ = "X11 window";
        }
        else
            note_ = "no X11 window: " + w.error().message;
    }
    fb_var_screeninfo var {};
    if (fb_ >= 0 && ::ioctl(fb_, FBIOGET_VSCREENINFO, &var) == 0 && var.xres > 0 && var.yres > 0)
        size_ = {static_cast<int>(var.xres), static_cast<int>(var.yres)};
    if (backlightDir_ != "none")
    {
        const int blFd = ::open("/dev/backlight", O_RDWR | O_CLOEXEC);
        if (blFd >= 0)
        {
            struct stat st {};
            if (::fstat(blFd, &st) == 0 && S_ISCHR(st.st_mode) && major(st.st_rdev) == 156 && minor(st.st_rdev) == 0)
            {
                backlightDir_ = "/dev/backlight";
                backlightMax_ = 0xf8;
            }
            else
                APP_LOG_WARN("display", "backlight: /dev/backlight unexpected device (expected 156:0)");
            ::close(blFd);
        }
        else if (errno == ENOENT)
        {
            if (isUnsafeBacklightPath(backlightDir_))
                APP_LOG_WARN("display", "backlight: refusing unsafe sysfs node %s (INV-MS-BL)", backlightDir_.c_str());
            else
                backlightMax_ = readInt(backlightDir_ + "/max_brightness", 0);
        }
        else
            APP_LOG_WARN("display", "backlight: cannot open /dev/backlight: %s", std::strerror(errno));
    }
}

Imx6Display::~Imx6Display()
{
    window_.reset();
    if (fb_ >= 0)
        ::close(fb_);
}

std::string Imx6Display::describe() const
{
    return (window_ ? std::string("X11") : fbDevice_) + " " + std::to_string(size_.width) + "x" + std::to_string(size_.height) +
           (note_.empty() ? "" : " (" + note_ + ")") + (backlightMax_ > 0 ? ", backlight" : ", no backlight");
}

base::Result<std::unique_ptr<hal::RenderSurface>> Imx6Display::createSurface(hal::RenderBackend backend)
{
    if (window_)
    {
        if (backend == hal::RenderBackend::Gles2)
            return gl::makeEglSurface(*window_, gl::kVivanteX11);
        return shared::linux_x11::makeX11SoftSurface(*window_);
    }
    if (backend == hal::RenderBackend::Gles2)
        return createGles2();
    return createSoft();
}

base::Result<std::unique_ptr<hal::RenderSurface>> Imx6Display::createGles2()
{
    using R = base::Result<std::unique_ptr<hal::RenderSurface>>;
    // Two pages when the frame buffer has room: eglSwapBuffers pans between them instead of copying.
    fb_var_screeninfo var {};
    fb_fix_screeninfo fix {};
    if (fb_ >= 0 && ::ioctl(fb_, FBIOGET_VSCREENINFO, &var) == 0 && ::ioctl(fb_, FBIOGET_FSCREENINFO, &fix) == 0 &&
        var.yres > 0 && var.yres_virtual >= 2 * var.yres && fix.line_length > 0 &&
        static_cast<std::uint64_t>(fix.smem_len) >= static_cast<std::uint64_t>(fix.line_length) * var.yres * 2u)
        ::setenv("FB_MULTI_BUFFER", "2", 0);
    auto& api = fbApi();
    if (! api.egl.loaded())
    {
        auto gal = base::os::DynLib::open(kVivanteFb.gal);
        if (! gal)
            return R::failure("The graphics driver is missing", gal.error().detail);
        api.gal = std::move(gal.value());
        auto egl = base::os::DynLib::open(kVivanteFb.egl);
        if (! egl)
            return R::failure("The graphics driver is missing", egl.error().detail);
        api.egl = std::move(egl.value());
        api.getDisplayByIndex = api.egl.function<void* (*)(int)>("fbGetDisplayByIndex");
        api.getDisplayGeometry = api.egl.function<void (*)(void*, int*, int*)>("fbGetDisplayGeometry");
        api.createWindow = api.egl.function<void* (*)(void*, int, int, int, int)>("fbCreateWindow");
    }
    if (api.getDisplayByIndex == nullptr || api.createWindow == nullptr)
        return R::failure("The graphics driver has no frame buffer windows", kVivanteFb.egl);
    void* display = api.getDisplayByIndex(0);
    int w = size_.width, h = size_.height;
    if (display != nullptr && api.getDisplayGeometry != nullptr)
        api.getDisplayGeometry(display, &w, &h);
    void* window = display != nullptr ? api.createWindow(display, 0, 0, w, h) : nullptr;
    if (window == nullptr)
        return R::failure("Cannot open the frame buffer for GLES2", fbDevice_);
    gl::EglTarget target;
    target.nativeDisplay = display;
    target.nativeWindow = reinterpret_cast<std::uintptr_t>(window);
    const hal::Size size {w, h};
    target.size = [size] { return size; };
    target.rgb565 = true;
    auto s = gl::makeEglSurface(target, kVivanteFb);
    if (s)
        note_ = std::string("GLES2 ") + kVivanteFb.flavour + (std::getenv("FB_MULTI_BUFFER") ? ", 2 pages" : "");
    return s;
}

base::Result<std::unique_ptr<hal::RenderSurface>> Imx6Display::createSoft()
{
    using R = base::Result<std::unique_ptr<hal::RenderSurface>>;
    if (fb_ < 0)
        return R::failure("No frame buffer", fbDevice_);
    fb_var_screeninfo var {};
    fb_fix_screeninfo fix {};
    if (::ioctl(fb_, FBIOGET_VSCREENINFO, &var) != 0 || ::ioctl(fb_, FBIOGET_FSCREENINFO, &fix) != 0)
        return R::failure("Cannot read the frame buffer's mode", fbDevice_);
    if (var.bits_per_pixel != 16)
        return R::failure("The frame buffer is not RGB565", std::to_string(var.bits_per_pixel) + " bits per pixel");
    restore(); // draw on page 0
    void* map = ::mmap(nullptr, fix.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fb_, 0);
    if (map == MAP_FAILED)
        return R::failure("Cannot map the frame buffer", fbDevice_);
    note_ = "soft RGB565";
    return std::unique_ptr<hal::RenderSurface>(std::make_unique<FbSoftSurface>(
        fb_, map, fix.smem_len, static_cast<int>(fix.line_length), size_));
}

void Imx6Display::setBacklight(float level01)
{
    level_ = std::clamp(level01, 0.0f, 1.0f);
    if (backlightMax_ <= 0 || dimmed_)
        return;
    writeBacklightLevel(backlightDir_, backlightMax_, level_);
}

void Imx6Display::setDimmed(bool on)
{
    constexpr float kDimLevel = 0.1f;
    if (backlightMax_ <= 0)
        return;
    dimmed_ = on;
    writeBacklightLevel(backlightDir_, backlightMax_, on ? kDimLevel * level_ : level_);
}

void Imx6Display::restore() noexcept
{
    if (fb_ < 0)
        return;
    fb_fix_screeninfo fix {};
    if (::ioctl(fb_, FBIOGET_FSCREENINFO, &fix) == 0 && fix.smem_len > 0)
    {
        void* map = ::mmap(nullptr, fix.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fb_, 0);
        if (map != MAP_FAILED)
        {
            std::memset(map, 0, fix.smem_len);
            ::munmap(map, fix.smem_len);
        }
    }
    fb_var_screeninfo var {};
    if (::ioctl(fb_, FBIOGET_VSCREENINFO, &var) == 0)
    {
        var.xoffset = 0;
        var.yoffset = 0;
        (void) ::ioctl(fb_, FBIOPAN_DISPLAY, &var);
    }
    int vsyncArg = 0;
    (void) ::ioctl(fb_, FBIO_WAITFORVSYNC, &vsyncArg);
}
} // namespace platform::imx6
