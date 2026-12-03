// GlesRenderer VBO ring, static IBO, 4-program batching, blend state, and fallback tests: exercises
// gui::makeGlesRenderer against a mock hal::RenderSurface and hal::Gles2Api table (no real GPU / X display needed).
#include "unit/gui/RenderFixtures.h"

#include "gui/render/GlesRenderer.h"
#include "hal/Display.h"
#include "hal/Gles2.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace
{
struct MockGlesState
{
    std::vector<unsigned> genBufferIds {101u, 102u, 103u};
    unsigned genIboId = 201u;
    int genBuffersCalls = 0;
    int lastGenBuffersCount = 0;
    std::vector<int> genBuffersCounts;
    int deleteBuffersCalls = 0;
    std::vector<unsigned> deletedBuffers;
    int deleteTexturesCalls = 0;
    std::vector<unsigned> createdPrograms;
    std::vector<unsigned> deletedPrograms;
    int deleteProgramCalls = 0;

    unsigned boundArrayBuffer = 0;
    unsigned boundElementArrayBuffer = 0;
    unsigned boundProgram = 0;
    bool blendEnabled = false;
    bool scissorEnabled = false;

    std::vector<unsigned> bindBufferHistory;
    std::vector<unsigned> bindElementBufferHistory;
    std::vector<unsigned> useProgramHistory;
    std::vector<bool> blendHistory;

    struct BufferDataCall
    {
        unsigned target = 0;
        unsigned buffer = 0;
        std::ptrdiff_t size = 0;
        bool dataIsNull = false;
        unsigned usage = 0;
    };
    std::vector<BufferDataCall> bufferDataCalls;

    struct BufferSubDataCall
    {
        unsigned target = 0;
        unsigned buffer = 0;
        std::ptrdiff_t offset = 0;
        std::ptrdiff_t size = 0;
    };
    std::vector<BufferSubDataCall> bufferSubDataCalls;

    struct DrawCall
    {
        bool indexed = false;
        unsigned mode = 0;
        unsigned boundBuffer = 0;
        unsigned boundElementBuffer = 0;
        unsigned program = 0;
        bool blendEnabled = false;
        int count = 0;
        unsigned indexType = 0;
        const void* indicesPtr = nullptr;
        const void* attrib0Ptr = nullptr;
    };
    std::vector<DrawCall> drawCalls;

    const void* attribPtrs[8] {};
    unsigned nextShader = 1;
    unsigned nextProgram = 10;
    unsigned nextTex = 50;
};

MockGlesState* g_state = nullptr;

struct ScopedState
{
    explicit ScopedState(MockGlesState& s) noexcept { g_state = &s; }
    ~ScopedState() { g_state = nullptr; }
    ScopedState(const ScopedState&) = delete;
    ScopedState& operator= (const ScopedState&) = delete;
};

void mockActiveTexture(unsigned) {}
void mockAttachShader(unsigned, unsigned) {}
void mockBindAttribLocation(unsigned, unsigned, const char*) {}
void mockBindBuffer(unsigned target, unsigned buffer)
{
    if (g_state == nullptr)
        return;
    if (target == hal::gl::kArrayBuffer)
    {
        g_state->boundArrayBuffer = buffer;
        g_state->bindBufferHistory.push_back(buffer);
    }
    else if (target == hal::gl::kElementArrayBuffer)
    {
        g_state->boundElementArrayBuffer = buffer;
        g_state->bindElementBufferHistory.push_back(buffer);
    }
}
void mockBindFramebuffer(unsigned, unsigned) {}
void mockBindTexture(unsigned, unsigned) {}
void mockBlendFunc(unsigned, unsigned) {}
void mockBufferData(unsigned target, std::ptrdiff_t size, const void* data, unsigned usage)
{
    if (g_state == nullptr)
        return;
    if (target == hal::gl::kArrayBuffer)
        g_state->bufferDataCalls.push_back({target, g_state->boundArrayBuffer, size, data == nullptr, usage});
    else if (target == hal::gl::kElementArrayBuffer)
        g_state->bufferDataCalls.push_back({target, g_state->boundElementArrayBuffer, size, data == nullptr, usage});
}
void mockBufferSubData(unsigned target, std::ptrdiff_t offset, std::ptrdiff_t size, const void*)
{
    if (g_state == nullptr)
        return;
    if (target == hal::gl::kArrayBuffer)
        g_state->bufferSubDataCalls.push_back({target, g_state->boundArrayBuffer, offset, size});
    else if (target == hal::gl::kElementArrayBuffer)
        g_state->bufferSubDataCalls.push_back({target, g_state->boundElementArrayBuffer, offset, size});
}
void mockClear(unsigned) {}
void mockClearColor(float, float, float, float) {}
void mockCompileShader(unsigned) {}
unsigned mockCreateProgram()
{
    if (g_state == nullptr)
        return 1u;
    const unsigned id = g_state->nextProgram++;
    g_state->createdPrograms.push_back(id);
    return id;
}
unsigned mockCreateShader(unsigned) { return g_state != nullptr ? g_state->nextShader++ : 1u; }
void mockDeleteBuffers(int n, const unsigned* buffers)
{
    if (g_state == nullptr)
        return;
    ++g_state->deleteBuffersCalls;
    for (int i = 0; i < n; ++i)
        g_state->deletedBuffers.push_back(buffers[i]);
}
void mockDeleteFramebuffers(int, const unsigned*) {}
void mockDeleteProgram(unsigned p)
{
    if (g_state != nullptr && p != 0)
    {
        ++g_state->deleteProgramCalls;
        g_state->deletedPrograms.push_back(p);
    }
}
void mockDeleteShader(unsigned) {}
void mockDeleteTextures(int n, const unsigned*)
{
    if (g_state != nullptr)
        g_state->deleteTexturesCalls += n;
}
void mockDisable(unsigned cap)
{
    if (g_state == nullptr)
        return;
    if (cap == hal::gl::kBlend)
    {
        g_state->blendEnabled = false;
        g_state->blendHistory.push_back(false);
    }
    else if (cap == hal::gl::kScissorTest)
    {
        g_state->scissorEnabled = false;
    }
}
void mockDisableVertexAttribArray(unsigned) {}
void mockDrawArrays(unsigned mode, int, int count)
{
    if (g_state != nullptr)
        g_state->drawCalls.push_back({false, mode, g_state->boundArrayBuffer, g_state->boundElementArrayBuffer,
                                      g_state->boundProgram, g_state->blendEnabled, count, 0u, nullptr,
                                      g_state->attribPtrs[0]});
}
void mockDrawElements(unsigned mode, int count, unsigned type, const void* indices)
{
    if (g_state != nullptr)
        g_state->drawCalls.push_back({true, mode, g_state->boundArrayBuffer, g_state->boundElementArrayBuffer,
                                      g_state->boundProgram, g_state->blendEnabled, count, type, indices,
                                      g_state->attribPtrs[0]});
}
void mockEnable(unsigned cap)
{
    if (g_state == nullptr)
        return;
    if (cap == hal::gl::kBlend)
    {
        g_state->blendEnabled = true;
        g_state->blendHistory.push_back(true);
    }
    else if (cap == hal::gl::kScissorTest)
    {
        g_state->scissorEnabled = true;
    }
}
void mockEnableVertexAttribArray(unsigned) {}
void mockFinish() {}
void mockFlush() {}
void mockFramebufferTexture2D(unsigned, unsigned, unsigned, unsigned, int) {}
void mockGenBuffers(int n, unsigned* buffers)
{
    if (g_state == nullptr)
        return;
    ++g_state->genBuffersCalls;
    g_state->lastGenBuffersCount = n;
    g_state->genBuffersCounts.push_back(n);
    if (n == 1)
    {
        buffers[0] = g_state->genIboId;
        return;
    }
    for (int i = 0; i < n; ++i)
        buffers[i] = static_cast<std::size_t>(i) < g_state->genBufferIds.size()
                         ? g_state->genBufferIds[static_cast<std::size_t>(i)]
                         : 0u;
}
void mockGenFramebuffers(int, unsigned*) {}
void mockGenTextures(int n, unsigned* textures)
{
    if (g_state == nullptr)
        return;
    for (int i = 0; i < n; ++i)
        textures[i] = g_state->nextTex++;
}
int mockGetAttribLocation(unsigned, const char*) { return 0; }
unsigned mockGetError() { return hal::gl::kNoError; }
void mockGetIntegerv(unsigned, int* data)
{
    if (data != nullptr)
        *data = 0;
}
void mockGetProgramInfoLog(unsigned, int, int* length, char* infoLog)
{
    if (length != nullptr)
        *length = 0;
    if (infoLog != nullptr)
        infoLog[0] = '\0';
}
void mockGetProgramiv(unsigned, unsigned pname, int* params)
{
    if (params != nullptr && pname == hal::gl::kLinkStatus)
        *params = 1;
}
void mockGetShaderInfoLog(unsigned, int, int* length, char* infoLog)
{
    if (length != nullptr)
        *length = 0;
    if (infoLog != nullptr)
        infoLog[0] = '\0';
}
void mockGetShaderiv(unsigned, unsigned pname, int* params)
{
    if (params != nullptr && pname == hal::gl::kCompileStatus)
        *params = 1;
}
const unsigned char* mockGetString(unsigned name)
{
    if (name == hal::gl::kRenderer)
        return reinterpret_cast<const unsigned char*>("Mock-GLES2");
    if (name == hal::gl::kVersion)
        return reinterpret_cast<const unsigned char*>("OpenGL ES 2.0 Mock");
    return reinterpret_cast<const unsigned char*>("Mock");
}
int mockGetUniformLocation(unsigned, const char*) { return 1; }
void mockLinkProgram(unsigned) {}
void mockPixelStorei(unsigned, int) {}
void mockReadPixels(int, int, int, int, unsigned, unsigned, void*) {}
void mockScissor(int, int, int, int) {}
void mockShaderSource(unsigned, int, const char* const*, const int*) {}
void mockTexImage2D(unsigned, int, int, int, int, int, unsigned, unsigned, const void*) {}
void mockTexParameteri(unsigned, unsigned, int) {}
void mockTexSubImage2D(unsigned, int, int, int, int, int, unsigned, unsigned, const void*) {}
void mockUniform1f(int, float) {}
void mockUniform1i(int, int) {}
void mockUniform2f(int, float, float) {}
void mockUniform4f(int, float, float, float, float) {}
void mockUniformMatrix4fv(int, int, unsigned char, const float*) {}
void mockUseProgram(unsigned p)
{
    if (g_state != nullptr)
    {
        g_state->boundProgram = p;
        g_state->useProgramHistory.push_back(p);
    }
}
void mockVertexAttribPointer(unsigned index, int, unsigned, unsigned char, int, const void* pointer)
{
    if (g_state != nullptr && index < 8)
        g_state->attribPtrs[index] = pointer;
}
void mockViewport(int, int, int, int) {}

hal::Gles2Api makeFullMockApi() noexcept
{
    hal::Gles2Api api {};
    api.activeTexture = &mockActiveTexture;
    api.attachShader = &mockAttachShader;
    api.bindAttribLocation = &mockBindAttribLocation;
    api.bindBuffer = &mockBindBuffer;
    api.bindFramebuffer = &mockBindFramebuffer;
    api.bindTexture = &mockBindTexture;
    api.blendFunc = &mockBlendFunc;
    api.bufferData = &mockBufferData;
    api.bufferSubData = &mockBufferSubData;
    api.clear = &mockClear;
    api.clearColor = &mockClearColor;
    api.compileShader = &mockCompileShader;
    api.createProgram = &mockCreateProgram;
    api.createShader = &mockCreateShader;
    api.deleteBuffers = &mockDeleteBuffers;
    api.deleteFramebuffers = &mockDeleteFramebuffers;
    api.deleteProgram = &mockDeleteProgram;
    api.deleteShader = &mockDeleteShader;
    api.deleteTextures = &mockDeleteTextures;
    api.disable = &mockDisable;
    api.disableVertexAttribArray = &mockDisableVertexAttribArray;
    api.drawArrays = &mockDrawArrays;
    api.drawElements = &mockDrawElements;
    api.enable = &mockEnable;
    api.enableVertexAttribArray = &mockEnableVertexAttribArray;
    api.finish = &mockFinish;
    api.flush = &mockFlush;
    api.framebufferTexture2D = &mockFramebufferTexture2D;
    api.genBuffers = &mockGenBuffers;
    api.genFramebuffers = &mockGenFramebuffers;
    api.genTextures = &mockGenTextures;
    api.getAttribLocation = &mockGetAttribLocation;
    api.getError = &mockGetError;
    api.getIntegerv = &mockGetIntegerv;
    api.getProgramInfoLog = &mockGetProgramInfoLog;
    api.getProgramiv = &mockGetProgramiv;
    api.getShaderInfoLog = &mockGetShaderInfoLog;
    api.getShaderiv = &mockGetShaderiv;
    api.getString = &mockGetString;
    api.getUniformLocation = &mockGetUniformLocation;
    api.linkProgram = &mockLinkProgram;
    api.pixelStorei = &mockPixelStorei;
    api.readPixels = &mockReadPixels;
    api.scissor = &mockScissor;
    api.shaderSource = &mockShaderSource;
    api.texImage2D = &mockTexImage2D;
    api.texParameteri = &mockTexParameteri;
    api.texSubImage2D = &mockTexSubImage2D;
    api.uniform1f = &mockUniform1f;
    api.uniform1i = &mockUniform1i;
    api.uniform2f = &mockUniform2f;
    api.uniform4f = &mockUniform4f;
    api.uniformMatrix4fv = &mockUniformMatrix4fv;
    api.useProgram = &mockUseProgram;
    api.vertexAttribPointer = &mockVertexAttribPointer;
    api.viewport = &mockViewport;
    return api;
}

class MockRenderSurface final : public hal::RenderSurface
{
public:
    explicit MockRenderSurface(hal::Gles2Api api) : api_(api) {}
    hal::RenderBackend backend() const noexcept override { return hal::RenderBackend::Gles2; }
    hal::Size size() const noexcept override { return {800, 480}; }
    bool makeCurrent() noexcept override
    {
        ++makeCurrentCalls;
        return currentOk;
    }
    const hal::Gles2Api* gles() const noexcept override { return &api_; }
    void present(std::span<const hal::Rect>) override { ++presentCalls; }

    hal::Gles2Api api_;
    bool currentOk = true;
    int makeCurrentCalls = 0;
    int presentCalls = 0;
};

gui::DrawList makeQuadList(int count)
{
    gui::DrawList dl;
    for (int i = 0; i < count; ++i)
        dl.fill({static_cast<float>(i % 20) * 10.0f, static_cast<float>(i / 20) * 4.0f, 8.0f, 3.0f}, 0xFF336699u);
    return dl;
}

constexpr std::ptrdiff_t kVertexBytes = 36;
constexpr std::ptrdiff_t kIboBytesPerQuad = 4 * kVertexBytes;    // 144 B/quad
constexpr std::ptrdiff_t kNonIboBytesPerQuad = 6 * kVertexBytes; // 216 B/quad
constexpr std::ptrdiff_t kExpectedIboSize = 16383 * 6 * 2;
} // namespace

TEST_CASE("gles renderer: VBO ring + static IBO pre-allocate, rotate IDs, grow cleanly, and delete 4 programs",
          "[gui][gles][vbo][ibo]")
{
    MockGlesState state;
    ScopedState guard(state);
    auto api = makeFullMockApi();
    REQUIRE(api.complete());
    MockRenderSurface surface(api);
    const auto& atlas = rendertest::atlas(0.625f);

    std::string error;
    {
        auto renderer = gui::makeGlesRenderer(surface, atlas, error);
        INFO(error);
        REQUIRE(renderer != nullptr);
        const std::string desc = renderer->describe();
        REQUIRE(desc.find("vbo=3") != std::string::npos);
        REQUIRE(desc.find("ibo=on") != std::string::npos);

        // init() generated 3 VBOs (64 KiB each) + 1 static IBO (16383 * 6 * 2 bytes), then unbound 0.
        REQUIRE(state.genBuffersCalls == 2);
        REQUIRE(state.genBuffersCounts == std::vector<int>{3, 1});
        REQUIRE(state.createdPrograms.size() == 4);
        REQUIRE(state.bufferDataCalls.size() == 4);
        for (std::size_t i = 0; i < 3; ++i)
        {
            CHECK(state.bufferDataCalls[i].target == hal::gl::kArrayBuffer);
            CHECK(state.bufferDataCalls[i].buffer == state.genBufferIds[i]);
            CHECK(state.bufferDataCalls[i].size == 64 * 1024);
            CHECK(state.bufferDataCalls[i].dataIsNull);
            CHECK(state.bufferDataCalls[i].usage == hal::gl::kStreamDraw);
        }
        CHECK(state.bufferDataCalls[3].target == hal::gl::kElementArrayBuffer);
        CHECK(state.bufferDataCalls[3].buffer == state.genIboId);
        CHECK(state.bufferDataCalls[3].size == kExpectedIboSize);
        CHECK_FALSE(state.bufferDataCalls[3].dataIsNull);
        CHECK(state.bufferDataCalls[3].usage == hal::gl::kStaticDraw);
        CHECK(state.boundArrayBuffer == 0);
        CHECK(state.boundElementArrayBuffer == 0);
        CHECK(state.blendEnabled);

        renderer->setDamageTracking(false);
        const gui::DrawList smallFrame = makeQuadList(10); // 40 vertices = 1440 bytes <= 64 KiB
        gui::FrameTiming timing {};

        for (int frame = 0; frame < 6; ++frame)
        {
            REQUIRE(renderer->render(smallFrame, timing));
            CHECK(state.boundArrayBuffer == 0);
            CHECK(state.boundElementArrayBuffer == 0);
            CHECK(state.blendEnabled);
        }

        REQUIRE(state.drawCalls.size() == 6);
        REQUIRE(state.bufferSubDataCalls.size() == 6);

        // Verify consecutive renders rotate across the 3 VBO IDs cleanly (0 -> 1 -> 2 -> 0 -> 1 -> 2).
        const unsigned v0 = state.drawCalls[0].boundBuffer;
        const unsigned v1 = state.drawCalls[1].boundBuffer;
        const unsigned v2 = state.drawCalls[2].boundBuffer;
        CHECK(v0 != 0);
        CHECK(v1 != 0);
        CHECK(v2 != 0);
        CHECK(v0 != v1);
        CHECK(v1 != v2);
        CHECK(v0 != v2);
        CHECK(state.drawCalls[3].boundBuffer == v0);
        CHECK(state.drawCalls[4].boundBuffer == v1);
        CHECK(state.drawCalls[5].boundBuffer == v2);

        for (std::size_t i = 0; i < 6; ++i)
        {
            CHECK(state.bufferSubDataCalls[i].target == hal::gl::kArrayBuffer);
            CHECK(state.bufferSubDataCalls[i].buffer == state.drawCalls[i].boundBuffer);
            CHECK(state.bufferSubDataCalls[i].offset == 0);
            CHECK(state.bufferSubDataCalls[i].size == 10 * kIboBytesPerQuad);
            CHECK(state.drawCalls[i].indexed);
            CHECK(state.drawCalls[i].mode == hal::gl::kTriangles);
            CHECK(state.drawCalls[i].boundElementBuffer == state.genIboId);
            CHECK(state.drawCalls[i].count == 10 * 6);
            CHECK(state.drawCalls[i].indexType == hal::gl::kUnsignedShort);
            CHECK(state.drawCalls[i].indicesPtr == nullptr);
            CHECK(state.drawCalls[i].attrib0Ptr == nullptr);
            CHECK_FALSE(state.drawCalls[i].blendEnabled); // opaque Solid batch disables GL_BLEND
        }

        // Frame between 64 KiB and 256 KiB grows the active slot cleanly without exceeding 256 KiB.
        const gui::DrawList mediumFrame = makeQuadList(500); // 2000 vertices = 72000 bytes (> 65536)
        const std::size_t prevBufferDataCount = state.bufferDataCalls.size();
        REQUIRE(renderer->render(mediumFrame, timing));
        REQUIRE(state.bufferDataCalls.size() == prevBufferDataCount + 1);
        CHECK(state.bufferDataCalls.back().target == hal::gl::kArrayBuffer);
        CHECK(state.bufferDataCalls.back().size == 128 * 1024);
        CHECK(state.bufferDataCalls.back().size <= 256 * 1024);
        CHECK(state.drawCalls.back().indexed);
        CHECK(state.drawCalls.back().boundBuffer == v0);
        CHECK(state.drawCalls.back().boundElementBuffer == state.genIboId);
        CHECK(state.drawCalls.back().count == 500 * 6);
        CHECK(state.bufferSubDataCalls.back().size == 500 * kIboBytesPerQuad);
        CHECK(state.boundArrayBuffer == 0);
        CHECK(state.boundElementArrayBuffer == 0);
    }

    // Destructor must delete the 3 VBOs, 1 IBO, atlas texture, and all 4 shader programs.
    REQUIRE(state.deleteBuffersCalls == 2);
    REQUIRE(state.deletedBuffers == std::vector<unsigned>{101u, 102u, 103u, 201u});
    CHECK(state.deleteTexturesCalls == 1);
    CHECK(state.deleteProgramCalls == 4);
    CHECK(state.deletedPrograms == state.createdPrograms);
}

TEST_CASE("gles renderer: 4-program branchless split, blend toggling, and IBO byte offsets across mixed batches",
          "[gui][gles][vbo][ibo]")
{
    MockGlesState state;
    ScopedState guard(state);
    auto api = makeFullMockApi();
    MockRenderSurface surface(api);
    const auto& atlas = rendertest::atlas(0.625f);

    std::string error;
    {
        auto renderer = gui::makeGlesRenderer(surface, atlas, error);
        INFO(error);
        REQUIRE(renderer != nullptr);
        REQUIRE(state.createdPrograms.size() == 4);
        const unsigned progSolid = state.createdPrograms[0];
        const unsigned progRounded = state.createdPrograms[1];
        const unsigned progGlyph = state.createdPrograms[2];
        const unsigned progImage = state.createdPrograms[3];

        state.useProgramHistory.clear();
        state.blendHistory.clear();

        const std::array<std::uint32_t, 16> imgPixels {
            0xFF112233u, 0xFF445566u, 0xFF778899u, 0xFFAABBCCu, 0xFF112233u, 0xFF445566u, 0xFF778899u, 0xFFAABBCCu,
            0xFF112233u, 0xFF445566u, 0xFF778899u, 0xFFAABBCCu, 0xFF112233u, 0xFF445566u, 0xFF778899u, 0xFFAABBCCu,
        };
        const gui::Image img {imgPixels.data(), 4, 4, 4, 1, {}};

        gui::DrawList mixed;
        mixed.fill({0, 0, 100, 50}, 0xFF203040u);                                                 // 1: Solid opaque
        mixed.fill({10, 10, 40, 20}, 0xFFE0E0E0u, 6.0f);                                          // 2: Rounded
        mixed.text(20, 80, gui::Align::Left, gui::TextStyleId::Body, 0xFFFFFFFFu, "AB");          // 3: Glyph (2 quads)
        mixed.image({200, 100, 32, 32}, img, 0xFFFFFFFFu);                                        // 4: Image
        mixed.fill({300, 100, 40, 40}, 0x80FF0000u);                                              // 5: Solid translucent
        mixed.fill({360, 100, 40, 40}, 0xFF00FF00u);                                              // 6: Solid opaque

        gui::FrameTiming timing {};
        REQUIRE(renderer->render(mixed, timing));

        REQUIRE(state.drawCalls.size() == 6);
        CHECK(state.useProgramHistory ==
              std::vector<unsigned>{progSolid, progRounded, progGlyph, progImage, progSolid});
        CHECK(state.blendHistory == std::vector<bool>{false, true, false, true});
        CHECK(state.blendEnabled);

        const int glyphQuads = state.drawCalls[2].count / 6;
        REQUIRE(glyphQuads >= 2);
        const std::size_t expectedOffsets[] = {
            0u,
            1u * 6u * sizeof(std::uint16_t),
            2u * 6u * sizeof(std::uint16_t),
            static_cast<std::size_t>(2 + glyphQuads) * 6u * sizeof(std::uint16_t),
            static_cast<std::size_t>(3 + glyphQuads) * 6u * sizeof(std::uint16_t),
            static_cast<std::size_t>(4 + glyphQuads) * 6u * sizeof(std::uint16_t),
        };
        const unsigned expectedProgs[] = {progSolid, progRounded, progGlyph, progImage, progSolid, progSolid};
        const bool expectedBlend[] = {false, true, true, true, true, false};

        for (std::size_t i = 0; i < 6; ++i)
        {
            CHECK(state.drawCalls[i].indexed);
            CHECK(state.drawCalls[i].program == expectedProgs[i]);
            CHECK(state.drawCalls[i].blendEnabled == expectedBlend[i]);
            CHECK(reinterpret_cast<std::uintptr_t>(state.drawCalls[i].indicesPtr) == expectedOffsets[i]);
            CHECK(state.drawCalls[i].boundBuffer != 0);
            CHECK(state.drawCalls[i].boundElementBuffer == state.genIboId);
        }
        CHECK(state.boundArrayBuffer == 0);
        CHECK(state.boundElementArrayBuffer == 0);
    }

    CHECK(state.deleteTexturesCalls == 2); // atlas + image texture
    CHECK(state.deleteProgramCalls == 4);
    CHECK(state.deletedPrograms == state.createdPrograms);
}

TEST_CASE("gles renderer: missing VBO entry points fall back to vbo=off ibo=off with client vertex arrays",
          "[gui][gles][vbo][ibo]")
{
    for (const int whichNull : {0, 1})
    {
        MockGlesState state;
        ScopedState guard(state);
        auto api = makeFullMockApi();
        if (whichNull == 0)
            api.genBuffers = nullptr;
        else
            api.bufferSubData = nullptr;

        MockRenderSurface surface(api);
        const auto& atlas = rendertest::atlas(0.625f);
        std::string error;
        {
            auto renderer = gui::makeGlesRenderer(surface, atlas, error);
            INFO(error);
            REQUIRE(renderer != nullptr);
            const std::string desc = renderer->describe();
            CHECK(desc.find("vbo=off") != std::string::npos);
            CHECK(desc.find("ibo=off") != std::string::npos);
            CHECK(state.genBuffersCalls == 0);
            CHECK(state.bufferDataCalls.empty());

            const gui::DrawList frame = makeQuadList(12);
            gui::FrameTiming timing {};
            REQUIRE(renderer->render(frame, timing));
            REQUIRE(state.drawCalls.size() == 1);
            CHECK_FALSE(state.drawCalls[0].indexed);
            CHECK(state.drawCalls[0].boundBuffer == 0);
            CHECK(state.drawCalls[0].boundElementBuffer == 0);
            CHECK(state.drawCalls[0].count == 72);
            CHECK(reinterpret_cast<std::uintptr_t>(state.drawCalls[0].attrib0Ptr) > 0x1000u);
            CHECK(state.bufferSubDataCalls.empty());
        }
        CHECK(state.deleteBuffersCalls == 0);
        CHECK(state.deleteProgramCalls == 4);
    }
}

TEST_CASE("gles renderer: missing drawElements or 0 IBO ID falls back to vbo=3 ibo=off with 6-vert VBO drawArrays",
          "[gui][gles][vbo][ibo]")
{
    for (const bool nullDrawElements : {true, false})
    {
        MockGlesState state;
        if (! nullDrawElements)
            state.genIboId = 0u;
        ScopedState guard(state);
        auto api = makeFullMockApi();
        if (nullDrawElements)
            api.drawElements = nullptr;

        MockRenderSurface surface(api);
        const auto& atlas = rendertest::atlas(0.625f);
        std::string error;
        {
            auto renderer = gui::makeGlesRenderer(surface, atlas, error);
            INFO(error);
            REQUIRE(renderer != nullptr);
            const std::string desc = renderer->describe();
            CHECK(desc.find("vbo=3") != std::string::npos);
            CHECK(desc.find("ibo=off") != std::string::npos);
            CHECK(state.genBuffersCalls == (nullDrawElements ? 1 : 2));
            CHECK(state.bufferDataCalls.size() == 3);

            const gui::DrawList frame = makeQuadList(10);
            gui::FrameTiming timing {};
            REQUIRE(renderer->render(frame, timing));
            REQUIRE(state.drawCalls.size() == 1);
            CHECK_FALSE(state.drawCalls[0].indexed);
            CHECK(state.drawCalls[0].boundBuffer != 0);
            CHECK(state.drawCalls[0].boundElementBuffer == 0);
            CHECK(state.drawCalls[0].count == 10 * 6);
            CHECK(state.drawCalls[0].attrib0Ptr == nullptr);
            REQUIRE(state.bufferSubDataCalls.size() == 1);
            CHECK(state.bufferSubDataCalls[0].size == 10 * kNonIboBytesPerQuad);
        }
        CHECK(state.deleteBuffersCalls == 1);
        CHECK(state.deletedBuffers == std::vector<unsigned>{101u, 102u, 103u});
        CHECK(state.deleteProgramCalls == 4);
    }
}

TEST_CASE("gles renderer: frame exceeding 256 KiB VBO cap falls back to client array without exceeding limit",
          "[gui][gles][vbo][ibo]")
{
    MockGlesState state;
    ScopedState guard(state);
    auto api = makeFullMockApi();
    MockRenderSurface surface(api);
    const auto& atlas = rendertest::atlas(0.625f);

    std::string error;
    auto renderer = gui::makeGlesRenderer(surface, atlas, error);
    INFO(error);
    REQUIRE(renderer != nullptr);
    REQUIRE(renderer->describe().find("vbo=3") != std::string::npos);
    REQUIRE(renderer->describe().find("ibo=on") != std::string::npos);
    renderer->setDamageTracking(false);

    // 1830 quads * 144 bytes/quad = 263520 bytes > 262144 bytes (256 KiB cap).
    const gui::DrawList hugeFrame = makeQuadList(1830);
    gui::FrameTiming timing {};
    const std::size_t initBufferDataCount = state.bufferDataCalls.size();

    REQUIRE(renderer->render(hugeFrame, timing));
    REQUIRE(state.drawCalls.size() == 1);
    CHECK_FALSE(state.drawCalls[0].indexed);
    CHECK(state.drawCalls[0].boundBuffer == 0);
    CHECK(state.drawCalls[0].boundElementBuffer == 0);
    CHECK(state.drawCalls[0].count == 1830 * 6);
    CHECK(reinterpret_cast<std::uintptr_t>(state.drawCalls[0].attrib0Ptr) > 0x1000u);
    CHECK(state.bufferDataCalls.size() == initBufferDataCount);
    CHECK(state.bufferSubDataCalls.empty());

    // Subsequent smaller frame resumes using the VBO ring + IBO cleanly.
    const gui::DrawList normalFrame = makeQuadList(8);
    REQUIRE(renderer->render(normalFrame, timing));
    REQUIRE(state.drawCalls.size() == 2);
    CHECK(state.drawCalls[1].indexed);
    CHECK(state.drawCalls[1].boundBuffer != 0);
    CHECK(state.drawCalls[1].boundElementBuffer == state.genIboId);
    CHECK(state.drawCalls[1].count == 8 * 6);
    CHECK(state.drawCalls[1].attrib0Ptr == nullptr);
    REQUIRE(state.bufferSubDataCalls.size() == 1);
    CHECK(state.bufferSubDataCalls[0].size == 8 * kIboBytesPerQuad);
    CHECK(state.boundArrayBuffer == 0);
    CHECK(state.boundElementArrayBuffer == 0);
}

TEST_CASE("gles renderer: genBuffers returning 0 IDs cleans up and falls back to vbo=off ibo=off",
          "[gui][gles][vbo][ibo]")
{
    MockGlesState state;
    state.genBufferIds = {101u, 0u, 103u};
    ScopedState guard(state);
    auto api = makeFullMockApi();
    MockRenderSurface surface(api);
    const auto& atlas = rendertest::atlas(0.625f);

    std::string error;
    {
        auto renderer = gui::makeGlesRenderer(surface, atlas, error);
        INFO(error);
        REQUIRE(renderer != nullptr);
        const std::string desc = renderer->describe();
        CHECK(desc.find("vbo=off") != std::string::npos);
        CHECK(desc.find("ibo=off") != std::string::npos);
        CHECK(state.genBuffersCalls == 1);
        CHECK(state.deleteBuffersCalls == 1);

        const gui::DrawList frame = makeQuadList(4);
        gui::FrameTiming timing {};
        REQUIRE(renderer->render(frame, timing));
        REQUIRE(state.drawCalls.size() == 1);
        CHECK_FALSE(state.drawCalls[0].indexed);
        CHECK(state.drawCalls[0].boundBuffer == 0);
        CHECK(state.drawCalls[0].boundElementBuffer == 0);
        CHECK(state.drawCalls[0].count == 4 * 6);
        CHECK(reinterpret_cast<std::uintptr_t>(state.drawCalls[0].attrib0Ptr) > 0x1000u);
    }
    CHECK(state.deleteBuffersCalls == 1); // no extra deleteBuffers on destroy when vbo=off
    CHECK(state.deleteProgramCalls == 4);
}
