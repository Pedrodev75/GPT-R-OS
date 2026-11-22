#include "file_operations.h"

#ifdef GPT_R_GRAPHICS
#include "trash.h"
#include "../apps/app.h"
#include "../apps/app_files.h"
#include "../shell/shell_internal.h"

static unsigned int name_size(const char *text)
{
    unsigned int length = 0;
    while (text[length])
        ++length;
    return length;
}

static unsigned char upper(unsigned char ch)
{
    return ch >= 'a' && ch <= 'z' ? ch - ('a' - 'A') : ch;
}

static int same_name(const char *a, const char *b)
{
    while (*a && upper(*a) == upper(*b)) {
        ++a;
        ++b;
    }
    return upper(*a) == upper(*b);
}

int browser_item_same(const struct browser_item *a, const struct browser_item *b)
{
    return fat16_path_cluster(&a->parent) == fat16_path_cluster(&b->parent) &&
        same_name(a->file.name, b->file.name);
}

int browser_path_contains(const struct fat16_path *path, unsigned int cluster)
{
    for (unsigned int i = 0; i < path->depth; ++i)
        if (path->folders[i].cluster == cluster)
            return 1;
    return 0;
}

int browser_path_valid(const struct fat16_volume *vol, const struct fat16_path *path)
{
    unsigned int parent = 0;
    for (unsigned int i = 0; i < path->depth; ++i) {
        const struct fat16_folder *part = &path->folders[i];
        struct fat16_file file;
        if (fat16_find_at(vol, parent, (const unsigned char *)part->name, &file) != 1 ||
            !file.is_directory || file.first_cluster != part->cluster ||
            !fat16_folder_parent(vol, file.first_cluster, parent))
            return 0;
        parent = part->cluster;
    }
    return 1;
}

void file_walk_begin(struct browser_walk *walk, const struct fat16_path *path)
{
    walk->path = *path;
    walk->base = path->depth;
    walk->dirs[path->depth] = (struct fat16_dir){ .first_cluster = fat16_path_cluster(path) };
    for (unsigned int i = 0; i < sizeof(walk->visited) / sizeof(walk->visited[0]); ++i)
        walk->visited[i] = 0;
    for (unsigned int i = 0; i < path->depth; ++i) {
        const unsigned int cluster = path->folders[i].cluster;
        walk->visited[cluster / 32] |= 1u << (cluster % 32);
    }
}

int file_walk_enter(const struct fat16_volume *volume, struct browser_walk *walk,
    const struct fat16_file *file)
{
    const unsigned int cluster = file->first_cluster;
    const unsigned int bit = 1u << (cluster % 32);
    if (cluster >= 65536 || (walk->visited[cluster / 32] & bit) ||
        !fat16_folder_parent(volume, cluster, fat16_path_cluster(&walk->path)) ||
        !fat16_path_enter(&walk->path, file))
        return 0;
    walk->visited[cluster / 32] |= bit;
    walk->dirs[walk->path.depth] = (struct fat16_dir){ .first_cluster = cluster };
    return 1;
}

enum fat16_scan_result file_walk_scan(const struct fat16_volume *volume,
    struct browser_walk *walk, struct fat16_file *file)
{
    return fat16_scan(volume, &walk->dirs[walk->path.depth], file);
}

static int reserved(const struct fat16_volume *volume, const struct fat16_path *parent,
    const char *name)
{
    if (!parent->depth)
        return same_name(name, "CONFIG") || same_name(name, "APPS") || same_name(name, "SYS64");
    const char *root = parent->folders[0].name;
    if (same_name(root, "CONFIG")) {
        if (parent->depth > 1)
            return same_name(parent->folders[1].name, "LIXEIRA");
        return same_name(name, "LIXEIRA") || same_name(name, "DESKTOP.DAT") ||
            same_name(name, "ATALHOS.DAT");
    }
    if (!same_name(root, "APPS"))
        return 0;
    if (same_name(name, "PKG.DAT"))
        return 1;
    struct fat16_file package, marker;
    unsigned int cluster;
    if (parent->depth > 1) {
        cluster = parent->folders[1].cluster;
    } else {
        const int found = fat16_find_at(volume, parent->folders[0].cluster,
            (const unsigned char *)name, &package);
        if (found != 1 || !package.is_directory)
            return found < 0;
        cluster = package.first_cluster;
    }
    return fat16_find_at(volume, cluster, (const unsigned char *)"PKG.DAT", &marker) != 0;
}

int file_operation_reserved(const struct fat16_volume *volume, const struct fat16_path *parent,
    const unsigned char *name)
{
    return reserved(volume, parent, (const char *)name);
}

static const char *check_access(const struct fat16_volume *volume,
    const struct browser_item *item, int entire_directory, int staged)
{
    const unsigned int parent = fat16_path_cluster(&item->parent);
    const char *name = item->file.name;
    if (!staged && reserved(volume, &item->parent, name))
        return "Item reservado pelo sistema";
    const enum fat16_edit_result status = fat16_check_entry(volume, parent,
        (const unsigned char *)name, item->file.is_directory);
    if (status != FAT16_EDIT_OK)
        return shell_file_error(status);
    if (item->file.is_directory) {
        const unsigned int folder = item->file.first_cluster;
        if (browser_path_contains(shell_directory(), folder) ||
            app_files_use_directory(volume, folder) || app_directory_running(volume, folder) ||
            (entire_directory && shell_editor_in_directory(folder)))
            return "Pasta em uso pelo Terminal, Editor ou APP";
    } else {
        struct fat16_location entry = { .directory = parent };
        for (unsigned int i = 0; name[i]; ++i)
            entry.name[i] = name[i];
        if (app_file_in_use(volume, &entry, 0) ||
            (entire_directory && shell_editor_has_file(parent, entry.name)))
            return "Feche o arquivo antes da operacao";
    }
    return 0;
}

const char *file_operation_access(const struct fat16_volume *volume,
    const struct browser_item *item, int entire_directory)
{
    return check_access(volume, item, entire_directory, 0);
}

enum work_phase { IDLE, PREFLIGHT, NEXT, VERIFY_TREE, COPY_TREE, COPY_FILE, DELETE_TREE, DELETE_FILE, ROLLBACK };
static struct {
    struct browser_item items[BROWSER_SELECTION_LIMIT];
    struct fat16_path target;
    struct browser_walk walk;
    struct fat16_copy copy;
    struct fat16_removal removal;
    struct fat16_file pending, stage;
    unsigned int to[FAT16_PATH_DEPTH + 1];
    unsigned int count, index, completed, seen, selected_at;
    enum work_phase phase, delete_next;
    enum file_operation operation;
    int copying_child, published, interrupted;
    const char *failure;
} work;

int file_operation_active(void)
{
    return work.phase != IDLE;
}

static int covered_by_parent(const struct browser_item *items, unsigned int count, unsigned int index)
{
    for (unsigned int i = 0; i < count; ++i)
        if (i != index && items[i].file.is_directory &&
            browser_path_contains(&items[index].parent, items[i].file.first_cluster))
            return 1;
    return 0;
}

const char *file_operation_start(const struct fat16_volume *volume, enum file_operation operation,
    const struct browser_item *items, unsigned int count, const struct fat16_path *target,
    unsigned int selected_at)
{
    if (!count || count > BROWSER_SELECTION_LIMIT || file_operation_active())
        return "Selecao invalida";
    if (operation != FILE_DELETE && !browser_path_valid(volume, target))
        return "Destino invalido";
    work.count = work.index = work.completed = 0;
    work.interrupted = 0;
    for (unsigned int i = 0; i < count; ++i)
        if (!covered_by_parent(items, count, i))
            work.items[work.count++] = items[i];
    work.target = *target;
    work.operation = operation;
    work.selected_at = selected_at;
    work.seen = fat16_mutations();
    work.phase = PREFLIGHT;
    return 0;
}

static int stable_item(const struct fat16_volume *volume, const struct browser_item *item)
{
    struct fat16_file current;
    const unsigned int parent = fat16_path_cluster(&item->parent);
    const unsigned char *name = (const unsigned char *)item->file.name;
    return browser_path_valid(volume, &item->parent) &&
        (work.phase != PREFLIGHT || !fat16_file_changed(parent, name, work.selected_at)) &&
        fat16_find_at(volume, parent, name, &current) == 1 &&
        current.first_cluster == item->file.first_cluster && current.size == item->file.size &&
        current.modified_date == item->file.modified_date &&
        current.is_directory == item->file.is_directory;
}

static int begin_walk(const struct fat16_volume *volume, const struct browser_item *root)
{
    struct fat16_path path = root->parent;
    const unsigned int parent = fat16_path_cluster(&path);
    struct fat16_file actual;
    if (fat16_find_at(volume, parent, (const unsigned char *)root->file.name, &actual) != 1 ||
        !actual.is_directory || actual.first_cluster != root->file.first_cluster ||
        !fat16_folder_parent(volume, root->file.first_cluster, parent) ||
        !fat16_path_enter(&path, &root->file))
        return 0;
    file_walk_begin(&work.walk, &path);
    return 1;
}

static const char *start_staging(const struct fat16_volume *volume, const char *final_name)
{
    const unsigned int target = fat16_path_cluster(&work.target);
    unsigned char name[] = "GTRTMP00";
    for (unsigned int attempt = 0; attempt < 256; ++attempt) {
        name[6] = "0123456789ABCDEF"[attempt >> 4];
        name[7] = "0123456789ABCDEF"[attempt & 15];
        if (same_name((const char *)name, final_name))
            continue;
        enum fat16_edit_result status = fat16_mkdir(volume, target, name, 8);
        if (status == FAT16_EDIT_EXISTS)
            continue;
        if (status != FAT16_EDIT_OK)
            return shell_file_error(status);
        if (fat16_find_at(volume, target, name, &work.stage) != 1)
            return "Falha ao confirmar pasta temporaria";
        work.to[work.walk.base] = work.stage.first_cluster;
        return 0;
    }
    return "Sem nome livre para pasta temporaria";
}

static const char *finish(const char *notice, unsigned int *completed)
{
    *completed = work.completed;
    work.phase = IDLE;
    return notice;
}

static void complete_item(void)
{
    ++work.completed;
    ++work.index;
    work.phase = NEXT;
}

static const char *fail(const struct fat16_volume *volume, const char *notice, unsigned int *completed)
{
    const enum fat16_edit_result cleanup = fat16_copy_abort(volume, &work.copy);
    if (cleanup != FAT16_EDIT_OK)
        return finish("Falha de limpeza FAT16. Verifique o volume", completed);
    if (work.phase == ROLLBACK || (work.phase == DELETE_FILE && work.delete_next == ROLLBACK))
        return finish("Falha de limpeza. Pasta GTRTMP preservada", completed);
    if (!work.published && work.stage.first_cluster) {
        const struct browser_item staged = {work.target, work.stage};
        if (!begin_walk(volume, &staged))
            return finish("Falha de limpeza. Pasta GTRTMP preservada", completed);
        work.phase = ROLLBACK;
        work.failure = notice;
        work.seen = fat16_mutations();
        return 0;
    }
    if (work.published && work.operation == FILE_MOVE)
        return finish("Destino completo. Falha ao remover a origem", completed);
    if (work.phase == DELETE_TREE || work.phase == DELETE_FILE)
        return finish("Exclusao interrompida. Alguns itens podem ter sido removidos", completed);
    return finish(notice, completed);
}

static const char *start_item(const struct fat16_volume *volume, const struct browser_item *item)
{
    if (!stable_item(volume, item))
        return "Origem mudou. Selecione novamente";
    if (work.operation != FILE_COPY) {
        const char *error = file_operation_access(volume, item, work.operation == FILE_DELETE ||
            item->file.is_directory);
        if (error)
            return error;
    }
    if (work.operation != FILE_DELETE) {
        const unsigned int target = fat16_path_cluster(&work.target);
        if (reserved(volume, &work.target, item->file.name))
            return "Destino reservado pelo sistema";
        if (item->file.is_directory && browser_path_contains(&work.target, item->file.first_cluster))
            return "A pasta nao pode ser copiada para dentro dela mesma";
        const enum fat16_edit_result status = fat16_copy_status(volume, target,
            (const unsigned char *)item->file.name);
        if (status != FAT16_EDIT_OK)
            return shell_file_error(status);
    }
    if (item->file.is_directory) {
        if (!begin_walk(volume, item))
            return "Pasta invalida ou profunda demais";
        work.phase = VERIFY_TREE;
    } else {
        work.copying_child = 0;
        work.copy = (struct fat16_copy){ .source = item->file.first_cluster };
        work.phase = COPY_FILE;
    }
    return 0;
}

static const char *verify_node(const struct fat16_volume *volume, const struct browser_item *item)
{
    if (work.operation != FILE_DELETE) {
        const unsigned int level = work.walk.path.depth - work.walk.base;
        if (work.target.depth + 1 + level + item->file.is_directory > FAT16_PATH_DEPTH)
            return "Destino ultrapassa o limite de pastas";
    }
    if (work.operation != FILE_COPY) {
        const char *error = file_operation_access(volume, item, 1);
        if (error)
            return error;
    }
    if (item->file.is_directory && !file_walk_enter(volume, &work.walk, &item->file))
        return "Pasta invalida, repetida ou profunda demais";
    return 0;
}

static void begin_removal(const struct fat16_file *file, enum work_phase next)
{
    work.pending = *file;
    work.removal = (struct fat16_removal){ .cluster = file->first_cluster };
    work.delete_next = next;
    work.phase = DELETE_FILE;
}

static const char *delete_node(const struct fat16_volume *volume, const struct browser_item *item)
{
    const char *error = check_access(volume, item, 1, work.phase == ROLLBACK);
    if (error)
        return error;
    if (item->file.is_directory)
        return file_walk_enter(volume, &work.walk, &item->file) ? 0 : "Pasta invalida ou repetida";
    begin_removal(&item->file, work.phase);
    return 0;
}

static const char *copy_node(const struct fat16_volume *volume, const struct fat16_file *file)
{
    if (!file->is_directory) {
        work.pending = *file;
        work.copying_child = 1;
        work.copy = (struct fat16_copy){ .source = file->first_cluster };
        work.phase = COPY_FILE;
        return 0;
    }
    const unsigned int to = work.to[work.walk.path.depth];
    if (!file_walk_enter(volume, &work.walk, file))
        return "Pasta invalida, repetida ou profunda demais";
    const unsigned char *name = (const unsigned char *)file->name;
    enum fat16_edit_result status = fat16_mkdir(volume, to, name, name_size(file->name));
    if (status != FAT16_EDIT_OK)
        return shell_file_error(status);
    struct fat16_file created;
    if (fat16_find_at(volume, to, name, &created) != 1)
        return "Falha ao confirmar pasta de destino";
    work.to[work.walk.path.depth] = created.first_cluster;
    return 0;
}

static const char *end_directory(const struct fat16_volume *volume, const struct browser_item *root)
{
    const struct fat16_path *path = &work.walk.path;
    const int top = path->depth == work.walk.base;
    if (work.phase == DELETE_TREE || work.phase == ROLLBACK) {
        const struct fat16_folder *folder = &path->folders[path->depth - 1];
        struct browser_item item = { .parent = *path };
        --item.parent.depth;
        const unsigned int parent = fat16_path_cluster(&item.parent);
        if (fat16_find_at(volume, parent, (const unsigned char *)folder->name, &item.file) != 1 ||
            item.file.first_cluster != folder->cluster || !item.file.is_directory)
            return "Pasta de origem mudou";
        const char *error = check_access(volume, &item, 1, work.phase == ROLLBACK);
        if (error)
            return error;
        error = shell_file_error(fat16_remove_empty_dir(volume, parent,
            (const unsigned char *)folder->name));
        if (error)
            return error;
        if (top && work.phase == ROLLBACK) {
            work.stage.first_cluster = 0;
            return work.failure;
        }
        if (top)
            complete_item();
    } else if (top && work.phase == VERIFY_TREE) {
        if (!begin_walk(volume, root))
            return "Pasta de origem invalida";
        if (work.operation == FILE_DELETE) {
            work.phase = DELETE_TREE;
        } else {
            if (work.target.depth == FAT16_PATH_DEPTH)
                return "Destino ultrapassa o limite de pastas";
            const char *error = start_staging(volume, root->file.name);
            if (error)
                return error;
            work.phase = COPY_TREE;
        }
    } else if (top && work.phase == COPY_TREE) {
        const struct browser_item staged = {work.target, work.stage};
        const char *error = check_access(volume, &staged, 1, 1);
        if (error)
            return error;
        const enum fat16_edit_result status = fat16_rename_dir(volume, fat16_path_cluster(&work.target),
            (const unsigned char *)work.stage.name, (const unsigned char *)root->file.name);
        if (status != FAT16_EDIT_OK)
            return shell_file_error(status);
        work.stage.first_cluster = 0;
        work.published = 1;
        if (work.operation == FILE_MOVE) {
            if (!begin_walk(volume, root))
                return "Pasta de origem invalida";
            work.phase = VERIFY_TREE;
        } else {
            complete_item();
        }
    }
    if (!top)
        --work.walk.path.depth;
    return 0;
}

const char *file_operation_step(const struct fat16_volume *volume, unsigned int *completed)
{
    if (work.seen != fat16_mutations()) {
        if (work.phase == DELETE_FILE && work.removal.detached) {
            /* The unlinked chain is still ours. Reclaim before stopping the batch. */
            work.seen = fat16_mutations();
            work.interrupted = 1;
        } else {
            if (fat16_copy_abort(volume, &work.copy) != FAT16_EDIT_OK)
                return finish("Falha de limpeza FAT16. Verifique o volume", completed);
            return finish(work.stage.first_cluster ?
                "Disco alterado. Pasta GTRTMP preservada" : "Disco alterado. Operacao interrompida", completed);
        }
    }
    /* Bound the work between dispatches, including sectors of a large file. */
    for (unsigned int budget = 0; budget < 4; ++budget) {
        if (work.index == work.count)
            return finish(work.operation == FILE_DELETE ? "Exclusao concluida" :
                work.operation == FILE_MOVE ? "Movimentacao concluida" : "Copia concluida", completed);
        const struct browser_item *root = &work.items[work.index];
        const char *error = 0;
        if (work.phase == PREFLIGHT) {
            if (!stable_item(volume, root))
                return finish("Origem mudou. Selecione novamente", completed);
            if (++work.index == work.count) {
                work.index = 0;
                work.phase = NEXT;
            }
        } else if (work.phase == NEXT) {
            work.stage = (struct fat16_file){0};
            work.copy = (struct fat16_copy){0};
            work.published = 0;
            if (work.operation == FILE_DELETE && !root->file.is_directory) {
                if (!stable_item(volume, root))
                    error = "Origem mudou. Selecione novamente";
                else
                    error = file_operation_access(volume, root, 1);
                if (!error)
                    error = trash_send(volume, &root->parent, &root->file);
                if (!error)
                    complete_item();
            } else {
                error = start_item(volume, root);
            }
        } else if (work.phase == DELETE_FILE) {
            const int top = work.delete_next == NEXT;
            const struct browser_item item = {
                .parent = top ? root->parent : work.walk.path, .file = work.pending
            };
            const unsigned int parent = fat16_path_cluster(&item.parent);
            const int detached = work.removal.detached;
            if (!detached)
                error = check_access(volume, &item, !top, work.delete_next == ROLLBACK);
            if (!error) {
                int done;
                const enum fat16_edit_result status = fat16_remove_step(volume, &work.removal,
                    parent, &work.pending, &done);
                if (top && !detached && work.removal.detached)
                    shell_editor_moved(parent, (const unsigned char *)item.file.name,
                        fat16_path_cluster(&work.target), (const unsigned char *)item.file.name);
                if (status == FAT16_EDIT_CLEANUP)
                    return finish("Falha de limpeza FAT16. Verifique o volume", completed);
                error = shell_file_error(status);
                if (!error && done) {
                    if (top)
                        complete_item();
                    else
                        work.phase = work.delete_next;
                    if (work.interrupted)
                        return finish("Disco alterado. Operacao interrompida", completed);
                }
            }
        } else if (work.phase == COPY_FILE) {
            const unsigned int to = work.copying_child ? work.to[work.walk.path.depth] :
                fat16_path_cluster(&work.target);
            const struct fat16_file *file = work.copying_child ? &work.pending : &root->file;
            int done;
            const enum fat16_edit_result status = fat16_copy_step(volume, &work.copy, file, to, &done);
            error = shell_file_error(status);
            if (!error && done) {
                if (work.copying_child) {
                    work.phase = COPY_TREE;
                } else {
                    work.published = 1;
                    if (work.operation == FILE_MOVE)
                        begin_removal(file, NEXT);
                    else
                        complete_item();
                }
            }
        } else {
            struct browser_item item = { .parent = work.walk.path };
            const enum fat16_scan_result result = file_walk_scan(volume, &work.walk, &item.file);
            if (result == FAT16_SCAN_ERROR) {
                error = "Falha ao ler arvore de pastas";
            } else if (result == FAT16_SCAN_END) {
                if (work.phase == ROLLBACK && work.walk.path.depth == work.walk.base) {
                    error = end_directory(volume, root);
                    if (!work.stage.first_cluster)
                        return finish(error, completed);
                } else if (work.phase == VERIFY_TREE && work.published &&
                    work.walk.path.depth == work.walk.base) {
                    if (!begin_walk(volume, root))
                        error = "Pasta de origem invalida";
                    else
                        work.phase = DELETE_TREE;
                } else {
                    error = end_directory(volume, root);
                }
            } else if (result == FAT16_SCAN_ENTRY) {
                if (work.phase == VERIFY_TREE)
                    error = verify_node(volume, &item);
                else if (work.phase == COPY_TREE)
                    error = copy_node(volume, &item.file);
                else
                    error = delete_node(volume, &item);
            }
        }
        work.seen = fat16_mutations();
        if (error)
            return fail(volume, error, completed);
    }
    return 0;
}
#endif
