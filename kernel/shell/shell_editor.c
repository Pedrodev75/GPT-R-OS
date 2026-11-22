#include "shell_internal.h"
#include "../drivers/keyboard.h"
#include "../desktop/desktop.h"
#include "../fs/file_type.h"

#ifdef GPT_R_GRAPHICS
#include "../desktop/style.h"

enum {
    TEXT_LIMIT = 32 * 1024, HISTORY_EDITS = 16, HISTORY_BYTES = TEXT_LIMIT,
    QUERY_LIMIT = 48, NO_MATCH = TEXT_LIMIT,
    CELL = VGA_OVERLAY_CELL_WIDTH, ROW_HEIGHT = VGA_LINE_HEIGHT,
    EDITOR_WIDTH = DESKTOP_EDITOR_WIDTH, EDITOR_HEIGHT = DESKTOP_EDITOR_HEIGHT,
    FOOTER_Y = EDITOR_HEIGHT - 62,
    VIEW_X = 104, VIEW_Y = 38,
    ROW_RIGHT = EDITOR_WIDTH - 22, SCROLL_X = EDITOR_WIDTH - 11,
    VIEW_ROWS = (FOOTER_Y - VIEW_Y) / ROW_HEIGHT,
    VIEW_COLS = (ROW_RIGHT - VIEW_X) / CELL,
    LINE_NUMBER_RIGHT = VIEW_X - 16, LINE_NUMBER_WIDTH = 5 * CELL,
    BADGE_WIDTH = 138, BADGE_X = EDITOR_WIDTH - BADGE_WIDTH - 12,
    STATUS_Y = FOOTER_Y + 7, SHORTCUTS_Y = FOOTER_Y + 33,
    COLUMN_RIGHT = 270, NOTICE_X = 280, ENCODING_X = EDITOR_WIDTH - 90,
    DIALOG_WIDTH = 560, DIALOG_HEIGHT = 140,
    DIALOG_LEFT = (EDITOR_WIDTH - DIALOG_WIDTH) / 2,
    DIALOG_TOP = (EDITOR_HEIGHT - DIALOG_HEIGHT) / 2
};

#define BACKGROUND (desktop_style->surface)
#define PANEL (desktop_style->panel)
#define ACTIVE (desktop_style->selection)
#define BORDER (desktop_style->border)
#define LABEL (desktop_style->muted)
#define TEXT (desktop_style->text)
#define ACCENT (desktop_style->accent)
#define MUTED (desktop_style->muted)
#define UNSAVED (desktop_style->gold)

struct editor {
    unsigned int length, cursor, top, left, goal;
    int use_goal, changed, exists, confirming;
    const char *notice;
};

static unsigned char document[TEXT_LIMIT], load_buffer[TEXT_LIMIT], saved_bytes[TEXT_LIMIT];
static unsigned char scratch[TEXT_LIMIT];
static struct editor edit_state;
static struct ata_disk current_disk;
static struct fat16_volume current_volume;
static unsigned char filename[13];
static unsigned int filename_size, current_directory, client_x, client_y;
static unsigned int saved_size;
static struct {
    unsigned char query[QUERY_LIMIT];
    unsigned int length, match;
    int open, missing;
} search;

static struct {
    struct editor_change {
        unsigned int at, offset, size, before, after, revision;
        int inserting;
    } edits[HISTORY_EDITS];
    unsigned char bytes[HISTORY_BYTES];
    unsigned int selected, count, used, base_revision, next_revision, saved_revision;
} history;

static unsigned int current_revision(void)
{
    return history.selected ? history.edits[history.selected - 1].revision : history.base_revision;
}

static void apply_change(struct editor *edit, unsigned int at, const unsigned char *bytes,
    unsigned int size, int inserting)
{
    if (inserting) {
        for (unsigned int i = edit->length; i > at; --i)
            document[i + size - 1] = document[i - 1];
        for (unsigned int i = 0; i < size; ++i)
            document[at + i] = bytes[i];
        edit->length += size;
    } else {
        for (unsigned int i = at + size; i < edit->length; ++i)
            document[i - size] = document[i];
        edit->length -= size;
    }
}

static void update_edit_state(struct editor *edit)
{
    search.match = NO_MATCH;
    search.missing = 0;
    edit->changed = current_revision() != history.saved_revision;
    edit->use_goal = 0;
    edit->notice = 0;
}

static void forget_oldest_change(void)
{
    const unsigned int size = history.edits[0].size;
    history.base_revision = history.edits[0].revision;
    for (unsigned int i = size; i < history.used; ++i)
        history.bytes[i - size] = history.bytes[i];
    --history.count;
    --history.selected;
    history.used -= size;
    for (unsigned int i = 0; i < history.count; ++i) {
        history.edits[i] = history.edits[i + 1];
        history.edits[i].offset -= size;
    }
}

static void record_change(struct editor *edit, unsigned int at, const unsigned char *bytes,
    unsigned int size, int inserting, unsigned int cursor)
{
    /* Only changed bytes are saved. Discard redo before evicting old edits. */
    history.count = history.selected;
    history.used = history.count ?
        history.edits[history.count - 1].offset + history.edits[history.count - 1].size : 0;
    while (history.count == HISTORY_EDITS || size > HISTORY_BYTES - history.used)
        forget_oldest_change();
    unsigned char *stored = history.bytes + history.used;
    for (unsigned int i = 0; i < size; ++i)
        stored[i] = bytes[i];
    history.edits[history.count++] = (struct editor_change){
        .at = at, .offset = history.used, .size = size, .before = edit->cursor,
        .after = cursor, .revision = ++history.next_revision, .inserting = inserting
    };
    history.selected = history.count;
    history.used += size;
    apply_change(edit, at, stored, size, inserting);
    edit->cursor = cursor;
    update_edit_state(edit);
}

static void change_version(struct editor *edit, int redo)
{
    if ((redo && history.selected == history.count) || (!redo && !history.selected))
        return;
    struct editor_change *change = &history.edits[redo ? history.selected : history.selected - 1];
    apply_change(edit, change->at, history.bytes + change->offset, change->size,
        redo ? change->inserting : !change->inserting);
    if (redo) {
        change->before = edit->cursor;
        edit->cursor = change->after;
        ++history.selected;
    } else {
        change->after = edit->cursor;
        edit->cursor = change->before;
        --history.selected;
    }
    update_edit_state(edit);
}

static unsigned int decode(const unsigned char *text, unsigned int available,
    unsigned int *codepoint)
{
    if (!available)
        return 0;
    const unsigned int lead = text[0];
    unsigned int size = 1, minimum = 0;
    *codepoint = lead;
    if (lead >= 0xc2 && lead < 0xe0) {
        size = 2;
        minimum = 0x80;
        *codepoint &= 0x1f;
    } else if (lead >= 0xe0 && lead < 0xf0) {
        size = 3;
        minimum = 0x800;
        *codepoint &= 0x0f;
    } else if (lead >= 0xf0 && lead <= 0xf4) {
        size = 4;
        minimum = 0x10000;
        *codepoint &= 7;
    } else if (lead >= 0x80) {
        return 0;
    }
    if (size > available)
        return 0;
    for (unsigned int i = 1; i < size; ++i) {
        if ((text[i] & 0xc0) != 0x80)
            return 0;
        *codepoint = (*codepoint << 6) | (text[i] & 0x3f);
    }
    if (*codepoint < minimum || *codepoint > 0x10ffff ||
        (*codepoint >= 0xd800 && *codepoint <= 0xdfff))
        return 0;
    return size;
}

static void find_text(struct editor *edit)
{
    if (!search.length)
        return;
    const unsigned int start = search.match == edit->cursor ? edit->cursor + 1 : edit->cursor;
    search.match = NO_MATCH;
    search.missing = 1;
    /* Search from the caret to EOF, then wrap once to the start. */
    for (unsigned int pass = 0; pass < 2; ++pass) {
        for (unsigned int at = pass ? 0 : start; at < (pass ? start : edit->length); ++at) {
            if (at >= edit->length || search.length > edit->length - at)
                break;
            unsigned int i = 0;
            while (i < search.length && document[at + i] == search.query[i])
                ++i;
            if (i == search.length) {
                search.match = edit->cursor = at;
                search.missing = edit->use_goal = 0;
                return;
            }
        }
    }
}

static void search_key(struct editor *edit, unsigned int key)
{
    if (key == KEY_ESCAPE) {
        search.open = 0;
    } else if (key == '\n') {
        find_text(edit);
    } else if (key == '\b') {
        if (!search.length)
            return;
        --search.length;
        while (search.length && (search.query[search.length] & 0xc0) == 0x80)
            --search.length;
        search.match = NO_MATCH;
        search.missing = 0;
    } else if (key >= ' ' && key <= 255) {
        unsigned char bytes[3];
        const unsigned int size = shell_encode_glyph(bytes, key);
        if (size <= QUERY_LIMIT - search.length) {
            for (unsigned int i = 0; i < size; ++i)
                search.query[search.length++] = bytes[i];
            search.match = NO_MATCH;
            search.missing = 0;
        }
    }
}

static int load_chunk(void *context, const unsigned char *data, unsigned int size)
{
    struct editor *edit = context;
    if (size > sizeof(document) - edit->length)
        return 0;
    for (unsigned int i = 0; i < size; ++i)
        load_buffer[edit->length++] = data[i];
    return 1;
}

static int normalize_text(struct editor *edit, unsigned char *normalized)
{
    unsigned int output = 0;
    for (unsigned int i = 0; i < edit->length;) {
        unsigned int cp;
        const unsigned int size = decode(load_buffer + i, edit->length - i, &cp);
        if (!size || (cp < 32 && cp != '\r' && cp != '\n' && cp != '\t') || cp == 127)
            return 0;
        if (cp == '\r') {
            normalized[output++] = '\n';
            ++i;
            if (i < edit->length && load_buffer[i] == '\n')
                ++i;
        } else {
            for (unsigned int j = 0; j < size; ++j)
                normalized[output++] = load_buffer[i++];
        }
    }
    edit->length = output;
    return 1;
}

static unsigned int after_character(const struct editor *edit, unsigned int at)
{
    if (at < edit->length) {
        ++at;
        while (at < edit->length && (document[at] & 0xc0) == 0x80)
            ++at;
    }
    return at;
}

static unsigned int before_character(unsigned int at)
{
    if (at) {
        --at;
        while (at && (document[at] & 0xc0) == 0x80)
            --at;
    }
    return at;
}

static unsigned int start_of_line(unsigned int at)
{
    while (at && document[at - 1] != '\n')
        --at;
    return at;
}

static unsigned int end_of_line(const struct editor *edit, unsigned int at)
{
    while (at < edit->length && document[at] != '\n')
        ++at;
    return at;
}

static unsigned int glyph_width(unsigned int column, unsigned char byte)
{
    return byte == '\t' ? 4 - column % 4 : 1;
}

static unsigned int column_at(const struct editor *edit, unsigned int at)
{
    unsigned int column = 0;
    for (unsigned int i = start_of_line(at); i < at; i = after_character(edit, i))
        column += glyph_width(column, document[i]);
    return column;
}

static void move_vertical(struct editor *edit, int down)
{
    if (!edit->use_goal)
        edit->goal = column_at(edit, edit->cursor);
    edit->use_goal = 1;
    unsigned int target = start_of_line(edit->cursor);
    if (down) {
        target = end_of_line(edit, target);
        if (target == edit->length)
            return;
        ++target;
    } else {
        if (!target)
            return;
        target = start_of_line(target - 1);
    }
    unsigned int column = 0;
    while (target < edit->length && document[target] != '\n') {
        const unsigned int next = column + glyph_width(column, document[target]);
        if (next > edit->goal)
            break;
        column = next;
        target = after_character(edit, target);
    }
    edit->cursor = target;
}

static void remove_text(struct editor *edit, unsigned int first, unsigned int last)
{
    if (first == last)
        return;
    unsigned int cursor = edit->cursor;
    if (cursor >= last)
        cursor -= last - first;
    else if (cursor > first)
        cursor = first;
    record_change(edit, first, document + first, last - first, 0, cursor);
}

static void insert_text(struct editor *edit, const unsigned char *text, unsigned int size)
{
    if (!size)
        return;
    if (size > TEXT_LIMIT - edit->length) {
        edit->notice = "Limite de 32 KiB";
        return;
    }
    record_change(edit, edit->cursor, text, size, 1, edit->cursor + size);
}

static int indent_byte(unsigned char ch)
{
    return ch == ' ' || ch == '\t';
}

static void split_line(struct editor *edit)
{
    scratch[0] = '\n';
    unsigned int size = 1;
    for (unsigned int i = start_of_line(edit->cursor); i < edit->cursor && indent_byte(document[i]); ++i)
        if (size >= TEXT_LIMIT - edit->length) {
            edit->notice = "Limite de 32 KiB";
            return;
        } else {
            scratch[size++] = document[i];
        }
    insert_text(edit, scratch, size);
}

static void unindent(struct editor *edit)
{
    const unsigned int first = start_of_line(edit->cursor);
    unsigned int end = first, columns = 0;
    while (end < edit->length && columns < 4 && indent_byte(document[end])) {
        columns += glyph_width(columns, document[end]);
        ++end;
    }
    remove_text(edit, first, end);
}

static void apply_key(struct editor *edit, unsigned int key)
{
    if (key == KEY_UP || key == KEY_DOWN) {
        move_vertical(edit, key == KEY_DOWN);
        return;
    }
    edit->use_goal = 0;
    switch (key) {
    case KEY_LEFT:
        edit->cursor = before_character(edit->cursor);
        break;
    case KEY_RIGHT:
        edit->cursor = after_character(edit, edit->cursor);
        break;
    case KEY_HOME:
        edit->cursor = start_of_line(edit->cursor);
        break;
    case KEY_END:
        edit->cursor = end_of_line(edit, edit->cursor);
        break;
    case '\b':
        remove_text(edit, before_character(edit->cursor), edit->cursor);
        break;
    case KEY_DELETE:
        remove_text(edit, edit->cursor, after_character(edit, edit->cursor));
        break;
    case KEY_UNDO:
    case KEY_REDO:
        change_version(edit, key == KEY_REDO);
        break;
    case KEY_BACKTAB:
        unindent(edit);
        break;
    case '\n':
        split_line(edit);
        break;
    case '\t': {
        const unsigned char blanks[] = "    ";
        insert_text(edit, blanks, glyph_width(column_at(edit, edit->cursor), '\t'));
        break;
    }
    default:
        if (key >= ' ' && key <= 255) {
            unsigned char bytes[3];
            const unsigned int size = shell_encode_glyph(bytes, key);
            insert_text(edit, bytes, size);
        }
        break;
    }
}

static void fill(unsigned int x, unsigned int y, unsigned int width,
    unsigned int height, unsigned int rgb)
{
    vga_graphics_fill(client_x + x, client_y + y,
        width, height, rgb);
}

static void glyph(unsigned int x, unsigned int y, unsigned char ch, unsigned int rgb)
{
    vga_graphics_console_glyph(client_x + x, client_y + y, ch, rgb);
}

static void label(unsigned int x, unsigned int y, const char *text, unsigned int rgb)
{
    desktop_text(client_x + x, client_y + y, text, rgb);
}

static void right_number(unsigned int x, unsigned int y, unsigned int number, unsigned int rgb)
{
    do {
        x -= CELL;
        glyph(x, y, '0' + number % 10, rgb);
        number /= 10;
    } while (number);
}

static unsigned int line_by_number(unsigned int row, unsigned int length)
{
    for (unsigned int i = 0; i < length; ++i)
        if (document[i] == '\n' && !--row)
            return i + 1;
    return 0;
}

struct editor_row {
    unsigned char glyphs[VIEW_COLS], styles[VIEW_COLS], matches[VIEW_COLS];
    unsigned int number;
    int active, caret;
};

static struct {
    struct editor_row rows[VIEW_ROWS];
    unsigned int line, column, scroll_y, scroll_size;
    const char *notice;
    int initialized, status, confirming;
} view;

static void paint_row(unsigned int index, const struct editor_row *next, int force)
{
    struct editor_row *old = &view.rows[index];
    const unsigned int y = VIEW_Y + index * ROW_HEIGHT;
    const unsigned int background = next->active ? ACTIVE : BACKGROUND;
    const unsigned int gutter = next->active ? ACTIVE : PANEL;
    const int repaint_background = force || next->active != old->active;
    if (repaint_background) {
        fill(0, y, VIEW_X - 8, ROW_HEIGHT, gutter);
        fill(VIEW_X - 8, y, 8, ROW_HEIGHT, background);
        const unsigned int text_right = VIEW_X + CELL * VIEW_COLS;
        fill(text_right, y, ROW_RIGHT - text_right, ROW_HEIGHT, background);
    }
    if (repaint_background || next->number != old->number) {
        if (!repaint_background)
            fill(LINE_NUMBER_RIGHT - LINE_NUMBER_WIDTH, y,
                LINE_NUMBER_WIDTH, ROW_HEIGHT, gutter);
        if (next->number)
            right_number(LINE_NUMBER_RIGHT, y, next->number, next->active ? ACCENT : MUTED);
    }
    for (unsigned int col = 0; col < VIEW_COLS; ++col) {
        const unsigned char glyph = next->glyphs[col];
        const int caret = (int)col == next->caret;
        if (!repaint_background && glyph == old->glyphs[col] &&
            (!glyph || next->styles[col] == old->styles[col]) && caret == ((int)col == old->caret) &&
            next->matches[col] == old->matches[col])
            continue;

        const unsigned int x = VIEW_X + col * CELL;
        fill(x, y, CELL, ROW_HEIGHT, next->matches[col] ?
            (desktop_style->dark ? 0x54473a : 0xf4dcae) : background);
        if (glyph && glyph != ' ') {
            const unsigned int ink[] = {TEXT, ACCENT, desktop_style->purple, desktop_style->green, UNSAVED};
            vga_graphics_console_glyph(client_x + x, client_y + y, glyph,
                next->matches[col] ? TEXT : ink[next->styles[col]]);
        }
        if (caret)
            fill(x, y + 1, 2, ROW_HEIGHT - 2, ACCENT);
    }
    *old = *next;
}

struct syntax_spans {
    unsigned int label_start, label_end, instruction_start, instruction_end, comment;
};

static int token_byte(unsigned char ch)
{
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
        (ch >= '0' && ch <= '9') || ch == '_' || ch == '.' || ch == '$';
}

static struct syntax_spans classify_asm(unsigned int at, unsigned int end)
{
    struct syntax_spans spans = { .comment = end };
    unsigned char quote = 0;
    for (unsigned int i = at; i < end; ++i) {
        const unsigned char ch = document[i];
        if (quote) {
            if (ch == '\\' && i + 1 < end)
                ++i;
            else if (ch == quote)
                quote = 0;
        } else if (ch == ';') {
            spans.comment = i;
            break;
        } else if (ch == '"' || ch == '\'') {
            quote = ch;
        }
    }
    while (at < spans.comment && indent_byte(document[at]))
        ++at;
    unsigned int start = at;
    while (at < spans.comment && token_byte(document[at]))
        ++at;
    unsigned int colon = at;
    while (colon < spans.comment && indent_byte(document[colon]))
        ++colon;
    if (at > start && colon < spans.comment && document[colon] == ':') {
        spans.label_start = start;
        spans.label_end = colon + 1;
        start = colon + 1;
        while (start < spans.comment && indent_byte(document[start]))
            ++start;
        at = start;
        while (at < spans.comment && token_byte(document[at]))
            ++at;
    }
    spans.instruction_start = start;
    spans.instruction_end = at;
    return spans;
}

static int kust_digit(unsigned char ch)
{
    return ch >= '0' && ch <= '9';
}

static int kust_letter(unsigned char ch)
{
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_';
}

static unsigned int kust_token(unsigned int at, unsigned int end, int *block, unsigned char *style)
{
    static const char *const keywords[] = {
        "app", "func", "let", "mut", "const", "if", "else", "while", "return",
        "true", "false", "i32", "bool"
    };
    const unsigned char ch = document[at];
    const unsigned char next = at + 1 < end ? document[at + 1] : 0;
    *style = 0;
    if (!*block && ch == '/' && next == '/') {
        *style = 3;
        return end;
    }
    if (*block || (ch == '/' && next == '*')) {
        if (!*block)
            at += 2;
        *style = 3;
        *block = 1;
        while (at + 1 < end) {
            if (document[at] == '*' && document[at + 1] == '/') {
                *block = 0;
                return at + 2;
            }
            ++at;
        }
        return end;
    }
    if (ch == '"') {
        *style = 4;
        while (++at < end) {
            if (document[at] == '"')
                return at + 1;
            if (document[at] == '\\' && at + 1 < end)
                ++at;
        }
        return end;
    }
    unsigned int stop = at + 1;
    if (kust_letter(ch)) {
        while (stop < end && (kust_letter(document[stop]) || kust_digit(document[stop])))
            ++stop;
        for (unsigned int i = 0; i < sizeof(keywords) / sizeof(keywords[0]); ++i) {
            unsigned int n = 0;
            while (at + n < stop && keywords[i][n] == document[at + n])
                ++n;
            if (at + n == stop && !keywords[i][n]) {
                *style = 1;
                break;
            }
        }
    } else if (kust_digit(ch)) {
        *style = 2;
        while (stop < end && kust_digit(document[stop]))
            ++stop;
    } else {
        while (stop < end && (document[stop] & 0xc0) == 0x80)
            ++stop;
    }
    return stop;
}

static void draw_body(struct editor *edit, unsigned int active_row, unsigned int active_col,
    unsigned int lines, int assembly, int kust)
{
    unsigned int at = edit->top ? line_by_number(edit->top, edit->length) : 0;
    int block = 0;
    if (kust) {
        for (unsigned int prior = 0; prior < at;) {
            const unsigned int end = end_of_line(edit, prior);
            unsigned char style;
            while (prior < end)
                prior = kust_token(prior, end, &block, &style);
            prior = end + 1;
        }
    }
    for (unsigned int visible = 0; visible < VIEW_ROWS; ++visible) {
        struct editor_row next = { .caret = -1 };
        const unsigned int row = visible + edit->top;
        if (row < lines) {
            next.number = row + 1;
            next.active = row == active_row;
            if (next.active)
                next.caret = active_col - edit->left;
            unsigned int col = 0;
            const unsigned int end = end_of_line(edit, at);
            const struct syntax_spans syntax = assembly ? classify_asm(at, end) :
                (struct syntax_spans){ .comment = end };
            unsigned int token_end = at;
            unsigned char token_style = 0;
            while (at < end && col < edit->left + VIEW_COLS) {
                if (kust && at >= token_end)
                    token_end = kust_token(at, end, &block, &token_style);
                unsigned int cp;
                const unsigned int bytes = decode(document + at, end - at, &cp);
                if (!bytes)
                    break;
                if (col >= edit->left && cp != '\t') {
                    const unsigned int cell = col - edit->left;
                    next.glyphs[cell] = shell_codepoint_glyph(cp);
                    next.matches[cell] = at >= search.match && at - search.match < search.length;
                    next.styles[cell] = kust ? token_style : at >= syntax.comment ? 3 :
                        at >= syntax.label_start && at < syntax.label_end ? 2 :
                        at >= syntax.instruction_start && at < syntax.instruction_end ? 1 : 0;
                }
                col += glyph_width(col, document[at]);
                at += bytes;
            }
            if (kust)
                while (token_end < end)
                    token_end = kust_token(token_end, end, &block, &token_style);
            at = end + 1;
        }
        const unsigned int y = VIEW_Y + visible * ROW_HEIGHT;
        const int covered = view.confirming && !edit->confirming &&
            y < DIALOG_TOP + DIALOG_HEIGHT && y + ROW_HEIGHT > DIALOG_TOP;
        paint_row(visible, &next, !view.initialized || covered);
    }
}

static void draw_scrollbar(unsigned int top, unsigned int lines)
{
    const unsigned int height = VIEW_ROWS * ROW_HEIGHT;
    unsigned int thumb = 0, y = VIEW_Y;
    if (lines > VIEW_ROWS) {
        thumb = height * VIEW_ROWS / lines;
        if (thumb < 9)
            thumb = 9;
        y += (height - thumb) * top / (lines - VIEW_ROWS);
    }
    if (!view.initialized || y != view.scroll_y || thumb != view.scroll_size) {
        fill(SCROLL_X, VIEW_Y, 3, height, thumb ? BORDER : BACKGROUND);
        if (thumb)
            fill(SCROLL_X, y, 3, thumb, MUTED);
        view.scroll_y = y;
        view.scroll_size = thumb;
    }
}

static void draw_toolbar(int kust)
{
    fill(0, 0, EDITOR_WIDTH, VIEW_Y - 4, PANEL);
    fill(0, VIEW_Y - 5, EDITOR_WIDTH, 1, BORDER);
    if (!search.open) {
        label(16, 6, kust ? "Kust" : "Editor", ACCENT);
        label(EDITOR_WIDTH - 238, 6, "Ctrl+F  Buscar   F3  Repetir", LABEL);
        return;
    }
    label(16, 6, "Buscar", TEXT);
    fill(87, 3, 444, 27, BACKGROUND);
    unsigned char glyphs[QUERY_LIMIT];
    unsigned int count = 0, width = 0, first = 0;
    for (unsigned int at = 0; at < search.length;) {
        unsigned int cp;
        const unsigned int size = decode(search.query + at, search.length - at, &cp);
        if (!size)
            break;
        const unsigned char ch = shell_codepoint_glyph(cp);
        glyphs[count++] = ch;
        width += desktop_glyph_advance(ch);
        at += size;
    }
    while (width > 428)
        width -= desktop_glyph_advance(glyphs[first++]);
    unsigned int x = 96;
    for (unsigned int i = first; i < count; ++i) {
        desktop_draw_glyph(client_x + x, client_y + 5, glyphs[i], TEXT);
        x += desktop_glyph_advance(glyphs[i]);
    }
    fill(x + 2, 7, 1, 18, ACCENT);
    label(548, 6, search.missing ? "Sem resultado" : "Enter  Buscar", search.missing ? UNSAVED : LABEL);
    label(750, 6, "Esc  Voltar", LABEL);
}

static void draw_frame(void)
{
    fill(0, 0, EDITOR_WIDTH, EDITOR_HEIGHT, BACKGROUND);
    fill(0, FOOTER_Y, EDITOR_WIDTH, EDITOR_HEIGHT - FOOTER_Y, PANEL);
    fill(0, FOOTER_Y, EDITOR_WIDTH, 1, BORDER);
    label(16, STATUS_Y, "Ln", LABEL);
    label(132, STATUS_Y, "Col", LABEL);
    label(ENCODING_X, STATUS_Y, "UTF-8", MUTED);
    fill(0, SHORTCUTS_Y - 3, EDITOR_WIDTH, EDITOR_HEIGHT - SHORTCUTS_Y + 3, desktop_style->brand);
    label(16, SHORTCUTS_Y, "Ctrl+S   Salvar", desktop_style->brand_text);
    label(166, SHORTCUTS_Y, "Ctrl+Z/Y   Desfazer / Refazer", desktop_style->brand_text);
    label(455, SHORTCUTS_Y, "Esc   Sair", desktop_style->brand_text);
}

static void draw_status(const struct editor *edit, unsigned int line, unsigned int col)
{
    const int status = edit->changed ? 2 : edit->exists ? 1 : 0;
    if (!view.initialized || status != view.status) {
        fill(BADGE_X, SHORTCUTS_Y - 4, BADGE_WIDTH, 28, ACTIVE);
        label(BADGE_X + 12, SHORTCUTS_Y, status == 2 ? "EDITADO" :
            status == 1 ? "SALVO" : "NOVO", status == 2 ? UNSAVED : ACCENT);
        view.status = status;
    }
    if (!view.initialized || line != view.line) {
        const unsigned int right = 116;
        fill(right - 5 * CELL, STATUS_Y, 5 * CELL, ROW_HEIGHT, PANEL);
        right_number(right, STATUS_Y, line + 1, TEXT);
        view.line = line;
    }
    if (!view.initialized || col != view.column) {
        fill(COLUMN_RIGHT - 6 * CELL, STATUS_Y, 6 * CELL,
            ROW_HEIGHT, PANEL);
        right_number(COLUMN_RIGHT, STATUS_Y, col + 1, TEXT);
        view.column = col;
    }
    if (!view.initialized || edit->notice != view.notice) {
        fill(NOTICE_X, STATUS_Y, ENCODING_X - NOTICE_X - 8,
            VGA_OVERLAY_GLYPH_HEIGHT, PANEL);
        if (edit->notice)
            desktop_text_fit(client_x + NOTICE_X, client_y + STATUS_Y, edit->notice,
                UNSAVED, ENCODING_X - NOTICE_X - 8);
        view.notice = edit->notice;
    }
}

static void draw_editor(struct editor *edit, const unsigned char *name)
{
    unsigned int line = 0, lines = 1;
    for (unsigned int i = 0; i < edit->length; ++i) {
        if (document[i] == '\n') {
            ++lines;
            if (i < edit->cursor)
                ++line;
        }
    }
    const unsigned int col = column_at(edit, edit->cursor);
    if (line < edit->top)
        edit->top = line;
    else if (line >= edit->top + VIEW_ROWS)
        edit->top = line - VIEW_ROWS + 1;
    if (edit->top && edit->top + VIEW_ROWS > lines)
        edit->top = lines > VIEW_ROWS ? lines - VIEW_ROWS : 0;
    if (col < edit->left)
        edit->left = col;
    else if (col >= edit->left + VIEW_COLS)
        edit->left = col - VIEW_COLS + 1;

    if (!view.initialized)
        draw_frame();
    const int assembly = file_has_extension((const char *)name, ".ASM");
    const int kust = file_has_extension((const char *)name, ".KST");
    draw_toolbar(kust);
    draw_body(edit, line, col, lines, assembly, kust);
    draw_scrollbar(edit->top, lines);
    draw_status(edit, line, col);

    if (edit->confirming && !view.confirming) {
        const unsigned int text_x = DIALOG_LEFT + 24;
        fill(DIALOG_LEFT, DIALOG_TOP, DIALOG_WIDTH, DIALOG_HEIGHT, BORDER);
        fill(DIALOG_LEFT + 2, DIALOG_TOP + 2, DIALOG_WIDTH - 4, DIALOG_HEIGHT - 4, PANEL);
        fill(DIALOG_LEFT + 2, DIALOG_TOP + 2, DIALOG_WIDTH - 4, 3, UNSAVED);
        label(text_x, DIALOG_TOP + 20, "Alteracoes sem salvar", UNSAVED);
        label(text_x, DIALOG_TOP + 59, "S Salvar e sair    D Descartar", TEXT);
        label(text_x, DIALOG_TOP + 100, "Esc Continuar editando", LABEL);
    }
    view.confirming = edit->confirming;
    view.initialized = 1;
}

static void remember_saved_bytes(const unsigned char *bytes, unsigned int size)
{
    for (unsigned int i = 0; i < size; ++i)
        saved_bytes[i] = bytes[i];
    saved_size = size;
}

static int compare_saved_chunk(void *context, const unsigned char *bytes, unsigned int size)
{
    unsigned int *offset = context;
    for (unsigned int i = 0; i < size; ++i)
        if (saved_bytes[(*offset)++] != bytes[i])
            return 0;
    return 1;
}

static int save_file(struct editor *edit, const struct fat16_volume *volume,
    const unsigned char *name, unsigned int name_size)
{
    struct fat16_file current;
    const int found = fat16_find_at(volume, current_directory, name, &current);
    if (found < 0) {
        edit->notice = "Falha ao conferir arquivo";
        return 0;
    }
    if (found != edit->exists || (found && (current.is_directory || current.size != saved_size))) {
        edit->notice = "Arquivo mudou no disco";
        return 0;
    }
    if (found) {
        unsigned int offset = 0;
        const enum fat16_read_result check =
            fat16_read(volume, &current, compare_saved_chunk, &offset);
        if (check != FAT16_READ_OK) {
            edit->notice = check == FAT16_READ_STOPPED ? "Arquivo mudou no disco" :
                "Falha ao conferir arquivo";
            return 0;
        }
        if (!edit->changed) {
            edit->notice = "Arquivo salvo";
            return 1;
        }
    }
    const enum fat16_edit_result result =
        fat16_write_at(volume, current_directory, name, name_size, document, edit->length);
    if (result == FAT16_EDIT_OK || result == FAT16_EDIT_CLEANUP) {
        remember_saved_bytes(document, edit->length);
        history.saved_revision = current_revision();
        edit->changed = 0;
        edit->exists = 1;
        edit->notice = result == FAT16_EDIT_OK ? "Arquivo salvo" : "Salvo; falha na limpeza do FAT";
        return 1;
    }
    switch (result) {
    case FAT16_EDIT_TEXT_EXTENSION:
        edit->notice = "Use a extensao .txt";
        break;
    case FAT16_EDIT_NAME:
        edit->notice = "Use um nome 8.3 valido";
        break;
    case FAT16_EDIT_CASE:
        edit->notice = "Nome com outra capitalizacao";
        break;
    case FAT16_EDIT_FULL:
        edit->notice = "Disco ou diretorio cheio";
        break;
    case FAT16_EDIT_PROTECTED:
        edit->notice = "Arquivo protegido";
        break;
    default:
        edit->notice = "Falha ao salvar no FAT16";
        break;
    }
    return 0;
}

void shell_editor_draw(unsigned int x, unsigned int y, int full)
{
    client_x = x;
    client_y = y;
    if (full)
        view.initialized = view.confirming = 0;
    draw_editor(&edit_state, filename);
}

int shell_editor_key(unsigned int key)
{
    struct editor *edit = &edit_state;
    if (edit->confirming) {
        if (key == 'd' || key == 'D') {
            filename_size = 0;
            return 1;
        }
        if (key == KEY_ESCAPE) {
            edit->confirming = 0;
        } else if (key == KEY_SAVE || key == 's' || key == 'S') {
            if (save_file(edit, &current_volume, filename, filename_size)) {
                filename_size = 0;
                return 1;
            }
            edit->confirming = 0;
        }
    } else if (key == KEY_FIND) {
        search.open = 1;
    } else if (key == KEY_FIND_NEXT) {
        if (search.length)
            find_text(edit);
        else
            search.open = 1;
    } else if (key == KEY_SAVE) {
        save_file(edit, &current_volume, filename, filename_size);
    } else if (search.open) {
        search_key(edit, key);
    } else if (key == KEY_ESCAPE) {
        if (!edit->changed) {
            filename_size = 0;
            return 1;
        }
        edit->confirming = 1;
    } else {
        apply_key(edit, key);
    }
    return 0;
}

int shell_editor_close(void)
{
    search.open = 0;
    return shell_editor_key(KEY_ESCAPE);
}

const char *shell_edit_file(const struct fat16_volume *volume, unsigned int directory,
    const unsigned char *name, const struct fat16_file *file)
{
    unsigned int name_size = 0;
    while (name[name_size] && name[name_size] != ' ')
        ++name_size;
    if (!name_size || name_size > 12 || name[name_size])
        return "Uso: edit <arquivo>";
    if (!file_has_extension((const char *)name, ".TXT") &&
        !file_has_extension((const char *)name, ".ASM") &&
        !file_has_extension((const char *)name, ".KST"))
        return "O Editor abre .txt, .asm e .kst";

    if (filename_size && current_directory == directory &&
        shell_equals(name, (const char *)filename)) {
        desktop_open_editor(filename);
        return 0;
    }
    if (filename_size && edit_state.changed) {
        edit_state.notice = "Salve o documento atual primeiro";
        desktop_open_editor(filename);
        return 0;
    }

    struct editor edit = { .exists = file != 0 };
    if (file) {
        if (file->size > sizeof(document))
            return "Limite do editor: 32 KiB";
        if (fat16_read(volume, file, load_chunk, &edit) != FAT16_READ_OK)
            return "Falha ao ler arquivo";
        if (!normalize_text(&edit, scratch))
            return "O editor precisa de um arquivo de texto UTF-8";
    }

    remember_saved_bytes(load_buffer, file ? file->size : 0);
    for (unsigned int i = 0; i < edit.length; ++i)
        document[i] = scratch[i];
    for (unsigned int i = 0; i <= name_size; ++i)
        filename[i] = name[i];
    filename_size = name_size;
    current_directory = directory;
    current_disk = *volume->disk;
    current_volume = *volume;
    current_volume.disk = &current_disk;
    edit_state = edit;
    search.length = search.open = search.missing = 0;
    search.match = NO_MATCH;
    history.selected = history.count = history.used = 0;
    history.base_revision = history.next_revision = history.saved_revision = 0;
    desktop_open_editor(filename);
    return 0;
}

int shell_editor_in_directory(unsigned int directory)
{
    return filename_size && directory == current_directory;
}

int shell_editor_has_file(unsigned int directory, const unsigned char *name)
{
    return filename_size && directory == current_directory && shell_equals(name, (const char *)filename);
}

void shell_editor_moved(unsigned int from, const unsigned char *old_name,
    unsigned int to, const unsigned char *new_name)
{
    if (!shell_editor_has_file(from, old_name))
        return;
    filename_size = 0;
    while (new_name[filename_size]) {
        filename[filename_size] = new_name[filename_size];
        ++filename_size;
    }
    filename[filename_size] = 0;
    current_directory = to;
}

void shell_edit(unsigned int *row, const unsigned char *argument)
{
    unsigned char path[FAT16_PATH_CAPACITY];
    if (!shell_word(&argument, path, sizeof(path)) || *argument) {
        shell_print_line(row, "Uso: edit <arquivo>");
        return;
    }
    struct ata_disk disk;
    struct fat16_volume volume;
    if (!shell_open_volume(row, &disk, &volume))
        return;
    struct fat16_location entry;
    if (fat16_resolve_parent(&volume, shell_directory(), path, &entry) != 1) {
        shell_print_line(row, "Caminho invalido");
        return;
    }
    struct fat16_file file;
    const int found = fat16_lookup_at(&volume, entry.directory, entry.name, &file);
    if (found < 0) {
        shell_print_line(row, "Falha ao ler diretorio");
        return;
    }
    const char *error = shell_edit_file(&volume, entry.directory, entry.name, found ? &file : 0);
    if (error)
        shell_print_line(row, error);
}

#endif
