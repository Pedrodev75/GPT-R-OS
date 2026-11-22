#ifndef GPT_R_DESKTOP_STYLE_H
#define GPT_R_DESKTOP_STYLE_H

#ifdef GPT_R_GRAPHICS

struct desktop_style {
    int dark;
    unsigned int brand, brand_text;
    unsigned int bar, surface, panel, row, border, selection, shadow;
    unsigned int text, muted, accent, gold, green, red, purple;
    unsigned int console, console_text;
};

extern const struct desktop_style *desktop_style;
enum desktop_symbol {
    SYMBOL_TERMINAL, SYMBOL_EDITOR, SYMBOL_FOLDER, SYMBOL_TASKS, SYMBOL_SETTINGS,
    SYMBOL_TRASH, SYMBOL_CENTER, SYMBOL_DOCUMENT, SYMBOL_DIRECTORY, SYMBOL_ASM,
    SYMBOL_EXECUTABLE, SYMBOL_TEXT, SYMBOL_PACKAGE, SYMBOL_COUNT
};
void desktop_symbol(enum desktop_symbol kind, unsigned int x, unsigned int y, int large);
void desktop_heading(unsigned int x, unsigned int y, const char *label, unsigned int color);
void desktop_landscape(unsigned int top, unsigned int height);
void desktop_style_set(int dark);
unsigned int desktop_glyph_advance(unsigned char ch);
void desktop_draw_glyph(unsigned int x, unsigned int y, unsigned char ch, unsigned int color);
unsigned int desktop_text_width(const char *text);
void desktop_text(unsigned int x, unsigned int y, const char *text, unsigned int color);
void desktop_text_fit(unsigned int x, unsigned int y, const char *text,
    unsigned int color, unsigned int width);

#endif
#endif
