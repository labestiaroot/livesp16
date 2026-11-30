// GlesRenderer VBO ring and fallback tests: exercises gui::makeGlesRenderer against a mock hal::RenderSurface
// and hal::Gles2Api table (no real GPU / X display needed) for VBO pre-allocation, 3-slot rotation, 256 KiB cap
// client-array fallback, missing-extension vbo=off fallback, and destructor cleanup.
#include "unit/gui/RenderFixtures.h"

#include "gui/render/GlesRenderer.h"
#include "hal/Display.h"
#include "hal/Gles2.h"

#include <catch_amalgamated.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace
{
struct MockGlesState
{
    std::vector<unsigned> genBufferIds {101u, 102u, 103u};
    int genBuffersCalls = 0;
    int lastGenBuffersCount = 0;
    int deleteBuffersCalls = 0;
    std::vector<unsigned> deletedBuffers;
    int deleteTexturesCalls = 0;
    int deleteProgramCalls = 0;

    unsigned boundArrayBuffer = 0;
    std::vector<unsigned> bindBufferHistory;

    struct BufferDataCall
    {
        unsigned buffer = 0;
        std::ptrdiff_t size = 0;
        bool dataIsNull = false;
        unsigned usage = 0;
    };
    std::vector<BufferDataCall> bufferDataCalls;

    struct BufferSubDataCall
    {
        unsigned buffer = 0;
        std::ptrdiff_t offset = 0;
        std::ptrdiff_t size = 0;
    };
    std::vector<BufferSubDataCall> bufferSubDataCalls;

    struct DrawCall
    {
        unsigned boundBuffer = 0;
        int count = 0;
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
    if (g_state != nullptr && target == hal::gl::kArrayBuffer)
    {
        g_state->boundArrayBuffer = buffer;
        g_state->bindBufferHistory.push_back(buffer);
    }
}
void mockBindFramebuffer(unsigned, unsigned) {}
void mockBindTexture(unsigned, unsigned) {}
void mockBlendFunc(unsigned, unsigned) {}
void mockBufferData(unsigned target, std::ptrdiff_t size, const void* data, unsigned usage)
{
    if (g_state != nullptr && target == hal::gl::kArrayBuffer)
        g_state->bufferDataCalls.push_back({g_state->boundArrayBuffer, size, data == nullptr, usage});
}
void mockBufferSubData(unsigned target, std::ptrdiff_t offset, std::ptrdiff_t size, const void*)
{
    if (g_state != nullptr && target == hal::gl::kArrayBuffer)
        g_state->bufferSubDataCalls.push_back({g_state->boundArrayBuffer, offset, size});
}
void mockClear(unsigned) {}
void mockClearColor(float, float, float, float) {}
void mockCompileShader(unsigned) {}
unsigned mockCreateProgram() { return g_state != nullptr ? g_state->nextProgram++ : 1u; }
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
        ++g_state->deleteProgramCalls;
}
void mockDeleteShader(unsigned) {}
void mockDeleteTextures(int n, const unsigned*)
{
    if (g_state != nullptr)
        g_state->deleteTexturesCalls += n;
}
void mockDisable(unsigned) {}
void mockDisableVertexAttribArray(unsigned) {}
void mockDrawArrays(unsigned, int, int count)
{
    if (g_state != nullptr)
        g_state->drawCalls.push_back({g_state->boundArrayBuffer, count, g_state->attribPtrs[0]});
}
void mockDrawElements(unsigned, int, unsigned, const void*) {}
void mockEnable(unsigned) {}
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
void mockUseProgram(unsigned) {}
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
} // namespace

TEST_CASE("gles renderer: VBO ring pre-allocates 3x64 KiB, rotates IDs across renders, and deletes on destroy",
          "[gui][gles][vbo]")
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
        REQUIRE(renderer->describe().find("vbo=3") != std::string::npos);

        // init() generated 3 VBOs and pre-allocated 64 KiB each, then unbound 0.
        REQUIRE(state.genBuffersCalls == 1);
        REQUIRE(state.lastGenBuffersCount == 3);
        REQUIRE(state.bufferDataCalls.size() == 3);
        for (std::size_t i = 0; i < 3; ++i)
        {
            CHECK(state.bufferDataCalls[i].buffer == state.genBufferIds[i]);
            CHECK(state.bufferDataCalls[i].size == 64 * 1024);
            CHECK(state.bufferDataCalls[i].dataIsNull);
            CHECK(state.bufferDataCalls[i].usage == hal::gl::kStreamDraw);
        }
        CHECK(state.boundArrayBuffer == 0);

        renderer->setDamageTracking(false);
        const gui::DrawList smallFrame = makeQuadList(10); // 60 vertices = 2880 bytes <= 64 KiB
        gui::FrameTiming timing {};

        for (int frame = 0; frame < 6; ++frame)
        {
            REQUIRE(renderer->render(smallFrame, timing));
            CHECK(state.boundArrayBuffer == 0); // unbound after each drawArrays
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
            CHECK(state.bufferSubDataCalls[i].buffer == state.drawCalls[i].boundBuffer);
            CHECK(state.bufferSubDataCalls[i].offset == 0);
            CHECK(state.bufferSubDataCalls[i].size == 60 * 48);
            CHECK(state.drawCalls[i].count == 60);
            CHECK(state.drawCalls[i].attrib0Ptr == nullptr); // offset 0 in bound VBO
        }

        // Frame between 64 KiB and 256 KiB grows the active slot cleanly without exceeding 256 KiB.
        const gui::DrawList mediumFrame = makeQuadList(250); // 1500 vertices = 72000 bytes
        const std::size_t prevBufferDataCount = state.bufferDataCalls.size();
        REQUIRE(renderer->render(mediumFrame, timing));
        REQUIRE(state.bufferDataCalls.size() == prevBufferDataCount + 1);
        CHECK(state.bufferDataCalls.back().size == 128 * 1024);
        CHECK(state.bufferDataCalls.back().size <= 256 * 1024);
        CHECK(state.drawCalls.back().boundBuffer == v0);
        CHECK(state.bufferSubDataCalls.back().size == 1500 * 48);
        CHECK(state.boundArrayBuffer == 0);
    }

    // Destructor must delete the 3 VBOs, atlas texture, and shader program.
    REQUIRE(state.deleteBuffersCalls == 1);
    REQUIRE(state.deletedBuffers == std::vector<unsigned>{101u, 102u, 103u});
    CHECK(state.deleteTexturesCalls == 1);
    CHECK(state.deleteProgramCalls == 1);
}

TEST_CASE("gles renderer: missing VBO entry points fall back to vbo=off with client vertex arrays",
          "[gui][gles][vbo]")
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
            CHECK(renderer->describe().find("vbo=off") != std::string::npos);
            CHECK(state.genBuffersCalls == 0);
            CHECK(state.bufferDataCalls.empty());

            const gui::DrawList frame = makeQuadList(12);
            gui::FrameTiming timing {};
            REQUIRE(renderer->render(frame, timing));
            REQUIRE(state.drawCalls.size() == 1);
            CHECK(state.drawCalls[0].boundBuffer == 0);
            CHECK(state.drawCalls[0].count == 72);
            CHECK(reinterpret_cast<std::uintptr_t>(state.drawCalls[0].attrib0Ptr) > 0x1000u);
            CHECK(state.bufferSubDataCalls.empty());
        }
        CHECK(state.deleteBuffersCalls == 0);
    }
}

TEST_CASE("gles renderer: frame exceeding 256 KiB VBO cap falls back to client array without exceeding limit",
          "[gui][gles][vbo]")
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
    renderer->setDamageTracking(false);

    // 920 quads = 5520 vertices = 264960 bytes > 262144 bytes (256 KiB cap).
    const gui::DrawList hugeFrame = makeQuadList(920);
    gui::FrameTiming timing {};
    const std::size_t initBufferDataCount = state.bufferDataCalls.size();

    REQUIRE(renderer->render(hugeFrame, timing));
    REQUIRE(state.drawCalls.size() == 1);
    CHECK(state.drawCalls[0].boundBuffer == 0);
    CHECK(state.drawCalls[0].count == 920 * 6);
    CHECK(reinterpret_cast<std::uintptr_t>(state.drawCalls[0].attrib0Ptr) > 0x1000u);
    CHECK(state.bufferDataCalls.size() == initBufferDataCount);
    CHECK(state.bufferSubDataCalls.empty());

    // Subsequent smaller frame resumes using the VBO ring cleanly.
    const gui::DrawList normalFrame = makeQuadList(8);
    REQUIRE(renderer->render(normalFrame, timing));
    REQUIRE(state.drawCalls.size() == 2);
    CHECK(state.drawCalls[1].boundBuffer != 0);
    CHECK(state.bufferSubDataCalls.size() == 1);
    CHECK(state.bufferSubDataCalls[0].size == 8 * 6 * 48);
}

TEST_CASE("gles renderer: genBuffers returning 0 IDs cleans up and falls back to vbo=off", "[gui][gles][vbo]")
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
        CHECK(renderer->describe().find("vbo=off") != std::string::npos);
        CHECK(state.deleteBuffersCalls == 1);

        const gui::DrawList frame = makeQuadList(4);
        gui::FrameTiming timing {};
        REQUIRE(renderer->render(frame, timing));
        REQUIRE(state.drawCalls.size() == 1);
        CHECK(state.drawCalls[0].boundBuffer == 0);
        CHECK(reinterpret_cast<std::uintptr_t>(state.drawCalls[0].attrib0Ptr) > 0x1000u);
    }
    CHECK(state.deleteBuffersCalls == 1); // no extra deleteBuffers on destroy when vbo=off
}
