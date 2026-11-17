#include "desktop.h"
#include "app_window.h"
#include "shortcuts.h"
#include "file_browser.h"
#include "task_manager.h"
#include "settings.h"
#include "trash.h"
#include "app_center.h"
#include "style.h"
#include "../drivers/timer.h"
#include "../drivers/keyboard.h"
#include "../drivers/mouse.h"
#include "../shell/shell_internal.h"

#ifdef GPT_R_GRAPHICS

enum {
    SCREEN_WIDTH = VGA_GRAPHICS_WIDTH, SCREEN_HEIGHT = VGA_GRAPHICS_HEIGHT,
    BAR_HEIGHT = 52, BAR_Y = SCREEN_HEIGHT - BAR_HEIGHT,
    MENU_X = 14, MENU_WIDTH = 300, MENU_HEIGHT = 364, MENU_Y = BAR_Y - MENU_HEIGHT - 8,
    MENU_ITEM_X = MENU_X + 8, MENU_ITEM_Y = MENU_Y + 47,
    MENU_ITEM_WIDTH = MENU_WIDTH - 16, MENU_ITEM_HEIGHT = 35, MENU_ITEM_STEP = 40,
    TAB_X = 181, TAB_WIDTH = 66, CLOCK_X = 882,
    NO_SHORTCUT = SHORTCUT_COUNT, SHORTCUT_DBL_TICKS = 35, SHORTCUT_TOP = 52
};

enum window_id {
    TERMINAL, EDITOR, EXPLORER, TASKS, SETTINGS, TRASH, CENTER,
    FIRST_APP, NO_WINDOW = FIRST_APP + APP_PROCESS_LIMIT
};

static const char *const builtin_names[FIRST_APP] = {
    "Terminal", "Editor", "Explorador de Arquivos", "Gerenciador de Tarefas",
    "Configuracoes", "Lixeira", "Central de Aplicativos"
};
static const char *const builtin_tabs[FIRST_APP] = {
    "Term", "Edit", "Arq", "Tar", "Conf", "Lix", "Apps"
};

struct window {
    unsigned int x, y, width, height;
    const char *title;
    int open, minimized;
};

static struct window windows[NO_WINDOW];
static enum window_id window_order[NO_WINDOW];
static char app_titles[APP_PROCESS_LIMIT][sizeof(((struct fat16_file *)0)->name)];
static unsigned int last_app_paint, pending_app_paint[APP_PROCESS_LIMIT];
static unsigned int events_since_slice;
static enum window_id focus, menu_choice, dragging;
static int menu_open;
static unsigned int pointer_x, pointer_y, drag_dx, drag_dy, buttons;
static const unsigned char *editor_name;
static unsigned int selected_shortcut, pressed_shortcut, previous_shortcut, shortcut_tick;
static int moving_shortcut;
static enum window_id painted_focus;
static unsigned int painted_visible, painted_open;
static int painted_menu;
static unsigned int clock_hour, clock_minute, clock_checked_at;
static int clock_valid;

static void text(unsigned int x, unsigned int y, const char *label, unsigned int color)
{
    desktop_text(x, y, label, color);
}

static void terminal_icon(unsigned int x, unsigned int y, unsigned int color, unsigned int background)
{
    vga_graphics_fill(x, y, 24, 17, color);
    vga_graphics_fill(x + 2, y + 2, 20, 13, background);
    vga_graphics_fill(x + 5, y + 5, 4, 2, color);
    vga_graphics_fill(x + 8, y + 7, 3, 2, color);
    vga_graphics_fill(x + 5, y + 9, 4, 2, color);
    vga_graphics_fill(x + 13, y + 10, 6, 2, color);
}

static void editor_icon(unsigned int x, unsigned int y, unsigned int color, unsigned int background)
{
    vga_graphics_fill(x + 4, y, 16, 18, color);
    vga_graphics_fill(x + 7, y + 3, 10, 2, background);
    vga_graphics_fill(x + 7, y + 7, 10, 2, background);
    vga_graphics_fill(x + 7, y + 11, 7, 2, background);
}

static void window_icon(enum window_id id, unsigned int x, unsigned int y,
    unsigned int color, unsigned int background)
{
    if (id == EDITOR) {
        editor_icon(x, y, color, background);
    } else if (id == EXPLORER) {
        vga_graphics_fill(x + 1, y + 1, 10, 5, color);
        vga_graphics_fill(x + 1, y + 6, 23, 12, color);
    } else if (id == TASKS) {
        vga_graphics_fill(x + 2, y + 9, 4, 9, color);
        vga_graphics_fill(x + 9, y + 4, 4, 14, color);
        vga_graphics_fill(x + 16, y, 4, 18, color);
    } else if (id == SETTINGS) {
        for (unsigned int row = 0; row < 3; ++row) {
            vga_graphics_fill(x + 2, y + 2 + row * 6, 20, 2, color);
            vga_graphics_fill(x + 5 + (row % 2) * 10, y + row * 6, 4, 6, color);
        }
    } else if (id == TRASH) {
        vga_graphics_fill(x + 3, y + 3, 18, 2, color);
        vga_graphics_fill(x + 9, y, 6, 2, color);
        vga_graphics_fill(x + 6, y + 7, 12, 11, color);
    } else if (id == CENTER) {
        vga_graphics_fill(x + 3, y + 3, 18, 15, color);
        vga_graphics_fill(x + 6, y + 7, 12, 2, background);
        vga_graphics_fill(x + 10, y + 10, 4, 6, background);
    } else {
        terminal_icon(x, y, color, background);
    }
}

static void logo(unsigned int x, unsigned int y, unsigned int color)
{
    vga_graphics_fill(x, y, 20, 4, color);
    vga_graphics_fill(x, y + 6, 4, 14, color);
    vga_graphics_fill(x + 6, y + 7, 14, 4, color);
    vga_graphics_fill(x + 12, y + 13, 4, 4, color);
    vga_graphics_fill(x + 16, y + 17, 4, 4, color);
}

static unsigned int mix(unsigned int a, unsigned int b, unsigned int weight)
{
    const unsigned int inverse = 256 - weight;
    const unsigned int rb = (((a & 0xff00ff) * inverse + (b & 0xff00ff) * weight) >> 8) & 0xff00ff;
    const unsigned int g = (((a & 0xff00) * inverse + (b & 0xff00) * weight) >> 8) & 0xff00;
    return rb | g;
}

static void desktop_background(unsigned int top, unsigned int height)
{
    const struct desktop_style *s = desktop_style;
    const unsigned int end = top + height < BAR_Y ? top + height : BAR_Y;
    for (unsigned int y = top; y < end; ++y) {
        const unsigned int color = mix(s->wallpaper_top, s->wallpaper_bottom, y * 256 / BAR_Y);
        vga_graphics_fill(0, y, SCREEN_WIDTH, 1, color);
        const unsigned int edge = 420 + (BAR_Y - y) * (BAR_Y - y) / 700;
        if (edge < SCREEN_WIDTH) {
            const unsigned int band = 72 + y / 6;
            vga_graphics_fill(edge, y, SCREEN_WIDTH - edge, 1,
                mix(color, s->wallpaper_ribbon, 65));
            if (edge + band < SCREEN_WIDTH)
                vga_graphics_fill(edge + band, y, SCREEN_WIDTH - edge - band, 1,
                    mix(color, s->wallpaper_ribbon, 100));
        }
    }
    logo(24, 15, s->wallpaper_ink);
    text(55, 15, "GPT-R OS", s->wallpaper_ink);
    shortcuts_draw(selected_shortcut);
}

static void draw_window(enum window_id id, int focused, const unsigned char *name)
{
    const struct window *window = &windows[id];
    const unsigned int x = window->x, y = window->y;
    const unsigned int width = window->width + 2 * DESKTOP_FRAME;
    const unsigned int height = window->height + DESKTOP_TITLE_HEIGHT + DESKTOP_FRAME;
    const struct desktop_style *s = desktop_style;
    const unsigned int title = focused ? s->surface : s->panel;
    const unsigned int ink = focused ? s->text : s->muted;
    vga_graphics_fill(x + 4, y + 5, width, height, s->shadow);
    vga_graphics_fill(x, y, width, height, s->border);
    vga_graphics_fill(x + 1, y + 1, width - 2, height - 2, s->surface);
    vga_graphics_fill(x + 1, y + 1, width - 2, DESKTOP_TITLE_HEIGHT - 2, title);
    vga_graphics_fill(x + 1, y + DESKTOP_TITLE_HEIGHT - 1, width - 2, 1, s->border);
    if (focused)
        vga_graphics_fill(x, y, width, 1, s->accent);
    window_icon(id, x + 12, y + 9, focused ? s->accent : s->muted, title);
    desktop_text_fit(x + 46, y + 8, window->title, ink, width - 126);
    if (name) {
        const unsigned int label = 46 + desktop_text_width(window->title);
        text(x + label + 12, y + 8, "/", s->muted);
        desktop_text_fit(x + label + 26, y + 8, (const char *)name, ink, width - label - 106);
    }
    vga_graphics_fill(x + width - 66, y + 18, 12, 2, ink);
    for (unsigned int i = 0; i < 10; ++i) {
        vga_graphics_fill(x + width - 29 + i, y + 13 + i, 2, 1, ink);
        vga_graphics_fill(x + width - 20 - i, y + 13 + i, 2, 1, ink);
    }
}

static void draw_clock(void)
{
    char label[9] = "--:--";
    if (clock_valid) {
        unsigned int hour = clock_hour;
        if (settings_clock_12h()) {
            label[5] = ' ';
            label[6] = hour < 12 ? 'A' : 'P';
            label[7] = 'M';
            hour = (hour + 11) % 12 + 1;
        }
        label[0] = '0' + hour / 10;
        label[1] = '0' + hour % 10;
        label[3] = '0' + clock_minute / 10;
        label[4] = '0' + clock_minute % 10;
    }
    const unsigned int width = desktop_text_width(label);
    vga_graphics_fill(CLOCK_X, BAR_Y + 7, SCREEN_WIDTH - CLOCK_X - 4, 38, desktop_style->bar);
    vga_graphics_fill(CLOCK_X, BAR_Y + 10, 1, 32, desktop_style->border);
    text(SCREEN_WIDTH - 24 - width, BAR_Y + 15, label, desktop_style->text);
}

static unsigned int tab_width(void)
{
    unsigned int count = 0;
    for (unsigned int i = 0; i < NO_WINDOW; ++i)
        count += windows[i].open != 0;
    return count > 10 ? 59 : TAB_WIDTH;
}

static void draw_taskbar(void)
{
    const unsigned int top = BAR_Y + 7;
    const struct desktop_style *s = desktop_style;
    vga_graphics_fill(0, BAR_Y, SCREEN_WIDTH, BAR_HEIGHT, s->bar);
    vga_graphics_fill(0, BAR_Y, SCREEN_WIDTH, 1, s->border);
    vga_graphics_fill(14, top, 158, 38, menu_open ? s->selection : s->panel);
    logo(26, top + 9, s->accent);
    text(57, top + 8, "Iniciar", s->text);
    vga_graphics_fill(131, top + 8, 1, 22, s->border);
    text(141, top + 8, "F1", s->muted);
    const unsigned int width = tab_width();
    unsigned int left = TAB_X;
    for (unsigned int id = 0; id < NO_WINDOW; ++id) {
        if (!windows[id].open)
            continue;
        const int focused = focus == id && !menu_open;
        if (focused)
            vga_graphics_fill(left, top, width, 38, s->selection);
        const char *label = id < FIRST_APP ? builtin_tabs[id] : windows[id].title;
        const unsigned int label_width = desktop_text_width(label);
        desktop_text_fit(left + (label_width < width - 12 ? (width - label_width) / 2 : 6),
            top + 8, label, windows[id].minimized ? s->muted : s->text, width - 12);
        vga_graphics_fill(left + (width - 22) / 2, top + 34, 22, 2,
            focused ? s->accent : windows[id].minimized ? s->border : s->muted);
        left += width + 4;
    }
    draw_clock();
}

static void draw_menu_items(enum window_id choice)
{
    const struct desktop_style *s = desktop_style;
    for (unsigned int item = 0; item < FIRST_APP; ++item) {
        const unsigned int y = MENU_ITEM_Y + item * MENU_ITEM_STEP;
        const int selected = item == (unsigned int)choice;
        const unsigned int tile = selected ? s->surface : s->panel;
        vga_graphics_fill(MENU_ITEM_X, y, MENU_ITEM_WIDTH, MENU_ITEM_HEIGHT,
            selected ? s->selection : s->surface);
        if (selected)
            vga_graphics_fill(MENU_ITEM_X, y + 6, 3, 23, s->accent);
        vga_graphics_fill(MENU_X + 17, y + 3, 34, 29, tile);
        window_icon(item, MENU_X + 22, y + 9, selected ? s->accent : s->muted, tile);
        text(MENU_X + 64, y + 7, builtin_names[item], s->text);
    }
}

static void draw_menu(enum window_id choice)
{
    const struct desktop_style *s = desktop_style;
    vga_graphics_fill(MENU_X + 4, MENU_Y + 5, MENU_WIDTH, MENU_HEIGHT, s->shadow);
    vga_graphics_fill(MENU_X, MENU_Y, MENU_WIDTH, MENU_HEIGHT, s->border);
    vga_graphics_fill(MENU_X + 1, MENU_Y + 1, MENU_WIDTH - 2, MENU_HEIGHT - 2, s->surface);
    vga_graphics_fill(MENU_X + 1, MENU_Y + 1, MENU_WIDTH - 2, 37, s->panel);
    logo(MENU_X + 17, MENU_Y + 9, s->accent);
    text(MENU_X + 50, MENU_Y + 9, "Aplicativos", s->text);
    vga_graphics_fill(MENU_X + 1, MENU_Y + 38, MENU_WIDTH - 2, 1, s->border);
    draw_menu_items(choice);
    vga_graphics_fill(MENU_X + 1, MENU_Y + 325, MENU_WIDTH - 2, 1, s->border);
    text(MENU_X + 17, MENU_Y + 333, "Setas / Enter", s->muted);
}

static int visible(enum window_id id)
{
    return id != NO_WINDOW && windows[id].open && !windows[id].minimized;
}

static unsigned int full_width(const struct window *window)
{
    return window->width + 2 * DESKTOP_FRAME;
}

static unsigned int full_height(const struct window *window)
{
    return window->height + DESKTOP_TITLE_HEIGHT + DESKTOP_FRAME;
}

struct region {
    unsigned int x, y, width, height;
};

static int intersects(struct region a, struct region b)
{
    return a.x < b.x + b.width && b.x < a.x + a.width &&
        a.y < b.y + b.height && b.y < a.y + a.height;
}

static struct region window_region(enum window_id id)
{
    const struct window *window = &windows[id];
    return (struct region){window->x, window->y, full_width(window) + 7, full_height(window) + 8};
}

static void paint_app(enum window_id id, struct region damage)
{
    if (!visible(id) || !intersects(damage, window_region(id)))
        return;
    const struct window *window = &windows[id];
    draw_window(id, focus == id, id == EDITOR ? editor_name : 0);
    const unsigned int x = window->x + DESKTOP_FRAME;
    const unsigned int y = window->y + DESKTOP_TITLE_HEIGHT;
    if (!intersects(damage, (struct region){x, y, window->width, window->height}))
        return;
    if (id == TERMINAL) {
        vga_graphics_place_console(x, y);
        vga_graphics_snapshot_console();
    } else if (id == EDITOR) {
        shell_editor_draw(x, y, 1);
    } else if (id == EXPLORER) {
        browser_draw(x, y, damage.y, damage.height);
    } else if (id == TASKS) {
        tasks_draw(x, y);
    } else if (id == SETTINGS) {
        settings_draw(x, y);
    } else if (id == TRASH) {
        trash_draw(x, y);
    } else if (id == CENTER) {
        center_draw(x, y);
    } else {
        app_window_draw(id - FIRST_APP, x, y, focus == id && !menu_open,
            damage.y, damage.height);
    }
}

static void compose_region(struct region damage)
{
    vga_graphics_clip(damage.x, damage.y, damage.width, damage.height);
    /* A fully covered region can start at the last opaque window beneath it. */
    unsigned int first = 0;
    int covered = 0;
    for (unsigned int i = NO_WINDOW; i; --i) {
        const enum window_id id = window_order[i - 1];
        if (!visible(id))
            continue;
        const struct window *w = &windows[id];
        if (damage.x >= w->x && damage.y >= w->y &&
            damage.x + damage.width <= w->x + full_width(w) &&
            damage.y + damage.height <= w->y + full_height(w)) {
            first = i - 1;
            covered = 1;
            break;
        }
    }
    if (!covered)
        desktop_background(damage.y, damage.height);
    for (unsigned int i = first; i < NO_WINDOW; ++i)
        paint_app(window_order[i], damage);
    if (intersects(damage, (struct region){0, BAR_Y, SCREEN_WIDTH, BAR_HEIGHT}))
        draw_taskbar();
    if (menu_open && intersects(damage,
        (struct region){MENU_X, MENU_Y, MENU_WIDTH + 6, MENU_HEIGHT + 6}))
        draw_menu(menu_choice);
}

static void begin_scene(void)
{
    vga_graphics_begin_overlay();
    vga_graphics_begin_frame();
}

static void present_scene(void)
{
    vga_graphics_clip(0, 0, SCREEN_WIDTH, SCREEN_HEIGHT);
    vga_graphics_end_frame();
    if (focus == TERMINAL && !menu_open)
        vga_graphics_resume_console();
    vga_graphics_mouse_cursor(pointer_x, pointer_y, mouse_available());
}

static unsigned int visibility(void)
{
    unsigned int mask = 0;
    for (unsigned int id = 0; id < NO_WINDOW; ++id)
        if (visible(id))
            mask |= 1u << id;
    return mask;
}

static unsigned int opened_windows(void)
{
    unsigned int mask = 0;
    for (unsigned int id = 0; id < NO_WINDOW; ++id)
        if (windows[id].open)
            mask |= 1u << id;
    return mask;
}

static void remember_scene(void)
{
    painted_focus = focus;
    painted_visible = visibility();
    painted_open = opened_windows();
    painted_menu = menu_open;
}

static void recompose_overlap(enum window_id id)
{
    const struct region raised = window_region(id);
    unsigned int left = SCREEN_WIDTH, top = SCREEN_HEIGHT, right = 0, bottom = 0;
    for (unsigned int other = 0; other < NO_WINDOW; ++other) {
        if (other == id || !visible(other))
            continue;
        const struct region w = window_region(other);
        if (!intersects(raised, w))
            continue;
        const unsigned int x = raised.x > w.x ? raised.x : w.x;
        const unsigned int y = raised.y > w.y ? raised.y : w.y;
        const unsigned int edge_x = raised.x + raised.width < w.x + w.width ?
            raised.x + raised.width : w.x + w.width;
        const unsigned int edge_y = raised.y + raised.height < w.y + w.height ?
            raised.y + raised.height : w.y + w.height;
        if (x < left)
            left = x;
        if (y < top)
            top = y;
        if (edge_x > right)
            right = edge_x;
        if (edge_y > bottom)
            bottom = edge_y;
    }
    if (left < right)
        compose_region((struct region){left, top, right - left, bottom - top});
}

static void repaint_client(enum window_id id)
{
    if (!visible(id))
        return;
    const struct window *window = &windows[id];
    begin_scene();
    compose_region((struct region){window->x + DESKTOP_FRAME, window->y + DESKTOP_TITLE_HEIGHT,
        window->width, window->height});
    present_scene();
}

static void service_clock(void)
{
    const unsigned int now = timer_ticks();
    if (now - clock_checked_at < TIMER_TICKS_PER_SECOND)
        return;
    clock_checked_at = now;
    unsigned int hour, minute;
    if (!rtc_read_time(&hour, &minute) ||
        (clock_valid && hour == clock_hour && minute == clock_minute))
        return;
    clock_valid = 1;
    clock_hour = hour;
    clock_minute = minute;
    begin_scene();
    compose_region((struct region){CLOCK_X, BAR_Y + 7, SCREEN_WIDTH - CLOCK_X, 38});
    present_scene();
}

static void service_tools(void)
{
    service_clock();
    if (visible(EXPLORER) && browser_busy() && browser_step())
        repaint_client(EXPLORER);
    if (windows[TASKS].open && tasks_refresh())
        repaint_client(TASKS);
    if (windows[TRASH].open && trash_refresh())
        repaint_client(TRASH);
}

static void repaint_app_output(int immediate)
{
    int repainting = 0;
    const unsigned int tick = timer_ticks();
    const int ready_to_paint = immediate || tick - last_app_paint >= 3;
    for (unsigned int slot = 0; slot < APP_PROCESS_LIMIT; ++slot) {
        const enum window_id id = FIRST_APP + slot;
        app_window_update(slot);
        pending_app_paint[slot] |= app_window_dirty(slot);
        if (!visible(id)) {
            pending_app_paint[slot] = 0;
            continue;
        }
        const unsigned int mask = pending_app_paint[slot];
        if (!mask || !ready_to_paint)
            continue;
        pending_app_paint[slot] = 0;
        if (!repainting) {
            begin_scene();
            repainting = 1;
        }
        const struct window *w = &windows[id];
        unsigned int bands = mask;
        while (bands) {
            const unsigned int first = __builtin_ctz(bands);
            unsigned int end = first + 1;
            while (bands & (1u << end))
                ++end;
            compose_region((struct region){w->x + DESKTOP_FRAME,
                w->y + DESKTOP_TITLE_HEIGHT + first * VGA_LINE_HEIGHT,
                w->width, (end - first) * VGA_LINE_HEIGHT});
            bands &= ~((1u << end) - 1);
        }
    }
    if (repainting) {
        present_scene();
        last_app_paint = tick;
    }
}

static void repaint_changed(int editor_content)
{
    const unsigned int now_visible = visibility();
    const unsigned int changed = painted_visible ^ now_visible;
    const int focus_changed = painted_focus != focus;
    const int menu_changed = painted_menu != menu_open;
    const int taskbar_changed = painted_open != opened_windows() || focus_changed || menu_changed;
    if (!changed && !taskbar_changed && !editor_content)
        return;

    begin_scene();
    for (unsigned int id = 0; id < NO_WINDOW; ++id) {
        if ((changed & (1u << id)) || (editor_content && id == EDITOR)) {
            compose_region(window_region(id));
        } else if (focus_changed && visible(id) && (id == painted_focus || id == focus)) {
            const struct window *window = &windows[id];
            const unsigned int width = full_width(window), height = full_height(window);
            const unsigned int x = window->x, y = window->y;
            compose_region((struct region){x, y, width, DESKTOP_TITLE_HEIGHT});
            compose_region((struct region){x, y + DESKTOP_TITLE_HEIGHT, 1, height - DESKTOP_TITLE_HEIGHT});
            compose_region((struct region){x + width - 1, y + DESKTOP_TITLE_HEIGHT,
                1, height - DESKTOP_TITLE_HEIGHT});
            compose_region((struct region){x, y + height - 1, width, 1});
        }
    }
    if (focus_changed && visible(focus) && !(changed & (1u << focus)))
        recompose_overlap(focus);
    if (focus_changed || menu_changed) {
        if (visible(painted_focus) && painted_focus >= FIRST_APP)
            app_window_focus(painted_focus - FIRST_APP);
        if (visible(focus) && focus >= FIRST_APP)
            app_window_focus(focus - FIRST_APP);
    }
    if (menu_changed)
        compose_region((struct region){MENU_X, MENU_Y, MENU_WIDTH + 6, MENU_HEIGHT + 6});
    if (taskbar_changed)
        compose_region((struct region){14, BAR_Y + 7, SCREEN_WIDTH - 14, 38});
    present_scene();
    remember_scene();
}

void desktop_repaint(void)
{
    begin_scene();
    compose_region((struct region){0, 0, SCREEN_WIDTH, SCREEN_HEIGHT});
    present_scene();
    remember_scene();
}

void desktop_init(void)
{
    windows[TERMINAL] = (struct window) {
        DESKTOP_TERMINAL_X, DESKTOP_TERMINAL_Y,
        CONSOLE_WIDTH * VGA_CELL_WIDTH, CONSOLE_HEIGHT * VGA_LINE_HEIGHT, "Terminal", 1, 0
    };
    windows[EDITOR] = (struct window) {
        DESKTOP_EDITOR_X, DESKTOP_EDITOR_Y,
        DESKTOP_EDITOR_WIDTH, DESKTOP_EDITOR_HEIGHT, "Editor", 0, 0
    };
    windows[EXPLORER] = (struct window){112, 93, BROWSER_WIDTH, BROWSER_HEIGHT, "Arquivos", 0, 0};
    windows[TASKS] = (struct window){196, 198, TASKS_WIDTH, TASKS_HEIGHT, "Gerenciador de tarefas", 0, 0};
    windows[SETTINGS] = (struct window){227, 202, SETTINGS_WIDTH, SETTINGS_HEIGHT, "Configuracoes", 0, 0};
    windows[TRASH] = (struct window){86, 132, TRASH_WIDTH, TRASH_HEIGHT, "Lixeira", 0, 0};

    windows[CENTER] = (struct window){94, 116, CENTER_WIDTH, CENTER_HEIGHT, "Central de Aplicativos", 0, 0};
    for (unsigned int i = 0; i < NO_WINDOW; ++i)
        window_order[i] = i;
    for (unsigned int slot = 0; slot < APP_PROCESS_LIMIT; ++slot) {
        windows[FIRST_APP + slot].open = 0;
        pending_app_paint[slot] = 0;
        app_window_reset(slot);
    }
    last_app_paint = timer_ticks();
    events_since_slice = 0;
    focus = menu_choice = TERMINAL;
    dragging = NO_WINDOW;
    buttons = menu_open = 0;
    pointer_x = SCREEN_WIDTH / 2;
    pointer_y = SCREEN_HEIGHT / 2;
    selected_shortcut = pressed_shortcut = previous_shortcut = NO_SHORTCUT;
    moving_shortcut = 0;
    shortcuts_init();
    settings_init();
    clock_valid = rtc_read_time(&clock_hour, &clock_minute);
    clock_checked_at = timer_ticks();
    desktop_repaint();
}

static void cancel_drag(void)
{
    if (dragging != NO_WINDOW || moving_shortcut)
        vga_graphics_drag_outline(0, 0, 0, 0);
    dragging = NO_WINDOW;
    pressed_shortcut = NO_SHORTCUT;
    moving_shortcut = 0;
}

static void raise_window(enum window_id id)
{
    unsigned int index = 0;
    while (window_order[index] != id)
        ++index;
    for (; index + 1 < NO_WINDOW; ++index)
        window_order[index] = window_order[index + 1];
    window_order[index] = id;
    focus = id;
}

static void focus_top_window(void)
{
    focus = NO_WINDOW;
    for (unsigned int i = NO_WINDOW; i; --i) {
        if (visible(window_order[i - 1])) {
            focus = window_order[i - 1];
            return;
        }
    }
}

enum app_status desktop_open_app(const struct fat16_volume *volume, const struct fat16_file *file,
    struct app_launch *launch)
{
    unsigned int slot = 0;
    while (slot < APP_PROCESS_LIMIT && windows[FIRST_APP + slot].open)
        ++slot;
    if (slot == APP_PROCESS_LIMIT)
        return APP_LIMIT;

    launch->output = app_window_write;
    launch->context = app_window_context(slot);
    const enum app_status result = app_start(slot, volume, file, launch);
    if (result != APP_STARTED)
        return result;

    app_window_reset(slot);
    pending_app_paint[slot] = 0;
    for (unsigned int i = 0; i < sizeof(file->name); ++i)
        app_titles[slot][i] = file->name[i];
    const enum window_id id = FIRST_APP + slot;
    windows[id] = (struct window){
        272 + slot * 54, 153 + slot * 57, APP_WINDOW_WIDTH, APP_WINDOW_HEIGHT,
        app_titles[slot], 1, 0
    };
    cancel_drag();
    raise_window(id);
    repaint_changed(0);
    return APP_STARTED;
}

void desktop_open_editor(const unsigned char *name)
{
    cancel_drag();
    editor_name = name;
    windows[EDITOR].open = 1;
    windows[EDITOR].minimized = 0;
    raise_window(EDITOR);
    repaint_changed(1);
}

static void focus_window(enum window_id id)
{
    windows[id].open = 1;
    windows[id].minimized = 0;
    cancel_drag();
    raise_window(id);
    repaint_changed(0);
}

void desktop_open_package(unsigned int directory, const struct fat16_file *file)
{
    center_open_package(directory, file);
    focus_window(CENTER);
}

static void hide_window(enum window_id id, int close)
{
    if (close && id == EDITOR && !shell_editor_key(KEY_ESCAPE)) {
        vga_graphics_begin_frame();
        shell_editor_draw(windows[EDITOR].x + DESKTOP_FRAME,
            windows[EDITOR].y + DESKTOP_TITLE_HEIGHT, 0);
        vga_graphics_end_frame();
        return;
    }
    windows[id].open = !close;
    windows[id].minimized = !close;
    if (close && id >= FIRST_APP)
        app_release(id - FIRST_APP);
    if (focus == id)
        focus_top_window();
    cancel_drag();
    repaint_changed(0);
}

void desktop_get_tasks(struct desktop_task tasks[APP_PROCESS_LIMIT])
{
    for (unsigned int slot = 0; slot < APP_PROCESS_LIMIT; ++slot) {
        const struct window *window = &windows[FIRST_APP + slot];
        tasks[slot] = window->open ? (struct desktop_task){
            .name = window->title, .app = app_task_info(slot), .minimized = window->minimized
        } : (struct desktop_task){0};
    }
}

int desktop_end_task(unsigned int pid)
{
    for (unsigned int slot = 0; slot < APP_PROCESS_LIMIT; ++slot) {
        const struct app_task_info info = app_task_info(slot);
        if (info.pid && info.pid == pid && info.state != APP_TASK_FINISHED) {
            app_cancel(slot);
            repaint_app_output(1);
            return 1;
        }
    }
    return 0;
}

int desktop_focus_task(unsigned int pid)
{
    for (unsigned int slot = 0; slot < APP_PROCESS_LIMIT; ++slot) {
        const enum window_id id = FIRST_APP + slot;
        if (windows[id].open && app_task_info(slot).pid == pid) {
            focus_window(id);
            return 1;
        }
    }
    return 0;
}

static void launch(enum window_id choice, unsigned int *row)
{
    menu_open = 0;
    if (choice == EDITOR && !windows[EDITOR].open) {
        shell_edit(row, (const unsigned char *)"/ola.asm");
        if (!windows[EDITOR].open)
            repaint_changed(0);
        return;
    }
    if (choice == EXPLORER && !windows[EXPLORER].open)
        browser_init();
    if (choice == TASKS && !windows[TASKS].open)
        tasks_init();
    if (choice == TRASH && !windows[TRASH].open)
        trash_init();
    if (choice == CENTER && !windows[CENTER].open)
        center_init();
    focus_window(choice);
}

static void toggle_menu(void)
{
    cancel_drag();
    menu_open = !menu_open;
    menu_choice = TERMINAL;
    repaint_changed(0);
}

static int hit(unsigned int x, unsigned int y,
    unsigned int left, unsigned int top, unsigned int width, unsigned int height)
{
    return x >= left && y >= top && x - left < width && y - top < height;
}

static int hit_window(enum window_id id)
{
    if (!visible(id))
        return 0;
    const struct window *w = &windows[id];
    return hit(pointer_x, pointer_y, w->x, w->y, full_width(w), full_height(w));
}

static enum window_id pointed_window(void)
{
    for (unsigned int i = NO_WINDOW; i; --i)
        if (hit_window(window_order[i - 1]))
            return window_order[i - 1];
    return NO_WINDOW;
}

static void repaint_shortcut(unsigned int index)
{
    const struct desktop_shortcut *item = shortcuts_at(index);
    if (item)
        compose_region((struct region){item->x, item->y, SHORTCUT_WIDTH, SHORTCUT_HEIGHT});
}

static void select_shortcut(unsigned int index)
{
    if (selected_shortcut == index)
        return;
    const unsigned int old = selected_shortcut;
    selected_shortcut = index;
    begin_scene();
    repaint_shortcut(old);
    repaint_shortcut(index);
    present_scene();
}

void desktop_shortcut_added(unsigned int index)
{
    select_shortcut(index);
}

static void open_shortcut(unsigned int index)
{
    const struct desktop_shortcut *item = shortcuts_at(index);
    if (!windows[EXPLORER].open)
        browser_init();
    if (browser_open_target(item->target)) {
        focus_window(EXPLORER);
        repaint_client(EXPLORER);
    }
}

static void press_shortcut(int index)
{
    if (index < 0) {
        select_shortcut(NO_SHORTCUT);
        previous_shortcut = NO_SHORTCUT;
        return;
    }
    const struct desktop_shortcut *item = shortcuts_at(index);
    pressed_shortcut = index;
    drag_dx = pointer_x - item->x;
    drag_dy = pointer_y - item->y;
    select_shortcut(index);
}

static void handle_shortcut_drag(int released)
{
    const unsigned int index = pressed_shortcut;
    const struct desktop_shortcut *item = shortcuts_at(index);
    const unsigned int old_x = item->x, old_y = item->y;
    int delta_x = (int)pointer_x - (int)(old_x + drag_dx);
    int delta_y = (int)pointer_y - (int)(old_y + drag_dy);
    if (delta_x < -4 || delta_x > 4 || delta_y < -4 || delta_y > 4)
        moving_shortcut = 1;
    const unsigned int left = pointer_x > drag_dx ? pointer_x - drag_dx : 0;
    const unsigned int top = pointer_y > drag_dy + SHORTCUT_TOP ?
        pointer_y - drag_dy : SHORTCUT_TOP;
    const unsigned int max_x = SCREEN_WIDTH - SHORTCUT_WIDTH;
    const unsigned int max_y = BAR_Y - SHORTCUT_HEIGHT;
    const unsigned int x = left < max_x ? left : max_x;
    const unsigned int y = top < max_y ? top : max_y;
    if (!released) {
        if (moving_shortcut)
            vga_graphics_drag_outline(x, y, SHORTCUT_WIDTH, SHORTCUT_HEIGHT);
        return;
    }

    const int moved = moving_shortcut;
    cancel_drag();
    if (moved) {
        previous_shortcut = NO_SHORTCUT;
        if (shortcuts_move(index, x, y)) {
            begin_scene();
            compose_region((struct region){old_x, old_y, SHORTCUT_WIDTH, SHORTCUT_HEIGHT});
            repaint_shortcut(index);
            present_scene();
        }
    } else if (shortcuts_pick(pointer_x, pointer_y) == (int)index) {
        const unsigned int tick = timer_ticks();
        if (previous_shortcut == index && tick - shortcut_tick <= SHORTCUT_DBL_TICKS) {
            previous_shortcut = NO_SHORTCUT;
            open_shortcut(index);
        } else {
            previous_shortcut = index;
            shortcut_tick = tick;
        }
    }
}

static int client_coordinates(enum window_id id, unsigned int *x, unsigned int *y)
{
    const struct window *w = &windows[id];
    const unsigned int left = w->x + DESKTOP_FRAME, top = w->y + DESKTOP_TITLE_HEIGHT;
    if (!hit(pointer_x, pointer_y, left, top, w->width, w->height))
        return 0;
    *x = pointer_x - left;
    *y = pointer_y - top;
    return 1;
}

static void right_click(void)
{
    if (menu_open || pointed_window() != EXPLORER)
        return;
    unsigned int x, y;
    if (client_coordinates(EXPLORER, &x, &y)) {
        if (focus != EXPLORER)
            focus_window(EXPLORER);
        if (browser_context(x, y))
            repaint_client(EXPLORER);
    }
}

static void click(unsigned int *row)
{
    const unsigned int x = pointer_x, y = pointer_y;
    if (hit(x, y, 14, BAR_Y + 7, 158, 38)) {
        toggle_menu();
        return;
    }
    if (menu_open) {
        for (unsigned int item = 0; item < FIRST_APP; ++item) {
            if (hit(x, y, MENU_ITEM_X, MENU_ITEM_Y + item * MENU_ITEM_STEP,
                MENU_ITEM_WIDTH, MENU_ITEM_HEIGHT)) {
                launch(item, row);
                return;
            }
        }
        toggle_menu();
        return;
    }
    const unsigned int width = tab_width();
    unsigned int tab_x = TAB_X;
    for (unsigned int id = 0; id < NO_WINDOW; ++id) {
        if (!windows[id].open)
            continue;
        if (hit(x, y, tab_x, BAR_Y + 7, width, 38)) {
            if (focus == id)
                hide_window(id, 0);
            else
                focus_window(id);
            return;
        }
        tab_x += width + 4;
    }

    const enum window_id id = pointed_window();
    if (id == NO_WINDOW) {
        press_shortcut(shortcuts_pick(x, y));
        return;
    }
    previous_shortcut = NO_SHORTCUT;
    struct window *w = &windows[id];
    if (focus != id)
        focus_window(id);
    if (y - w->y >= DESKTOP_TITLE_HEIGHT) {
        unsigned int local_x, local_y;
        if (!client_coordinates(id, &local_x, &local_y))
            return;
        if ((id == EXPLORER && browser_click(local_x, local_y)) ||
            (id == TASKS && tasks_click(local_x, local_y)) ||
            (id == TRASH && trash_click(local_x, local_y)) ||
            (id == CENTER && center_click(local_x, local_y))) {
            repaint_client(id);
        } else if (id == SETTINGS && settings_click(local_x, local_y)) {
            desktop_repaint();
        } else if (id >= FIRST_APP) {
            app_deliver_click(id - FIRST_APP, local_x, local_y);
        }
        return;
    }
    const unsigned int right = w->x + full_width(w);
    if (hit(x, y, right - 39, w->y + 7, 30, 23)) {
        hide_window(id, 1);
    } else if (hit(x, y, right - 75, w->y + 7, 30, 23)) {
        hide_window(id, 0);
    } else {
        dragging = id;
        drag_dx = x - w->x;
        drag_dy = y - w->y;
    }
}

static void drag_window(int commit)
{
    struct window *w = &windows[dragging];
    const unsigned int limit_x = SCREEN_WIDTH - full_width(w) - 8;
    const unsigned int limit_y = BAR_Y - full_height(w) - 8;
    unsigned int x = pointer_x > drag_dx ? pointer_x - drag_dx : 0;
    unsigned int y = pointer_y > drag_dy ? pointer_y - drag_dy : 0;
    if (x > limit_x)
        x = limit_x;
    if (y > limit_y)
        y = limit_y;
    if (!commit) {
        if (x == w->x && y == w->y)
            vga_graphics_drag_outline(0, 0, 0, 0);
        else
            vga_graphics_drag_outline(x, y, full_width(w), full_height(w));
        return;
    }
    cancel_drag();
    if (x == w->x && y == w->y)
        return;
    const unsigned int left = x < w->x ? x : w->x;
    const unsigned int top = y < w->y ? y : w->y;
    const unsigned int width = (x > w->x ? x : w->x) - left + full_width(w) + 7;
    const unsigned int height = (y > w->y ? y : w->y) - top + full_height(w) + 8;
    w->x = x;
    w->y = y;
    begin_scene();
    compose_region((struct region){left, top, width, height});
    present_scene();
}

static void mouse_event(const struct mouse_event *event, unsigned int *row)
{
    pointer_x = event->x;
    pointer_y = event->y;
    vga_graphics_mouse_cursor(pointer_x, pointer_y, 1);
    if (event->buttons & MOUSE_LEFT) {
        if (!(buttons & MOUSE_LEFT))
            click(row);
        else if (dragging != NO_WINDOW)
            drag_window(0);
        else if (pressed_shortcut != NO_SHORTCUT)
            handle_shortcut_drag(0);
    } else if (dragging != NO_WINDOW) {
        drag_window(1);
    } else if (pressed_shortcut != NO_SHORTCUT) {
        handle_shortcut_drag(1);
    }
    if ((event->buttons & MOUSE_RIGHT) && !(buttons & MOUSE_RIGHT) &&
        !(event->buttons & MOUSE_LEFT))
        right_click();
    buttons = event->buttons;
}

static void switch_window(void)
{
    const unsigned int start = focus < NO_WINDOW ? focus + 1u : 0u;
    for (unsigned int offset = 0; offset < NO_WINDOW; ++offset) {
        const enum window_id id = (start + offset) % NO_WINDOW;
        if (windows[id].open) {
            menu_open = 0;
            focus_window(id);
            return;
        }
    }
}

static void run_slice(void)
{
    events_since_slice = 0;
    app_schedule();
    repaint_app_output(0);
}

static unsigned int terminal_key(struct keyboard_state *keyboard, unsigned int *row, int wait)
{
    for (;;) {
        struct mouse_event event;
        service_tools();
        if (events_since_slice >= 8 && app_ready())
            run_slice();

        __asm__ volatile ("cli" : : : "memory");
        if (mouse_poll(&event)) {
            __asm__ volatile ("sti" : : : "memory");
            ++events_since_slice;
            mouse_event(&event, row);
            repaint_app_output(0);
            if (!wait)
                return 0;
            continue;
        }
        const unsigned int key = keyboard_poll(keyboard);
        if (!key) {
            if (app_ready()) {
                __asm__ volatile ("sti" : : : "memory");
                run_slice();
            } else if (!wait || (visible(EXPLORER) && browser_busy())) {
                __asm__ volatile ("sti" : : : "memory");
            } else {
                __asm__ volatile ("sti; hlt" : : : "memory");
                repaint_app_output(0);
            }
            if (!wait)
                return 0;
            continue;
        }
        __asm__ volatile ("sti" : : : "memory");
        ++events_since_slice;

        if (!wait && key == KEY_INTERRUPT && focus == TERMINAL) {
            if (menu_open)
                toggle_menu();
            return key;
        }
        if (key == KEY_F1) {
            toggle_menu();
        } else if (key == KEY_SWITCH_WINDOW) {
            switch_window();
        } else if (menu_open) {
            if (key == KEY_ESCAPE) {
                toggle_menu();
            } else if (key == KEY_UP || key == KEY_DOWN) {
                menu_choice = (menu_choice + (key == KEY_UP ? FIRST_APP - 1 : 1)) % FIRST_APP;
                vga_graphics_begin_frame();
                draw_menu_items(menu_choice);
                vga_graphics_end_frame();
            } else if (key == '\n') {
                launch(menu_choice, row);
            }
        } else if (focus == EDITOR) {
            if (shell_editor_key(key)) {
                cancel_drag();
                windows[EDITOR].open = 0;
                focus_top_window();
                repaint_changed(0);
            } else {
                vga_graphics_begin_frame();
                shell_editor_draw(windows[EDITOR].x + DESKTOP_FRAME,
                    windows[EDITOR].y + DESKTOP_TITLE_HEIGHT, 0);
                vga_graphics_end_frame();
            }
        } else if (focus == EXPLORER) {
            if (browser_key(key))
                repaint_client(EXPLORER);
        } else if (focus == TASKS) {
            if (key == KEY_ESCAPE)
                hide_window(TASKS, 1);
            else if (tasks_key(key))
                repaint_client(TASKS);
        } else if (focus == SETTINGS) {
            if (key == KEY_ESCAPE)
                hide_window(SETTINGS, 1);
            else if (settings_key(key))
                desktop_repaint();
        } else if (focus == TRASH) {
            if (key == KEY_ESCAPE)
                hide_window(TRASH, 1);
            else if (trash_key(key))
                repaint_client(TRASH);
        } else if (focus == CENTER) {
            if (center_key(key))
                repaint_client(CENTER);
            else if (key == KEY_ESCAPE)
                hide_window(CENTER, 1);
        } else if (focus >= FIRST_APP && focus < NO_WINDOW) {
            app_window_key(focus - FIRST_APP, key);
            repaint_app_output(1);
        } else if (focus == TERMINAL) {
            if (key == KEY_ESCAPE)
                hide_window(TERMINAL, 1);
            else {
                if (key == '\n')
                    cancel_drag();
                return key;
            }
        }
        if (!wait)
            return 0;
    }
}

unsigned int desktop_wait_key(struct keyboard_state *keyboard, unsigned int *row)
{
    return terminal_key(keyboard, row, 1);
}

unsigned int desktop_poll_key(struct keyboard_state *keyboard, unsigned int *row)
{
    return terminal_key(keyboard, row, 0);
}

#endif
