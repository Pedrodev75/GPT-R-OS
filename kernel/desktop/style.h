#ifndef GPT_R_DESKTOP_STYLE_H
#define GPT_R_DESKTOP_STYLE_H

#ifdef GPT_R_GRAPHICS

struct desktop_style {
    unsigned int wallpaper_top, wallpaper_bottom, wallpaper_ribbon, wallpaper_ink;
    unsigned int bar, surface, panel, row, border, selection, shadow;
    unsigned int text, muted, accent, gold, green, red, purple;
    unsigned int console, console_text;
};

extern const struct desktop_style *desktop_style;
void desktop_style_set(int dark);
unsigned int desktop_glyph_advance(unsigned char ch);
void desktop_draw_glyph(unsigned int x, unsigned int y, unsigned char ch, unsigned int color);
unsigned int desktop_text_width(const char *text);
void desktop_text(unsigned int x, unsigned int y, const char *text, unsigned int color);
void desktop_text_fit(unsigned int x, unsigned int y, const char *text,
    unsigned int color, unsigned int width);

#endif
#endif
