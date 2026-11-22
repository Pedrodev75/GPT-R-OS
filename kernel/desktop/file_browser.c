#include "file_browser.h"

#ifdef GPT_R_GRAPHICS
#include "desktop.h"
#include "file_icons.h"
#include "file_operations.h"
#include "shortcuts.h"
#include "tool_view.h"
#include "trash.h"
#include "../drivers/keyboard.h"
#include "../drivers/timer.h"
#include "../shell/shell_internal.h"

enum {
    PATH_DEPTH = FAT16_PATH_DEPTH, FILE_ROWS = 9, FILE_ROW_HEIGHT = 36, TABLE_TOP = 119, SIDEBAR = 145,
    SCAN_BUDGET = 16, NO_SELECTION = FILE_ROWS, DOUBLE_CLICK_TICKS = 35,
    CONTEXT_WIDTH = 238, MENU_ROW = 35,
    ADDRESS_X = SIDEBAR + 12, ADDRESS_WIDTH = BROWSER_WIDTH - ADDRESS_X - 12,
    SEARCH_Y = 52, SEARCH_WIDTH = ADDRESS_WIDTH - 185
};

enum name_action { NAME_NONE, NAME_FOLDER, NAME_TEXT, NAME_SOURCE, NAME_RENAME };
enum menu_type { MENU_NONE, MENU_ITEM, MENU_NEW };
enum input_type { INPUT_NONE, INPUT_ADDRESS, INPUT_SEARCH };

static struct {
    struct browser_item items[BROWSER_SELECTION_LIMIT];
    unsigned int count, seen;
    int move;
} clipboard;

static struct {
    struct ata_disk disk;
    struct fat16_volume volume;
    struct fat16_path here, history[PATH_DEPTH];
    struct browser_walk walk;
    struct browser_item items[FILE_ROWS], next_item, selection[BROWSER_SELECTION_LIMIT];
    unsigned int selection_count, anchor, completed;
    unsigned int count, selected, previous_click, click_tick;
    unsigned int page, skip, seen_mutations, history_start, history_count;
    unsigned int name_length, context_x, context_y, menu_row;
    unsigned int input_length, input_cursor;
    unsigned char new_name[13], input[FAT16_PATH_CAPACITY], query[13];
    const char *notice;
    int mounted, loading, more, recursive, truncated, confirm_delete, replace_input;
    enum input_type input_type;
    enum name_action naming;
    enum menu_type context_open;
} browser;

static struct {
    struct browser_walk walk;
    struct browser_item item;
    unsigned long long bytes;
    unsigned int files, folders;
    int open, loading, incomplete;
} properties;

static unsigned int current_folder_cluster(void)
{
    return fat16_path_cluster(&browser.here);
}

static void clear_selection(void)
{
    browser.selection_count = 0;
    browser.selected = browser.anchor = browser.previous_click = NO_SELECTION;
}

static void scan_page(unsigned int page)
{
    const int advance = browser.more && page == browser.page + 1;
    browser.page = page;
    browser.count = 0;
    browser.selected = browser.anchor = browser.previous_click = NO_SELECTION;
    browser.skip = advance ? 0 : page * FILE_ROWS;
    if (advance)
        browser.items[browser.count++] = browser.next_item;
    else {
        file_walk_begin(&browser.walk, &browser.here);
        browser.truncated = 0;
    }
    browser.more = 0;
    browser.context_open = MENU_NONE;
    browser.naming = NAME_NONE;
    browser.loading = browser.mounted;
    browser.seen_mutations = fat16_mutations();
}

static void refresh_list(void)
{
    clear_selection();
    browser.confirm_delete = 0;
    browser.more = 0;
    scan_page(0);
}

void browser_init(void)
{
    if (file_operation_active())
        return;
    browser = (typeof(browser)){0};
    properties.open = properties.loading = 0;
    browser.mounted = ata_identify(&browser.disk) && fat16_mount(&browser.volume, &browser.disk);
    if (!browser.mounted)
        browser.notice = "Volume FAT16 indisponivel";
    scan_page(0);
}

int browser_job_active(void)
{
    return file_operation_active();
}

int browser_busy(void)
{
    return file_operation_active() || properties.loading || browser.loading ||
        (browser.mounted && browser.seen_mutations != fat16_mutations());
}

static unsigned char fold(unsigned char ch)
{
    return ch >= 'a' && ch <= 'z' ? ch - ('a' - 'A') : ch;
}

static int name_matches(const char *name)
{
    if (!browser.query[0])
        return 1;
    for (unsigned int start = 0; name[start]; ++start) {
        unsigned int i = 0;
        while (browser.query[i] && fold(name[start + i]) == fold(browser.query[i]))
            ++i;
        if (!browser.query[i])
            return 1;
    }
    return 0;
}

static int property_step(void)
{
    for (unsigned int i = 0; i < SCAN_BUDGET; ++i) {
        struct fat16_file file;
        const enum fat16_scan_result result = file_walk_scan(&browser.volume, &properties.walk, &file);
        if (result == FAT16_SCAN_ERROR) {
            properties.incomplete = 1;
            properties.loading = 0;
            return 1;
        }
        if (result == FAT16_SCAN_END) {
            if (properties.walk.path.depth == properties.walk.base) {
                properties.loading = 0;
                return 1;
            }
            --properties.walk.path.depth;
        } else if (result == FAT16_SCAN_ENTRY) {
            if (file.is_directory) {
                ++properties.folders;
                if (!file_walk_enter(&browser.volume, &properties.walk, &file))
                    properties.incomplete = 1;
            } else {
                properties.bytes += file.size;
                ++properties.files;
            }
        }
    }
    return 0;
}

static void validate_location(void)
{
    if (browser_path_valid(&browser.volume, &browser.here))
        return;
    browser.here.depth = 0;
    browser.history_count = 0;
    browser.query[0] = 0;
    browser.notice = "Pasta mudou no disco. Voltando para a raiz";
}

int browser_step(void)
{
    if (file_operation_active()) {
        const char *notice = file_operation_step(&browser.volume, &browser.completed);
        if (!notice)
            return 0;
        browser.notice = notice;
        validate_location();
        refresh_list();
        return 1;
    }
    if (browser.seen_mutations != fat16_mutations()) {
        if (properties.loading) {
            properties.loading = 0;
            properties.incomplete = 1;
        }
        const unsigned int depth = browser.here.depth;
        validate_location();
        if (browser.query[0] || depth != browser.here.depth ||
            fat16_dir_changed(current_folder_cluster(), browser.seen_mutations))
            refresh_list();
        else
            browser.seen_mutations = fat16_mutations();
        if (properties.open)
            return 1;
    }
    if (properties.loading)
        return property_step();
    if (!browser.loading)
        return 0;

    for (unsigned int i = 0; i < SCAN_BUDGET; ++i) {
        struct browser_item item = { .parent = browser.walk.path };
        const enum fat16_scan_result result = file_walk_scan(&browser.volume, &browser.walk, &item.file);
        if (result == FAT16_SCAN_ERROR) {
            browser.notice = "Falha ao ler a pasta";
            browser.loading = 0;
            return 1;
        }
        if (result == FAT16_SCAN_END) {
            if (browser.walk.path.depth != browser.walk.base) {
                --browser.walk.path.depth;
                continue;
            }
            if (browser.truncated)
                browser.notice = "Busca parcial. Pasta invalida ou profunda demais";
            browser.loading = 0;
            return 1;
        }
        if (result != FAT16_SCAN_ENTRY)
            continue;
        if (browser.query[0] && browser.recursive && item.file.is_directory &&
            !file_walk_enter(&browser.volume, &browser.walk, &item.file))
            browser.truncated = 1;
        if (!name_matches(item.file.name))
            continue;
        if (browser.skip) {
            --browser.skip;
            continue;
        }
        if (browser.count == FILE_ROWS) {
            browser.next_item = item;
            browser.more = 1;
            browser.loading = 0;
            return 1;
        }
        browser.items[browser.count++] = item;
    }
    return 0;
}

static void open_path(const struct fat16_path *path)
{
    properties.open = properties.loading = 0;
    browser.here = *path;
    browser.notice = 0;
    browser.query[0] = 0;
    browser.completed = 0;
    browser.input_type = INPUT_NONE;
    validate_location();
    refresh_list();
}

static void navigate(const struct fat16_path *path)
{
    const unsigned int next = (browser.history_start + browser.history_count) % PATH_DEPTH;
    browser.history[next] = browser.here;
    if (browser.history_count == PATH_DEPTH)
        browser.history_start = (browser.history_start + 1) % PATH_DEPTH;
    else
        ++browser.history_count;
    open_path(path);
}

static const char *open_file(const struct fat16_file *file, const struct fat16_path *directory)
{
    const enum file_icon_kind kind = file_icon_kind(file->name, file->is_directory);
    if (kind == FILE_ICON_APP) {
        unsigned int length = 0;
        while (file->name[length])
            ++length;
        struct app_launch launch = {
            .args = (const unsigned char *)file->name, .args_size = length + 1, .argc = 1,
            .directory = directory, .executable_directory = fat16_path_cluster(directory)
        };
        const enum app_status status = desktop_open_app(&browser.volume, file, &launch);
        if (status == APP_STARTED)
            return 0;
        return status == APP_LIMIT ? "Feche uma janela de APP" :
            status == APP_INVALID ? "Formato APP invalido" : "Falha ao abrir o APP";
    }
    if (kind == FILE_ICON_PKG) {
        desktop_open_package(fat16_path_cluster(directory), file);
        return 0;
    }
    if (kind == FILE_ICON_TEXT || kind == FILE_ICON_ASM)
        return shell_edit_file(&browser.volume, fat16_path_cluster(directory),
            (const unsigned char *)file->name, file);
    return "Abra arquivos TXT, ASM, APP ou PKG";
}

static void open_selected(void)
{
    if (browser.loading || browser.selected >= browser.count)
        return;
    const struct browser_item *item = &browser.items[browser.selected];
    const struct fat16_file *file = &item->file;
    browser.notice = 0;
    if (file->is_directory) {
        struct fat16_path path = item->parent;
        if (fat16_path_enter(&path, file) && browser_path_valid(&browser.volume, &path))
            navigate(&path);
        else
            browser.notice = "Pasta invalida ou muito profunda";
    } else {
        browser.notice = open_file(file, &item->parent);
    }
}

int browser_open_target(const char *target)
{
    if (file_operation_active())
        return 1;
    if (!browser.mounted) {
        browser.notice = "Volume FAT16 indisponivel";
        return 1;
    }
    const struct fat16_path root = {0};
    struct fat16_path path;
    if (fat16_resolve_dir(&browser.volume, &root, (const unsigned char *)target, &path) == 1) {
        navigate(&path);
        return 1;
    }
    unsigned char name[13];
    struct fat16_file file;
    if (fat16_split_path(&browser.volume, &root, (const unsigned char *)target, &path, name) == 1 &&
        fat16_lookup_at(&browser.volume, fat16_path_cluster(&path), name, &file) == 1) {
        browser.notice = open_file(&file, &path);
        return browser.notice != 0;
    }
    browser.notice = "Destino do atalho nao encontrado";
    return 1;
}

static void create_shortcut(void)
{
    const struct browser_item *item = &browser.items[browser.selected];
    const struct fat16_file *file = &item->file;
    _Static_assert(SHORTCUT_PATH_LIMIT >= 13 * (PATH_DEPTH + 1) + 1, "Shortcut path capacity");
    char path[SHORTCUT_PATH_LIMIT];
    unsigned int used = 0;
    for (unsigned int i = 0; i <= item->parent.depth; ++i) {
        const char *name = i == item->parent.depth ? file->name : item->parent.folders[i].name;
        path[used++] = '/';
        for (; *name; ++name)
            path[used++] = *name;
    }
    path[used] = 0;
    const enum shortcut_kind kind = file->is_directory ? SHORTCUT_FOLDER :
        file_icon_kind(file->name, 0) == FILE_ICON_APP ? SHORTCUT_APP : SHORTCUT_FILE;
    unsigned int index;
    const enum shortcut_result result = shortcuts_add(path, kind, &index);
    switch (result) {
    case SHORTCUT_SAVED:
    case SHORTCUT_SESSION:
        desktop_shortcut_added(index);
        browser.notice = result == SHORTCUT_SAVED ? "Atalho criado no desktop" :
            "Atalho criado nesta sessao";
        break;
    case SHORTCUT_EXISTS:
        browser.notice = "O atalho ja existe";
        break;
    case SHORTCUT_FULL:
        browser.notice = "Sem espaco ou nome invalido";
        break;
    }
}

static int begin_name(enum name_action action)
{
    if (!browser.mounted || browser.loading)
        return 0;
    browser.naming = action;
    browser.name_length = 0;
    browser.new_name[0] = 0;
    browser.previous_click = NO_SELECTION;
    return 1;
}

static int submit_name(void)
{
    const enum name_action action = browser.naming;
    browser.naming = NAME_NONE;
    const unsigned int folder = current_folder_cluster();
    enum fat16_edit_result result;
    const struct fat16_path *destination = action == NAME_RENAME && browser.selection_count == 1 ?
        &browser.selection[0].parent : &browser.here;
    if ((action == NAME_FOLDER || action == NAME_RENAME) &&
        file_operation_reserved(&browser.volume, destination, browser.new_name)) {
        browser.notice = "Destino reservado pelo sistema";
        return 1;
    }
    if (action == NAME_FOLDER) {
        result = fat16_mkdir(&browser.volume, folder, browser.new_name, browser.name_length);
    } else if (action == NAME_RENAME) {
        if (browser.selection_count != 1)
            return 1;
        const struct browser_item *item = &browser.selection[0];
        const unsigned char *old = (const unsigned char *)item->file.name;
        const unsigned int parent = fat16_path_cluster(&item->parent);
        browser.notice = file_operation_access(&browser.volume, item, 0);
        if (browser.notice)
            return 1;
        result = item->file.is_directory ?
            fat16_rename_dir(&browser.volume, parent, old, browser.new_name) :
            fat16_transfer(&browser.volume, parent, old, parent, browser.new_name, 1);
        if (result == FAT16_EDIT_OK && !item->file.is_directory)
            shell_editor_moved(parent, old, parent, browser.new_name);
    } else {
        const char *extension = action == NAME_TEXT ? ".txt" : ".asm";
        if (!browser.name_length) {
            browser.notice = "Digite um nome";
            return 1;
        }
        for (unsigned int i = 0; i <= 4; ++i)
            browser.new_name[browser.name_length + i] = extension[i];
        if (file_operation_reserved(&browser.volume, &browser.here, browser.new_name)) {
            browser.notice = "Destino reservado pelo sistema";
            return 1;
        }
        result = fat16_create(&browser.volume, folder, browser.new_name, browser.name_length + 4);
    }
    if (result == FAT16_EDIT_OK) {
        refresh_list();
        browser.notice = action == NAME_FOLDER ? "Pasta criada" :
            action == NAME_RENAME ? "Item renomeado" : "Arquivo criado";
    } else {
        browser.notice = shell_file_error(result);
    }
    return 1;
}

static int selection_index(const struct browser_item *item)
{
    for (unsigned int i = 0; i < browser.selection_count; ++i)
        if (browser_item_same(item, &browser.selection[i]))
            return i;
    return -1;
}

static void add_selection(const struct browser_item *item)
{
    if (selection_index(item) >= 0)
        return;
    if (browser.selection_count == BROWSER_SELECTION_LIMIT)
        browser.notice = "Limite de 32 itens selecionados";
    else
        browser.selection[browser.selection_count++] = *item;
}

static void select_row(unsigned int row, unsigned int mods)
{
    if ((mods & KEY_MOD_SHIFT) && browser.anchor < browser.count) {
        const unsigned int start = row < browser.anchor ? row : browser.anchor;
        const unsigned int end = row > browser.anchor ? row : browser.anchor;
        if (!(mods & KEY_MOD_CTRL))
            browser.selection_count = 0;
        for (unsigned int i = start; i <= end; ++i)
            add_selection(&browser.items[i]);
    } else {
        if (!(mods & KEY_MOD_CTRL))
            browser.selection_count = 0;
        const int existing = selection_index(&browser.items[row]);
        if (existing < 0) {
            add_selection(&browser.items[row]);
        } else {
            --browser.selection_count;
            for (unsigned int i = existing; i < browser.selection_count; ++i)
                browser.selection[i] = browser.selection[i + 1];
        }
        browser.anchor = row;
    }
    browser.selected = row;
}

static int take_file(int move)
{
    if (!browser.selection_count)
        return 0;
    clipboard.count = browser.selection_count;
    for (unsigned int i = 0; i < clipboard.count; ++i)
        clipboard.items[i] = browser.selection[i];
    clipboard.seen = fat16_mutations();
    clipboard.move = move;
    browser.notice = move ? "Selecao recortada. Escolha onde colar" :
        "Selecao copiada. Escolha onde colar";
    return 1;
}

static int paste_file(void)
{
    if (!clipboard.count || browser.loading || !browser.mounted)
        return 0;
    browser.completed = 0;
    browser.notice = file_operation_start(&browser.volume, clipboard.move ? FILE_MOVE : FILE_COPY,
        clipboard.items, clipboard.count, &browser.here, clipboard.seen);
    if (!browser.notice) {
        browser.notice = clipboard.move ? "Movendo itens..." : "Copiando itens...";
        if (clipboard.move)
            clipboard.count = 0;
    }
    return 1;
}

static int delete_selection(int confirmed)
{
    if (!browser.selection_count)
        return 0;
    if (!confirmed) {
        for (unsigned int i = 0; i < browser.selection_count; ++i)
            if (browser.selection[i].file.is_directory) {
                browser.confirm_delete = 1;
                return 1;
            }
    }
    browser.confirm_delete = 0;
    browser.completed = 0;
    browser.notice = file_operation_start(&browser.volume, FILE_DELETE, browser.selection,
        browser.selection_count, &browser.here, browser.seen_mutations);
    if (!browser.notice)
        browser.notice = "Excluindo itens...";
    return 1;
}

static int show_properties(void)
{
    if (browser.selection_count != 1)
        return 0;
    properties.item = browser.selection[0];
    properties.bytes = properties.item.file.size;
    properties.open = 1;
    properties.loading = properties.incomplete = 0;
    properties.files = properties.folders = 0;
    if (properties.item.file.is_directory) {
        struct fat16_path path = properties.item.parent;
        properties.bytes = 0;
        if (!fat16_path_enter(&path, &properties.item.file) ||
            !browser_path_valid(&browser.volume, &path)) {
            properties.incomplete = 1;
        } else {
            file_walk_begin(&properties.walk, &path);
            properties.loading = 1;
        }
    }
    return 1;
}

static void start_input(enum input_type kind)
{
    char path[FAT16_PATH_CAPACITY];
    fat16_format_path(&browser.here, path);
    const unsigned char *original = kind == INPUT_SEARCH ? browser.query : (const unsigned char *)path;
    browser.input_length = 0;
    while (*original)
        browser.input[browser.input_length++] = *original++;
    browser.input[browser.input_length] = 0;
    browser.input_type = kind;
    browser.input_cursor = browser.input_length;
    browser.replace_input = 1;
    browser.context_open = MENU_NONE;
}

static int submit_input(void)
{
    const enum input_type kind = browser.input_type;
    browser.input_type = INPUT_NONE;
    if (kind == INPUT_SEARCH) {
        for (unsigned int i = 0; i <= browser.input_length; ++i)
            browser.query[i] = browser.input[i];
        browser.notice = 0;
        browser.completed = 0;
        refresh_list();
    } else {
        struct fat16_path path;
        const int result = browser.input_length ? fat16_resolve_dir(&browser.volume,
            &browser.here, browser.input, &path) : 0;
        if (result == 1 && browser_path_valid(&browser.volume, &path))
            navigate(&path);
        else
            browser.notice = result < 0 ? "Falha ao ler o caminho" : "Caminho de pasta invalido";
    }
    return 1;
}

static int input_key(unsigned int key)
{
    if (key == KEY_ESCAPE) {
        browser.input_type = INPUT_NONE;
        return 1;
    }
    if (key == '\n')
        return submit_input();
    if (key == KEY_HOME || key == KEY_END || key == KEY_LEFT || key == KEY_RIGHT) {
        if (key == KEY_HOME)
            browser.input_cursor = 0;
        else if (key == KEY_END)
            browser.input_cursor = browser.input_length;
        else if (key == KEY_LEFT && browser.input_cursor)
            --browser.input_cursor;
        else if (key == KEY_RIGHT && browser.input_cursor < browser.input_length)
            ++browser.input_cursor;
        browser.replace_input = 0;
        return 1;
    }
    if (key != '\b' && key != KEY_DELETE && (key < ' ' || key > '~'))
        return 0;
    if (browser.replace_input) {
        browser.input_cursor = browser.input_length = 0;
        browser.input[0] = 0;
        browser.replace_input = 0;
    }
    if (key == '\b' || key == KEY_DELETE) {
        if (key == '\b' && browser.input_cursor)
            --browser.input_cursor;
        else if (key == '\b')
            return 1;
        if (browser.input_cursor < browser.input_length) {
            --browser.input_length;
            for (unsigned int i = browser.input_cursor; i <= browser.input_length; ++i)
                browser.input[i] = browser.input[i + 1];
        }
    } else {
        const unsigned int limit = browser.input_type == INPUT_SEARCH ?
            sizeof(browser.query) - 1 : sizeof(browser.input) - 1;
        if (browser.input_length < limit) {
            for (unsigned int i = ++browser.input_length; i > browser.input_cursor; --i)
                browser.input[i] = browser.input[i - 1];
            browser.input[browser.input_cursor++] = key;
        }
    }
    return 1;
}

static unsigned int menu_count(void)
{
    return browser.context_open == MENU_NEW ? 3 : 6;
}

static void show_menu(enum menu_type menu, unsigned int x, unsigned int y)
{
    browser.context_open = menu;
    browser.menu_row = 0;
    const unsigned int height = menu_count() * MENU_ROW;
    browser.context_x = x + CONTEXT_WIDTH + 8 < BROWSER_WIDTH ? x : BROWSER_WIDTH - CONTEXT_WIDTH - 8;
    browser.context_y = y + height + 8 < BROWSER_HEIGHT ? y : BROWSER_HEIGHT - height - 8;
}

static int menu_action(unsigned int row)
{
    const enum menu_type type = browser.context_open;
    browser.context_open = MENU_NONE;
    if (type == MENU_NEW)
        return begin_name(NAME_FOLDER + row);
    if (row == 0 || row == 1)
        return take_file(row == 1);
    if (row == 4)
        return delete_selection(0);
    if (browser.selection_count != 1 || browser.selected >= browser.count) {
        browser.notice = "Escolha um item para esta acao";
        return 1;
    }
    if (row == 2)
        return begin_name(NAME_RENAME);
    if (row == 3)
        create_shortcut();
    else
        show_properties();
    return 1;
}

int browser_key(unsigned int key)
{
    if (file_operation_active())
        return 0;
    if (browser.confirm_delete) {
        if (key == 's' || key == 'S')
            return delete_selection(1);
        if (key == KEY_ESCAPE || key == 'n' || key == 'N') {
            browser.confirm_delete = 0;
            return 1;
        }
        return 0;
    }
    if (properties.open) {
        if (key != KEY_ESCAPE && key != '\n')
            return 0;
        properties.open = properties.loading = 0;
        return 1;
    }
    if (!browser.context_open && !browser.naming && browser.mounted &&
        (key == KEY_ADDRESS || key == KEY_FIND)) {
        start_input(key == KEY_ADDRESS ? INPUT_ADDRESS : INPUT_SEARCH);
        return 1;
    }
    if (browser.input_type)
        return input_key(key);
    if (browser.context_open) {
        if (key == '\n') {
            return menu_action(browser.menu_row);
        } else if (key == KEY_UP) {
            browser.menu_row = (browser.menu_row + menu_count() - 1) % menu_count();
        } else if (key == KEY_DOWN) {
            browser.menu_row = (browser.menu_row + 1) % menu_count();
        } else if (key == KEY_ESCAPE) {
            browser.context_open = MENU_NONE;
        } else {
            return 0;
        }
        return 1;
    }
    if (browser.naming) {
        if (key == '\n')
            return submit_name();
        if (key == KEY_ESCAPE) {
            browser.naming = 0;
        } else if (key == '\b' && browser.name_length) {
            browser.new_name[--browser.name_length] = 0;
        } else if (key >= '!' && key <= '~' && browser.name_length < (browser.naming == NAME_RENAME ? 12u : 8u) &&
            (browser.naming == NAME_RENAME || key != '.')) {
            browser.new_name[browser.name_length++] = key;
            browser.new_name[browser.name_length] = 0;
        } else {
            return 0;
        }
        return 1;
    }
    if (browser.loading)
        return 0;
    if (key == KEY_INTERRUPT || key == KEY_CUT) {
        return take_file(key == KEY_CUT);
    }
    if (key == KEY_PASTE)
        return paste_file();
    if (key == KEY_DELETE)
        return delete_selection(0);
    if (key == '\n') {
        open_selected();
    } else if (key == KEY_DOWN && browser.count) {
        if (browser.selected != NO_SELECTION && browser.selected + 1 >= browser.count)
            return 0;
        select_row(browser.selected == NO_SELECTION ? 0 : browser.selected + 1, 0);
    } else if (key == KEY_UP && browser.selected != NO_SELECTION && browser.selected) {
        select_row(browser.selected - 1, 0);
    } else if (key == KEY_LEFT && browser.page) {
        scan_page(browser.page - 1);
    } else if (key == KEY_RIGHT && browser.more) {
        scan_page(browser.page + 1);
    } else if (key == 'n' || key == 'N') {
        if (!browser.mounted)
            return 0;
        show_menu(MENU_NEW, 132, 208);
    } else {
        return 0;
    }
    browser.previous_click = NO_SELECTION;
    return 1;
}

int browser_context(unsigned int x, unsigned int y)
{
    if (browser.loading || browser.naming || browser.input_type || properties.open ||
        browser.confirm_delete || file_operation_active())
        return 0;
    if (!tool_hit(x, y, SIDEBAR + 8, TABLE_TOP, BROWSER_WIDTH - SIDEBAR - 18, browser.count * FILE_ROW_HEIGHT)) {
        const int closed = browser.context_open;
        browser.context_open = 0;
        return closed;
    }
    const unsigned int row = (y - TABLE_TOP) / FILE_ROW_HEIGHT;
    if (selection_index(&browser.items[row]) < 0)
        select_row(row, 0);
    else
        browser.selected = row;
    browser.previous_click = NO_SELECTION;
    show_menu(MENU_ITEM, x, y);
    return 1;
}

int browser_click(unsigned int x, unsigned int y)
{
    if (file_operation_active())
        return 0;
    if (browser.confirm_delete) {
        if (tool_hit(x, y, 319, 317, 174, 33))
            return delete_selection(1);
        if (tool_hit(x, y, 503, 317, 118, 33)) {
            browser.confirm_delete = 0;
            return 1;
        }
        return 0;
    }
    if (properties.open) {
        if (tool_hit(x, y, 503, 317, 118, 33)) {
            properties.open = properties.loading = 0;
            return 1;
        }
        return 0;
    }
    if (browser.context_open) {
        if (tool_hit(x, y, browser.context_x, browser.context_y, CONTEXT_WIDTH, menu_count() * MENU_ROW))
            return menu_action((y - browser.context_y) / MENU_ROW);
        browser.context_open = MENU_NONE;
        return 1;
    }
    if (browser.naming) {
        if (tool_hit(x, y, 500, 448, 92, 33))
            return submit_name();
        if (tool_hit(x, y, 602, 448, 112, 33)) {
            browser.naming = 0;
            return 1;
        }
        return 0;
    }
    if (browser.mounted && tool_hit(x, y, ADDRESS_X, 11, ADDRESS_WIDTH, 32)) {
        if (browser.input_type != INPUT_ADDRESS)
            start_input(INPUT_ADDRESS);
        return 1;
    }
    if (browser.mounted && tool_hit(x, y, ADDRESS_X, SEARCH_Y, SEARCH_WIDTH, 33)) {
        if (browser.input_type != INPUT_SEARCH)
            start_input(INPUT_SEARCH);
        return 1;
    }
    if (browser.mounted && tool_hit(x, y, ADDRESS_X + SEARCH_WIDTH + 9, SEARCH_Y, 176, 33)) {
        browser.recursive = !browser.recursive;
        if (browser.input_type == INPUT_SEARCH)
            return submit_input();
        if (browser.query[0])
            refresh_list();
        return 1;
    }
    if (browser.input_type) {
        browser.input_type = INPUT_NONE;
        return 1;
    }
    if (tool_hit(x, y, 12, 263, 121, 33))
        return show_properties();
    if (tool_hit(x, y, 12, 65, 121, 33) && browser.history_count) {
        const unsigned int previous =
            (browser.history_start + --browser.history_count) % PATH_DEPTH;
        open_path(&browser.history[previous]);
        return 1;
    }
    if (tool_hit(x, y, 12, 108, 121, 33) && browser.here.depth) {
        struct fat16_path parent = browser.here;
        --parent.depth;
        navigate(&parent);
        return 1;
    }
    if (tool_hit(x, y, 12, 165, 121, 33))
        return paste_file();
    if (tool_hit(x, y, 12, 208, 121, 33) && browser.mounted && !browser.loading) {
        show_menu(MENU_NEW, 132, 208);
        return 1;
    }
    if (browser.loading)
        return 0;
    if (tool_hit(x, y, 14, 452, 42, 33) && browser.page) {
        scan_page(browser.page - 1);
        return 1;
    }
    if (tool_hit(x, y, 62, 452, 42, 33) && browser.more) {
        scan_page(browser.page + 1);
        return 1;
    }
    if (!tool_hit(x, y, SIDEBAR + 8, TABLE_TOP, BROWSER_WIDTH - SIDEBAR - 18, browser.count * FILE_ROW_HEIGHT))
        return 0;
    const unsigned int index = (y - TABLE_TOP) / FILE_ROW_HEIGHT;
    const unsigned int now = timer_ticks();
    const unsigned int mods = keyboard_modifiers();
    select_row(index, mods);
    if (mods) {
        browser.previous_click = NO_SELECTION;
    } else if (browser.previous_click == index && now - browser.click_tick <= DOUBLE_CLICK_TICKS) {
        browser.previous_click = NO_SELECTION;
        open_selected();
    } else {
        browser.previous_click = index;
        browser.click_tick = now;
    }
    return 1;
}

static void draw_row(unsigned int x, unsigned int y, unsigned int index)
{
    const struct browser_item *item = &browser.items[index];
    const struct fat16_file *file = &item->file;
    const int marked = selection_index(item) >= 0;
    const unsigned int background = marked ? TOOL_HILITE :
        index % 2 ? TOOL_ROW : TOOL_BG;
    const int folder = file->is_directory;
    const enum file_icon_kind kind = file_icon_kind(file->name, folder);
    const unsigned int accent = file_icon_color(kind);
    vga_graphics_fill(x, y, BROWSER_WIDTH - SIDEBAR - 18, FILE_ROW_HEIGHT, background);
    vga_graphics_fill(x, y + FILE_ROW_HEIGHT - 1, BROWSER_WIDTH - SIDEBAR - 18, 1, TOOL_PANEL);
    if (marked)
        vga_graphics_fill(x, y + 5, 3, FILE_ROW_HEIGHT - 10, TOOL_BLUE);
    file_icon_draw(kind, x + 13, y + 7, 1, background);
    static const char *const types[] = {
        [FILE_ICON_GENERIC] = "Arquivo", [FILE_ICON_FOLDER] = "Pasta",
        [FILE_ICON_ASM] = "Fonte ASM", [FILE_ICON_APP] = "Programa", [FILE_ICON_TEXT] = "Texto", [FILE_ICON_PKG] = "Pacote"
    };
    tool_label(x + 54, y + 7, file->name, TOOL_TEXT);
    if (browser.query[0]) {
        char path[FAT16_PATH_CAPACITY];
        fat16_format_path(&item->parent, path);
        const char *suffix = path;
        while (*suffix && desktop_text_width(suffix) > 159)
            ++suffix;
        desktop_text_fit(x + 253, y + 7, suffix, TOOL_MUTED, 159);
    } else {
        tool_label(x + 253, y + 7, types[kind], accent);
    }
    if (folder)
        tool_label(x + 421, y + 7, "-", TOOL_MUTED);
    else
        tool_number(x + 421, y + 7, file->size, TOOL_MUTED);
}

static void draw_field(unsigned int x, unsigned int y, unsigned int width,
    const char *text, enum input_type kind)
{
    const int editing = browser.input_type == kind;
    vga_graphics_fill(x, y, width, 32, editing ? TOOL_BLUE : TOOL_BORDER);
    vga_graphics_fill(x + 1, y + 1, width - 2, 30,
        editing && browser.replace_input ? TOOL_HILITE : TOOL_ROW);
    if (editing)
        text = (const char *)browser.input;
    const char *first = text;
    unsigned int caret = 0, prefix = 0;
    if (editing) {
        for (unsigned int i = 0; i < browser.input_cursor; ++i)
            caret += desktop_glyph_advance(text[i]);
        while (caret - prefix >= width - 24)
            prefix += desktop_glyph_advance(*first++);
    } else if (kind == INPUT_ADDRESS) {
        unsigned int total = desktop_text_width(text);
        while (total > width - 22)
            total -= desktop_glyph_advance(*first++);
    }
    if (!editing && first != text) {
        while (desktop_text_width(first) > width - 43)
            ++first;
        tool_label(x + 10, y + 5, "...", TOOL_MUTED);
        desktop_text_fit(x + 31, y + 5, first, TOOL_TEXT, width - 41);
    } else {
        desktop_text_fit(x + 10, y + 5, first, TOOL_TEXT, width - 20);
    }
    if (editing && !browser.replace_input)
        vga_graphics_fill(x + 10 + caret - prefix, y + 7, 1, 17, TOOL_BLUE);
}

static void number64(char text[21], unsigned long long value)
{
    char digits[20];
    unsigned int count = 0, out = 0;
    do {
        digits[count++] = '0' + value % 10;
        value /= 10;
    } while (value);
    while (count)
        text[out++] = digits[--count];
    text[out] = 0;
}

static void draw_dialog(unsigned int x, unsigned int y)
{
    vga_graphics_fill(x + 102, y + 120, 536, 247, desktop_style->shadow);
    vga_graphics_fill(x + 98, y + 116, 536, 247, TOOL_BORDER);
    vga_graphics_fill(x + 99, y + 117, 534, 245, TOOL_BG);
    vga_graphics_fill(x + 99, y + 117, 534, 43, TOOL_PANEL);
    tool_button(x + 503, y + 317, 118, browser.confirm_delete ? "Cancelar" : "Fechar", TOOL_TEXT, 1);
    if (browser.confirm_delete) {
        desktop_heading(x + 115, y + 124, "Excluir pastas", TOOL_TEXT);
        tool_label(x + 115, y + 187, "O conteudo das pastas sera excluido permanentemente.", TOOL_RED);
        tool_label(x + 115, y + 217, "Arquivos selecionados separadamente vao para a Lixeira.", TOOL_MUTED);
        tool_button(x + 319, y + 317, 174, "Excluir  [S]", TOOL_RED, 1);
        return;
    }

    const struct browser_item *item = &properties.item;
    const struct fat16_file *file = &item->file;
    const enum file_icon_kind kind = file_icon_kind(file->name, file->is_directory);
    desktop_heading(x + 115, y + 124, "Propriedades", TOOL_TEXT);
    file_icon_draw(kind, x + 116, y + 168, 1, TOOL_BG);
    tool_label(x + 145, y + 168, file->name, TOOL_TEXT);
    static const char *const types[] = {
        [FILE_ICON_GENERIC] = "Arquivo", [FILE_ICON_FOLDER] = "Pasta",
        [FILE_ICON_ASM] = "Assembly", [FILE_ICON_APP] = "Aplicativo GTRA",
        [FILE_ICON_TEXT] = "Texto", [FILE_ICON_PKG] = "Pacote GTRP"
    };
    tool_label(x + 371, y + 168, types[kind], TOOL_MUTED);
    char path[FAT16_PATH_CAPACITY];
    fat16_format_path(&item->parent, path);
    tool_label(x + 115, y + 197, "Local", TOOL_MUTED);
    const char *suffix = path;
    while (desktop_text_width(suffix) > 418)
        ++suffix;
    if (suffix != path)
        tool_label(x + 161, y + 197, "...", TOOL_MUTED);
    desktop_text_fit(x + 180, y + 197, suffix, TOOL_TEXT, 428);
    const unsigned int date = file->modified_date;
    if (date) {
        const unsigned int year = 1980 + (date >> 9), month = (date >> 5) & 15, day = date & 31;
        char formatted[] = {
            '0' + year / 1000, '0' + year / 100 % 10, '0' + year / 10 % 10, '0' + year % 10,
            '-', '0' + month / 10, '0' + month % 10, '-', '0' + day / 10, '0' + day % 10, 0
        };
        tool_label(x + 115, y + 226, "Modificado", TOOL_MUTED);
        tool_label(x + 211, y + 226, formatted, TOOL_TEXT);
    }
    if (properties.loading) {
        tool_label(x + 115, y + 258, "Calculando tamanho total...", TOOL_MUTED);
    } else {
        char size[21];
        number64(size, properties.bytes);
        tool_label(x + 115, y + 258, properties.incomplete ? "Bytes (parcial)" : "Bytes", TOOL_MUTED);
        tool_label(x + 240, y + 258, size, TOOL_TEXT);
        if (file->is_directory) {
            tool_number(x + 116, y + 286, properties.files, TOOL_TEXT);
            tool_label(x + 201, y + 286, "arquivo(s)", TOOL_MUTED);
            tool_number(x + 330, y + 286, properties.folders, TOOL_TEXT);
            tool_label(x + 415, y + 286, "pasta(s)", TOOL_MUTED);
        }
    }
}

void browser_draw(unsigned int x, unsigned int y, unsigned int clip_y, unsigned int clip_height)
{
    vga_graphics_fill(x, y, BROWSER_WIDTH, BROWSER_HEIGHT, TOOL_BG);
    vga_graphics_fill(x, y, SIDEBAR, 446, TOOL_PANEL);
    desktop_symbol(SYMBOL_FOLDER, x + 15, y + 19, 0);
    tool_label(x + 43, y + 19, "Pastas", TOOL_TEXT);
    tool_button(x + 12, y + 65, 121, "Voltar", TOOL_TEXT, browser.history_count != 0);
    tool_button(x + 12, y + 108, 121, "Subir", TOOL_TEXT, browser.here.depth != 0);
    vga_graphics_fill(x + 14, y + 152, SIDEBAR - 28, 1, TOOL_BORDER);
    tool_button(x + 12, y + 165, 121, "Colar", TOOL_TEXT, clipboard.count && !browser.loading);
    tool_button(x + 12, y + 208, 121, "Novo", TOOL_BLUE, browser.mounted && !browser.loading);
    tool_button(x + 12, y + 263, 121, "Propriedades", TOOL_TEXT, browser.selection_count == 1);
    tool_label(x + 16, y + 376, "Ctrl / Shift", TOOL_MUTED);
    tool_label(x + 16, y + 398, "para selecionar", TOOL_MUTED);
    char path[FAT16_PATH_CAPACITY];
    fat16_format_path(&browser.here, path);
    draw_field(x + ADDRESS_X, y + 11, ADDRESS_WIDTH, path, INPUT_ADDRESS);
    draw_field(x + ADDRESS_X, y + SEARCH_Y, SEARCH_WIDTH,
        browser.query[0] ? (const char *)browser.query : "Buscar por nome   Ctrl+F", INPUT_SEARCH);
    tool_button(x + ADDRESS_X + SEARCH_WIDTH + 9, y + SEARCH_Y, 176,
        browser.recursive ? "[x] Subpastas" : "[ ] Subpastas", TOOL_TEXT, browser.mounted);
    tool_label(x + SIDEBAR + 62, y + 91, "Nome", TOOL_MUTED);
    tool_label(x + SIDEBAR + 261, y + 91, browser.query[0] ? "Local" : "Tipo", TOOL_MUTED);
    tool_label(x + SIDEBAR + 429, y + 91, "Bytes", TOOL_MUTED);
    if (browser.loading)
        tool_label(x + SIDEBAR + 20, y + TABLE_TOP + 24, browser.query[0] ? "Buscando arquivos..." : "Lendo a pasta...", TOOL_MUTED);
    else if (!browser.count && browser.mounted)
        tool_label(x + SIDEBAR + 20, y + TABLE_TOP + 24, browser.query[0] ? "Nenhum resultado" : "Pasta vazia", TOOL_MUTED);
    else
        for (unsigned int i = 0; i < browser.count; ++i) {
            const unsigned int top = y + TABLE_TOP + i * FILE_ROW_HEIGHT;
            if (top < clip_y + clip_height && top + FILE_ROW_HEIGHT > clip_y)
                draw_row(x + SIDEBAR + 8, top, i);
        }

    vga_graphics_fill(x, y + 446, BROWSER_WIDTH, 52, TOOL_PANEL);
    vga_graphics_fill(x, y + 446, BROWSER_WIDTH, 1, TOOL_BORDER);
    if (browser.naming) {
        static const char *const names[] = {
            [NAME_FOLDER] = "Nome da pasta", [NAME_TEXT] = "Nome do .txt",
            [NAME_SOURCE] = "Nome do .asm", [NAME_RENAME] = "Novo nome 8.3"
        };
        tool_label(x + 14, y + 455, names[browser.naming], TOOL_MUTED);
        const char *name = (const char *)browser.new_name;
        vga_graphics_fill(x + 278, y + 448, 210, 34, TOOL_BLUE);
        vga_graphics_fill(x + 279, y + 449, 208, 32, TOOL_BG);
        tool_label(x + 286, y + 455, name, TOOL_TEXT);
        vga_graphics_fill(x + 287 + desktop_text_width(name), y + 457, 1, 17, TOOL_BLUE);
        tool_button(x + 500, y + 448, 92, browser.naming == NAME_RENAME ? "OK" : "Criar", TOOL_BLUE, 1);
        tool_button(x + 602, y + 448, 112, "Sair", TOOL_TEXT, 1);
    } else {
        tool_button(x + 14, y + 452, 42, "<", TOOL_TEXT, browser.page != 0 && !browser.loading);
        tool_button(x + 62, y + 452, 42, ">", TOOL_TEXT, browser.more);
        tool_number(x + 114, y + 458, browser.page + 1, TOOL_MUTED);
        const char *notice = browser.notice ? browser.notice : "Duplo clique ou Enter para abrir";
        if (browser.selection_count) {
            tool_number(x + 554, y + 458, browser.selection_count, TOOL_BLUE);
            tool_label(x + 579, y + 458, "selecionado(s)", TOOL_MUTED);
        } else if (browser.completed) {
            tool_number(x + 554, y + 458, browser.completed, TOOL_BLUE);
            tool_label(x + 579, y + 458, "concluido(s)", TOOL_MUTED);
        }
        desktop_text_fit(x + 150, y + 458, notice, TOOL_MUTED,
            browser.selection_count || browser.completed ? 398 : BROWSER_WIDTH - 165);
        if (file_operation_active())
            vga_graphics_fill(x + 150, y + 486, BROWSER_WIDTH - 165, 2, TOOL_BLUE);
    }
    if (properties.open || browser.confirm_delete)
        draw_dialog(x, y);
    if (browser.context_open) {
        const unsigned int left = x + browser.context_x, top = y + browser.context_y;
        const unsigned int height = menu_count() * MENU_ROW;
        vga_graphics_fill(left + 3, top + 4, CONTEXT_WIDTH, height, desktop_style->shadow);
        vga_graphics_fill(left, top, CONTEXT_WIDTH, height, TOOL_BORDER);
        vga_graphics_fill(left + 1, top + 1, CONTEXT_WIDTH - 2, height - 2, TOOL_BG);
        for (unsigned int i = 0; i < menu_count(); ++i) {
            static const char *const actions[] = {"Copiar", "Recortar", "Renomear", "Criar atalho", "Excluir / Lixeira", "Propriedades"};
            static const char *const types[] = {"Pasta", "Texto .txt", "Fonte .asm"};
            const char *label = browser.context_open == MENU_NEW ? types[i] : actions[i];
            const unsigned int line = top + i * MENU_ROW;
            vga_graphics_fill(left + 1, line + 1, CONTEXT_WIDTH - 2, MENU_ROW - 2,
                i == browser.menu_row ? TOOL_HILITE : TOOL_BG);
            tool_label(left + 14, line + 7, label, TOOL_TEXT);
        }
    }
}

#endif
