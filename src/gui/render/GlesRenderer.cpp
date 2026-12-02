#include "gui/render/GlesRenderer.h"

#include "base/os/Time.h"
#include "gui/render/GlyphAtlas.h"
#include "hal/Display.h"
#include "hal/Gles2.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>
#include <vector>

namespace gui
{
namespace
{
// The GLES2 constants (hal::gl), plus the two this backend alone needs.
namespace gl
{
using namespace hal::gl;
constexpr unsigned kAlpha = 0x1906, kDither = 0x0BD0;
} // namespace gl

constexpr std::size_t kVboSlots = 3;
constexpr std::size_t kInitialVboBytes = 64u * 1024u;
constexpr std::size_t kMaxVboBytesPerSlot = 256u * 1024u; // 3 * 256 KiB = 768 KiB <= 1 MiB (inside Vivante SZ_16M)

// Vertex: position (surface px), atlas uv (u < 0: shape), local coords relative to the rect centre, rect half size,
// corner radius, stroke width (0 = fill; < 0 with uv ≥ 0: the image texture), colour. 48 bytes.
struct Vertex
{
    float x, y, u, v, lx, ly, hw, hh, radius, strokeW;
    std::uint8_t rgba[4];
    float pad;
};

constexpr const char* kVertexShader = R"(
attribute vec2 a_pos; attribute vec2 a_uv; attribute vec4 a_shape; attribute vec2 a_rs; attribute vec4 a_col;
uniform vec2 u_scale;
varying vec2 v_uv; varying vec4 v_shape; varying vec2 v_rs; varying vec4 v_col;
void main() {
  gl_Position = vec4(a_pos * u_scale + vec2(-1.0, 1.0), 0.0, 1.0);
  v_uv = a_uv; v_shape = a_shape; v_rs = a_rs; v_col = a_col;
})";
// The image texture holds 0xAARRGGBB words as RGBA bytes (little-endian: B, G, R, A): .bgra gives the colour back.
constexpr const char* kFragmentShader = R"(
precision mediump float;
uniform sampler2D u_atlas;
uniform sampler2D u_image;
varying vec2 v_uv; varying vec4 v_shape; varying vec2 v_rs; varying vec4 v_col;
void main() {
  if (v_uv.x >= 0.0 && v_rs.y < 0.0) {
    vec4 px = texture2D(u_image, v_uv).bgra;
    gl_FragColor = vec4(px.rgb, px.a * v_col.a);
    return;
  }
  float a;
  if (v_uv.x >= 0.0) {
    a = texture2D(u_atlas, v_uv).a;
  } else {
    vec2 q = abs(v_shape.xy) - (v_shape.zw - vec2(v_rs.x));
    float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - v_rs.x;
    a = v_rs.y > 0.0 ? clamp(0.5 - (abs(d) - 0.5 * v_rs.y), 0.0, 1.0) : clamp(0.5 - d, 0.0, 1.0);
  }
  gl_FragColor = vec4(v_col.rgb, v_col.a * a);
})";

double nowMs() noexcept
{
    return static_cast<double>(base::os::monotonicNs()) / 1e6;
}

class GlesRenderer final : public Renderer
{
public:
    GlesRenderer(hal::RenderSurface& s, const GlyphAtlas& atlas) : surface_(s), atlas_(atlas), damage_(&atlas) {}
    ~GlesRenderer() override
    {
        if (api_ != nullptr && surface_.makeCurrent())
        {
            if (useVbo_)
                api_->deleteBuffers(static_cast<int>(kVboSlots), vbos_);
            unsigned texs[2] {};
            int ntex = 0;
            if (atlasTex_ != 0)
                texs[ntex++] = atlasTex_;
            if (imageTex_ != 0)
                texs[ntex++] = imageTex_;
            if (ntex > 0)
                api_->deleteTextures(ntex, texs);
            if (program_ != 0)
                api_->deleteProgram(program_);
        }
    }

    bool init(std::string& error)
    {
        api_ = surface_.gles();
        if (surface_.backend() != hal::RenderBackend::Gles2 || api_ == nullptr || ! surface_.makeCurrent())
            return fail(error, "the surface has no GLES2 context");
        const auto& g = *api_;
        w_ = surface_.size().width;
        h_ = surface_.size().height;
        if (! buildProgram(error))
            return false;
        g.genTextures(1, &atlasTex_);
        g.bindTexture(gl::kTexture2D, atlasTex_);
        g.texParameteri(gl::kTexture2D, gl::kTextureMinFilter, static_cast<int>(gl::kLinear));
        g.texParameteri(gl::kTexture2D, gl::kTextureMagFilter, static_cast<int>(gl::kLinear));
        g.texParameteri(gl::kTexture2D, gl::kTextureWrapS, static_cast<int>(gl::kClampToEdge));
        g.texParameteri(gl::kTexture2D, gl::kTextureWrapT, static_cast<int>(gl::kClampToEdge));
        g.pixelStorei(gl::kUnpackAlignment, 1);
        g.texImage2D(gl::kTexture2D, 0, static_cast<int>(gl::kAlpha), atlas_.width(), atlas_.height(), 0, gl::kAlpha,
                     gl::kUnsignedByte, atlas_.pixels());
        g.viewport(0, 0, w_, h_);
        g.disable(gl::kDither);
        g.disable(gl::kScissorTest);
        g.enable(gl::kBlend);
        g.blendFunc(gl::kSrcAlpha, gl::kOneMinusSrcAlpha);
        verts_.reserve(16384);
        batches_.reserve(4);
        if (g.genBuffers && g.deleteBuffers && g.bindBuffer && g.bufferData && g.bufferSubData)
        {
            g.genBuffers(static_cast<int>(kVboSlots), vbos_);
            bool vboOk = true;
            for (std::size_t i = 0; i < kVboSlots; ++i)
            {
                if (vbos_[i] == 0)
                {
                    vboOk = false;
                    break;
                }
                g.bindBuffer(gl::kArrayBuffer, vbos_[i]);
                g.bufferData(gl::kArrayBuffer, static_cast<std::ptrdiff_t>(kInitialVboBytes), nullptr, gl::kStreamDraw);
                vboCap_[i] = kInitialVboBytes;
            }
            g.bindBuffer(gl::kArrayBuffer, 0);
            if (vboOk)
                useVbo_ = true;
            else
            {
                g.deleteBuffers(static_cast<int>(kVboSlots), vbos_);
                for (std::size_t i = 0; i < kVboSlots; ++i)
                {
                    vbos_[i] = 0;
                    vboCap_[i] = 0;
                }
            }
        }
        const auto* renderer = reinterpret_cast<const char*>(g.getString(gl::kRenderer));
        const auto* version = reinterpret_cast<const char*>(g.getString(gl::kVersion));
        char info[320];
        std::snprintf(info, sizeof info, "gles2 surface %dx%d atlas %.3f GL_RENDERER=%s GL_VERSION=%s%s", w_, h_,
                      static_cast<double>(atlas_.scale()), renderer != nullptr ? renderer : "?",
                      version != nullptr ? version : "?", useVbo_ ? " vbo=3" : " vbo=off");
        info_ = info;
        return true;
    }

    std::string_view name() const noexcept override { return "gles2"; }
    int width() const noexcept override { return w_; }
    int height() const noexcept override { return h_; }
    std::string describe() const override { return info_; }
    void setDamageTracking(bool on) override { damage_.setEnabled(on); }
    void invalidate() override { damage_.forceFull(); }

    bool render(const DrawList& list, FrameTiming& t) override
    {
        const double a = nowMs();
        if (damage_.compute(list, w_, h_) == FrameDamage::Kind::None)
        {
            t.damagedPixels = 0;
            t.rasterMs = nowMs() - a;
            t.presentMs = 0;
            return true;
        }
        if (! surface_.makeCurrent())
        {
            damage_.forceFull();
            return false;
        }
        build(list);
        bg_ = background(list);
        draw();
        const double b = nowMs();
        surface_.present({}); // waits for vsync where the platform does
        t.damagedPixels = static_cast<long>(w_) * h_;
        t.rasterMs = b - a;
        t.presentMs = nowMs() - b;
        return true;
    }

    bool readPixels(std::vector<std::uint32_t>& out) override
    {
        if (! surface_.makeCurrent())
            return false;
        // After the swap the back buffer is undefined: draw the last frame again (its vertices are kept) and read that.
        draw();
        std::vector<std::uint8_t> rgba(static_cast<std::size_t>(w_) * static_cast<std::size_t>(h_) * 4);
        api_->pixelStorei(gl::kPackAlignment, 1);
        api_->readPixels(0, 0, w_, h_, gl::kRgba, gl::kUnsignedByte, rgba.data());
        out.resize(static_cast<std::size_t>(w_) * static_cast<std::size_t>(h_));
        for (int y = 0; y < h_; ++y)
            for (int x = 0; x < w_; ++x)
            {
                const auto* p = &rgba[(static_cast<std::size_t>(h_ - 1 - y) * static_cast<std::size_t>(w_) +
                                       static_cast<std::size_t>(x)) *
                                      4];
                out[static_cast<std::size_t>(y) * static_cast<std::size_t>(w_) + static_cast<std::size_t>(x)] =
                    static_cast<std::uint32_t>(p[0]) << 16 | static_cast<std::uint32_t>(p[1]) << 8 | p[2];
            }
        return true;
    }

private:
    void draw()
    {
        const auto& g = *api_;
        g.clearColor(static_cast<float>((bg_ >> 16) & 0xFF) / 255.0f, static_cast<float>((bg_ >> 8) & 0xFF) / 255.0f,
                     static_cast<float>(bg_ & 0xFF) / 255.0f, 1.0f);
        g.clear(gl::kColorBufferBit);
        if (verts_.empty())
            return;
        const std::size_t vertsBytes = verts_.size() * sizeof(Vertex);
        constexpr int stride = static_cast<int>(sizeof(Vertex));
        const bool usingVbo = useVbo_ && vertsBytes <= kMaxVboBytesPerSlot;
        if (usingVbo)
        {
            vboIndex_ = (vboIndex_ + 1) % kVboSlots;
            g.bindBuffer(gl::kArrayBuffer, vbos_[vboIndex_]);
            if (vertsBytes > vboCap_[vboIndex_])
            {
                vboCap_[vboIndex_] = std::min(kMaxVboBytesPerSlot, std::max(vertsBytes, vboCap_[vboIndex_] * 2));
                g.bufferData(gl::kArrayBuffer, static_cast<std::ptrdiff_t>(vboCap_[vboIndex_]), nullptr, gl::kStreamDraw);
            }
            g.bufferSubData(gl::kArrayBuffer, 0, static_cast<std::ptrdiff_t>(vertsBytes), verts_.data());
            g.vertexAttribPointer(0, 2, gl::kFloat, 0, stride, reinterpret_cast<const void*>(offsetof(Vertex, x)));
            g.vertexAttribPointer(1, 2, gl::kFloat, 0, stride, reinterpret_cast<const void*>(offsetof(Vertex, u)));
            g.vertexAttribPointer(2, 4, gl::kFloat, 0, stride, reinterpret_cast<const void*>(offsetof(Vertex, lx)));
            g.vertexAttribPointer(3, 2, gl::kFloat, 0, stride, reinterpret_cast<const void*>(offsetof(Vertex, radius)));
            g.vertexAttribPointer(4, 4, gl::kUnsignedByte, 1, stride,
                                  reinterpret_cast<const void*>(offsetof(Vertex, rgba)));
        }
        else
        {
            if (g.bindBuffer)
                g.bindBuffer(gl::kArrayBuffer, 0);
            const auto* base = reinterpret_cast<const char*>(verts_.data());
            g.vertexAttribPointer(0, 2, gl::kFloat, 0, stride, base + offsetof(Vertex, x));
            g.vertexAttribPointer(1, 2, gl::kFloat, 0, stride, base + offsetof(Vertex, u));
            g.vertexAttribPointer(2, 4, gl::kFloat, 0, stride, base + offsetof(Vertex, lx));
            g.vertexAttribPointer(3, 2, gl::kFloat, 0, stride, base + offsetof(Vertex, radius));
            g.vertexAttribPointer(4, 4, gl::kUnsignedByte, 1, stride, base + offsetof(Vertex, rgba));
        }
        for (const auto& b : batches_)
        {
            if (b.count <= 0)
                continue;
            if (b.image != nullptr)
                upload(*b.image);
            g.drawArrays(gl::kTriangles, b.first, b.count);
        }
        if (usingVbo)
            g.bindBuffer(gl::kArrayBuffer, 0);
    }

    // Brings the image texture to `img`'s serial: nothing when it holds it, its dirty rectangles when it holds the
    // serial before (same pixels, same size), else the whole image. GLES2 has no unpack row length: rows that are not
    // contiguous go through a scratch copy.
    void upload(const Image& img)
    {
        const bool same = img.pixels == texPixels_ && img.width == texW_ && img.height == texH_;
        if (same && img.serial == texSerial_)
            return;
        const auto& g = *api_;
        g.activeTexture(gl::kTexture0 + 1);
        if (imageTex_ == 0)
        {
            g.genTextures(1, &imageTex_);
            g.bindTexture(gl::kTexture2D, imageTex_);
            g.texParameteri(gl::kTexture2D, gl::kTextureMinFilter, static_cast<int>(gl::kNearest));
            g.texParameteri(gl::kTexture2D, gl::kTextureMagFilter, static_cast<int>(gl::kNearest));
            g.texParameteri(gl::kTexture2D, gl::kTextureWrapS, static_cast<int>(gl::kClampToEdge));
            g.texParameteri(gl::kTexture2D, gl::kTextureWrapT, static_cast<int>(gl::kClampToEdge));
            texW_ = 0;
            texH_ = 0;
        }
        else
            g.bindTexture(gl::kTexture2D, imageTex_);
        g.pixelStorei(gl::kUnpackAlignment, 4);
        if (img.width != texW_ || img.height != texH_)
            g.texImage2D(gl::kTexture2D, 0, static_cast<int>(gl::kRgba), img.width, img.height, 0, gl::kRgba,
                         gl::kUnsignedByte, nullptr);
        const ImageRect whole {0, 0, img.width, img.height};
        const bool partial = same && img.serial == texSerial_ + 1 && ! img.dirty.empty();
        const std::span<const ImageRect> rects = partial ? img.dirty : std::span<const ImageRect>(&whole, 1);
        for (const auto& r : rects)
        {
            const int x = std::min<int>(r.x, img.width), y = std::min<int>(r.y, img.height);
            const int w = std::min<int>(r.w, img.width - x), h = std::min<int>(r.h, img.height - y);
            if (w <= 0 || h <= 0)
                continue;
            const std::uint32_t* src = img.pixels + static_cast<std::ptrdiff_t>(y) * img.stride + x;
            if (w != img.stride)
            {
                scratch_.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h));
                for (int row = 0; row < h; ++row)
                    std::memcpy(scratch_.data() + static_cast<std::ptrdiff_t>(row) * w,
                                src + static_cast<std::ptrdiff_t>(row) * img.stride,
                                static_cast<std::size_t>(w) * sizeof(std::uint32_t));
                src = scratch_.data();
            }
            g.texSubImage2D(gl::kTexture2D, 0, x, y, w, h, gl::kRgba, gl::kUnsignedByte, src);
        }
        g.pixelStorei(gl::kUnpackAlignment, 1);
        g.activeTexture(gl::kTexture0);
        texPixels_ = img.pixels;
        texW_ = img.width;
        texH_ = img.height;
        texSerial_ = img.serial;
    }

    bool fail(std::string& error, const std::string& what)
    {
        error = "gles2: " + what;
        return false;
    }

    unsigned shader(unsigned type, const char* src, std::string& error)
    {
        const auto& g = *api_;
        const unsigned s = g.createShader(type);
        g.shaderSource(s, 1, &src, nullptr);
        g.compileShader(s);
        int ok = 0;
        g.getShaderiv(s, gl::kCompileStatus, &ok);
        if (ok == 0)
        {
            char log[512] = "";
            g.getShaderInfoLog(s, sizeof log, nullptr, log);
            g.deleteShader(s);
            fail(error, std::string("shader compile: ") + log);
            return 0;
        }
        return s;
    }

    bool buildProgram(std::string& error)
    {
        const auto& g = *api_;
        const unsigned vs = shader(gl::kVertexShader, kVertexShader, error);
        const unsigned fs = vs != 0 ? shader(gl::kFragmentShader, kFragmentShader, error) : 0;
        if (fs == 0)
        {
            if (vs != 0)
                g.deleteShader(vs);
            return false;
        }
        program_ = g.createProgram();
        g.attachShader(program_, vs);
        g.attachShader(program_, fs);
        static const char* attribs[] = {"a_pos", "a_uv", "a_shape", "a_rs", "a_col"};
        for (unsigned i = 0; i < 5; ++i)
            g.bindAttribLocation(program_, i, attribs[i]);
        g.linkProgram(program_);
        g.deleteShader(vs); // flagged: freed with the program
        g.deleteShader(fs);
        int linked = 0;
        g.getProgramiv(program_, gl::kLinkStatus, &linked);
        if (linked == 0)
        {
            char log[512] = "";
            g.getProgramInfoLog(program_, sizeof log, nullptr, log);
            return fail(error, std::string("shader link: ") + log);
        }
        g.useProgram(program_);
        g.uniform2f(g.getUniformLocation(program_, "u_scale"), 2.0f / static_cast<float>(w_),
                    -2.0f / static_cast<float>(h_));
        g.uniform1i(g.getUniformLocation(program_, "u_atlas"), 0);
        g.uniform1i(g.getUniformLocation(program_, "u_image"), 1);
        for (unsigned i = 0; i < 5; ++i)
            g.enableVertexAttribArray(i);
        return true;
    }

    // The canvas background: the first command when it is a fill of the whole canvas, else black.
    static std::uint32_t background(const DrawList& list) noexcept
    {
        const auto cmds = list.commands();
        if (! cmds.empty() && cmds.front().op == DrawCmd::Op::Fill && cmds.front().rect.x <= 0 && cmds.front().rect.y <= 0)
            return cmds.front().argb;
        return 0;
    }

    void quad(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, float cx, float cy,
              float hw, float hh, float r, float sw, std::uint32_t argb)
    {
        const std::uint8_t c[4] = {static_cast<std::uint8_t>(argb >> 16), static_cast<std::uint8_t>(argb >> 8),
                                   static_cast<std::uint8_t>(argb), static_cast<std::uint8_t>(argb >> 24)};
        constexpr int kQuad = 6; // lint-ok: two triangles
        const float xs[kQuad] = {x0, x1, x0, x0, x1, x1}, ys[kQuad] = {y0, y0, y1, y1, y0, y1};
        const float us[kQuad] = {u0, u1, u0, u0, u1, u1}, vs[kQuad] = {v0, v0, v1, v1, v0, v1};
        for (int k = 0; k < kQuad; ++k)
            verts_.push_back({xs[k], ys[k], us[k], vs[k], xs[k] - cx, ys[k] - cy, hw, hh, r, sw,
                              {c[0], c[1], c[2], c[3]}, 0});
    }

    struct Batch
    {
        int first = 0, count = 0;
        const Image* image = nullptr; // the texture this batch's image quad samples
    };

    // A batch ends where an image starts (its texture is brought up to date before its draw).
    void cut(const Image* next)
    {
        const int at = static_cast<int>(verts_.size());
        if (batches_.empty() || at > batches_.back().first)
            batches_.push_back({at, 0, next});
        else
            batches_.back().image = next;
    }

    void build(const DrawList& list)
    {
        verts_.clear();
        batches_.clear();
        cut(nullptr);
        // The canvas at the atlas's scale (glyph metrics are surface pixels at that scale), centred like the soft path.
        const float s = atlas_.scale();
        const float ox = std::round((static_cast<float>(w_) - 1280.0f * s) * 0.5f); // lint-ok: the canvas size
        const float oy = std::round((static_cast<float>(h_) - 768.0f * s) * 0.5f);  // lint-ok: the canvas size
        const float aw = 1.0f / static_cast<float>(atlas_.width()), ah = 1.0f / static_cast<float>(atlas_.height());
        for (const auto& c : list.commands())
        {
            if (c.op == DrawCmd::Op::Image)
            {
                if (c.image == nullptr)
                    continue;
                cut(c.image);
                const float x0 = ox + c.rect.x * s, y0 = oy + c.rect.y * s;
                quad(x0, y0, x0 + c.rect.w * s, y0 + c.rect.h * s, 0, 0, 1, 1, 0, 0, 0, 0, 0, -1, c.argb);
                cut(nullptr);
                continue;
            }
            if (c.op == DrawCmd::Op::Text)
            {
                const auto text = list.textOf(c);
                const auto& m = atlas_.metrics(c.style);
                float pen = ox + c.rect.x * s;
                if (c.align != Align::Left)
                {
                    const float w = atlas_.measure(c.style, text);
                    pen -= c.align == Align::Centre ? w * 0.5f : w;
                }
                const float baseline = oy + c.rect.y * s + m.baselineBelowCentre();
                for (std::size_t i = 0; i < text.size();)
                {
                    const auto* g = atlas_.find(c.style, nextCodepoint(text, i));
                    if (g == nullptr)
                        continue;
                    if (g->w != 0)
                    {
                        const float gx = std::round(pen + g->left), gy = std::round(baseline + g->top);
                        const float gw = static_cast<float>(g->w), gh = static_cast<float>(g->h);
                        const float u0 = static_cast<float>(g->x) * aw, v0 = static_cast<float>(g->y) * ah;
                        quad(gx, gy, gx + gw, gy + gh, u0, v0, u0 + gw * aw, v0 + gh * ah, 0, 0, 0, 0, 0, 0, c.argb);
                    }
                    pen += g->advance;
                }
                continue;
            }
            const float x0 = ox + c.rect.x * s, y0 = oy + c.rect.y * s;
            const float hw = c.rect.w * s * 0.5f, hh = c.rect.h * s * 0.5f;
            const float cx = x0 + hw, cy = y0 + hh;
            const float sw = c.op == DrawCmd::Op::Stroke ? c.strokeWidth * s : 0.0f;
            const float r = std::min(c.radius * s, std::min(hw, hh));
            const float grow = sw * 0.5f + 1.0f; // room for the outline and the anti-aliased edge
            quad(x0 - grow, y0 - grow, x0 + 2 * hw + grow, y0 + 2 * hh + grow, -1, -1, -1, -1, cx, cy, hw, hh, r, sw,
                 c.argb);
        }
        for (std::size_t k = 0; k < batches_.size(); ++k)
            batches_[k].count =
                (k + 1 < batches_.size() ? batches_[k + 1].first : static_cast<int>(verts_.size())) - batches_[k].first;
    }

    hal::RenderSurface& surface_;
    const GlyphAtlas& atlas_;
    const hal::Gles2Api* api_ = nullptr;
    int w_ = 0, h_ = 0;
    unsigned program_ = 0, atlasTex_ = 0, imageTex_ = 0;
    unsigned vbos_[kVboSlots] {};
    std::size_t vboCap_[kVboSlots] {};
    std::size_t vboIndex_ = 0;
    bool useVbo_ = false;
    std::vector<Vertex> verts_;
    std::vector<Batch> batches_;
    const std::uint32_t* texPixels_ = nullptr; // what the image texture holds
    std::uint16_t texW_ = 1, texH_ = 1;
    std::uint64_t texSerial_ = 0;
    std::vector<std::uint32_t> scratch_;
    std::uint32_t bg_ = 0;
    std::string info_;
    FrameDamage damage_;
};
} // namespace

std::unique_ptr<Renderer> makeGlesRenderer(hal::RenderSurface& surface, const GlyphAtlas& atlas, std::string& error)
{
    if (! atlas.loaded())
    {
        error = "gles2: the glyph atlas is not loaded";
        return nullptr;
    }
    auto r = std::make_unique<GlesRenderer>(surface, atlas);
    if (! r->init(error))
        return nullptr;
    return r;
}
} // namespace gui
