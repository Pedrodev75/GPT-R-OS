#include "console.h"
#include "keyboard.h"
#include "timer.h"
#include "../memory/pages.h"
#include "../apps/app.h"

enum {
    WIDTH = VGA_GRAPHICS_WIDTH,
    HEIGHT = VGA_GRAPHICS_HEIGHT,
    GLYPH_SIZE = VGA_GLYPH_SIZE
};
static volatile unsigned char* video;
static unsigned int pitch;
static unsigned int palette[256];

/* A 1024-pixel RGB row fits in one page. Pages may be physically scattered. */
_Static_assert(WIDTH * sizeof(unsigned int) <= PAGE_SIZE, "Framebuffer row exceeds one page");
static struct frame_row {
    unsigned int *pixels, *shown;
    unsigned short left, right;
} frame_rows[HEIGHT];
static int frame_storage, frame_active, screen_cached, screen_ready;
static unsigned int clip_left, clip_top, clip_right, clip_bottom;
static unsigned int mouse_x, mouse_y;
static int mouse_visible;
static struct {
    unsigned int x, y, width, height;
} drag_outline;

void vga_graphics_clip(unsigned int x, unsigned int y, unsigned int width, unsigned int height)
{
    if (x > WIDTH)
        x = WIDTH;
    if (y > HEIGHT)
        y = HEIGHT;
    clip_left = x;
    clip_top = y;
    clip_right = width < WIDTH - x ? x + width : WIDTH;
    clip_bottom = height < HEIGHT - y ? y + height : HEIGHT;
}

static int allocate_frame(void)
{
    unsigned int row = 0;
    for (; row < HEIGHT; ++row) {
        frame_rows[row].pixels = page_alloc();
        if (!frame_rows[row].pixels) {
            while (row)
                page_free(frame_rows[--row].pixels);
            return -1;
        }
    }

    /* Retain the last presented scene in RAM so unchanged pixels skip VRAM I/O. */
    for (row = 0; row < HEIGHT; ++row) {
        frame_rows[row].shown = page_alloc();
        if (!frame_rows[row].shown) {
            while (row)
                page_free(frame_rows[--row].shown);
            return 1;
        }
    }
    screen_cached = 1;
    return 1;
}

void vga_graphics_begin_frame(void)
{
    if (frame_active)
        return;
    if (!frame_storage)
        frame_storage = allocate_frame();
    if (frame_storage < 0)
        return;
    for (unsigned int row = 0; row < HEIGHT; ++row) {
        frame_rows[row].left = WIDTH;
        frame_rows[row].right = 0;
    }
    frame_active = 1;
}

static void mark_span(struct frame_row *row, unsigned int left, unsigned int right)
{
    if (left < row->left)
        row->left = left;
    if (right > row->right)
        row->right = right;
}

static void init_palette(void)
{
    static const unsigned int base[] = {
        0x000000, 0x0000aa, 0x00aa00, 0x00aaaa,
        0xaa0000, 0xaa00aa, 0xaa5500, 0xaaaaaa,
        0x555555, 0x5555ff, 0x55ff55, 0x55ffff,
        0xff5555, 0xff55ff, 0xffff55, 0xffffff
    };
    for (unsigned int i = 0; i < 16; ++i)
        palette[i] = base[i];
    for (unsigned int i = 0; i < 216; ++i) {
        const unsigned int r = (i / 36) * 51;
        const unsigned int g = (i / 6 % 6) * 51;
        const unsigned int b = (i % 6) * 51;
        palette[16 + i] = (r << 16) | (g << 8) | b;
    }
    for (unsigned int i = 0; i < 24; ++i)
        palette[232 + i] = (i * 255 / 23) * 0x010101;
}

static void put_pixel(volatile unsigned char* pixel, unsigned int rgb)
{
    pixel[0] = rgb;
    pixel[1] = rgb >> 8;
    pixel[2] = rgb >> 16;
}
static void present_pixel(volatile unsigned char *pixel, unsigned int *cached, unsigned int rgb)
{
    if (cached) {
        if (screen_ready && *cached == rgb)
            return;
        *cached = rgb;
    }
    put_pixel(pixel, rgb);
}

/* Four BGR pixels occupy three aligned 32-bit writes. */
static void put_four(volatile unsigned char *pixel, const unsigned int *colors)
{
    volatile unsigned int *words = (volatile unsigned int *)pixel;
    words[0] = colors[0] | (colors[1] << 24);
    words[1] = (colors[1] >> 8) | (colors[2] << 16);
    words[2] = (colors[2] >> 16) | (colors[3] << 8);
}

static void present_row(unsigned int y, const struct frame_row *row)
{
    unsigned int x = row->left;
    volatile unsigned char *pixel = video + y * pitch + x * 3;
    unsigned int *shown = screen_cached ? row->shown : 0;
    for (; x < row->right && ((unsigned long long)pixel & 3); ++x, pixel += 3)
        present_pixel(pixel, shown ? shown + x : 0, row->pixels[x]);
    for (; x + 4 <= row->right; x += 4, pixel += 12) {
        const unsigned int *colors = row->pixels + x;
        unsigned int *previous = shown ? shown + x : 0;
        if (previous && screen_ready && previous[0] == colors[0] && previous[1] == colors[1] &&
            previous[2] == colors[2] && previous[3] == colors[3])
            continue;
        put_four(pixel, colors);
        if (previous)
            for (unsigned int i = 0; i < 4; ++i)
                previous[i] = colors[i];
    }
    for (; x < row->right; ++x, pixel += 3)
        present_pixel(pixel, shown ? shown + x : 0, row->pixels[x]);
}

enum { OUTLINE_THICKNESS = 2, OUTLINE_COLOR = 0x61dcf5 };

static int outline_at(unsigned int x, unsigned int y)
{
    if (!drag_outline.width || x < drag_outline.x || y < drag_outline.y)
        return 0;
    x -= drag_outline.x;
    y -= drag_outline.y;
    return x < drag_outline.width && y < drag_outline.height &&
        (x < OUTLINE_THICKNESS || x >= drag_outline.width - OUTLINE_THICKNESS ||
         y < OUTLINE_THICKNESS || y >= drag_outline.height - OUTLINE_THICKNESS);
}

static void paint_outline_area(unsigned int left, unsigned int top,
    unsigned int right, unsigned int bottom, int erase)
{
    if (!drag_outline.width)
        return;
    const unsigned int x0 = drag_outline.x, y0 = drag_outline.y;
    const unsigned int x1 = x0 + drag_outline.width, y1 = y0 + drag_outline.height;
    if (left < x0)
        left = x0;
    if (right > x1)
        right = x1;
    if (top < y0)
        top = y0;
    if (bottom > y1)
        bottom = y1;
    if (left >= right || top >= bottom)
        return;

    for (unsigned int y = top; y < bottom; ++y) {
        const int horizontal = y < y0 + OUTLINE_THICKNESS || y >= y1 - OUTLINE_THICKNESS;
        unsigned int x = left;
        while (x < right) {
            if (!horizontal && x >= x0 + OUTLINE_THICKNESS && x < x1 - OUTLINE_THICKNESS) {
                x = x1 - OUTLINE_THICKNESS;
                continue;
            }
            const unsigned int rgb = erase ? frame_rows[y].pixels[x] : OUTLINE_COLOR;
            put_pixel(video + y * pitch + x * 3, rgb);
            ++x;
        }
    }
}

enum { POINTER_WIDTH = 13, POINTER_HEIGHT = 19 };

static void paint_pointer(int erase)
{
    static const unsigned short outline[POINTER_HEIGHT] = {
        0x1000,0x1800,0x1c00,0x1e00,0x1f00,0x1f80,0x1fc0,0x1fe0,0x1ff0,0x1ff8,
        0x1ffc,0x1ffe,0x1fff,0x1fe0,0x1cf0,0x1878,0x1038,0x0018,0
    };
    static const unsigned short inside[POINTER_HEIGHT] = {
        0,0,0x0800,0x0c00,0x0e00,0x0f00,0x0f80,0x0fc0,0x0fe0,0x0ff0,
        0x0ff8,0x0ffc,0x0fe0,0x0ce0,0x0870,0x0030,0x0010,0,0
    };
    if (!mouse_visible || frame_storage <= 0)
        return;
    for (unsigned int dy = 0; dy < POINTER_HEIGHT && mouse_y + dy < HEIGHT; ++dy) {
        const unsigned int y = mouse_y + dy;
        volatile unsigned char *pixel = video + y * pitch + mouse_x * 3;
        for (unsigned int dx = 0; dx < POINTER_WIDTH && mouse_x + dx < WIDTH; ++dx) {
            const unsigned int bit = 0x1000 >> dx;
            if (outline[dy] & bit) {
                const unsigned int x = mouse_x + dx;
                const unsigned int rgb = erase ?
                    (outline_at(x, y) ? OUTLINE_COLOR : frame_rows[y].pixels[x]) :
                    (inside[dy] & bit ? 0xf5fcff : 0x122035);
                put_pixel(pixel + dx * 3, rgb);
            }
        }
    }
}

static void refresh_overlays(unsigned int x, unsigned int y, unsigned int right, unsigned int bottom)
{
    paint_outline_area(x, y, right, bottom, 0);
    if (mouse_visible && x < mouse_x + POINTER_WIDTH && right > mouse_x &&
        y < mouse_y + POINTER_HEIGHT && bottom > mouse_y)
        paint_pointer(0);
}

void vga_graphics_mouse_cursor(unsigned int x, unsigned int y, int visible)
{
    visible = visible && x < WIDTH && y < HEIGHT;
    if (mouse_visible == visible && (!visible || (mouse_x == x && mouse_y == y)))
        return;
    unsigned long long flags;
    __asm__ volatile ("pushfq; pop %0; cli" : "=r"(flags) : : "memory");
    paint_pointer(1);
    mouse_x = x;
    mouse_y = y;
    mouse_visible = visible;
    paint_pointer(0);
    if (flags & 0x200)
        __asm__ volatile ("sti" : : : "memory");
}

void vga_graphics_drag_outline(unsigned int x, unsigned int y,
    unsigned int width, unsigned int height)
{
    if (frame_storage <= 0 || x >= WIDTH || y >= HEIGHT)
        return;
    if (width > WIDTH - x)
        width = WIDTH - x;
    if (height > HEIGHT - y)
        height = HEIGHT - y;
    if (width < 2 * OUTLINE_THICKNESS || height < 2 * OUTLINE_THICKNESS)
        width = height = 0;
    if (drag_outline.width == width && (!width ||
        (drag_outline.x == x && drag_outline.y == y && drag_outline.height == height)))
        return;

    unsigned long long flags;
    __asm__ volatile ("pushfq; pop %0; cli" : "=r"(flags) : : "memory");
    paint_outline_area(0, 0, WIDTH, HEIGHT, 1);
    drag_outline.x = x;
    drag_outline.y = y;
    drag_outline.width = width;
    drag_outline.height = height;
    paint_outline_area(0, 0, WIDTH, HEIGHT, 0);
    paint_pointer(0);
    if (flags & 0x200)
        __asm__ volatile ("sti" : : : "memory");
}

void vga_graphics_end_frame(void)
{
    if (!frame_active)
        return;
    for (unsigned int y = 0; y < HEIGHT; ++y) {
        const struct frame_row *row = &frame_rows[y];
        if (row->left >= row->right)
            continue;
        present_row(y, row);
    }
    screen_ready = screen_cached;
    frame_active = 0;
    paint_outline_area(0, 0, WIDTH, HEIGHT, 0);
    paint_pointer(0);
}

/* boot.S copies the BIOS 8x8 font here before entering long mode. */
static const unsigned char* const font = (const unsigned char*)0x6000;

void vga_graphics_fill(unsigned int x, unsigned int y, unsigned int width,
    unsigned int height, unsigned int rgb)
{
    const unsigned int right = x + width < clip_right ? x + width : clip_right;
    const unsigned int bottom = y + height < clip_bottom ? y + height : clip_bottom;
    if (x < clip_left)
        x = clip_left;
    if (y < clip_top)
        y = clip_top;
    if (x >= right || y >= bottom)
        return;

    for (unsigned int line = y; line < bottom; ++line) {
        struct frame_row *row = &frame_rows[line];
        if (frame_storage > 0)
            for (unsigned int col = x; col < right; ++col)
                row->pixels[col] = rgb;
        if (frame_active) {
            mark_span(row, x, right);
        } else {
            volatile unsigned char *pixel = video + line * pitch + x * 3;
            for (unsigned int col = x; col < right; ++col, pixel += 3)
                present_pixel(pixel, screen_cached ? row->shown + col : 0, rgb);
        }
    }
    if (!frame_active)
        refresh_overlays(x, y, right, bottom);
}

static unsigned int blend_coverage(unsigned int under, unsigned int over, unsigned int a)
{
    const unsigned int r = ((under >> 16) * (15 - a) + (over >> 16) * a) / 15;
    const unsigned int g = (((under >> 8) & 255) * (15 - a) + ((over >> 8) & 255) * a) / 15;
    const unsigned int b = ((under & 255) * (15 - a) + (over & 255) * a) / 15;
    return (r << 16) | (g << 8) | b;
}

static void raster_mask(unsigned int x, unsigned int y, unsigned int width,
    unsigned int height, const unsigned char *coverage, unsigned int rgb, const unsigned int *tints)
{
    const unsigned int left = x < clip_left ? clip_left : x;
    const unsigned int top = y < clip_top ? clip_top : y;
    const unsigned int right = x + width < clip_right ? x + width : clip_right;
    const unsigned int bottom = y + height < clip_bottom ? y + height : clip_bottom;
    if (left >= right || top >= bottom)
        return;
    for (unsigned int row = top; row < bottom; ++row) {
        struct frame_row *line = &frame_rows[row];
        volatile unsigned char *pixels = video + row * pitch;
        if (frame_active)
            mark_span(line, left, right);
        for (unsigned int col = left; col < right; ++col) {
            const unsigned int index = (row - y) * width + col - x;
            const unsigned int a = tints ? coverage[index] >> 4 : (coverage[index / 2] >> (index % 2 ? 0 : 4)) & 15;
            if (!a || (frame_storage <= 0 && a < 8))
                continue;
            unsigned int color = tints ? tints[coverage[index] & 15] : rgb;
            if (frame_storage > 0) {
                if (a < 15)
                    color = blend_coverage(line->pixels[col], color, a);
                line->pixels[col] = color;
            }
            if (!frame_active)
                present_pixel(pixels + col * 3, screen_cached ? line->shown + col : 0, color);
        }
    }
    if (!frame_active)
        refresh_overlays(left, top, right, bottom);
}

void vga_graphics_mask(unsigned int x, unsigned int y, unsigned int width,
    unsigned int height, const unsigned char *coverage, unsigned int rgb)
{
    raster_mask(x, y, width, height, coverage, rgb, 0);
}

void vga_graphics_sprite(unsigned int x, unsigned int y, unsigned int size,
    const unsigned char *pixels, const unsigned int tints[16])
{
    raster_mask(x, y, size, size, pixels, 0, tints);
}

static void rect(unsigned int x, unsigned int y, unsigned int width,
    unsigned int height, unsigned char color)
{
    vga_graphics_fill(x, y, width, height, palette[color]);
}

static void draw_text(unsigned int x, unsigned int y, const char *text, unsigned char color)
{
    while (*text) {
        vga_graphics_overlay_glyph(x, y, (unsigned char)*text++, palette[color]);
        x += VGA_OVERLAY_CELL_WIDTH;
    }
}

enum { COLUMNS = CONSOLE_WIDTH, CELL_COUNT = COLUMNS * CONSOLE_HEIGHT };
static unsigned short cells[CELL_COUNT];
static unsigned int console_x, console_y;
/* Zero means hidden, including before the shell starts. */
static unsigned int cursor_slot;
static unsigned int cursor_visible;
static volatile int overlay_active;
/* Seven rows per glyph, five pixels packed into each row. */
static const unsigned char terminal_font['z' - '0' + 1][7] = {
    ['A' - '0'] = { 0x0e, 0x11, 0x11, 0x1f, 0x11, 0x11, 0x11 },
    ['B' - '0'] = { 0x1e, 0x11, 0x11, 0x1e, 0x11, 0x11, 0x1e },
    ['C' - '0'] = { 0x0e, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0e },
    ['D' - '0'] = { 0x1e, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1e },
    ['E' - '0'] = { 0x1f, 0x10, 0x10, 0x1e, 0x10, 0x10, 0x1f },
    ['F' - '0'] = { 0x1f, 0x10, 0x10, 0x1e, 0x10, 0x10, 0x10 },
    ['G' - '0'] = { 0x0e, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0f },
    ['H' - '0'] = { 0x11, 0x11, 0x11, 0x1f, 0x11, 0x11, 0x11 },
    ['I' - '0'] = { 0x0e, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0e },
    ['J' - '0'] = { 0x07, 0x02, 0x02, 0x02, 0x12, 0x12, 0x0c },
    ['K' - '0'] = { 0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11 },
    ['L' - '0'] = { 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1f },
    ['M' - '0'] = { 0x11, 0x1b, 0x15, 0x15, 0x11, 0x11, 0x11 },
    ['N' - '0'] = { 0x11, 0x19, 0x19, 0x15, 0x13, 0x13, 0x11 },
    ['O' - '0'] = { 0x0e, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0e },
    ['P' - '0'] = { 0x1e, 0x11, 0x11, 0x1e, 0x10, 0x10, 0x10 },
    ['Q' - '0'] = { 0x0e, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0d },
    ['R' - '0'] = { 0x1e, 0x11, 0x11, 0x1e, 0x14, 0x12, 0x11 },
    ['S' - '0'] = { 0x0f, 0x10, 0x10, 0x0e, 0x01, 0x01, 0x1e },
    ['T' - '0'] = { 0x1f, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04 },
    ['U' - '0'] = { 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0e },
    ['V' - '0'] = { 0x11, 0x11, 0x11, 0x11, 0x11, 0x0a, 0x04 },
    ['W' - '0'] = { 0x11, 0x11, 0x11, 0x15, 0x15, 0x1b, 0x11 },
    ['X' - '0'] = { 0x11, 0x11, 0x0a, 0x04, 0x0a, 0x11, 0x11 },
    ['Y' - '0'] = { 0x11, 0x11, 0x0a, 0x04, 0x04, 0x04, 0x04 },
    ['Z' - '0'] = { 0x1f, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1f },
    ['a' - '0'] = { 0x00, 0x00, 0x0e, 0x01, 0x0f, 0x11, 0x0f },
    ['b' - '0'] = { 0x10, 0x10, 0x1e, 0x11, 0x11, 0x11, 0x1e },
    ['c' - '0'] = { 0x00, 0x00, 0x0f, 0x10, 0x10, 0x10, 0x0f },
    ['d' - '0'] = { 0x01, 0x01, 0x0f, 0x11, 0x11, 0x11, 0x0f },
    ['e' - '0'] = { 0x00, 0x00, 0x0e, 0x11, 0x1f, 0x10, 0x0f },
    ['f' - '0'] = { 0x06, 0x09, 0x09, 0x1c, 0x08, 0x08, 0x08 },
    ['g' - '0'] = { 0x00, 0x00, 0x0f, 0x11, 0x11, 0x0f, 0x01 },
    ['h' - '0'] = { 0x10, 0x10, 0x1e, 0x11, 0x11, 0x11, 0x11 },
    ['i' - '0'] = { 0x04, 0x00, 0x0c, 0x04, 0x04, 0x04, 0x0e },
    ['j' - '0'] = { 0x02, 0x00, 0x06, 0x02, 0x02, 0x02, 0x12 },
    ['k' - '0'] = { 0x10, 0x10, 0x11, 0x12, 0x1c, 0x12, 0x11 },
    ['l' - '0'] = { 0x0c, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0e },
    ['m' - '0'] = { 0x00, 0x00, 0x1a, 0x15, 0x15, 0x15, 0x15 },
    ['n' - '0'] = { 0x00, 0x00, 0x1e, 0x11, 0x11, 0x11, 0x11 },
    ['o' - '0'] = { 0x00, 0x00, 0x0e, 0x11, 0x11, 0x11, 0x0e },
    ['p' - '0'] = { 0x00, 0x00, 0x1e, 0x11, 0x11, 0x11, 0x1e },
    ['q' - '0'] = { 0x00, 0x00, 0x0f, 0x11, 0x11, 0x0f, 0x01 },
    ['r' - '0'] = { 0x00, 0x00, 0x16, 0x19, 0x10, 0x10, 0x10 },
    ['s' - '0'] = { 0x00, 0x00, 0x0f, 0x10, 0x0e, 0x01, 0x1e },
    ['t' - '0'] = { 0x08, 0x08, 0x1e, 0x08, 0x08, 0x09, 0x06 },
    ['u' - '0'] = { 0x00, 0x00, 0x11, 0x11, 0x11, 0x11, 0x0f },
    ['v' - '0'] = { 0x00, 0x00, 0x11, 0x11, 0x11, 0x0a, 0x04 },
    ['w' - '0'] = { 0x00, 0x00, 0x11, 0x11, 0x15, 0x15, 0x0a },
    ['x' - '0'] = { 0x00, 0x00, 0x11, 0x0a, 0x04, 0x0a, 0x11 },
    ['y' - '0'] = { 0x00, 0x00, 0x11, 0x11, 0x11, 0x0f, 0x01 },
    ['z' - '0'] = { 0x00, 0x00, 0x1f, 0x02, 0x04, 0x08, 0x1f },
    ['0' - '0'] = { 0x0e, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0e },
    ['1' - '0'] = { 0x04, 0x0c, 0x04, 0x04, 0x04, 0x04, 0x0e },
    ['2' - '0'] = { 0x0e, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1f },
    ['3' - '0'] = { 0x1e, 0x01, 0x01, 0x06, 0x01, 0x01, 0x1e },
    ['4' - '0'] = { 0x02, 0x06, 0x0a, 0x12, 0x1f, 0x02, 0x02 },
    ['5' - '0'] = { 0x1f, 0x10, 0x10, 0x1e, 0x01, 0x01, 0x1e },
    ['6' - '0'] = { 0x06, 0x08, 0x10, 0x1e, 0x11, 0x11, 0x0e },
    ['7' - '0'] = { 0x1f, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08 },
    ['8' - '0'] = { 0x0e, 0x11, 0x11, 0x0e, 0x11, 0x11, 0x0e },
    ['9' - '0'] = { 0x0e, 0x11, 0x11, 0x0f, 0x01, 0x02, 0x0c },
};

static unsigned char letter_row(unsigned char ch, unsigned int row)
{
    if (row == 7) {
        if (ch == 'g' || ch == 'y')
            return 0x38;
        if (ch == 'p')
            return 0x40;
        if (ch == 'j')
            return 0x18;
        return 0;
    }
    return terminal_font[ch - '0'][row] << 2;
}

static unsigned char glyph_row(unsigned char ch, unsigned int row)
{
    static const unsigned char accents[][2] = {
        { 0x08, 0x10 },{ 0x20, 0x10 },{ 0x14, 0x28 },{ 0x10, 0x28 }
    };
    static const char vowels[] = "aeiouAEIOU";

    if (row < VGA_ACCENT_ROWS) {
        if (ch >= 0x82 && ch < 0xaa)
            return accents[(ch - 0x82) / 10][row];
        if (ch >= 0xf0 && ch <= 0xf3)
            return accents[ch - 0xf0][row];
        return 0;
    }

    row -= VGA_ACCENT_ROWS;
    if (ch >= 0xf0 && ch <= 0xf3)
        return 0;
    if (ch == 0x80 || ch == 0x81) {
        const unsigned char base = ch == 0x80 ? 'c' : 'C';
        if (row == 7)
            return 0x18;
        if (row == 6)
            return letter_row(base, row) | 0x08;
        return letter_row(base, row);
    }
    if (ch >= 0x82 && ch < 0xaa) {
        ch = vowels[(ch - 0x82) % 10];
        /* The accent takes the place of the dot on lowercase i. */
        if (ch == 'i' && row == 0)
            return 0;
    }
    if ((ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z') ||
        (ch >= 'a' && ch <= 'z'))
        return letter_row(ch, row);
    return font[(ch < 128 ? ch : '?') * GLYPH_SIZE + row];
}

static void overlay_glyph(unsigned int x, unsigned int y,
    unsigned char glyph, unsigned int rgb, unsigned int background)
{
    const unsigned int left = x < clip_left ? clip_left : x;
    const unsigned int top = y < clip_top ? clip_top : y;
    const unsigned int right = x + VGA_OVERLAY_CELL_WIDTH < clip_right ?
        x + VGA_OVERLAY_CELL_WIDTH : clip_right;
    const unsigned int bottom = y + VGA_OVERLAY_GLYPH_HEIGHT < clip_bottom ?
        y + VGA_OVERLAY_GLYPH_HEIGHT : clip_bottom;
    if (left >= right || top >= bottom)
        return;
    for (unsigned int row = top; row < bottom; ++row) {
        const unsigned char bits = glyph_row(glyph, (row - y) / VGA_GLYPH_SCALE);
        struct frame_row *line = &frame_rows[row];
        volatile unsigned char *pixels = video + row * pitch;
        if (frame_active && (bits || background <= 0xffffff))
            mark_span(line, left, right);
        for (unsigned int col = left; col < right; ++col) {
            const unsigned int source_x = (col - x) / VGA_GLYPH_SCALE;
            const unsigned int color = bits & (0x80 >> source_x) ? rgb : background;
            if (color > 0xffffff)
                continue;
            if (frame_storage > 0)
                line->pixels[col] = color;
            if (!frame_active)
                present_pixel(pixels + col * 3, screen_cached ? line->shown + col : 0, color);
        }
    }
    if (!frame_active)
        refresh_overlays(left, top, right, bottom);
}

void vga_graphics_overlay_glyph(unsigned int x, unsigned int y,
    unsigned char glyph, unsigned int rgb)
{
    overlay_glyph(x, y, glyph, rgb, 0x1000000);
}

void vga_graphics_overlay_cell(unsigned int x, unsigned int y,
    unsigned char glyph, unsigned int foreground, unsigned int background)
{
    overlay_glyph(x, y, glyph, foreground, background);
}

struct console_glyph {
    unsigned short offset;
    unsigned char width, height;
    signed char left, top;
};

#include "console_font.inc"

void vga_graphics_console_glyph(unsigned int x, unsigned int y,
    unsigned char glyph, unsigned int rgb)
{
    unsigned int index;
    if (glyph >= 32 && glyph <= 126)
        index = glyph - 32;
    else if (glyph >= 0x80 && glyph <= 0xa9)
        index = 95 + glyph - 0x80;
    else if (glyph == 0xf0)
        index = 95 + 42;
    else if (glyph >= 0xf1 && glyph <= 0xf3) {
        static const unsigned char marks[] = {'`', '~', '^'};
        index = marks[glyph - 0xf1] - 32;
    } else {
        index = '?' - 32;
    }
    const struct console_glyph *g = &console_glyphs[index];
    if (g->width && g->height)
        vga_graphics_mask(x + 2 + g->left, y + 18 + g->top,
            g->width, g->height, console_mask + g->offset, rgb);
}

/* GUI_TEXT supplies printable ASCII and reserves a 16 x 20 cell per byte. */
void vga_graphics_app_glyph(unsigned int x, unsigned int y, unsigned char glyph, unsigned int rgb)
{
    const struct console_glyph *g = &console_glyphs[(glyph >= 32 && glyph <= 126 ? glyph : '?') - 32];
    if (g->width && g->height)
        vga_graphics_mask(x + 2 + g->left, y + 16 + g->top,
            g->width, g->height, console_mask + g->offset, rgb);
}

static int console_dark = 1, console_custom;
static const unsigned int console_ink[2][16] = {
    {0x182638, 0x1e50aa, 0x11613e, 0x00647b, 0xa12d3d, 0x884683, 0x754209, 0x334861,
     0x4e6178, 0x125db2, 0x116343, 0x116878, 0xa72a3c, 0x723c93, 0x74510c, 0x20373c},
    {0x16222b, 0x80adf8, 0x89cfa9, 0x8cc9d5, 0xf0a0a6, 0xe2a9e6, 0xf3bd8b, 0xd0d9e7,
     0xabbace, 0x98bcff, 0x99deb8, 0xa1deeb, 0xffa0ab, 0xe6b6fc, 0xf9d491, 0xe6edf7}
};

void vga_graphics_set_console_theme(int dark)
{
    console_dark = dark != 0;
}

void vga_graphics_use_custom_console_colors(void)
{
    console_custom = 1;
}

static unsigned int console_foreground(unsigned short value)
{
    const unsigned int index = (value >> 8) & 15;
    return console_custom ? palette[index] : console_ink[console_dark][index];
}

static void render_cell(unsigned int cell, unsigned short value)
{
    const unsigned int foreground = console_foreground(value);
    const unsigned int background = console_custom ? palette[(value >> 12) & 7] :
        console_dark ? 0x16222b : 0xf5f6ef;
    const unsigned int x = console_x + (cell % COLUMNS) * VGA_CELL_WIDTH;
    const unsigned int y = console_y + (cell / COLUMNS) * VGA_LINE_HEIGHT;
    /* The two reserved console rows form the masthead in the desktop. */
    if (!console_custom && cell < COLUMNS * 2) {
        const unsigned int panel = console_dark ? 0x283945 : 0xe3eae2;
        vga_graphics_fill(x, y, VGA_CELL_WIDTH, VGA_LINE_HEIGHT, panel);
        if (cell >= COLUMNS)
            vga_graphics_fill(x, y + VGA_LINE_HEIGHT - 1, VGA_CELL_WIDTH, 1,
                console_dark ? 0x41545f : 0xccd3cb);
    } else {
        vga_graphics_fill(x, y, VGA_CELL_WIDTH, VGA_LINE_HEIGHT, background);
    }
    if ((unsigned char)value != ' ')
        vga_graphics_console_glyph(x, y, (unsigned char)value, foreground);
}

static void redraw_cursor(void)
{
    const unsigned int cell = cursor_slot - 1;
    render_cell(cell, cells[cell]);
    if (cursor_visible)
        vga_graphics_fill(console_x + cell % COLUMNS * VGA_CELL_WIDTH,
            console_y + cell / COLUMNS * VGA_LINE_HEIGHT + VGA_OVERLAY_GLYPH_HEIGHT,
            VGA_CELL_WIDTH, 1, console_foreground(cells[cell]));
}

void vga_graphics_put(unsigned int cell, unsigned short value)
{
    if (cell < CELL_COUNT) {
        cells[cell] = value;
        if (!overlay_active)
            render_cell(cell, value);
    }
}

unsigned short vga_graphics_get(unsigned int cell)
{
    return cells[cell];
}

void vga_graphics_cursor(unsigned int cell)
{
    if (overlay_active && cell < CELL_COUNT)
        return;
    unsigned long long flags;
    __asm__ volatile ("pushfq; pop %0; cli" : "=r"(flags) : : "memory");
    if (cursor_slot)
        render_cell(cursor_slot - 1, cells[cursor_slot - 1]);
    cursor_slot = cell < CELL_COUNT ? cell + 1 : 0;
    cursor_visible = 1;
    if (cursor_slot)
        redraw_cursor();
    if (flags & 0x200)
        __asm__ volatile ("sti" : : : "memory");
}

void vga_graphics_blink(void)
{
    if (cursor_slot) {
        cursor_visible ^= 1;
        redraw_cursor();
    }
}

static void clear_console_margins(void)
{
    const unsigned int right = COLUMNS * VGA_CELL_WIDTH;
    const unsigned int bottom = CONSOLE_HEIGHT * VGA_LINE_HEIGHT;
    rect(right, 0, WIDTH - right, bottom, 0);
    rect(0, bottom, WIDTH, HEIGHT - bottom, 0);
}

void vga_graphics_init(void)
{
    /* Firmware mode info and the virtual window established by boot.S. */
    const unsigned int physical = *(const volatile unsigned int*)0x6428;
    pitch = *(const volatile unsigned short*)0x6410;
    video = (volatile unsigned char*)(0x100000000ull + (physical & 0x1fffff));
    init_palette();
    frame_storage = frame_active = mouse_visible = 0;
    screen_cached = screen_ready = 0;
    drag_outline.width = 0;
    vga_graphics_clip(0, 0, WIDTH, HEIGHT);
    console_x = console_y = 0;
    cursor_slot = 0;
    cursor_visible = 0;
    overlay_active = 0;
    clear_console_margins();
}

void vga_graphics_begin_overlay(void)
{
    vga_graphics_cursor(CELL_COUNT);
    overlay_active = 1;
}

void vga_graphics_place_console(unsigned int x, unsigned int y)
{
    if (x <= WIDTH - COLUMNS * VGA_CELL_WIDTH &&
        y <= HEIGHT - CONSOLE_HEIGHT * VGA_LINE_HEIGHT) {
        console_x = x;
        console_y = y;
    }
}

static void paint_timer_row(int resume)
{
    unsigned long long flags;
    __asm__ volatile ("pushfq; pop %0; cli" : "=r"(flags) : : "memory");
    for (unsigned int cell = COLUMNS; cell < 2 * COLUMNS; ++cell)
        render_cell(cell, cells[cell]);
    if (resume)
        overlay_active = 0;
    if (flags & 0x200)
        __asm__ volatile ("sti" : : : "memory");
}

void vga_graphics_snapshot_console(void)
{
    /* Only the timer row can change while an overlay owns the screen. */
    for (unsigned int cell = 0; cell < CELL_COUNT; ++cell)
        if (cell / COLUMNS != 1)
            render_cell(cell, cells[cell]);
    paint_timer_row(0);
}

void vga_graphics_resume_console(void)
{
    /* The timer can tick between composing and presenting a frame. */
    paint_timer_row(1);
}

void vga_graphics_scroll(unsigned int first_row, unsigned short blank)
{
    const int visible = !overlay_active;
    if (visible) {
        vga_graphics_begin_overlay();
        vga_graphics_begin_frame();
    }
    for (unsigned int cell = first_row * COLUMNS; cell < CELL_COUNT; ++cell) {
        const unsigned short next = cell + COLUMNS < CELL_COUNT ? cells[cell + COLUMNS] : blank;
        if (cells[cell] != next) {
            cells[cell] = next;
            if (visible)
                render_cell(cell, next);
        }
    }
    if (visible) {
        vga_graphics_end_frame();
        vga_graphics_resume_console();
    }
}

void vga_graphics_present_panic(void)
{
    if (!video)
        return;

    /* Fatal diagnostics bypass any unfinished desktop frame and its RAM buffers. */
    frame_active = 0;
    frame_storage = -1;
    screen_cached = screen_ready = 0;
    cursor_slot = 0;
    mouse_visible = 0;
    drag_outline.width = 0;
    const unsigned short blank = (cells[0] & 0xff00) | ' ';
    vga_graphics_clip(0, 0, WIDTH, HEIGHT);
    vga_graphics_fill(0, 0, WIDTH, HEIGHT, palette[(blank >> 12) & 7]);
    vga_graphics_place_console(VGA_CELL_WIDTH, VGA_LINE_HEIGHT);
    for (unsigned int cell = 0; cell < CELL_COUNT; ++cell)
        if (cells[cell] != blank)
            render_cell(cell, cells[cell]);
}

void vga_graphics_demo(struct keyboard_state* keyboard)
{
    enum { SQUARE = 28, STEP = 4, TOP = 112, BOTTOM = HEIGHT - 36, ANIMATION_TICKS = 12 };
    static const unsigned char colors[] = { 9, 10, 11, 12, 13, 14, 15 };
    unsigned int x = (WIDTH - SQUARE) / 2;
    unsigned int y = (TOP + BOTTOM - SQUARE) / 2;
    unsigned int color = 0;
    unsigned int last = timer_ticks();

    vga_graphics_mouse_cursor(0, 0, 0);
    vga_graphics_begin_overlay();
    vga_graphics_begin_frame();
    rect(0, 0, WIDTH, HEIGHT, 0);
    draw_text(24, 20, "GPT-R OS / DEMO", 15);
    for (unsigned int i = 0; i < 256; ++i)
        rect((WIDTH - 512) / 2 + i * 2, 64, 2, 28, i);
    draw_text(24, HEIGHT - 29, "Setas: mover   Esc: voltar", 15);
    rect(x, y, SQUARE, SQUARE, colors[color]);
    vga_graphics_end_frame();

    for (;;) {
        const unsigned int key = keyboard_poll(keyboard);
        if (key == KEY_ESCAPE)
            break;
        unsigned int next_x = x;
        unsigned int next_y = y;
        if (key == KEY_LEFT && x >= STEP)
            next_x -= STEP;
        if (key == KEY_RIGHT && x + SQUARE + STEP <= WIDTH)
            next_x += STEP;
        if (key == KEY_UP && y >= TOP + STEP)
            next_y -= STEP;
        if (key == KEY_DOWN && y + SQUARE + STEP <= BOTTOM)
            next_y += STEP;

        const unsigned int now = timer_ticks();
        const int animate = now - last >= ANIMATION_TICKS;
        if (animate) {
            color = (color + 1) % sizeof(colors);
            last = now;
        }
        if (x != next_x || y != next_y) {
            rect(x, y, SQUARE, SQUARE, 0);
            x = next_x;
            y = next_y;
            rect(x, y, SQUARE, SQUARE, colors[color]);
        }
        else if (animate) {
            rect(x, y, SQUARE, SQUARE, colors[color]);
        }
        if (app_ready())
            app_schedule();
        else if (!key)
            __asm__ volatile ("hlt" : : : "memory");
    }
}
