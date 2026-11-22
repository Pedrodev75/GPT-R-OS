#include "file_icons.h"

#ifdef GPT_R_GRAPHICS
#include "tool_view.h"
#include "../fs/file_type.h"

enum file_icon_kind file_icon_kind(const char *name, int folder)
{
    if (folder)
        return FILE_ICON_FOLDER;
    if (file_has_extension(name, ".ASM"))
        return FILE_ICON_ASM;
    if (file_has_extension(name, ".APP"))
        return FILE_ICON_APP;
    if (file_has_extension(name, ".PKG"))
        return FILE_ICON_PKG;
    if (file_has_extension(name, ".TXT") || file_has_extension(name, ".KST"))
        return FILE_ICON_TEXT;
    return FILE_ICON_GENERIC;
}

unsigned int file_icon_color(enum file_icon_kind kind)
{
    const unsigned int colors[] = {
        [FILE_ICON_GENERIC] = TOOL_MUTED, [FILE_ICON_FOLDER] = TOOL_GOLD,
        [FILE_ICON_ASM] = desktop_style->purple, [FILE_ICON_APP] = TOOL_BLUE,
        [FILE_ICON_TEXT] = TOOL_TEXT, [FILE_ICON_PKG] = TOOL_GREEN
    };
    return colors[kind];
}

void file_icon_draw(enum file_icon_kind kind, unsigned int x, unsigned int y,
    unsigned int scale, unsigned int background)
{
    static const enum desktop_symbol symbols[] = {
        SYMBOL_DOCUMENT, SYMBOL_DIRECTORY, SYMBOL_ASM, SYMBOL_EXECUTABLE, SYMBOL_TEXT, SYMBOL_PACKAGE
    };
    (void)background;
    desktop_symbol(symbols[kind], x, y, scale > 1);
}

#endif
