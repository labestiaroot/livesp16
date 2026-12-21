#include "platform/shared/linux/display/X11Window.h"

#include "base/os/Time.h"

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>

#include <cstring>
#include <span>
#include <vector>

namespace platform::shared::linux_x11
{
struct X11Window::Impl
{
    Display* dpy = nullptr;
    Window win = 0;
    GC gc = nullptr;
    int w = 0, h = 0, depth = 0;
    Visual* visual = nullptr;
    Atom wmDelete = 0;        // managed windows: WM_DELETE_WINDOW
    bool fullPresent = false; // set after an Expose: the next present sends the whole frame
    ~Impl()
    {
        if (dpy != nullptr)
        {
            if (gc != nullptr)
                XFreeGC(dpy, gc);
            if (win != 0)
                XDestroyWindow(dpy, win);
            XCloseDisplay(dpy);
        }
    }
};

X11Window::X11Window(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
X11Window::~X11Window() = default;

hal::Size X11Window::size() const noexcept { return {impl_->w, impl_->h}; }
void* X11Window::nativeDisplay() const noexcept { return impl_->dpy; }
unsigned long X11Window::nativeWindow() const noexcept { return impl_->win; }
unsigned long X11Window::wmDeleteAtom() const noexcept { return impl_->wmDelete; }
int X11Window::connectionHandle() const noexcept { return ConnectionNumber(impl_->dpy); }
void X11Window::requestFullPresent() noexcept { impl_->fullPresent = true; }

bool X11Window::nextPointer(hal::TouchEvent& out) noexcept
{
    while (XPending(impl_->dpy) > 0)
    {
        XEvent ev;
        XNextEvent(impl_->dpy, &ev);
        if ((ev.type == ButtonPress || ev.type == ButtonRelease) && ev.xbutton.button == Button1)
        {
            out.kind = ev.type == ButtonPress ? hal::TouchEvent::Kind::Down : hal::TouchEvent::Kind::Up;
            out.x = ev.xbutton.x;
            out.y = ev.xbutton.y;
            return true;
        }
        if (ev.type == MotionNotify && (ev.xmotion.state & Button1Mask) != 0)
        {
            out.kind = hal::TouchEvent::Kind::Move;
            out.x = ev.xmotion.x;
            out.y = ev.xmotion.y;
            return true;
        }
    }
    return false;
}

bool x11ScreenSize(int& w, int& h)
{
    Display* dpy = XOpenDisplay(nullptr);
    if (dpy == nullptr)
        return false;
    w = DisplayWidth(dpy, DefaultScreen(dpy));
    h = DisplayHeight(dpy, DefaultScreen(dpy));
    XCloseDisplay(dpy);
    return true;
}

namespace
{
// A managed window is mapped by the window manager: wait for its MapNotify so the first frame is not lost (an Expose
// later re-sends the whole frame anyway). Other events stay queued for the input reader.
void waitMapped(Display* dpy, Window win)
{
    const auto deadline = base::os::monotonicNs() + 2'000'000'000;
    XEvent ev;
    while (base::os::monotonicNs() < deadline)
    {
        if (XCheckTypedWindowEvent(dpy, win, MapNotify, &ev))
            return;
        pollfd fd {ConnectionNumber(dpy), POLLIN, 0};
        ::poll(&fd, 1, 10);
    }
}
} // namespace

base::Result<std::unique_ptr<X11Window>> X11Window::open(const X11WindowOptions& o)
{
    using R = base::Result<std::unique_ptr<X11Window>>;
    const bool inputOnly = o.inputOnly;
    auto x = std::make_unique<Impl>();
    if (o.threads)
        XInitThreads(); // must precede every other Xlib call of the process
    x->dpy = XOpenDisplay(nullptr);
    if (x->dpy == nullptr)
        return R::failure("No X display", "XOpenDisplay failed (DISPLAY not set or server unreachable)");
    // A TCP display (the emulator's Xvfb; DISPLAY=host:n) must not hold small requests back: with Nagle on, a partial
    // XPutImage + XSync waits for the server's delayed ACK (~40 ms per frame). Harmless on a Unix socket (it fails).
    {
        int one = 1;
        setsockopt(ConnectionNumber(x->dpy), IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    }
    const int screen = DefaultScreen(x->dpy);
    const Window root = RootWindow(x->dpy, screen);
    x->w = DisplayWidth(x->dpy, screen);
    x->h = DisplayHeight(x->dpy, screen);
    x->depth = DefaultDepth(x->dpy, screen);
    x->visual = DefaultVisual(x->dpy, screen);
    if (o.managed)
    {
        if (o.width > 0 && o.height > 0)
            x->w = o.width, x->h = o.height;
        XSetWindowAttributes a;
        std::memset(&a, 0, sizeof a);
        a.event_mask = KeyPressMask | KeyReleaseMask | ButtonPressMask | ButtonReleaseMask | ButtonMotionMask |
                       ExposureMask | StructureNotifyMask | FocusChangeMask;
        a.background_pixmap = None; // X never paints over a frame
        x->win = XCreateWindow(x->dpy, root, 0, 0, static_cast<unsigned>(x->w), static_cast<unsigned>(x->h), 0,
                               inputOnly ? 0 : x->depth, inputOnly ? InputOnly : InputOutput,
                               inputOnly ? CopyFromParent : x->visual,
                               CWEventMask | (inputOnly ? 0ul : static_cast<unsigned long>(CWBackPixmap)), &a);
        XSizeHints* hints = XAllocSizeHints(); // fixed size: the frame is 800 x 480 x scale, never stretched
        if (hints != nullptr)
        {
            hints->flags = PSize | PMinSize | PMaxSize;
            hints->width = hints->min_width = hints->max_width = x->w;
            hints->height = hints->min_height = hints->max_height = x->h;
            XSetWMNormalHints(x->dpy, x->win, hints);
            XFree(hints);
        }
        XStoreName(x->dpy, x->win, o.title.c_str());
        const Atom utf8 = XInternAtom(x->dpy, "UTF8_STRING", False);
        XChangeProperty(x->dpy, x->win, XInternAtom(x->dpy, "_NET_WM_NAME", False), utf8, 8, PropModeReplace,
                        reinterpret_cast<const unsigned char*>(o.title.c_str()), static_cast<int>(o.title.size()));
        x->wmDelete = XInternAtom(x->dpy, "WM_DELETE_WINDOW", False);
        XSetWMProtocols(x->dpy, x->win, &x->wmDelete, 1);
        XMapWindow(x->dpy, x->win);
        if (! inputOnly)
            x->gc = XCreateGC(x->dpy, x->win, 0, nullptr);
        XSync(x->dpy, False);
        waitMapped(x->dpy, x->win);
        return std::unique_ptr<X11Window>(new X11Window(std::move(x)));
    }

    XSetWindowAttributes a;
    std::memset(&a, 0, sizeof a);
    a.override_redirect = True; // no window manager on the device
    a.event_mask = ButtonPressMask | ButtonReleaseMask | ButtonMotionMask;
    a.background_pixmap = None;
    if (inputOnly)
        x->win = XCreateWindow(x->dpy, root, 0, 0, static_cast<unsigned>(x->w), static_cast<unsigned>(x->h), 0, 0,
                               InputOnly, CopyFromParent, CWOverrideRedirect | CWEventMask, &a);
    else
        x->win = XCreateWindow(x->dpy, root, 0, 0, static_cast<unsigned>(x->w), static_cast<unsigned>(x->h), 0,
                               x->depth, InputOutput, x->visual, CWOverrideRedirect | CWEventMask | CWBackPixmap, &a);

    const Pixmap empty = XCreatePixmap(x->dpy, root, 1, 1, 1);
    XColor black;
    std::memset(&black, 0, sizeof black);
    const Cursor none = XCreatePixmapCursor(x->dpy, empty, empty, &black, &black, 0, 0);
    XDefineCursor(x->dpy, x->win, none);
    XFreePixmap(x->dpy, empty);
    XMapRaised(x->dpy, x->win);
    if (! inputOnly)
        x->gc = XCreateGC(x->dpy, x->win, 0, nullptr);
    XSync(x->dpy, False);
    return std::unique_ptr<X11Window>(new X11Window(std::move(x)));
}

class X11SoftSurface final : public hal::RenderSurface
{
public:
    explicit X11SoftSurface(X11Window& w) : x_(*w.impl_) {}
    ~X11SoftSurface() override
    {
        if (image_ != nullptr)
        {
            // The pixels are never Xlib's: buffer_ (zero-copy) or imageWords_ (RGB565) own them. Left set,
            // XDestroyImage would free() them and the vector would free them again.
            image_->data = nullptr;
            XDestroyImage(image_);
        }
    }

    base::Result<void> init()
    {
        buffer_.assign(static_cast<std::size_t>(x_.w) * static_cast<std::size_t>(x_.h), 0u);
        const int bpp = x_.depth > 16 ? 32 : 16;
        imageWords_.resize(static_cast<std::size_t>(x_.w) * static_cast<std::size_t>(x_.h) *
                               static_cast<std::size_t>(bpp / 8) / 4 +
                           1);
        image_ = XCreateImage(x_.dpy, x_.visual, static_cast<unsigned>(x_.depth), ZPixmap, 0,
                              reinterpret_cast<char*>(imageWords_.data()), static_cast<unsigned>(x_.w),
                              static_cast<unsigned>(x_.h), bpp, 0);
        if (image_ == nullptr)
            return base::Result<void>::failure("Cannot create the window image", "XCreateImage failed");
        const bool hostLsb = true; // base/Compiler.h: every target is little-endian
        direct_ = image_->bits_per_pixel == 32 && x_.visual->red_mask == 0xFF0000 && x_.visual->green_mask == 0xFF00 &&
                  x_.visual->blue_mask == 0xFF && (image_->byte_order == LSBFirst) == hostLsb &&
                  image_->bytes_per_line == x_.w * 4;
        rgb565_ = image_->bits_per_pixel == 16 && x_.visual->red_mask == 0xF800 && x_.visual->green_mask == 0x07E0 &&
                  x_.visual->blue_mask == 0x001F && (image_->byte_order == LSBFirst) == hostLsb &&
                  image_->bytes_per_line >= x_.w * 2 && (image_->bytes_per_line & 1) == 0;
        if (direct_)
            image_->data = reinterpret_cast<char*>(buffer_.data()); // the GUI draws straight into the XImage
        if (rgb565_)
        {
            const std::size_t needBytes =
                static_cast<std::size_t>(image_->bytes_per_line) * static_cast<std::size_t>(x_.h);
            const std::size_t needWords = (needBytes + 3u) / 4u;
            if (needWords > imageWords_.size())
            {
                imageWords_.resize(needWords);
                image_->data = reinterpret_cast<char*>(imageWords_.data());
            }
        }
        if (! direct_ && ! rgb565_)
            return base::Result<void>::failure("Unsupported X visual", "depth " + std::to_string(x_.depth));
        fb_.pixels = buffer_.data();
        fb_.strideBytes = x_.w * 4;
        fb_.size = {x_.w, x_.h};
        fb_.format = hal::PixelFormat::Xrgb8888;
        return {};
    }

    hal::RenderBackend backend() const noexcept override { return hal::RenderBackend::Soft; }
    hal::Size size() const noexcept override { return {x_.w, x_.h}; }
    hal::FrameBuffer* backBuffer() noexcept override { return &fb_; }

    void present(std::span<const hal::Rect> damage) override
    {
        const hal::Rect all {0, 0, x_.w, x_.h};
        if (damage.empty() || x_.fullPresent) // an Expose lost the window's content: send the whole frame
        {
            x_.fullPresent = false;
            damage = {&all, 1};
        }
        for (const auto& d : damage)
        {
            const int x0 = d.x < 0 ? 0 : d.x, y0 = d.y < 0 ? 0 : d.y;
            const int x1 = d.x + d.width > x_.w ? x_.w : d.x + d.width;
            const int y1 = d.y + d.height > x_.h ? x_.h : d.y + d.height;
            if (x1 <= x0 || y1 <= y0)
                continue;
            if (rgb565_)
            {
                auto* dst = reinterpret_cast<std::uint16_t*>(imageWords_.data());
                const auto stridePixels = static_cast<std::size_t>(image_->bytes_per_line) / sizeof(std::uint16_t);
                for (int y = y0; y < y1; ++y)
                {
                    std::uint16_t* dstRow = dst + static_cast<std::size_t>(y) * stridePixels;
                    const std::uint32_t* srcRow =
                        buffer_.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(x_.w);
                    for (int x = x0; x < x1; ++x)
                    {
                        const std::uint32_t p = srcRow[x];
                        dstRow[x] =
                            static_cast<std::uint16_t>(((p >> 8) & 0xF800) | ((p >> 5) & 0x07E0) | ((p >> 3) & 0x001F));
                    }
                }
            }
            XPutImage(x_.dpy, x_.win, x_.gc, image_, x0, y0, x0, y0, static_cast<unsigned>(x1 - x0),
                      static_cast<unsigned>(y1 - y0));
        }
        XSync(x_.dpy, False);
    }

private:
    X11Window::Impl& x_;
    std::vector<std::uint32_t> buffer_;
    std::vector<std::uint32_t> imageWords_; // 32-bit aligned backing store of the XImage
    XImage* image_ = nullptr;
    bool direct_ = false, rgb565_ = false;
    hal::FrameBuffer fb_;
};

base::Result<std::unique_ptr<hal::RenderSurface>> makeX11SoftSurface(X11Window& window)
{
    auto s = std::make_unique<X11SoftSurface>(window);
    if (auto r = s->init(); ! r)
        return r.error();
    return std::unique_ptr<hal::RenderSurface>(std::move(s));
}
} // namespace platform::shared::linux_x11
