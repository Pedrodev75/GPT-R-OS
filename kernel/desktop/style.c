#include "style.h"

#ifdef GPT_R_GRAPHICS
#include "../drivers/vga_graphics.h"

static const struct desktop_style palettes[] = {
    {
        .wallpaper_top = 0x31597b, .wallpaper_bottom = 0x122e4e,
        .wallpaper_ribbon = 0x5487a8, .wallpaper_ink = 0xffffff,
        .bar = 0xeaf0f6, .surface = 0xffffff, .panel = 0xf3f6fa,
        .row = 0xf8fafd, .border = 0xc5d0dc, .selection = 0xdbeaff, .shadow = 0x173250,
        .text = 0x182638, .muted = 0x4e6178, .accent = 0x125db2,
        .gold = 0x795012, .green = 0x116343, .red = 0xa72a3c, .purple = 0x673e99,
        .console = 0xf6f8fc, .console_text = 0x17273b
    },
    {
        .wallpaper_top = 0x20374e, .wallpaper_bottom = 0x101c2f,
        .wallpaper_ribbon = 0x385a73, .wallpaper_ink = 0xf0f6fc,
        .bar = 0x1d2631, .surface = 0x202a36, .panel = 0x283544,
        .row = 0x242f3e, .border = 0x455469, .selection = 0x304c69, .shadow = 0x0e1724,
        .text = 0xf0f4fa, .muted = 0xb2c0d1, .accent = 0x87bfff,
        .gold = 0xf9c77c, .green = 0x8edab5, .red = 0xffa0ab, .purple = 0xd6b6ff,
        .console = 0x151e29, .console_text = 0xe6edf7
    }
};

const struct desktop_style *desktop_style = &palettes[0];

void desktop_style_set(int dark)
{
    desktop_style = &palettes[dark != 0];
    vga_graphics_set_console_theme(dark);
}

struct ui_glyph {
    unsigned short offset;
    unsigned char width, height, advance;
    signed char left, top;
};

#include "ui_font.inc"

static const struct ui_glyph *glyph(unsigned char ch)
{
    if (ch >= 0x80 && ch <= 0xa9)
        return &ui_glyphs[95 + ch - 0x80];
    return &ui_glyphs[(ch >= 32 && ch <= 126 ? ch : '?') - 32];
}

unsigned int desktop_glyph_advance(unsigned char ch)
{
    return glyph(ch)->advance;
}

static void draw_glyph(unsigned int x, unsigned int y, const struct ui_glyph *g, unsigned int color)
{
    if (g->width && g->height)
        vga_graphics_mask(x + g->left, y + 16 + g->top, g->width, g->height,
            ui_mask + g->offset, color);
}

void desktop_draw_glyph(unsigned int x, unsigned int y, unsigned char ch, unsigned int color)
{
    draw_glyph(x, y, glyph(ch), color);
}

unsigned int desktop_text_width(const char *text)
{
    unsigned int width = 0;
    for (; *text; ++text)
        width += glyph(*text)->advance;
    return width;
}

void desktop_text_fit(unsigned int x, unsigned int y, const char *text,
    unsigned int color, unsigned int width)
{
    for (; *text; ++text) {
        const struct ui_glyph *g = glyph(*text);
        if (g->advance > width || (unsigned int)(g->left + g->width) > width)
            return;
        draw_glyph(x, y, g, color);
        x += g->advance;
        width -= g->advance;
    }
}

void desktop_text(unsigned int x, unsigned int y, const char *text, unsigned int color)
{
    desktop_text_fit(x, y, text, color, x < VGA_GRAPHICS_WIDTH ? VGA_GRAPHICS_WIDTH - x : 0);
}
#endif
