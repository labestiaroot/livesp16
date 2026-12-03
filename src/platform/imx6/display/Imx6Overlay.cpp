// Freescale/NXP i.MX6 IPUv3 /dev/fb1 (DISP3 FG) hardware overlay driver wrapper (see Imx6Overlay.h).
#include "platform/imx6/display/Imx6Overlay.h"

#include <fcntl.h>
#include <linux/fb.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cstring>
#include <utility>

namespace platform::imx6
{
Imx6Overlay::Imx6Overlay(std::string device) noexcept : device_(std::move(device)) {}

Imx6Overlay::~Imx6Overlay() { close(); }

bool Imx6Overlay::open() noexcept
{
    if (available())
        return true;
    if (device_.empty())
        return false;

    const int fd = ::open(device_.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return false;

    fb_var_screeninfo var {};
    fb_fix_screeninfo fix {};
    if (::ioctl(fd, FBIOGET_VSCREENINFO, &var) != 0 || ::ioctl(fd, FBIOGET_FSCREENINFO, &fix) != 0 ||
        var.bits_per_pixel != 16 || var.xres == 0 || var.yres == 0 || fix.line_length == 0 || fix.smem_len == 0)
    {
        ::close(fd);
        return false;
    }

    const std::size_t onePageBytes = static_cast<std::size_t>(fix.line_length) * static_cast<std::size_t>(var.yres);
    if (fix.smem_len < onePageBytes)
    {
        ::close(fd);
        return false;
    }

    void* map = ::mmap(nullptr, fix.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED)
    {
        ::close(fd);
        return false;
    }

    fd_ = fd;
    map_ = static_cast<std::uint16_t*>(map);
    mapBytes_ = fix.smem_len;
    std::memset(map_, 0, mapBytes_);

    static_assert(sizeof(fb_var_screeninfo) <= sizeof(varStorage_));
    std::memcpy(varStorage_, &var, sizeof(var));

    io::OverlayGeometry geom;
    geom.width = static_cast<int>(var.xres);
    geom.height = static_cast<int>(var.yres);
    geom.virtualHeight = var.yres_virtual;
    geom.stridePixels = static_cast<int>(fix.line_length / 2u);
    geom.smemLen = fix.smem_len;
    geom.pageCount = io::computeOverlayPages(var.yres, var.yres_virtual, fix.line_length, fix.smem_len);

    io::OverlayOps ops;
    ops.setPosition = &Imx6Overlay::opSetPosition;
    ops.setColorKey = &Imx6Overlay::opSetColorKey;
    ops.setGlobalAlpha = &Imx6Overlay::opSetGlobalAlpha;
    ops.blank = &Imx6Overlay::opBlank;
    ops.panDisplay = &Imx6Overlay::opPanDisplay;
    ops.waitVsync = &Imx6Overlay::opWaitVsync;
    ops.ctx = this;

    controller_.configure(geom, ops);
    if (! available())
    {
        close();
        return false;
    }
    (void) controller_.hide(); // power down overlay channel until first frame is presented
    return true;
}

void Imx6Overlay::close() noexcept
{
    if (fd_ < 0 && map_ == nullptr)
    {
        controller_.reset();
        return;
    }
    if (map_ != nullptr && mapBytes_ > 0)
        std::memset(map_, 0, mapBytes_);
    controller_.restoreRed02();
    if (map_ != nullptr)
    {
        ::munmap(map_, mapBytes_);
        map_ = nullptr;
        mapBytes_ = 0;
    }
    if (fd_ >= 0)
    {
        ::close(fd_);
        fd_ = -1;
    }
    std::memset(varStorage_, 0, sizeof(varStorage_));
    controller_.reset();
}

bool Imx6Overlay::setPosition(int x, int y) noexcept
{
    if (! available())
        return false;
    return controller_.setPosition(x, y);
}

bool Imx6Overlay::setGlobalAlpha(int alpha, bool enable) noexcept
{
    if (! available())
        return false;
    return controller_.setGlobalAlpha(alpha, enable);
}

bool Imx6Overlay::setColorKey(std::uint32_t rgb888, bool enable) noexcept
{
    if (! available())
        return false;
    return controller_.setColorKey(rgb888, enable);
}

bool Imx6Overlay::show() noexcept
{
    if (! available())
        return false;
    return controller_.show();
}

bool Imx6Overlay::hide() noexcept
{
    if (! available())
        return false;
    return controller_.hide();
}

bool Imx6Overlay::presentXrgb(const std::uint32_t* xrgb, int w, int h, int stridePixels) noexcept
{
    if (! available())
        return false;
    return controller_.presentXrgb(map_, mapBytes_, xrgb, w, h, stridePixels);
}

bool Imx6Overlay::opSetPosition(void* ctx, io::MxcFbPos pos) noexcept
{
    auto* self = static_cast<Imx6Overlay*>(ctx);
    return self->fd_ >= 0 && ::ioctl(self->fd_, io::kMxcFbSetOverlayPos, &pos) == 0;
}

bool Imx6Overlay::opSetColorKey(void* ctx, io::MxcFbColorKey key) noexcept
{
    auto* self = static_cast<Imx6Overlay*>(ctx);
    return self->fd_ >= 0 && ::ioctl(self->fd_, io::kMxcFbSetClrKey, &key) == 0;
}

bool Imx6Overlay::opSetGlobalAlpha(void* ctx, io::MxcFbGblAlpha alpha) noexcept
{
    auto* self = static_cast<Imx6Overlay*>(ctx);
    return self->fd_ >= 0 && ::ioctl(self->fd_, io::kMxcFbSetGblAlpha, &alpha) == 0;
}

bool Imx6Overlay::opBlank(void* ctx, int blankMode) noexcept
{
    auto* self = static_cast<Imx6Overlay*>(ctx);
    return self->fd_ >= 0 && ::ioctl(self->fd_, io::kFbIoBlank, blankMode) == 0;
}

bool Imx6Overlay::opPanDisplay(void* ctx, std::uint32_t xoffset, std::uint32_t yoffset) noexcept
{
    auto* self = static_cast<Imx6Overlay*>(ctx);
    if (self->fd_ < 0)
        return false;
    fb_var_screeninfo var {};
    std::memcpy(&var, self->varStorage_, sizeof(var));
    var.xoffset = xoffset;
    var.yoffset = yoffset;
    return ::ioctl(self->fd_, FBIOPAN_DISPLAY, &var) == 0;
}

bool Imx6Overlay::opWaitVsync(void* ctx) noexcept
{
    auto* self = static_cast<Imx6Overlay*>(ctx);
    int arg = 0;
    return self->fd_ >= 0 && ::ioctl(self->fd_, FBIO_WAITFORVSYNC, &arg) == 0;
}
} // namespace platform::imx6
