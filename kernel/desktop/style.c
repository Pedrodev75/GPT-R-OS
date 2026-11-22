#include "style.h"

#ifdef GPT_R_GRAPHICS
#include "../drivers/vga_graphics.h"

static const struct desktop_style palettes[] = {
    {
        .dark = 0, .brand = 0x254b59, .brand_text = 0xffffff,
        .bar = 0xf6f5f0, .surface = 0xfffefa, .panel = 0xeceee8,
        .row = 0xf6f6ef, .border = 0xccd3cb, .selection = 0xd8ece4, .shadow = 0x384950,
        .text = 0x182f35, .muted = 0x50666a, .accent = 0x126756,
        .gold = 0x865511, .green = 0x196747, .red = 0xa33e43, .purple = 0x634e95,
        .console = 0xf5f6ef, .console_text = 0x20373c
    },
    {
        .dark = 1, .brand = 0x25354b, .brand_text = 0xecf8fd,
        .bar = 0x18232e, .surface = 0x1f2d39, .panel = 0x283945,
        .row = 0x24343e, .border = 0x41545f, .selection = 0x324f53, .shadow = 0x101821,
        .text = 0xeaf4f1, .muted = 0xb0c1c6, .accent = 0x8ee1c2,
        .gold = 0xf1ca8d, .green = 0x9ee2ae, .red = 0xffa4a6, .purple = 0xcbbaf3,
        .console = 0x16222b, .console_text = 0xe4f0e9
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

#include "heading.inc"

void desktop_heading(unsigned int x, unsigned int y, const char *label, unsigned int color)
{
    for (; *label; ++label) {
        unsigned char ch = *label;
        const struct ui_glyph *g = &heading_glyphs[(ch >= 32 && ch <= 126 ? ch : '?') - 32];
        if (g->width && g->height)
            vga_graphics_mask(x + g->left, y + 26 + g->top, g->width, g->height,
                heading_mask + g->offset, color);
        x += g->advance;
    }
}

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
