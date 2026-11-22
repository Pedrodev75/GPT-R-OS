#include "style.h"

#ifdef GPT_R_GRAPHICS
#include "../drivers/vga_graphics.h"
#include "icons.inc"
#include "landscape.inc"

static unsigned int tint(unsigned int first, unsigned int last, unsigned int t)
{
    const unsigned int rb = (((first & 0xff00ff) * (256 - t) +
        (last & 0xff00ff) * t) >> 8) & 0xff00ff;
    const unsigned int g = (((first & 0xff00) * (256 - t) +
        (last & 0xff00) * t) >> 8) & 0xff00;
    return rb | g;
}

void desktop_symbol(enum desktop_symbol kind, unsigned int x, unsigned int y, int large)
{
    static const unsigned int pigments[SYMBOL_COUNT] = {
        0x315b72, 0x566ab0, 0xb67324, 0x32866c, 0x586b83, 0x458a98, 0x9c5c64,
        0x74808c, 0xb67324, 0x805b99, 0x267b86, 0x5c79a4, 0x9c5c64
    };
    unsigned int colors[16];
    for (unsigned int i = 0; i < 16; ++i)
        colors[i] = tint(pigments[kind], 0xffffff, i * 256 / 15);
    unsigned int size = large ? 42 : 20;
    unsigned int offset = large ? SYMBOL_COUNT * 20 * 20 : 0;
    vga_graphics_sprite(x, y, size, icon_pixels + offset + kind * size * size, colors);
}

/* Sky, sun, three mountain planes, rock face, foothills, water, glints, shores. */
static const unsigned int horizons[2][12][2] = {
    {{0x849dbb,0xffc796},{0xffedc6,0xffd49c},{0xc6a3a5,0xe5bab0},
     {0xa28fa2,0xb99da7},{0x756e8b,0xa58b99},{0xe1b5aa,0xb294a3},
     {0x557487,0x70969c},{0xddb8a2,0x5b97a0},{0xffdab1,0xd0c6ad},
     {0x53818a,0x437783},{0x34536a,0x224f5d},{0x263d52,0x193e4b}},
    {{0x182441,0x877d9b},{0xddd9e4,0xf1dfc8},{0x656583,0x827c99},
     {0x4f587b,0x677794},{0x383e61,0x565877},{0x938aa3,0x646682},
     {0x334d66,0x526879},{0x77859a,0x284e69},{0xb3b8c8,0x778aa3},
     {0x385367,0x2c475f},{0x28374e,0x1c3147},{0x1b273e,0x121f30}}
};

void desktop_landscape(unsigned int top, unsigned int height)
{
    const unsigned int end = top + height < 716 ? top + height : 716;
    const unsigned int (*palette)[2] = horizons[desktop_style->dark];
    for (unsigned int y = top; y < end; ++y) {
        unsigned int stop = horizon_rows[y + 1];
        for (unsigned int i = horizon_rows[y]; i < stop; ++i) {
            unsigned int material = horizon_runs[i] >> 10;
            unsigned int left = horizon_runs[i] & 1023;
            unsigned int right = i + 1 == stop ? 1024 : horizon_runs[i + 1] & 1023;
            unsigned int t = material == 7 || material == 8 ? (y - 427) * 256 / 289 :
                y < 427 ? y * 256 / 427 : 256;
            vga_graphics_fill(left, y, right - left, 1,
                tint(palette[material][0], palette[material][1], t));
        }
    }
}
#endif
