#include "platform/linux/display/WaylandWindow.h"

#include "base/os/Time.h"
#include "platform/shared/linux/display/EglSurface.h"

#if APP_WAYLAND_CURSOR_SHAPE
#include "cursor-shape-v1-client-protocol.h"
#endif
#include "viewporter-client-protocol.h"
#include "xdg-decoration-unstable-v1-client-protocol.h"
#include "xdg-output-unstable-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"

#include <wayland-client.h>
#include <wayland-egl.h>

#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstring>

namespace platform::linux_desktop
{
namespace
{
struct ScreenProbe
{
    ScreenInfo info;
    wl_output* output = nullptr;
    zxdg_output_manager_v1* outputs = nullptr;
};

void onOutputGeometry(void*, wl_output*, std::int32_t, std::int32_t, std::int32_t, std::int32_t, std::int32_t,
                      const char*, const char*, std::int32_t)
{
}
void onOutputMode(void* data, wl_output*, std::uint32_t flags, std::int32_t width, std::int32_t height, std::int32_t)
{
    if ((flags & WL_OUTPUT_MODE_CURRENT) != 0)
        static_cast<ScreenProbe*>(data)->info.pixels = {width, height};
}
void onOutputDone(void*, wl_output*) {}
void onOutputScale(void* data, wl_output*, std::int32_t factor)
{
    static_cast<ScreenProbe*>(data)->info.integerScale = std::max(1, factor);
}
void onLogicalPosition(void*, zxdg_output_v1*, std::int32_t, std::int32_t) {}
void onLogicalSize(void* data, zxdg_output_v1*, std::int32_t width, std::int32_t height)
{
    static_cast<ScreenProbe*>(data)->info.logical = {width, height};
}
void onXdgOutputDone(void*, zxdg_output_v1*) {}
void onXdgOutputName(void*, zxdg_output_v1*, const char*) {}
void onXdgOutputDescription(void*, zxdg_output_v1*, const char*) {}

void onProbeGlobal(void* data, wl_registry* registry, std::uint32_t name, const char* interface, std::uint32_t version)
{
    auto& p = *static_cast<ScreenProbe*>(data);
    if (std::strcmp(interface, wl_output_interface.name) == 0 && p.output == nullptr && version >= 2)
    {
        p.output = static_cast<wl_output*>(wl_registry_bind(registry, name, &wl_output_interface, 2));
        static const wl_output_listener l = []
        {
            wl_output_listener r {};
            r.geometry = onOutputGeometry;
            r.mode = onOutputMode;
            r.done = onOutputDone;
            r.scale = onOutputScale;
            return r;
        }();
        wl_output_add_listener(p.output, &l, &p);
    }
    else if (std::strcmp(interface, zxdg_output_manager_v1_interface.name) == 0 && p.outputs == nullptr)
        p.outputs = static_cast<zxdg_output_manager_v1*>(
            wl_registry_bind(registry, name, &zxdg_output_manager_v1_interface, std::min<std::uint32_t>(version, 2)));
    else if (std::strcmp(interface, wp_viewporter_interface.name) == 0)
        p.info.viewporter = true;
}
void onProbeGlobalRemove(void*, wl_registry*, std::uint32_t) {}
} // namespace

double ScreenInfo::fractional() const noexcept
{
    const int physical = std::max(pixels.width, pixels.height), points = std::max(logical.width, logical.height);
    if (physical > 0 && points > 0)
        return static_cast<double>(physical) / points;
    return integerScale;
}

hal::Size ScreenInfo::windowPixels() const noexcept
{
    // With a viewport the buffer is shown 1:1 on the screen's pixels; without, the compositor scales it by the
    // output's scale, so only the logical size is available.
    if (viewporter)
        return pixels;
    if (logical.width > 0 && logical.height > 0)
        return logical;
    return {pixels.width / integerScale, pixels.height / integerScale};
}

ScreenInfo probeScreen(wl_display* display)
{
    ScreenProbe probe;
    wl_registry* registry = wl_display_get_registry(display);
    static const wl_registry_listener l = []
    {
        wl_registry_listener r {};
        r.global = onProbeGlobal;
        r.global_remove = onProbeGlobalRemove;
        return r;
    }();
    wl_registry_add_listener(registry, &l, &probe);
    wl_display_roundtrip(display); // the globals
    zxdg_output_v1* xdgOutput = nullptr;
    if (probe.output != nullptr && probe.outputs != nullptr)
    {
        xdgOutput = zxdg_output_manager_v1_get_xdg_output(probe.outputs, probe.output);
        static const zxdg_output_v1_listener xl = []
        {
            zxdg_output_v1_listener r {};
            r.logical_position = onLogicalPosition;
            r.logical_size = onLogicalSize;
            r.done = onXdgOutputDone;
            r.name = onXdgOutputName;
            r.description = onXdgOutputDescription;
            return r;
        }();
        zxdg_output_v1_add_listener(xdgOutput, &xl, &probe);
    }
    wl_display_roundtrip(display); // the output's mode, scale and logical size
    if (xdgOutput != nullptr)
        zxdg_output_v1_destroy(xdgOutput);
    if (probe.outputs != nullptr)
        zxdg_output_manager_v1_destroy(probe.outputs);
    if (probe.output != nullptr)
        wl_output_destroy(probe.output);
    wl_registry_destroy(registry);
    return probe.info;
}

// Every listener table is value-initialised and then filled member by member: the tables grow with the protocol
// versions of the installed headers, and the events of versions we do not bind never arrive.
struct WaylandWindow::Impl
{
    wl_display* display = nullptr;
    wl_registry* registry = nullptr;
    wl_compositor* compositor = nullptr;
    std::uint32_t compositorVersion = 0;
    wl_shm* shm = nullptr;
    xdg_wm_base* wm = nullptr;
    zxdg_decoration_manager_v1* decorations = nullptr;
    wp_viewporter* viewporter = nullptr;
    wp_viewport* viewport = nullptr;
    wp_cursor_shape_manager_v1* cursorShapes = nullptr;
    wl_seat* seat = nullptr;
    wl_surface* surface = nullptr;
    xdg_surface* xdgSurface = nullptr;
    xdg_toplevel* toplevel = nullptr;
    zxdg_toplevel_decoration_v1* decoration = nullptr;
    WaylandSeatClient* seatClient = nullptr;
    int width = 0, height = 0;               // the buffers
    int logicalWidth = 0, logicalHeight = 0; // the window on the desktop (differs with a fractional scale)
    double fractional = 1.0;
    bool configured = false, closeRequested = false, serverDecorations = false, broken = false;

    ~Impl()
    {
        if (decoration != nullptr)
            zxdg_toplevel_decoration_v1_destroy(decoration);
        if (viewport != nullptr)
            wp_viewport_destroy(viewport);
        if (toplevel != nullptr)
            xdg_toplevel_destroy(toplevel);
        if (xdgSurface != nullptr)
            xdg_surface_destroy(xdgSurface);
        if (surface != nullptr)
            wl_surface_destroy(surface);
        if (decorations != nullptr)
            zxdg_decoration_manager_v1_destroy(decorations);
        if (viewporter != nullptr)
            wp_viewporter_destroy(viewporter);
#if APP_WAYLAND_CURSOR_SHAPE
        if (cursorShapes != nullptr)
            wp_cursor_shape_manager_v1_destroy(cursorShapes);
#endif
        if (wm != nullptr)
            xdg_wm_base_destroy(wm);
        if (seat != nullptr)
            wl_seat_destroy(seat);
        if (shm != nullptr)
            wl_shm_destroy(shm);
        if (compositor != nullptr)
            wl_compositor_destroy(compositor);
        if (registry != nullptr)
            wl_registry_destroy(registry);
        if (display != nullptr)
            wl_display_disconnect(display);
    }
};

namespace
{
using Impl = WaylandWindow::Impl;

Impl& self(void* data) { return *static_cast<Impl*>(data); }

void onGlobal(void* data, wl_registry* registry, std::uint32_t name, const char* interface, std::uint32_t version)
{
    auto& w = self(data);
    if (std::strcmp(interface, wl_compositor_interface.name) == 0 && w.compositor == nullptr)
    {
        w.compositorVersion = std::min<std::uint32_t>(version, 4); // 4: damage_buffer
        w.compositor = static_cast<wl_compositor*>(
            wl_registry_bind(registry, name, &wl_compositor_interface, w.compositorVersion));
    }
    else if (std::strcmp(interface, wl_shm_interface.name) == 0 && w.shm == nullptr)
        w.shm = static_cast<wl_shm*>(wl_registry_bind(registry, name, &wl_shm_interface, 1));
    else if (std::strcmp(interface, xdg_wm_base_interface.name) == 0 && w.wm == nullptr)
        w.wm = static_cast<xdg_wm_base*>(wl_registry_bind(registry, name, &xdg_wm_base_interface, 1));
    else if (std::strcmp(interface, zxdg_decoration_manager_v1_interface.name) == 0 && w.decorations == nullptr)
        w.decorations = static_cast<zxdg_decoration_manager_v1*>(
            wl_registry_bind(registry, name, &zxdg_decoration_manager_v1_interface, 1));
    else if (std::strcmp(interface, wp_viewporter_interface.name) == 0 && w.viewporter == nullptr)
        w.viewporter = static_cast<wp_viewporter*>(wl_registry_bind(registry, name, &wp_viewporter_interface, 1));
#if APP_WAYLAND_CURSOR_SHAPE
    else if (std::strcmp(interface, wp_cursor_shape_manager_v1_interface.name) == 0 && w.cursorShapes == nullptr)
        w.cursorShapes = static_cast<wp_cursor_shape_manager_v1*>(
            wl_registry_bind(registry, name, &wp_cursor_shape_manager_v1_interface, 1));
#endif
    else if (std::strcmp(interface, wl_seat_interface.name) == 0 && w.seat == nullptr)
    {
        // 5: wl_pointer frame / axis_discrete and wl_keyboard repeat_info.
        w.seat = static_cast<wl_seat*>(wl_registry_bind(registry, name, &wl_seat_interface, std::min<std::uint32_t>(version, 5)));
        if (w.seatClient != nullptr)
            w.seatClient->seatOffered(w.seat);
    }
}

void onGlobalRemove(void*, wl_registry*, std::uint32_t) {}

void onPing(void*, xdg_wm_base* wm, std::uint32_t serial) { xdg_wm_base_pong(wm, serial); }

void onSurfaceConfigure(void* data, xdg_surface* surface, std::uint32_t serial)
{
    xdg_surface_ack_configure(surface, serial);
    self(data).configured = true;
}

void onToplevelConfigure(void*, xdg_toplevel*, std::int32_t, std::int32_t, wl_array*) {} // the size is ours, fixed
void onToplevelClose(void* data, xdg_toplevel*) { self(data).closeRequested = true; }

void onDecorationConfigure(void* data, zxdg_toplevel_decoration_v1*, std::uint32_t mode)
{
    self(data).serverDecorations = mode == ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE;
}

const wl_registry_listener& registryListener()
{
    static const wl_registry_listener l = []
    {
        wl_registry_listener r {};
        r.global = onGlobal;
        r.global_remove = onGlobalRemove;
        return r;
    }();
    return l;
}

const xdg_wm_base_listener& wmListener()
{
    static const xdg_wm_base_listener l = []
    {
        xdg_wm_base_listener r {};
        r.ping = onPing;
        return r;
    }();
    return l;
}

const xdg_surface_listener& surfaceListener()
{
    static const xdg_surface_listener l = []
    {
        xdg_surface_listener r {};
        r.configure = onSurfaceConfigure;
        return r;
    }();
    return l;
}

const xdg_toplevel_listener& toplevelListener()
{
    static const xdg_toplevel_listener l = []
    {
        xdg_toplevel_listener r {};
        r.configure = onToplevelConfigure;
        r.close = onToplevelClose;
        return r;
    }();
    return l;
}

const zxdg_toplevel_decoration_v1_listener& decorationListener()
{
    static const zxdg_toplevel_decoration_v1_listener l = []
    {
        zxdg_toplevel_decoration_v1_listener r {};
        r.configure = onDecorationConfigure;
        return r;
    }();
    return l;
}

// Sends, reads (waiting at most timeoutMs) and dispatches. False when the connection is broken.
bool pumpDisplay(wl_display* display, int timeoutMs)
{
    while (wl_display_prepare_read(display) != 0)
        if (wl_display_dispatch_pending(display) < 0)
            return false;
    if (wl_display_flush(display) < 0 && errno != EAGAIN)
    {
        wl_display_cancel_read(display);
        return false;
    }
    pollfd p {wl_display_get_fd(display), POLLIN, 0};
    if (::poll(&p, 1, timeoutMs) > 0 && (p.revents & POLLIN) != 0)
    {
        if (wl_display_read_events(display) < 0)
            return false;
    }
    else
        wl_display_cancel_read(display);
    return wl_display_dispatch_pending(display) >= 0;
}
} // namespace

WaylandWindow::WaylandWindow(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
WaylandWindow::~WaylandWindow() = default;

base::Result<std::unique_ptr<WaylandWindow>> WaylandWindow::open(const WaylandWindowOptions& options,
                                                                 WaylandSeatClient* seatClient)
{
    using R = base::Result<std::unique_ptr<WaylandWindow>>;
    auto w = std::make_unique<Impl>();
    w->seatClient = seatClient;
    w->width = std::max(1, options.width);
    w->height = std::max(1, options.height);
    w->display = wl_display_connect(options.socket.empty() ? nullptr : options.socket.c_str());
    if (w->display == nullptr)
        return R::failure("No Wayland compositor", options.socket.empty() ? "WAYLAND_DISPLAY" : options.socket);
    w->registry = wl_display_get_registry(w->display);
    wl_registry_add_listener(w->registry, &registryListener(), w.get());
    if (wl_display_roundtrip(w->display) < 0)
        return R::failure("The Wayland connection failed", "registry");
    if (w->compositor == nullptr || w->shm == nullptr || w->wm == nullptr)
        return R::failure("The compositor lacks a needed interface", "wl_compositor, wl_shm and xdg_wm_base");
    xdg_wm_base_add_listener(w->wm, &wmListener(), w.get());
    // A fractional scale (KDE's 1.25, 1.5 …): the window is buffer / scale on the desktop, the viewport maps the buffer
    // onto it, so every buffer pixel is one screen pixel (sharp, as an X11 window of the same pixel size).
    w->fractional = w->viewporter != nullptr ? probeScreen(w->display).fractional() : 1.0;
    const auto logical = logicalWindowSize({w->width, w->height}, w->fractional);
    w->logicalWidth = logical.width;
    w->logicalHeight = logical.height;

    w->surface = wl_compositor_create_surface(w->compositor);
    if (w->viewporter != nullptr && (logical.width != w->width || logical.height != w->height))
    {
        w->viewport = wp_viewporter_get_viewport(w->viewporter, w->surface);
        wp_viewport_set_destination(w->viewport, logical.width, logical.height);
    }
    w->xdgSurface = xdg_wm_base_get_xdg_surface(w->wm, w->surface);
    xdg_surface_add_listener(w->xdgSurface, &surfaceListener(), w.get());
    w->toplevel = xdg_surface_get_toplevel(w->xdgSurface);
    xdg_toplevel_add_listener(w->toplevel, &toplevelListener(), w.get());
    xdg_toplevel_set_title(w->toplevel, options.title.c_str());
    xdg_toplevel_set_app_id(w->toplevel, options.appId.c_str());
    xdg_toplevel_set_min_size(w->toplevel, w->logicalWidth, w->logicalHeight);
    xdg_toplevel_set_max_size(w->toplevel, w->logicalWidth, w->logicalHeight);
    if (w->decorations != nullptr)
    {
        w->decoration = zxdg_decoration_manager_v1_get_toplevel_decoration(w->decorations, w->toplevel);
        zxdg_toplevel_decoration_v1_add_listener(w->decoration, &decorationListener(), w.get());
        zxdg_toplevel_decoration_v1_set_mode(w->decoration, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
    }
    wl_surface_commit(w->surface); // no buffer yet: asks for the first configure
    const auto deadline = base::os::monotonicNs() + 2'000'000'000LL;
    while (! w->configured && base::os::monotonicNs() < deadline)
        if (! pumpDisplay(w->display, 50))
            return R::failure("The Wayland connection failed", "first configure");
    if (! w->configured)
        return R::failure("The compositor did not configure the window", "no xdg_surface.configure in 2 s");
    return R(std::unique_ptr<WaylandWindow>(new WaylandWindow(std::move(w))));
}

hal::Size WaylandWindow::size() const noexcept { return {impl_->width, impl_->height}; }
hal::Size WaylandWindow::logicalSize() const noexcept { return {impl_->logicalWidth, impl_->logicalHeight}; }
double WaylandWindow::fractionalScale() const noexcept { return impl_->viewport != nullptr ? impl_->fractional : 1.0; }
wl_display* WaylandWindow::display() const noexcept { return impl_->display; }
wl_surface* WaylandWindow::surface() const noexcept { return impl_->surface; }
bool WaylandWindow::closeRequested() const noexcept { return impl_->closeRequested; }
bool WaylandWindow::serverDecorations() const noexcept { return impl_->serverDecorations; }
wp_cursor_shape_manager_v1* WaylandWindow::cursorShapes() const noexcept { return impl_->cursorShapes; }

bool WaylandWindow::dispatch(int timeoutMs)
{
    if (! impl_->broken && ! pumpDisplay(impl_->display, timeoutMs))
        impl_->broken = true;
    return ! impl_->broken;
}

bool waylandScreenSize(int& width, int& height, const std::string& socket)
{
    wl_display* d = wl_display_connect(socket.empty() ? nullptr : socket.c_str());
    if (d == nullptr)
        return false;
    const auto screen = probeScreen(d);
    wl_display_disconnect(d);
    const auto px = screen.windowPixels();
    if (px.width <= 0 || px.height <= 0)
        return false;
    width = px.width;
    height = px.height;
    return true;
}

hal::Size logicalWindowSize(hal::Size buffer, double fractional) noexcept
{
    if (fractional <= 0 || std::abs(fractional - 1.0) < 0.01)
        return buffer;
    return {std::max(1, static_cast<int>(std::lround(buffer.width / fractional))),
            std::max(1, static_cast<int>(std::lround(buffer.height / fractional)))};
}

// ---- software surface -----------------------------------------------------------------------------------------------

class WaylandSoftSurface final : public hal::RenderSurface
{
public:
    explicit WaylandSoftSurface(WaylandWindow& window) : window_(window) {}

    ~WaylandSoftSurface() override
    {
        auto& w = *window_.impl_;
        if (frame_ != nullptr)
            wl_callback_destroy(frame_);
        wl_surface_attach(w.surface, nullptr, 0, 0);
        wl_surface_commit(w.surface);
        for (auto& b : buffers_)
            if (b.buffer != nullptr)
                wl_buffer_destroy(b.buffer);
        if (pool_ != nullptr)
            wl_shm_pool_destroy(pool_);
        wl_display_flush(w.display);
        if (map_ != MAP_FAILED)
            ::munmap(map_, mapBytes_);
        if (fd_ >= 0)
            ::close(fd_);
    }

    base::Result<void> init()
    {
        using R = base::Result<void>;
        auto& w = *window_.impl_;
        const int stride = w.width * 4;
        const std::size_t bytes = static_cast<std::size_t>(stride) * static_cast<std::size_t>(w.height);
        mapBytes_ = bytes * buffers_.size();
        fd_ = ::memfd_create("livesp16-wayland", MFD_CLOEXEC);
        if (fd_ < 0 || ::ftruncate(fd_, static_cast<off_t>(mapBytes_)) != 0)
            return R::failure("Cannot allocate the window's pixels", std::strerror(errno));
        map_ = ::mmap(nullptr, mapBytes_, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
        if (map_ == MAP_FAILED)
            return R::failure("Cannot allocate the window's pixels", std::strerror(errno));
        pool_ = wl_shm_create_pool(w.shm, fd_, static_cast<std::int32_t>(mapBytes_));
        static const wl_buffer_listener release = []
        {
            wl_buffer_listener r {};
            r.release = [](void* data, wl_buffer*) { static_cast<Buffer*>(data)->busy = false; };
            return r;
        }();
        for (std::size_t k = 0; k < buffers_.size(); ++k)
        {
            auto& b = buffers_[k];
            b.pixels = static_cast<std::uint8_t*>(map_) + k * bytes;
            b.buffer = wl_shm_pool_create_buffer(pool_, static_cast<std::int32_t>(k * bytes), w.width, w.height, stride,
                                                 WL_SHM_FORMAT_XRGB8888);
            wl_buffer_add_listener(b.buffer, &release, &b);
        }
        fb_.size = {w.width, w.height};
        fb_.strideBytes = stride;
        fb_.format = hal::PixelFormat::Xrgb8888;
        return {};
    }

    hal::RenderBackend backend() const noexcept override { return hal::RenderBackend::Soft; }
    hal::Size size() const noexcept override { return window_.size(); }

    hal::FrameBuffer* backBuffer() noexcept override
    {
        if (current_ < 0)
        {
            // All three held by the compositor only when it is far behind: wait a little for a release.
            for (int tries = 0; tries < 10 && (current_ = freeBuffer()) < 0; ++tries)
                window_.dispatch(5);
            if (current_ < 0)
                return nullptr;
        }
        fb_.pixels = buffers_[static_cast<std::size_t>(current_)].pixels;
        return &fb_;
    }

    void present(std::span<const hal::Rect>) override
    {
        if (current_ < 0)
            return;
        auto& w = *window_.impl_;
        // Pacing: the previous frame was shown (its frame callback came) or 50 ms passed (hidden window).
        const auto deadline = base::os::monotonicNs() + 50'000'000LL;
        while (frame_ != nullptr && base::os::monotonicNs() < deadline)
            if (! window_.dispatch(5))
                break;
        if (frame_ != nullptr)
        {
            wl_callback_destroy(frame_);
            frame_ = nullptr;
        }
        auto& b = buffers_[static_cast<std::size_t>(current_)];
        wl_surface_attach(w.surface, b.buffer, 0, 0);
        if (w.compositorVersion >= 4)
            wl_surface_damage_buffer(w.surface, 0, 0, w.width, w.height);
        else
            wl_surface_damage(w.surface, 0, 0, w.width, w.height);
        static const wl_callback_listener done = []
        {
            wl_callback_listener r {};
            r.done = [](void* data, wl_callback* cb, std::uint32_t)
            {
                auto& s = *static_cast<WaylandSoftSurface*>(data);
                if (s.frame_ == cb)
                    s.frame_ = nullptr;
                wl_callback_destroy(cb);
            };
            return r;
        }();
        frame_ = wl_surface_frame(w.surface);
        wl_callback_add_listener(frame_, &done, this);
        b.busy = true;
        wl_surface_commit(w.surface);
        wl_display_flush(w.display);
        current_ = -1;
    }

private:
    struct Buffer
    {
        wl_buffer* buffer = nullptr;
        void* pixels = nullptr;
        bool busy = false;
    };

    int freeBuffer() const noexcept
    {
        for (std::size_t k = 0; k < buffers_.size(); ++k)
            if (! buffers_[k].busy)
                return static_cast<int>(k);
        return -1;
    }

    WaylandWindow& window_;
    int fd_ = -1;
    void* map_ = MAP_FAILED;
    std::size_t mapBytes_ = 0;
    wl_shm_pool* pool_ = nullptr;
    std::array<Buffer, 3> buffers_ {};
    hal::FrameBuffer fb_ {};
    wl_callback* frame_ = nullptr;
    int current_ = -1;
};

base::Result<std::unique_ptr<hal::RenderSurface>> makeWaylandSoftSurface(WaylandWindow& window)
{
    auto s = std::make_unique<WaylandSoftSurface>(window);
    if (auto r = s->init(); ! r)
        return r.error();
    return std::unique_ptr<hal::RenderSurface>(std::move(s));
}

// ---- GLES2 surface --------------------------------------------------------------------------------------------------

// EGL on a wl_egl_window. Swap interval 0 (eglSwapBuffers never waits); the pacing is ours: a frame callback asked for
// before each swap, on a private event queue so the render thread never dispatches the UI thread's events, waited for
// (at most 50 ms) before the next swap.
class WaylandEglSurface final : public hal::RenderSurface
{
public:
    explicit WaylandEglSurface(WaylandWindow& window) : window_(window) {}

    ~WaylandEglSurface() override
    {
        inner_.reset(); // the EGL surface before its native window
        if (frame_ != nullptr)
            wl_callback_destroy(frame_);
        if (eglWindow_ != nullptr)
            wl_egl_window_destroy(eglWindow_);
        if (wrapper_ != nullptr)
            wl_proxy_wrapper_destroy(wrapper_);
        if (queue_ != nullptr)
            wl_event_queue_destroy(queue_);
    }

    base::Result<void> init()
    {
        auto& w = *window_.impl_;
        queue_ = wl_display_create_queue(w.display);
        wrapper_ = static_cast<wl_surface*>(wl_proxy_create_wrapper(w.surface));
        if (queue_ == nullptr || wrapper_ == nullptr)
            return base::Result<void>::failure("Cannot prepare the window for GLES2", "wl_event_queue");
        wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(wrapper_), queue_);
        eglWindow_ = wl_egl_window_create(w.surface, w.width, w.height);
        if (eglWindow_ == nullptr)
            return base::Result<void>::failure("Cannot prepare the window for GLES2", "wl_egl_window_create");
        shared::linux_gl::EglTarget t;
        t.nativeDisplay = w.display;
        t.nativeWindow = reinterpret_cast<std::uintptr_t>(eglWindow_);
        t.size = [this] { return window_.size(); };
        t.wayland = true;
        auto inner = shared::linux_gl::makeEglSurface(t, shared::linux_gl::kMesa);
        if (! inner)
            return inner.error();
        inner_ = std::move(inner.value());
        return {};
    }

    hal::RenderBackend backend() const noexcept override { return hal::RenderBackend::Gles2; }
    hal::Size size() const noexcept override { return window_.size(); }
    bool makeCurrent() noexcept override { return inner_->makeCurrent(); }
    const hal::Gles2Api* gles() const noexcept override { return inner_->gles(); }

    void present(std::span<const hal::Rect> damage) override
    {
        auto* display = window_.impl_->display;
        const auto deadline = base::os::monotonicNs() + 50'000'000LL;
        while (frame_ != nullptr && base::os::monotonicNs() < deadline)
            if (! waitQueue(display, 5))
                break;
        if (frame_ != nullptr)
        {
            wl_callback_destroy(frame_);
            frame_ = nullptr;
        }
        static const wl_callback_listener done = []
        {
            wl_callback_listener r {};
            r.done = [](void* data, wl_callback* cb, std::uint32_t)
            {
                auto& s = *static_cast<WaylandEglSurface*>(data);
                if (s.frame_ == cb)
                    s.frame_ = nullptr;
                wl_callback_destroy(cb);
            };
            return r;
        }();
        frame_ = wl_surface_frame(wrapper_); // on our queue; committed by the swap
        wl_callback_add_listener(frame_, &done, this);
        inner_->present(damage);
    }

private:
    // One read + dispatch of the private queue (the multi-reader protocol of libwayland).
    bool waitQueue(wl_display* display, int timeoutMs)
    {
        while (wl_display_prepare_read_queue(display, queue_) != 0)
            if (wl_display_dispatch_queue_pending(display, queue_) < 0)
                return false;
        wl_display_flush(display);
        pollfd p {wl_display_get_fd(display), POLLIN, 0};
        if (::poll(&p, 1, timeoutMs) > 0 && (p.revents & POLLIN) != 0)
        {
            if (wl_display_read_events(display) < 0)
                return false;
        }
        else
            wl_display_cancel_read(display);
        return wl_display_dispatch_queue_pending(display, queue_) >= 0;
    }

    WaylandWindow& window_;
    wl_event_queue* queue_ = nullptr;
    wl_surface* wrapper_ = nullptr;
    wl_egl_window* eglWindow_ = nullptr;
    wl_callback* frame_ = nullptr;
    std::unique_ptr<hal::RenderSurface> inner_;
};

base::Result<std::unique_ptr<hal::RenderSurface>> makeWaylandEglSurface(WaylandWindow& window)
{
    auto s = std::make_unique<WaylandEglSurface>(window);
    if (auto r = s->init(); ! r)
        return r.error();
    return std::unique_ptr<hal::RenderSurface>(std::move(s));
}

base::Result<std::unique_ptr<hal::RenderSurface>> WaylandDisplay::createSurface(hal::RenderBackend backend)
{
    if (backend == hal::RenderBackend::Gles2)
        return makeWaylandEglSurface(window_);
    return makeWaylandSoftSurface(window_);
}
} // namespace platform::linux_desktop
