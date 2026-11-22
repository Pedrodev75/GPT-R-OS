#ifndef GPT_R_TOOL_VIEW_H
#define GPT_R_TOOL_VIEW_H

#ifdef GPT_R_GRAPHICS
#include "../drivers/vga_graphics.h"
#include "style.h"

#define TOOL_BG (desktop_style->surface)
#define TOOL_PANEL (desktop_style->panel)
#define TOOL_ROW (desktop_style->row)
#define TOOL_BORDER (desktop_style->border)
#define TOOL_HILITE (desktop_style->selection)
#define TOOL_TEXT (desktop_style->text)
#define TOOL_MUTED (desktop_style->muted)
#define TOOL_BLUE (desktop_style->accent)
#define TOOL_GOLD (desktop_style->gold)
#define TOOL_GREEN (desktop_style->green)
#define TOOL_RED (desktop_style->red)
enum { TOOL_CELL = VGA_OVERLAY_CELL_WIDTH };

static inline void tool_label(unsigned int x, unsigned int y, const char *text, unsigned int color)
{
    desktop_text(x, y, text, color);
}

static inline void tool_number(unsigned int x, unsigned int y, unsigned int number, unsigned int color)
{
    char digits[11];
    unsigned int first = sizeof(digits) - 1;
    digits[first] = 0;
    do {
        digits[--first] = '0' + number % 10;
        number /= 10;
    } while (number);
    desktop_text(x, y, digits + first, color);
}

static inline void tool_button(unsigned int x, unsigned int y, unsigned int width,
    const char *label, unsigned int color, int enabled)
{
    const int primary = enabled && color == TOOL_BLUE;
    vga_graphics_fill(x, y, width, 33, enabled ? primary ? TOOL_BLUE : TOOL_BORDER : TOOL_PANEL);
    vga_graphics_fill(x + 1, y + 1, width - 2, 31, primary ? TOOL_BLUE : enabled ? TOOL_BG : TOOL_PANEL);
    const unsigned int text_width = desktop_text_width(label);
    const unsigned int padding = text_width < width - 12 ? (width - text_width) / 2 : 6;
    desktop_text_fit(x + padding, y + 6, label, primary ? TOOL_BG : enabled ? color : TOOL_MUTED, width - 12);
}

static inline int tool_hit(unsigned int x, unsigned int y, unsigned int left,
    unsigned int top, unsigned int width, unsigned int height)
{
    return x >= left && x - left < width && y >= top && y - top < height;
}
#endif
#endif
