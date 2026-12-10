/* aLinkBetweenScreens: the size albw-native's bch.c asks for (texture.h: a texture's mip chain in bytes), without its
   decoder (which uploads to OpenGL), and without names the renderer has its own of (pica_sw.c's pica_tex_bpp). */
#include "texture.h"

static int format_bits(int fmt) {
    static const int bpp[PICA_TEX_FORMAT_COUNT] = { 32, 24, 16, 16, 16, 16, 16, 8, 8, 8, 4, 4, 4, 8 };
    return fmt >= 0 && fmt < PICA_TEX_FORMAT_COUNT ? bpp[fmt] : 0;
}
size_t pica_tex_size_mips(int fmt, int w, int h, int levels) {
    size_t s = 0;
    for (int i = 0; i < levels && w >= 8 && h >= 8; i++, w >>= 1, h >>= 1) s += (size_t)w * (size_t)h * (size_t)format_bits(fmt) / 8;
    return s;
}
