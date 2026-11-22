#ifndef GPT_R_FILE_OPERATIONS_H
#define GPT_R_FILE_OPERATIONS_H

#ifdef GPT_R_GRAPHICS
#include "../fs/fat16_path.h"

enum { BROWSER_SELECTION_LIMIT = 32 };
struct browser_item {
    struct fat16_path parent;
    struct fat16_file file;
};

struct browser_walk {
    struct fat16_path path;
    struct fat16_dir dirs[FAT16_PATH_DEPTH + 1];
    unsigned int visited[65536 / 32];
    unsigned int base;
};

void file_walk_begin(struct browser_walk *walk, const struct fat16_path *path);
int file_walk_enter(const struct fat16_volume *volume, struct browser_walk *walk,
    const struct fat16_file *file);
enum fat16_scan_result file_walk_scan(const struct fat16_volume *volume,
    struct browser_walk *walk, struct fat16_file *file);

int browser_item_same(const struct browser_item *a, const struct browser_item *b);
int browser_path_contains(const struct fat16_path *path, unsigned int cluster);
int browser_path_valid(const struct fat16_volume *vol, const struct fat16_path *path);
int file_operation_reserved(const struct fat16_volume *vol, const struct fat16_path *parent,
    const unsigned char *name);
const char *file_operation_access(const struct fat16_volume *vol,
    const struct browser_item *item, int entire_directory);
enum file_operation { FILE_COPY, FILE_MOVE, FILE_DELETE };
int file_operation_active(void);
const char *file_operation_start(const struct fat16_volume *volume, enum file_operation operation,
    const struct browser_item *items, unsigned int count, const struct fat16_path *target,
    unsigned int selected_at);
/* Non-null result indicates completion. Return the number of completed top-level items. */
const char *file_operation_step(const struct fat16_volume *volume, unsigned int *completed);
#endif
#endif
