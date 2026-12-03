// GlyphAtlas::embedded: the atlas built into the program. APP_EMBED_ATLAS_0625 (set by src/gui/CMakeLists.txt for
// the unit's build) names the 0.625 atlas file, which the assembler includes as read-only data; other builds carry
// none and load resources/atlas from disk.
#include "gui/render/GlyphAtlas.h"

#if defined(APP_EMBED_ATLAS_0625)
asm(".section .rodata\n"
    ".balign 16\n"
    ".globl freesp16_atlas_0625_begin\n"
    ".hidden freesp16_atlas_0625_begin\n"
    "freesp16_atlas_0625_begin:\n"
    ".incbin \"" APP_EMBED_ATLAS_0625 "\"\n"
    ".globl freesp16_atlas_0625_end\n"
    ".hidden freesp16_atlas_0625_end\n"
    "freesp16_atlas_0625_end:\n"
    ".previous\n");
extern "C" const unsigned char freesp16_atlas_0625_begin[];
extern "C" const unsigned char freesp16_atlas_0625_end[];
#endif

namespace gui
{
std::span<const unsigned char> GlyphAtlas::embedded(float scale) noexcept
{
#if defined(APP_EMBED_ATLAS_0625)
    if (scale == 0.625f)
        return {freesp16_atlas_0625_begin, freesp16_atlas_0625_end};
#endif
    (void) scale;
    return {};
}
} // namespace gui
