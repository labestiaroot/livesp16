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
#include <utility>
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
constexpr std::size_t kMaxIndexedQuads = 16383u;          // 16383 * 4 = 65532 <= 65535 (uint16_t index cap)
constexpr std::size_t kVertsPerQuad = 4u;
constexpr std::size_t kIndicesPerQuad = 6u; // lint-ok: two triangles per quad

// Compact 36-byte vertex shared across all 4 branchless programs:
// - loc 0 (a_pos):   x, y (surface pixels)
// - loc 1 (a_uv / a_shape): a0..a3 (u, v, 0, 0 for Glyph/Image; lx, ly, hw, hh for Rounded)
// - loc 2 (a_rs):    a4, a5 (radius, strokeW for Rounded)
// - loc 3 (a_col):   rgba[4] (0..255 straight alpha)
struct Vertex
{
    float x, y;
    float a0, a1, a2, a3;
    float a4, a5;
    std::uint8_t rgba[4];
};
static_assert(sizeof(Vertex) == 36);

// 4 branchless shader programs (zero fragment `if` branches) for Vivante GC2000 ALU efficiency:
// 1) Solid: flat fill rects (radius <= 0, no texture, no SDF).
constexpr const char* kSolidVertexShader = R"(
attribute vec2 a_pos; attribute vec4 a_col;
uniform vec2 u_scale;
varying vec4 v_col;
void main() {
  gl_Position = vec4(a_pos * u_scale + vec2(-1.0, 1.0), 0.0, 1.0);
  v_col = a_col;
})";
constexpr const char* kSolidFragmentShader = R"(
precision mediump float;
varying vec4 v_col;
void main() {
  gl_FragColor = v_col;
})";

// 2 & 3) Textured vertex shader shared by Glyph (u_atlas) and Image (u_image).
constexpr const char* kTexVertexShader = R"(
attribute vec2 a_pos; attribute vec2 a_uv; attribute vec4 a_col;
uniform vec2 u_scale;
varying vec2 v_uv; varying vec4 v_col;
void main() {
  gl_Position = vec4(a_pos * u_scale + vec2(-1.0, 1.0), 0.0, 1.0);
  v_uv = a_uv; v_col = a_col;
})";
constexpr const char* kGlyphFragmentShader = R"(
precision mediump float;
uniform sampler2D u_atlas;
varying vec2 v_uv; varying vec4 v_col;
void main() {
  float a = texture2D(u_atlas, v_uv).a;
  gl_FragColor = vec4(v_col.rgb, v_col.a * a);
})";
// The image texture holds 0xAARRGGBB words as RGBA bytes (little-endian: B, G, R, A): .bgra gives the colour back.
constexpr const char* kImageFragmentShader = R"(
precision mediump float;
uniform sampler2D u_image;
varying vec2 v_uv; varying vec4 v_col;
void main() {
  vec4 px = texture2D(u_image, v_uv).bgra;
  gl_FragColor = vec4(px.rgb, px.a * v_col.a);
})";

// 4) Rounded: branchless rounded-box SDF for rounded fills (strokeW == 0) and strokes (strokeW > 0).
constexpr const char* kRoundedVertexShader = R"(
attribute vec2 a_pos; attribute vec4 a_shape; attribute vec2 a_rs; attribute vec4 a_col;
uniform vec2 u_scale;
varying vec4 v_shape; varying vec2 v_rs; varying vec4 v_col;
void main() {
  gl_Position = vec4(a_pos * u_scale + vec2(-1.0, 1.0), 0.0, 1.0);
  v_shape = a_shape; v_rs = a_rs; v_col = a_col;
})";
constexpr const char* kRoundedFragmentShader = R"(
precision mediump float;
varying vec4 v_shape; varying vec2 v_rs; varying vec4 v_col;
void main() {
  vec2 q = abs(v_shape.xy) - (v_shape.zw - vec2(v_rs.x));
  float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - v_rs.x;
  float sd = mix(d, abs(d) - 0.5 * v_rs.y, step(0.00001, v_rs.y));
  float a = clamp(0.5 - sd, 0.0, 1.0);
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
            if (useIbo_ && ibo_ != 0)
                api_->deleteBuffers(1, &ibo_);
            unsigned texs[2]{};
            int ntex = 0;
            if (atlasTex_ != 0)
                texs[ntex++] = atlasTex_;
            if (imageTex_ != 0)
                texs[ntex++] = imageTex_;
            if (ntex > 0)
                api_->deleteTextures(ntex, texs);
            for (const unsigned prog : {progSolid_, progRounded_, progGlyph_, progImage_})
                if (prog != 0)
                    api_->deleteProgram(prog);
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
        if (! buildPrograms(error))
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
        scissorEnabled_ = false;
        g.enable(gl::kBlend);
        g.blendFunc(gl::kSrcAlpha, gl::kOneMinusSrcAlpha);
        blendEnabled_ = true;
        verts_.reserve(16384);
        fallbackVerts_.reserve(16384); // zero per-frame allocation: never reserve inside draw()
        batches_.reserve(16);
        presentRects_.reserve(DamageTracker::kMaxRects);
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
        if (useVbo_ && g.genBuffers != nullptr && g.bindBuffer != nullptr && g.bufferData != nullptr &&
            g.drawElements != nullptr)
        {
            g.genBuffers(1, &ibo_);
            if (ibo_ != 0)
            {
                std::vector<std::uint16_t> indices(kMaxIndexedQuads * kIndicesPerQuad);
                for (std::size_t q = 0; q < kMaxIndexedQuads; ++q)
                {
                    const auto base = static_cast<std::uint16_t>(q * kVertsPerQuad);
                    const std::size_t idx = q * kIndicesPerQuad;
                    indices[idx + 0] = static_cast<std::uint16_t>(base + 0);
                    indices[idx + 1] = static_cast<std::uint16_t>(base + 1);
                    indices[idx + 2] = static_cast<std::uint16_t>(base + 2);
                    indices[idx + 3] = static_cast<std::uint16_t>(base + 2);
                    indices[idx + 4] = static_cast<std::uint16_t>(base + 1);
                    indices[idx + 5] = static_cast<std::uint16_t>(base + 3);
                }
                g.bindBuffer(gl::kElementArrayBuffer, ibo_);
                g.bufferData(gl::kElementArrayBuffer,
                             static_cast<std::ptrdiff_t>(indices.size() * sizeof(std::uint16_t)), indices.data(),
                             gl::kStaticDraw);
                g.bindBuffer(gl::kElementArrayBuffer, 0);
                useIbo_ = true;
            }
        }
        const auto* renderer = reinterpret_cast<const char*>(g.getString(gl::kRenderer));
        const auto* version = reinterpret_cast<const char*>(g.getString(gl::kVersion));
        char info[384];
        std::snprintf(info, sizeof info, "gles2 surface %dx%d atlas %.3f GL_RENDERER=%s GL_VERSION=%s%s%s", w_, h_,
                      static_cast<double>(atlas_.scale()), renderer != nullptr ? renderer : "?",
                      version != nullptr ? version : "?", useVbo_ ? " vbo=3" : " vbo=off",
                      useIbo_ ? " ibo=on" : " ibo=off");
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
        const auto kind = damage_.compute(list, w_, h_);
        if (kind == FrameDamage::Kind::None)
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
        // EGL window surfaces swap back buffers whose age is unknown (GlesRenderer.h), so partial scissor redraws are
        // only safe when the surface preserves back-buffer contents; otherwise redraw the full surface safely while
        // forwarding damage rects to present().
        const IRect* clip = nullptr;
        IRect dirtyBounds{};
        presentRects_.clear();
        if (kind == FrameDamage::Kind::Partial)
        {
            for (const auto& r : damage_.rects())
            {
                dirtyBounds = unite(dirtyBounds, r);
                presentRects_.push_back({r.x0, r.y0, r.x1 - r.x0, r.y1 - r.y0});
            }
            if (preservesBackBuffer_ && ! dirtyBounds.empty())
                clip = &dirtyBounds;
        }
        draw(clip);
        const double b = nowMs();
        surface_.present(presentRects_); // waits for vsync where the platform does
        t.damagedPixels = clip != nullptr ? dirtyBounds.area() : static_cast<long>(w_) * h_;
        t.rasterMs = b - a;
        t.presentMs = nowMs() - b;
        return true;
    }

    bool readPixels(std::vector<std::uint32_t>& out) override
    {
        if (! surface_.makeCurrent())
            return false;
        // After the swap the back buffer is undefined: draw the last frame again in full (scissor off) and read that.
        draw(nullptr);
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
    enum class BatchKind : std::uint8_t
    {
        Solid,
        Rounded,
        Glyph,
        Image
    };

    struct Batch
    {
        BatchKind kind = BatchKind::Solid;
        bool blend = true;
        int firstQuad = 0;
        int quadCount = 0;
        const gui::Image* image = nullptr; // the texture this batch's image quad samples
    };

    unsigned programFor(BatchKind kind) const noexcept
    {
        switch (kind)
        {
        case BatchKind::Solid:
            return progSolid_;
        case BatchKind::Rounded:
            return progRounded_;
        case BatchKind::Glyph:
            return progGlyph_;
        case BatchKind::Image:
            return progImage_;
        }
        return progSolid_;
    }

    void setScissor(const IRect* clip)
    {
        const auto& g = *api_;
        if (clip != nullptr && ! clip->empty())
        {
            if (! scissorEnabled_)
            {
                g.enable(gl::kScissorTest);
                scissorEnabled_ = true;
            }
            g.scissor(clip->x0, h_ - clip->y1, clip->x1 - clip->x0, clip->y1 - clip->y0);
        }
        else if (scissorEnabled_)
        {
            g.disable(gl::kScissorTest);
            scissorEnabled_ = false;
        }
    }

    void bindAttribPointers(const char* base)
    {
        const auto& g = *api_;
        constexpr int stride = static_cast<int>(sizeof(Vertex));
        g.vertexAttribPointer(0, 2, gl::kFloat, 0, stride, base + offsetof(Vertex, x));
        g.vertexAttribPointer(1, 4, gl::kFloat, 0, stride, base + offsetof(Vertex, a0));
        g.vertexAttribPointer(2, 2, gl::kFloat, 0, stride, base + offsetof(Vertex, a4));
        g.vertexAttribPointer(3, 4, gl::kUnsignedByte, 1, stride, base + offsetof(Vertex, rgba));
    }

    void draw(const IRect* clip)
    {
        const auto& g = *api_;
        setScissor(clip);
        g.clearColor(static_cast<float>((bg_ >> 16) & 0xFF) / 255.0f, static_cast<float>((bg_ >> 8) & 0xFF) / 255.0f,
                     static_cast<float>(bg_ & 0xFF) / 255.0f, 1.0f);
        g.clear(gl::kColorBufferBit);
        if (verts_.empty())
        {
            setScissor(nullptr);
            return;
        }
        const std::size_t vertsPerQuad = useIbo_ ? kVertsPerQuad : kIndicesPerQuad;
        const std::size_t totalQuads = verts_.size() / vertsPerQuad;
        const std::size_t vertsBytes = verts_.size() * sizeof(Vertex);
        const bool usingVbo =
            useVbo_ && vertsBytes <= kMaxVboBytesPerSlot && (! useIbo_ || totalQuads <= kMaxIndexedQuads);
        if (usingVbo)
        {
            vboIndex_ = (vboIndex_ + 1) % kVboSlots;
            g.bindBuffer(gl::kArrayBuffer, vbos_[vboIndex_]);
            if (vertsBytes > vboCap_[vboIndex_])
            {
                vboCap_[vboIndex_] = std::min(kMaxVboBytesPerSlot, std::max(vertsBytes, vboCap_[vboIndex_] * 2));
                g.bufferData(gl::kArrayBuffer, static_cast<std::ptrdiff_t>(vboCap_[vboIndex_]), nullptr,
                             gl::kStreamDraw);
            }
            g.bufferSubData(gl::kArrayBuffer, 0, static_cast<std::ptrdiff_t>(vertsBytes), verts_.data());
            bindAttribPointers(nullptr);
            if (useIbo_)
                g.bindBuffer(gl::kElementArrayBuffer, ibo_);
        }
        else
        {
            if (g.bindBuffer)
            {
                g.bindBuffer(gl::kArrayBuffer, 0);
                if (useIbo_)
                    g.bindBuffer(gl::kElementArrayBuffer, 0);
            }
            const Vertex* clientData = verts_.data();
            if (useIbo_)
            {
                fallbackVerts_.clear();
                for (std::size_t q = 0; q < totalQuads; ++q)
                {
                    const Vertex* v = &verts_[q * kVertsPerQuad];
                    fallbackVerts_.push_back(v[0]);
                    fallbackVerts_.push_back(v[1]);
                    fallbackVerts_.push_back(v[2]);
                    fallbackVerts_.push_back(v[2]);
                    fallbackVerts_.push_back(v[1]);
                    fallbackVerts_.push_back(v[3]);
                }
                clientData = fallbackVerts_.data();
            }
            bindAttribPointers(reinterpret_cast<const char*>(clientData));
        }

        const bool indexedDraw = usingVbo && useIbo_;
        for (const auto& b : batches_)
        {
            if (b.quadCount <= 0)
                continue;
            if (b.image != nullptr)
                upload(*b.image);
            const unsigned prog = programFor(b.kind);
            if (prog != boundProgram_)
            {
                g.useProgram(prog);
                boundProgram_ = prog;
            }
            if (b.blend != blendEnabled_)
            {
                if (b.blend)
                    g.enable(gl::kBlend);
                else
                    g.disable(gl::kBlend);
                blendEnabled_ = b.blend;
            }
            if (indexedDraw)
            {
                const auto byteOffset =
                    static_cast<std::uintptr_t>(b.firstQuad) * kIndicesPerQuad * sizeof(std::uint16_t);
                g.drawElements(gl::kTriangles, b.quadCount * static_cast<int>(kIndicesPerQuad), gl::kUnsignedShort,
                               reinterpret_cast<const void*>(byteOffset));
            }
            else
            {
                g.drawArrays(gl::kTriangles, b.firstQuad * static_cast<int>(kIndicesPerQuad),
                             b.quadCount * static_cast<int>(kIndicesPerQuad));
            }
        }
        if (usingVbo)
        {
            g.bindBuffer(gl::kArrayBuffer, 0);
            if (useIbo_)
                g.bindBuffer(gl::kElementArrayBuffer, 0);
        }
        if (! blendEnabled_)
        {
            g.enable(gl::kBlend);
            blendEnabled_ = true;
        }
        setScissor(nullptr);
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
        const ImageRect whole{0, 0, img.width, img.height};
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

    unsigned linkProgram(unsigned vs, unsigned fs, std::span<const std::pair<unsigned, const char*>> attribs,
                         std::string& error)
    {
        const auto& g = *api_;
        const unsigned prog = g.createProgram();
        g.attachShader(prog, vs);
        g.attachShader(prog, fs);
        for (const auto& [loc, attribName] : attribs)
            g.bindAttribLocation(prog, loc, attribName);
        g.linkProgram(prog);
        int linked = 0;
        g.getProgramiv(prog, gl::kLinkStatus, &linked);
        if (linked == 0)
        {
            char log[512] = "";
            g.getProgramInfoLog(prog, sizeof log, nullptr, log);
            g.deleteProgram(prog);
            fail(error, std::string("shader link: ") + log);
            return 0;
        }
        return prog;
    }

    bool buildPrograms(std::string& error)
    {
        const auto& g = *api_;
        const float scaleX = 2.0f / static_cast<float>(w_);
        const float scaleY = -2.0f / static_cast<float>(h_);

        auto buildOne = [&](const char* vsSrc, const char* fsSrc,
                            std::span<const std::pair<unsigned, const char*>> attribs, unsigned& outProg) -> bool
        {
            const unsigned vs = shader(gl::kVertexShader, vsSrc, error);
            const unsigned fs = vs != 0 ? shader(gl::kFragmentShader, fsSrc, error) : 0;
            if (fs == 0)
            {
                if (vs != 0)
                    g.deleteShader(vs);
                return false;
            }
            outProg = linkProgram(vs, fs, attribs, error);
            g.deleteShader(vs);
            g.deleteShader(fs);
            if (outProg == 0)
                return false;
            g.useProgram(outProg);
            g.uniform2f(g.getUniformLocation(outProg, "u_scale"), scaleX, scaleY);
            return true;
        };

        const std::pair<unsigned, const char*> solidAttribs[] = {{0u, "a_pos"}, {3u, "a_col"}};
        if (! buildOne(kSolidVertexShader, kSolidFragmentShader, solidAttribs, progSolid_))
            return false;

        const std::pair<unsigned, const char*> roundedAttribs[] = {
            {0u, "a_pos"}, {1u, "a_shape"}, {2u, "a_rs"}, {3u, "a_col"}};
        if (! buildOne(kRoundedVertexShader, kRoundedFragmentShader, roundedAttribs, progRounded_))
            return false;

        // Share kTexVertexShader between Glyph and Image to avoid an extra shader compilation on GC2000.
        const unsigned vsTex = shader(gl::kVertexShader, kTexVertexShader, error);
        const unsigned fsGlyph = vsTex != 0 ? shader(gl::kFragmentShader, kGlyphFragmentShader, error) : 0;
        if (fsGlyph == 0)
        {
            if (vsTex != 0)
                g.deleteShader(vsTex);
            return false;
        }
        const std::pair<unsigned, const char*> texAttribs[] = {{0u, "a_pos"}, {1u, "a_uv"}, {3u, "a_col"}};
        progGlyph_ = linkProgram(vsTex, fsGlyph, texAttribs, error);
        g.deleteShader(fsGlyph);
        if (progGlyph_ == 0)
        {
            g.deleteShader(vsTex);
            return false;
        }
        g.useProgram(progGlyph_);
        g.uniform2f(g.getUniformLocation(progGlyph_, "u_scale"), scaleX, scaleY);
        g.uniform1i(g.getUniformLocation(progGlyph_, "u_atlas"), 0);

        const unsigned fsImage = shader(gl::kFragmentShader, kImageFragmentShader, error);
        if (fsImage == 0)
        {
            g.deleteShader(vsTex);
            return false;
        }
        progImage_ = linkProgram(vsTex, fsImage, texAttribs, error);
        g.deleteShader(vsTex);
        g.deleteShader(fsImage);
        if (progImage_ == 0)
            return false;
        g.useProgram(progImage_);
        g.uniform2f(g.getUniformLocation(progImage_, "u_scale"), scaleX, scaleY);
        g.uniform1i(g.getUniformLocation(progImage_, "u_image"), 1);
        boundProgram_ = progImage_;

        for (unsigned i = 0; i < 4; ++i)
            g.enableVertexAttribArray(i);
        return true;
    }

    // The canvas background: the first command when it is a fill of the whole canvas, else black.
    static std::uint32_t background(const DrawList& list) noexcept
    {
        const auto cmds = list.commands();
        if (! cmds.empty() && cmds.front().op == DrawCmd::Op::Fill && cmds.front().rect.x <= 0 &&
            cmds.front().rect.y <= 0)
            return cmds.front().argb;
        return 0;
    }

    void emitQuad(const Vertex& tl, const Vertex& tr, const Vertex& bl, const Vertex& br)
    {
        if (useIbo_)
        {
            verts_.push_back(tl);
            verts_.push_back(tr);
            verts_.push_back(bl);
            verts_.push_back(br);
        }
        else
        {
            verts_.push_back(tl);
            verts_.push_back(tr);
            verts_.push_back(bl);
            verts_.push_back(bl);
            verts_.push_back(tr);
            verts_.push_back(br);
        }
    }

    void emitSolidQuad(float x0, float y0, float x1, float y1, std::uint32_t argb)
    {
        const std::uint8_t c0 = static_cast<std::uint8_t>(argb >> 16);
        const std::uint8_t c1 = static_cast<std::uint8_t>(argb >> 8);
        const std::uint8_t c2 = static_cast<std::uint8_t>(argb);
        const std::uint8_t c3 = static_cast<std::uint8_t>(argb >> 24);
        emitQuad({x0, y0, 0, 0, 0, 0, 0, 0, {c0, c1, c2, c3}}, {x1, y0, 0, 0, 0, 0, 0, 0, {c0, c1, c2, c3}},
                 {x0, y1, 0, 0, 0, 0, 0, 0, {c0, c1, c2, c3}}, {x1, y1, 0, 0, 0, 0, 0, 0, {c0, c1, c2, c3}});
    }

    void emitTexQuad(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, std::uint32_t argb)
    {
        const std::uint8_t c0 = static_cast<std::uint8_t>(argb >> 16);
        const std::uint8_t c1 = static_cast<std::uint8_t>(argb >> 8);
        const std::uint8_t c2 = static_cast<std::uint8_t>(argb);
        const std::uint8_t c3 = static_cast<std::uint8_t>(argb >> 24);
        emitQuad({x0, y0, u0, v0, 0, 0, 0, 0, {c0, c1, c2, c3}}, {x1, y0, u1, v0, 0, 0, 0, 0, {c0, c1, c2, c3}},
                 {x0, y1, u0, v1, 0, 0, 0, 0, {c0, c1, c2, c3}}, {x1, y1, u1, v1, 0, 0, 0, 0, {c0, c1, c2, c3}});
    }

    void emitRoundedQuad(float x0, float y0, float x1, float y1, float cx, float cy, float hw, float hh, float r,
                         float sw, std::uint32_t argb)
    {
        const std::uint8_t c0 = static_cast<std::uint8_t>(argb >> 16);
        const std::uint8_t c1 = static_cast<std::uint8_t>(argb >> 8);
        const std::uint8_t c2 = static_cast<std::uint8_t>(argb);
        const std::uint8_t c3 = static_cast<std::uint8_t>(argb >> 24);
        emitQuad({x0, y0, x0 - cx, y0 - cy, hw, hh, r, sw, {c0, c1, c2, c3}},
                 {x1, y0, x1 - cx, y0 - cy, hw, hh, r, sw, {c0, c1, c2, c3}},
                 {x0, y1, x0 - cx, y1 - cy, hw, hh, r, sw, {c0, c1, c2, c3}},
                 {x1, y1, x1 - cx, y1 - cy, hw, hh, r, sw, {c0, c1, c2, c3}});
    }

    void ensureBatch(BatchKind kind, bool blend, const gui::Image* image)
    {
        const std::size_t vertsPerQuad = useIbo_ ? kVertsPerQuad : kIndicesPerQuad;
        const int q = static_cast<int>(verts_.size() / vertsPerQuad);
        if (! batches_.empty())
        {
            auto& back = batches_.back();
            if (back.kind == kind && back.blend == blend && back.image == image)
                return;
            back.quadCount = q - back.firstQuad;
            if (back.quadCount == 0)
            {
                back.kind = kind;
                back.blend = blend;
                back.image = image;
                return;
            }
        }
        batches_.push_back({kind, blend, q, 0, image});
    }

    void build(const DrawList& list)
    {
        verts_.clear();
        batches_.clear();
        // The canvas at the atlas's scale (glyph metrics are surface pixels at that scale), centred like the soft path.
        const float s = atlas_.scale();
        const float ox = std::round((static_cast<float>(w_) - 1280.0f * s) * 0.5f); // lint-ok: the canvas size
        const float oy = std::round((static_cast<float>(h_) - 768.0f * s) * 0.5f);  // lint-ok: the canvas size
        const float aw = 1.0f / static_cast<float>(atlas_.width()), ah = 1.0f / static_cast<float>(atlas_.height());
        for (const auto& c : list.commands())
        {
            const bool hasClip = c.clip.w > 0.0f && c.clip.h > 0.0f;
            const float cl0 = hasClip ? ox + c.clip.x * s : 0.0f;
            const float ct0 = hasClip ? oy + c.clip.y * s : 0.0f;
            const float cr0 = hasClip ? ox + c.clip.right() * s : 0.0f;
            const float cb0 = hasClip ? oy + c.clip.bottom() * s : 0.0f;
            if (c.op == DrawCmd::Op::Image)
            {
                if (c.image == nullptr || c.rect.w <= 0.0f || c.rect.h <= 0.0f)
                    continue;
                const float x0 = ox + c.rect.x * s, y0 = oy + c.rect.y * s;
                const float iw = c.rect.w * s, ih = c.rect.h * s;
                const float x1 = x0 + iw, y1 = y0 + ih;
                if (hasClip)
                {
                    const float qx0 = std::max(x0, cl0);
                    const float qy0 = std::max(y0, ct0);
                    const float qx1 = std::min(x1, cr0);
                    const float qy1 = std::min(y1, cb0);
                    if (qx1 <= qx0 || qy1 <= qy0)
                        continue;
                    const float invW = 1.0f / iw, invH = 1.0f / ih;
                    const float u0 = (qx0 - x0) * invW, v0 = (qy0 - y0) * invH;
                    const float u1 = (qx1 - x0) * invW, v1 = (qy1 - y0) * invH;
                    ensureBatch(BatchKind::Image, true, c.image);
                    emitTexQuad(qx0, qy0, qx1, qy1, u0, v0, u1, v1, c.argb);
                }
                else
                {
                    ensureBatch(BatchKind::Image, true, c.image);
                    emitTexQuad(x0, y0, x1, y1, 0, 0, 1, 1, c.argb);
                }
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
                    if (g->w != 0 && g->h != 0)
                    {
                        const float gx = std::round(pen + g->left), gy = std::round(baseline + g->top);
                        const float gw = static_cast<float>(g->w), gh = static_cast<float>(g->h);
                        const float u0 = static_cast<float>(g->x) * aw, v0 = static_cast<float>(g->y) * ah;
                        const float u1 = u0 + gw * aw, v1 = v0 + gh * ah;
                        if (hasClip)
                        {
                            const float qx0 = std::max(gx, cl0);
                            const float qy0 = std::max(gy, ct0);
                            const float qx1 = std::min(gx + gw, cr0);
                            const float qy1 = std::min(gy + gh, cb0);
                            if (qx1 > qx0 && qy1 > qy0)
                            {
                                const float invW = 1.0f / gw;
                                const float invH = 1.0f / gh;
                                const float nu0 = u0 + (u1 - u0) * ((qx0 - gx) * invW);
                                const float nv0 = v0 + (v1 - v0) * ((qy0 - gy) * invH);
                                const float nu1 = u0 + (u1 - u0) * ((qx1 - gx) * invW);
                                const float nv1 = v0 + (v1 - v0) * ((qy1 - gy) * invH);
                                ensureBatch(BatchKind::Glyph, true, nullptr);
                                emitTexQuad(qx0, qy0, qx1, qy1, nu0, nv0, nu1, nv1, c.argb);
                            }
                        }
                        else
                        {
                            ensureBatch(BatchKind::Glyph, true, nullptr);
                            emitTexQuad(gx, gy, gx + gw, gy + gh, u0, v0, u1, v1, c.argb);
                        }
                    }
                    pen += g->advance;
                }
                continue;
            }
            if (c.rect.w <= 0.0f || c.rect.h <= 0.0f)
                continue;
            const float x0 = ox + c.rect.x * s, y0 = oy + c.rect.y * s;
            const float sw = c.op == DrawCmd::Op::Stroke ? c.strokeWidth * s : 0.0f;
            const float hw = c.rect.w * s * 0.5f, hh = c.rect.h * s * 0.5f;
            const float r = std::min(c.radius * s, std::min(hw, hh));
            if (c.op == DrawCmd::Op::Fill && r <= 0.0f)
            {
                float qx0 = x0, qy0 = y0, qx1 = x0 + 2.0f * hw, qy1 = y0 + 2.0f * hh;
                if (hasClip)
                {
                    qx0 = std::max(qx0, cl0);
                    qy0 = std::max(qy0, ct0);
                    qx1 = std::min(qx1, cr0);
                    qy1 = std::min(qy1, cb0);
                    if (qx1 <= qx0 || qy1 <= qy0)
                        continue;
                }
                const bool opaque = (c.argb >> 24) == 0xFFu;
                ensureBatch(BatchKind::Solid, ! opaque, nullptr);
                emitSolidQuad(qx0, qy0, qx1, qy1, c.argb);
                continue;
            }
            const float cx = x0 + hw, cy = y0 + hh;
            const float grow = sw * 0.5f + 1.0f; // room for the outline and the anti-aliased edge
            float qx0 = x0 - grow, qy0 = y0 - grow, qx1 = x0 + 2.0f * hw + grow, qy1 = y0 + 2.0f * hh + grow;
            if (hasClip)
            {
                qx0 = std::max(qx0, cl0);
                qy0 = std::max(qy0, ct0);
                qx1 = std::min(qx1, cr0);
                qy1 = std::min(qy1, cb0);
                if (qx1 <= qx0 || qy1 <= qy0)
                    continue;
            }
            ensureBatch(BatchKind::Rounded, true, nullptr);
            emitRoundedQuad(qx0, qy0, qx1, qy1, cx, cy, hw, hh, r, sw, c.argb);
        }
        if (! batches_.empty())
        {
            const std::size_t vertsPerQuad = useIbo_ ? kVertsPerQuad : kIndicesPerQuad;
            const int q = static_cast<int>(verts_.size() / vertsPerQuad);
            batches_.back().quadCount = q - batches_.back().firstQuad;
            if (batches_.back().quadCount == 0)
                batches_.pop_back();
        }
    }

    hal::RenderSurface& surface_;
    const GlyphAtlas& atlas_;
    const hal::Gles2Api* api_ = nullptr;
    int w_ = 0, h_ = 0;
    unsigned progSolid_ = 0, progRounded_ = 0, progGlyph_ = 0, progImage_ = 0;
    unsigned atlasTex_ = 0, imageTex_ = 0;
    unsigned boundProgram_ = 0;
    bool blendEnabled_ = true;
    bool scissorEnabled_ = false;
    bool preservesBackBuffer_ = false;
    unsigned vbos_[kVboSlots]{};
    std::size_t vboCap_[kVboSlots]{};
    std::size_t vboIndex_ = 0;
    unsigned ibo_ = 0;
    bool useVbo_ = false;
    bool useIbo_ = false;
    std::vector<Vertex> verts_;
    std::vector<Vertex> fallbackVerts_;
    std::vector<Batch> batches_;
    std::vector<hal::Rect> presentRects_;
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
