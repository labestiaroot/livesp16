// The GLES2 entry points the GUI may call, as a typed table the platform fills from the one driver it loaded (plan
// §12, §13). Replaces v1's gldispatch (generated assembler stubs from an `nm` scan of JUCE): without JUCE the set of
// calls is ours and fixed, so a table of function pointers resolved at run time is enough — the program links no GL
// library, the one-driver-flavour-per-process rule of the Vivante GC2000 holds, and no GL header leaks above the
// platform. Types are the GLES2 ABI's: GLenum/GLbitfield/GLuint = unsigned, GLint/GLsizei = int, GLfloat = float,
// GLboolean = unsigned char, GLintptr/GLsizeiptr = std::ptrdiff_t.
//
// A row: X(member, "glName", return type, (parameter list)). Add a row to use a new GL function.
#pragma once

#include <cstddef>
#include <cstdint>

namespace hal
{
// clang-format off
#define APP_HAL_GLES2(X) \
    X(activeTexture, "glActiveTexture", void, (unsigned texture)) \
    X(attachShader, "glAttachShader", void, (unsigned program, unsigned shader)) \
    X(bindAttribLocation, "glBindAttribLocation", void, (unsigned program, unsigned index, const char* name)) \
    X(bindBuffer, "glBindBuffer", void, (unsigned target, unsigned buffer)) \
    X(bindFramebuffer, "glBindFramebuffer", void, (unsigned target, unsigned framebuffer)) \
    X(bindTexture, "glBindTexture", void, (unsigned target, unsigned texture)) \
    X(blendFunc, "glBlendFunc", void, (unsigned sfactor, unsigned dfactor)) \
    X(bufferData, "glBufferData", void, (unsigned target, std::ptrdiff_t size, const void* data, unsigned usage)) \
    X(bufferSubData, "glBufferSubData", void, (unsigned target, std::ptrdiff_t offset, std::ptrdiff_t size, const void* data)) \
    X(clear, "glClear", void, (unsigned mask)) \
    X(clearColor, "glClearColor", void, (float r, float g, float b, float a)) \
    X(compileShader, "glCompileShader", void, (unsigned shader)) \
    X(createProgram, "glCreateProgram", unsigned, ()) \
    X(createShader, "glCreateShader", unsigned, (unsigned type)) \
    X(deleteBuffers, "glDeleteBuffers", void, (int n, const unsigned* buffers)) \
    X(deleteFramebuffers, "glDeleteFramebuffers", void, (int n, const unsigned* framebuffers)) \
    X(deleteProgram, "glDeleteProgram", void, (unsigned program)) \
    X(deleteShader, "glDeleteShader", void, (unsigned shader)) \
    X(deleteTextures, "glDeleteTextures", void, (int n, const unsigned* textures)) \
    X(disable, "glDisable", void, (unsigned cap)) \
    X(disableVertexAttribArray, "glDisableVertexAttribArray", void, (unsigned index)) \
    X(drawArrays, "glDrawArrays", void, (unsigned mode, int first, int count)) \
    X(drawElements, "glDrawElements", void, (unsigned mode, int count, unsigned type, const void* indices)) \
    X(enable, "glEnable", void, (unsigned cap)) \
    X(enableVertexAttribArray, "glEnableVertexAttribArray", void, (unsigned index)) \
    X(finish, "glFinish", void, ()) \
    X(flush, "glFlush", void, ()) \
    X(framebufferTexture2D, "glFramebufferTexture2D", void, (unsigned target, unsigned attachment, unsigned textarget, unsigned texture, int level)) \
    X(genBuffers, "glGenBuffers", void, (int n, unsigned* buffers)) \
    X(genFramebuffers, "glGenFramebuffers", void, (int n, unsigned* framebuffers)) \
    X(genTextures, "glGenTextures", void, (int n, unsigned* textures)) \
    X(getAttribLocation, "glGetAttribLocation", int, (unsigned program, const char* name)) \
    X(getError, "glGetError", unsigned, ()) \
    X(getIntegerv, "glGetIntegerv", void, (unsigned pname, int* data)) \
    X(getProgramInfoLog, "glGetProgramInfoLog", void, (unsigned program, int bufSize, int* length, char* infoLog)) \
    X(getProgramiv, "glGetProgramiv", void, (unsigned program, unsigned pname, int* params)) \
    X(getShaderInfoLog, "glGetShaderInfoLog", void, (unsigned shader, int bufSize, int* length, char* infoLog)) \
    X(getShaderiv, "glGetShaderiv", void, (unsigned shader, unsigned pname, int* params)) \
    X(getString, "glGetString", const unsigned char*, (unsigned name)) \
    X(getUniformLocation, "glGetUniformLocation", int, (unsigned program, const char* name)) \
    X(linkProgram, "glLinkProgram", void, (unsigned program)) \
    X(pixelStorei, "glPixelStorei", void, (unsigned pname, int param)) \
    X(readPixels, "glReadPixels", void, (int x, int y, int width, int height, unsigned format, unsigned type, void* pixels)) \
    X(scissor, "glScissor", void, (int x, int y, int width, int height)) \
    X(shaderSource, "glShaderSource", void, (unsigned shader, int count, const char* const* string, const int* length)) \
    X(texImage2D, "glTexImage2D", void, (unsigned target, int level, int internalformat, int width, int height, int border, unsigned format, unsigned type, const void* pixels)) \
    X(texParameteri, "glTexParameteri", void, (unsigned target, unsigned pname, int param)) \
    X(texSubImage2D, "glTexSubImage2D", void, (unsigned target, int level, int xoffset, int yoffset, int width, int height, unsigned format, unsigned type, const void* pixels)) \
    X(uniform1f, "glUniform1f", void, (int location, float v0)) \
    X(uniform1i, "glUniform1i", void, (int location, int v0)) \
    X(uniform2f, "glUniform2f", void, (int location, float v0, float v1)) \
    X(uniform4f, "glUniform4f", void, (int location, float v0, float v1, float v2, float v3)) \
    X(uniformMatrix4fv, "glUniformMatrix4fv", void, (int location, int count, unsigned char transpose, const float* value)) \
    X(useProgram, "glUseProgram", void, (unsigned program)) \
    X(vertexAttribPointer, "glVertexAttribPointer", void, (unsigned index, int size, unsigned type, unsigned char normalized, int stride, const void* pointer)) \
    X(viewport, "glViewport", void, (int x, int y, int width, int height))
// clang-format on

struct Gles2Api
{
#define APP_HAL_GLES2_MEMBER(member, name, ret, params) ret(*member) params = nullptr;
    APP_HAL_GLES2(APP_HAL_GLES2_MEMBER)
#undef APP_HAL_GLES2_MEMBER

    // True when every entry point was resolved.
    bool complete() const noexcept
    {
        bool ok = true;
#define APP_HAL_GLES2_CHECK(member, name, ret, params) ok = ok && member != nullptr;
        APP_HAL_GLES2(APP_HAL_GLES2_CHECK)
#undef APP_HAL_GLES2_CHECK
        return ok;
    }
};

// The GLES2 enum values the GUI uses (the ABI's numbers, so no GL header is needed above the platform).
namespace gl
{
inline constexpr unsigned kColorBufferBit = 0x4000;
inline constexpr unsigned kTriangles = 0x0004, kTriangleStrip = 0x0005;
inline constexpr unsigned kBlend = 0x0BE2, kScissorTest = 0x0C11;
inline constexpr unsigned kSrcAlpha = 0x0302, kOneMinusSrcAlpha = 0x0303, kOne = 1;
inline constexpr unsigned kTexture2D = 0x0DE1, kTexture0 = 0x84C0;
inline constexpr unsigned kRgba = 0x1908, kUnsignedByte = 0x1401, kFloat = 0x1406, kUnsignedShort = 0x1403;
inline constexpr unsigned kArrayBuffer = 0x8892, kElementArrayBuffer = 0x8893, kStreamDraw = 0x88E0,
                          kStaticDraw = 0x88E4, kDynamicDraw = 0x88E8;
inline constexpr unsigned kVertexShader = 0x8B31, kFragmentShader = 0x8B30, kCompileStatus = 0x8B81,
                          kLinkStatus = 0x8B82, kInfoLogLength = 0x8B84;
inline constexpr unsigned kTextureMinFilter = 0x2801, kTextureMagFilter = 0x2800, kTextureWrapS = 0x2802,
                          kTextureWrapT = 0x2803, kNearest = 0x2600, kLinear = 0x2601, kClampToEdge = 0x812F;
inline constexpr unsigned kUnpackAlignment = 0x0CF5, kPackAlignment = 0x0D05;
inline constexpr unsigned kVendor = 0x1F00, kRenderer = 0x1F01, kVersion = 0x1F02;
inline constexpr unsigned kNoError = 0;
} // namespace gl
} // namespace hal
