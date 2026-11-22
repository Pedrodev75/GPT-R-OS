#include "fat16_internal.h"
#include "fat16_path.h"

enum { EMPTY_SLOT = 0, DELETED_SLOT = 0xe5 };

enum { MUTATION_WINDOW = 64 };
static unsigned int mutations;
static struct {
    unsigned int directory;
    unsigned char alias[11];
} changes[MUTATION_WINDOW];

static void record_change(unsigned int directory, const unsigned char *alias)
{
    const unsigned int index = mutations++ % MUTATION_WINDOW;
    changes[index].directory = directory;
    for (unsigned int i = 0; i < sizeof(changes[index].alias); ++i)
        changes[index].alias[i] = alias[i];
}

unsigned int fat16_mutations(void)
{
    return mutations;
}

int fat16_dir_changed(unsigned int directory, unsigned int since)
{
    const unsigned int count = mutations - since;
    if (count > MUTATION_WINDOW)
        return 1;
    for (unsigned int i = 0; i < count; ++i)
        if (changes[(since + i) % MUTATION_WINDOW].directory == directory)
            return 1;
    return 0;
}

struct edit_entry {
    unsigned int index, lba, next_lba, tail, directory;
    unsigned int extension, previous_end;
    unsigned int first_cluster;
    unsigned int size;
    int exists;
};

static unsigned int get16(const unsigned char *p)
{
    return p[0] | ((unsigned int)p[1] << 8);
}

static void put16(unsigned char *p, unsigned int value)
{
    p[0] = value;
    p[1] = value >> 8;
}

static void put32(unsigned char *p, unsigned int value)
{
    put16(p, value);
    put16(p + 2, value >> 16);
}

struct short_name {
    unsigned char alias[11];
    unsigned int lower, upper;
};

static int equal_bytes(const unsigned char *a, const unsigned char *b, unsigned int size)
{
    for (unsigned int i = 0; i < size; ++i)
        if (a[i] != b[i])
            return 0;
    return 1;
}

enum fat16_edit_result fat16_sys64_directory(const struct fat16_volume *vol, struct fat16_file *folder)
{
    static const unsigned char upper[] = "SYS64", lower[] = "sys64";
    struct fat16_dir root = {0};
    int found;
    while ((found = fat16_next_at(vol, &root, folder)) == 1) {
        const unsigned char *name = (const unsigned char *)folder->name;
        if (!equal_bytes(name, upper, sizeof(upper)) && !equal_bytes(name, lower, sizeof(lower)))
            continue;
        if (!folder->is_directory)
            return FAT16_EDIT_EXISTS;
        return fat16_cluster_valid(vol, folder->first_cluster) ? FAT16_EDIT_OK : FAT16_EDIT_IO;
    }
    return found < 0 ? FAT16_EDIT_IO : FAT16_EDIT_MISSING;
}

static int read_parent(const struct fat16_volume *vol, unsigned int directory, unsigned int *parent)
{
    static const unsigned char dot[] = ".          ", dotdot[] = "..         ";
    unsigned char sector[512];
    if (!fat16_cluster_valid(vol, directory) ||
        !ata_read_sector(vol->disk, fat16_cluster_lba(vol, directory), sector) ||
        !equal_bytes(sector, dot, 11) || (sector[11] & 0x18) != 0x10 || get16(sector + 26) != directory ||
        !equal_bytes(sector + 32, dotdot, 11) || (sector[43] & 0x18) != 0x10)
        return 0;
    *parent = get16(sector + 58);
    return *parent == 0 || fat16_cluster_valid(vol, *parent);
}

static enum fat16_edit_result mutation_allowed(const struct fat16_volume *vol, unsigned int dir,
    const struct short_name *name)
{
    const unsigned char reserved[] = "SYS64      ";
    if (!dir)
        return equal_bytes(name->alias, reserved, 11) ? FAT16_EDIT_PROTECTED : FAT16_EDIT_OK;
    struct fat16_file system;
    const enum fat16_edit_result status = fat16_sys64_directory(vol, &system);
    if (status == FAT16_EDIT_MISSING || status == FAT16_EDIT_EXISTS)
        return FAT16_EDIT_OK;
    if (status != FAT16_EDIT_OK)
        return status;
    for (unsigned int depth = 0; dir && depth < FAT16_PATH_DEPTH; ++depth) {
        if (dir == system.first_cluster)
            return FAT16_EDIT_PROTECTED;
        if (!read_parent(vol, dir, &dir))
            return FAT16_EDIT_IO;
    }
    return dir ? FAT16_EDIT_IO : FAT16_EDIT_OK;
}

static int encode_name(struct short_name *name, const unsigned char *text,
    unsigned int length)
{
    for (unsigned int i = 0; i < 11; ++i)
        name->alias[i] = ' ';
    name->lower = name->upper = 0;
    unsigned int position = 0, part = FAT16_LOWER_BASE;
    if (!length)
        return 0;
    for (unsigned int i = 0; i < length; ++i) {
        unsigned char ch = text[i];
        if (ch == '.' && part == FAT16_LOWER_BASE && position) {
            position = 8;
            part = FAT16_LOWER_EXTENSION;
            continue;
        }
        if (ch >= 'a' && ch <= 'z') {
            name->lower |= part;
            ch -= 'a' - 'A';
        } else if (ch >= 'A' && ch <= 'Z') {
            name->upper |= part;
        } else if (!((ch >= '0' && ch <= '9') || ch == '_' || ch == '-')) {
            return 0;
        }
        if (position == (part == FAT16_LOWER_EXTENSION ? 11u : 8u))
            return 0;
        name->alias[position++] = ch;
    }
    return (part == FAT16_LOWER_BASE || position > 8) &&
        !(name->lower & name->upper);
}

enum fat16_edit_result fat16_check_mutation(const struct fat16_volume *vol, unsigned int directory,
    const unsigned char *text_name, unsigned int size)
{
    struct short_name name;
    return encode_name(&name, text_name, size) ? mutation_allowed(vol, directory, &name) : FAT16_EDIT_NAME;
}

int fat16_file_changed(unsigned int directory, const unsigned char *name, unsigned int since)
{
    const unsigned int count = mutations - since;
    if (count > MUTATION_WINDOW)
        return 1;
    unsigned int size = 0;
    while (name[size])
        ++size;
    struct short_name short_name;
    if (!encode_name(&short_name, name, size))
        return fat16_dir_changed(directory, since);
    for (unsigned int i = 0; i < count; ++i) {
        const unsigned int index = (since + i) % MUTATION_WINDOW;
        if (changes[index].directory != directory)
            continue;
        unsigned int byte = 0;
        while (byte < sizeof(short_name.alias) && short_name.alias[byte] == changes[index].alias[byte])
            ++byte;
        if (byte == sizeof(short_name.alias))
            return 1;
    }
    return 0;
}

static enum fat16_edit_result find_entry_kind(const struct fat16_volume *vol, unsigned int directory,
    const struct short_name *name, struct edit_entry *entry, int exclusive, int folder)
{
    struct fat16_dir dir = { .first_cluster = directory };
    *entry = (struct edit_entry){ .directory = directory };
    const unsigned char *slot;
    int long_name = 0, result;
    while ((result = fat16_slot(vol, &dir, &slot)) > 0) {
        if (slot[0] == EMPTY_SLOT || slot[0] == DELETED_SLOT) {
            if (!entry->lba) {
                entry->index = dir.index - 1;
                entry->lba = dir.lba;
                if (slot[0] == EMPTY_SLOT && !(dir.index % 16)) {
                    if (!directory) {
                        if (dir.index < vol->root_entries)
                            entry->next_lba = dir.lba + 1;
                    } else if (dir.cluster_sector + 1 < vol->sectors_per_cluster) {
                        entry->next_lba = dir.lba + 1;
                    } else {
                        unsigned int next;
                        if (!fat16_get_link(vol, dir.cluster, &next))
                            return FAT16_EDIT_IO;
                        if (next < 0xfff8) {
                            if (next == dir.cluster || !fat16_cluster_valid(vol, next))
                                return FAT16_EDIT_IO;
                            entry->next_lba = fat16_cluster_lba(vol, next);
                        }
                    }
                }
            }
            if (slot[0] == EMPTY_SLOT)
                break;
            long_name = 0;
            continue;
        }
        if (slot[11] == 0x0f) {
            long_name = 1;
            continue;
        }
        unsigned int match = 0;
        while (match < 11 && slot[match] == name->alias[match])
            ++match;
        if (match == 11) {
            if (exclusive)
                return FAT16_EDIT_EXISTS;
            if (((slot[12] ^ name->lower) & (name->lower | name->upper)) != 0)
                return FAT16_EDIT_CASE;
            if (long_name || (slot[11] & 9) || !!(slot[11] & 0x10) != folder)
                return FAT16_EDIT_PROTECTED;
            *entry = (struct edit_entry){
                .lba = dir.lba, .index = dir.index - 1, .exists = 1, .directory = directory,
                .first_cluster = get16(slot + 26),
                .size = get16(slot + 28) | (get16(slot + 30) << 16)
            };
            return FAT16_EDIT_OK;
        }
        long_name = 0;
    }
    entry->tail = dir.cluster;
    return result < 0 ? FAT16_EDIT_IO : FAT16_EDIT_OK;
}

static enum fat16_edit_result find_entry(const struct fat16_volume *vol, unsigned int directory,
    const struct short_name *name, struct edit_entry *entry, int exclusive)
{
    return find_entry_kind(vol, directory, name, entry, exclusive, 0);
}

static int fat_set(const struct fat16_volume *vol, unsigned int cluster,
                   unsigned int old_value, unsigned int value)
{
    unsigned char sector[512];
    const unsigned int offset = (cluster % 256) * 2;
    const unsigned int first = vol->fat_start + cluster / 256;
    for (unsigned int copy = 0; copy < vol->fat_copies; ++copy)
        if (!ata_read_sector(vol->disk, first + copy * vol->fat_sectors, sector) ||
            get16(sector + offset) != old_value)
            return 0;

    /* Update the primary copy last. A failed update is never reused blindly. */
    for (unsigned int copy = vol->fat_copies; copy-- > 0;) {
        const unsigned int lba = first + copy * vol->fat_sectors;
        if (ata_read_sector(vol->disk, lba, sector)) {
            put16(sector + offset, value);
            if (ata_write_sector(vol->disk, lba, sector))
                continue;
        }
        /* The failed write may already be visible if the cache flush failed. */
        for (unsigned int restore = copy; restore < vol->fat_copies; ++restore) {
            const unsigned int target = first + restore * vol->fat_sectors;
            if (ata_read_sector(vol->disk, target, sector) && get16(sector + offset) == value) {
                put16(sector + offset, old_value);
                ata_write_sector(vol->disk, target, sector);
            }
        }
        return 0;
    }
    return 1;
}

static int find_free_from(const struct fat16_volume *vol, unsigned int first, unsigned int *free)
{
    unsigned char sector[512];
    for (unsigned int cluster = first; fat16_cluster_valid(vol, cluster); ++cluster) {
        if ((cluster == first || !(cluster % 256)) &&
            !ata_read_sector(vol->disk, vol->fat_start + cluster / 256, sector))
            return 0;
        if (get16(sector + (cluster % 256) * 2) == 0) {
            *free = cluster;
            return 1;
        }
    }
    *free = 0;
    return 1;
}

/* Reach EOC at exactly the file length before making any metadata changes. */
static int valid_chain(const struct fat16_volume *vol, const struct edit_entry *entry)
{
    const unsigned int cluster_size = vol->sectors_per_cluster * 512;
    const unsigned int needed = entry->size / cluster_size +
                                (entry->size % cluster_size != 0);
    unsigned int cluster = entry->first_cluster;
    if (!needed)
        return !cluster;
    if (needed > vol->clusters)
        return 0;
    for (unsigned int i = 0; i < needed; ++i)
        if (!fat16_cluster_valid(vol, cluster) || !fat16_get_link(vol, cluster, &cluster))
            return 0;
    return cluster >= 0xfff8;
}

static int release_chain(const struct fat16_volume *vol, unsigned int cluster)
{
    while (fat16_cluster_valid(vol, cluster)) {
        unsigned int next;
        if (!fat16_get_link(vol, cluster, &next) || !fat_set(vol, cluster, next, 0))
            return 0;
        cluster = next;
    }
    return !cluster || cluster >= 0xfff8;
}

static int init_cluster(const struct fat16_volume *vol, unsigned int cluster,
    const unsigned char *first_sector)
{
    const unsigned char empty[512] = {0};
    const unsigned int first = fat16_cluster_lba(vol, cluster);
    for (unsigned int i = 0; i < vol->sectors_per_cluster; ++i)
        if (!ata_write_sector(vol->disk, first + i, i == 0 && first_sector ? first_sector : empty))
            return 0;
    return fat_set(vol, cluster, 0, FAT16_END);
}

static enum fat16_edit_result prepare_slot(const struct fat16_volume *vol,
    struct edit_entry *entry)
{
    if (entry->lba)
        return FAT16_EDIT_OK;
    if (!entry->tail)
        return FAT16_EDIT_FULL;

    unsigned int next, end;
    if (!fat16_get_link(vol, entry->tail, &end) || end < 0xfff8 ||
        !find_free_from(vol, 2, &next))
        return FAT16_EDIT_IO;
    if (!next)
        return FAT16_EDIT_FULL;
    if (!init_cluster(vol, next, 0))
        return FAT16_EDIT_IO;
    if (!fat_set(vol, entry->tail, end, next)) {
        unsigned int link;
        if (fat16_get_link(vol, entry->tail, &link) && link == end)
            fat_set(vol, next, FAT16_END, 0);
        return FAT16_EDIT_IO;
    }
    entry->extension = next;
    entry->previous_end = end;
    entry->lba = fat16_cluster_lba(vol, next);
    entry->index = 0;
    return FAT16_EDIT_OK;
}

static void write_entry(unsigned char *slot, const unsigned char *alias,
    unsigned char lower, unsigned char attr, unsigned int cluster, unsigned int length)
{
    for (unsigned int i = 0; i < 32; ++i)
        slot[i] = i < 11 ? alias[i] : 0;
    slot[11] = attr;
    slot[12] = lower;
    /* Jan 1, 1980 is a valid default without an RTC driver. */
    put16(slot + 16, 0x21);
    put16(slot + 18, 0x21);
    put16(slot + 24, 0x21);
    put16(slot + 26, cluster);
    put32(slot + 28, length);
}

static int update_directory(const struct fat16_volume *vol,
    const struct edit_entry *entry, const struct short_name *name,
    unsigned int cluster, unsigned int length, unsigned char attr, int *unchanged)
{
    unsigned char sector[512], original[512], next[512];
    unsigned char previous_end = EMPTY_SLOT;
    if (!ata_read_sector(vol->disk, entry->lba, sector))
        return 0;
    if (unchanged)
        for (unsigned int i = 0; i < sizeof(original); ++i)
            original[i] = sector[i];
    unsigned char *slot = sector + (entry->index % 16) * 32;
    unsigned char old_alias[11];
    if (!name) {
        for (unsigned int i = 0; i < sizeof(old_alias); ++i)
            old_alias[i] = slot[i];
        slot[0] = DELETED_SLOT;
    } else if (entry->exists) {
        slot[11] |= attr;
        put16(slot + 26, cluster);
        put32(slot + 28, length);
    } else {
        if (slot[0] == EMPTY_SLOT) {
            if (entry->index % 16 != 15) {
                slot[32] = EMPTY_SLOT;
            } else if (entry->next_lba) {
                if (!ata_read_sector(vol->disk, entry->next_lba, next))
                    return 0;
                if (next[0] != EMPTY_SLOT) {
                    previous_end = next[0];
                    next[0] = EMPTY_SLOT;
                    if (!ata_write_sector(vol->disk, entry->next_lba, next)) {
                        if (unchanged) {
                            next[0] = previous_end;
                            ata_write_sector(vol->disk, entry->next_lba, next);
                        }
                        return 0;
                    }
                }
            }
        }
        write_entry(slot, name->alias, name->lower, attr, cluster, length);
    }
    record_change(entry->directory, name ? name->alias : old_alias);
    if (ata_write_sector(vol->disk, entry->lba, sector))
        return 1;
    if (unchanged) {
        /* A failed flush can leave the new directory entry visible. Restore it before freeing either chain. */
        *unchanged = ata_write_sector(vol->disk, entry->lba, original);
        if (*unchanged && previous_end != EMPTY_SLOT) {
            next[0] = previous_end;
            ata_write_sector(vol->disk, entry->next_lba, next);
        }
    }
    return 0;
}

static void discard_extension(const struct fat16_volume *vol, const struct edit_entry *entry)
{
    if (entry->extension && fat_set(vol, entry->tail, entry->extension, entry->previous_end))
        fat_set(vol, entry->extension, FAT16_END, 0);
}

static enum fat16_edit_result make_directory(const struct fat16_volume *vol, unsigned int directory,
    const unsigned char *text_name, unsigned int name_size, int create_sys64)
{
    struct short_name name;
    if (!encode_name(&name, text_name, name_size) || name.alias[8] != ' ')
        return FAT16_EDIT_NAME;
    struct edit_entry entry;
    enum fat16_edit_result result = create_sys64 ? FAT16_EDIT_OK : mutation_allowed(vol, directory, &name);
    if (result != FAT16_EDIT_OK)
        return result;
    result = find_entry(vol, directory, &name, &entry, 1);
    if (result != FAT16_EDIT_OK)
        return result;
    result = prepare_slot(vol, &entry);
    if (result != FAT16_EDIT_OK)
        return result;

    unsigned int cluster;
    if (!find_free_from(vol, 2, &cluster)) {
        discard_extension(vol, &entry);
        return FAT16_EDIT_IO;
    }
    if (!cluster) {
        discard_extension(vol, &entry);
        return FAT16_EDIT_FULL;
    }
    unsigned char first_sector[512] = {0};
    write_entry(first_sector, (const unsigned char *)".          ", 0, 0x10, cluster, 0);
    write_entry(first_sector + 32, (const unsigned char *)"..         ", 0, 0x10, directory, 0);
    if (!init_cluster(vol, cluster, first_sector)) {
        discard_extension(vol, &entry);
        return FAT16_EDIT_IO;
    }
    int unchanged = 1;
    if (!update_directory(vol, &entry, &name, cluster, 0, 0x10, &unchanged)) {
        if (!unchanged)
            return FAT16_EDIT_UNCERTAIN;
        release_chain(vol, cluster);
        discard_extension(vol, &entry);
        return FAT16_EDIT_IO;
    }
    return FAT16_EDIT_OK;
}

enum fat16_edit_result fat16_mkdir(const struct fat16_volume *vol, unsigned int directory,
    const unsigned char *name, unsigned int size)
{
    return make_directory(vol, directory, name, size, 0);
}

enum fat16_edit_result fat16_sys64_ensure(const struct fat16_volume *vol, struct fat16_file *folder)
{
    static const unsigned char name[] = "SYS64";
    enum fat16_edit_result status = fat16_sys64_directory(vol, folder);
    if (status == FAT16_EDIT_MISSING) {
        status = make_directory(vol, FAT16_ROOT, name, sizeof(name) - 1, 1);
        if (status == FAT16_EDIT_OK)
            status = fat16_sys64_directory(vol, folder);
    }
    unsigned int parent;
    if (status == FAT16_EDIT_OK &&
        (!read_parent(vol, folder->first_cluster, &parent) || parent))
        return FAT16_EDIT_IO;
    return status;
}

static int uppercase_txt(const struct short_name *name)
{
    return (name->upper & FAT16_LOWER_EXTENSION) &&
        name->alias[8] == 'T' && name->alias[9] == 'X' && name->alias[10] == 'T';
}

enum fat16_edit_result fat16_check_write(const struct fat16_volume *vol, unsigned int directory,
    const unsigned char *text_name, unsigned int name_size)
{
    struct short_name name;
    if (!encode_name(&name, text_name, name_size))
        return FAT16_EDIT_NAME;
    struct edit_entry entry;
    enum fat16_edit_result result = mutation_allowed(vol, directory, &name);
    if (result != FAT16_EDIT_OK)
        return result;
    result = find_entry(vol, directory, &name, &entry, 0);
    if (result != FAT16_EDIT_OK)
        return result;
    if (!entry.exists && uppercase_txt(&name))
        return FAT16_EDIT_TEXT_EXTENSION;
    if (entry.exists && !valid_chain(vol, &entry))
        return FAT16_EDIT_IO;
    return entry.lba || entry.tail ? FAT16_EDIT_OK : FAT16_EDIT_FULL;
}

enum { WRITE_EXCLUSIVE = 1, WRITE_ORIGINAL_NAME = 2, WRITE_SYS64 = 4 };

static enum fat16_edit_result write_source(const struct fat16_volume *vol, unsigned int directory,
    const unsigned char *text_name, unsigned int name_size, unsigned int length,
    fat16_sector_source source, void *context, unsigned int flags)
{
    struct short_name name;
    if (!encode_name(&name, text_name, name_size))
        return FAT16_EDIT_NAME;
    const enum fat16_edit_result access = flags & WRITE_SYS64 ? FAT16_EDIT_OK : mutation_allowed(vol, directory, &name);
    if (access != FAT16_EDIT_OK)
        return access;
    const unsigned int cluster_size = vol->sectors_per_cluster * 512;
    if (length > (unsigned long long)vol->clusters * cluster_size)
        return FAT16_EDIT_SIZE;

    struct edit_entry entry;
    enum fat16_edit_result result = find_entry(vol, directory, &name, &entry, flags & WRITE_EXCLUSIVE);
    if (result != FAT16_EDIT_OK)
        return result;
    if (!entry.exists && !(flags & WRITE_ORIGINAL_NAME) && uppercase_txt(&name))
        return FAT16_EDIT_TEXT_EXTENSION;
    if (!entry.lba && !entry.tail)
        return FAT16_EDIT_FULL;
    if (entry.exists && !valid_chain(vol, &entry))
        return FAT16_EDIT_IO;

    unsigned int cluster = 0, tail = 0, written = 0;
    while (written < length) {
        unsigned int next;
        if (!find_free_from(vol, tail ? tail + 1 : 2, &next)) {
            result = FAT16_EDIT_IO;
            break;
        }
        if (!next) {
            result = FAT16_EDIT_FULL;
            break;
        }

        const unsigned int first = fat16_cluster_lba(vol, next);
        unsigned char sector[512];
        for (unsigned int i = 0; i < vol->sectors_per_cluster && written < length; ++i) {
            const unsigned int size = length - written < sizeof(sector) ?
                length - written : sizeof(sector);
            if (!source(context, sector, size)) {
                result = FAT16_EDIT_IO;
                break;
            }
            for (unsigned int j = size; j < sizeof(sector); ++j)
                sector[j] = 0;
            if (!ata_write_sector(vol->disk, first + i, sector)) {
                result = FAT16_EDIT_IO;
                break;
            }
            written += size;
        }
        if (result != FAT16_EDIT_OK)
            break;
        if (!fat_set(vol, next, 0, FAT16_END)) {
            result = FAT16_EDIT_IO;
            break;
        }
        if (tail && !fat_set(vol, tail, FAT16_END, next)) {
            unsigned int link;
            if (fat16_get_link(vol, tail, &link) && link >= 0xfff8)
                fat_set(vol, next, FAT16_END, 0);
            result = FAT16_EDIT_IO;
            break;
        }
        if (!cluster)
            cluster = next;
        tail = next;
    }
    if (result != FAT16_EDIT_OK) {
        if (cluster && !release_chain(vol, cluster))
            return FAT16_EDIT_IO;
        return result;
    }

    result = prepare_slot(vol, &entry);
    if (result != FAT16_EDIT_OK) {
        if (!release_chain(vol, cluster))
            return FAT16_EDIT_IO;
        return result;
    }

    /* Publish the new chain before releasing the old one. */
    int unchanged = 1;
    if (!update_directory(vol, &entry, &name, cluster, length, 0x20, &unchanged)) {
        if (!unchanged)
            return FAT16_EDIT_UNCERTAIN;
        release_chain(vol, cluster);
        discard_extension(vol, &entry);
        return FAT16_EDIT_IO;
    }
    if (entry.exists && !release_chain(vol, entry.first_cluster))
        return FAT16_EDIT_CLEANUP;
    return FAT16_EDIT_OK;
}

static int memory_sector(void *context, unsigned char sector[512], unsigned int size)
{
    const unsigned char **data = context;
    for (unsigned int i = 0; i < size; ++i)
        sector[i] = (*data)[i];
    *data += size;
    return 1;
}

enum fat16_edit_result fat16_write_stream_at(const struct fat16_volume *vol, unsigned int directory,
    const unsigned char *name, unsigned int name_size, unsigned int length,
    fat16_sector_source source, void *context)
{
    return write_source(vol, directory, name, name_size, length, source, context, 0);
}

enum fat16_edit_result fat16_write_at(const struct fat16_volume *vol, unsigned int directory,
    const unsigned char *name, unsigned int name_size, const unsigned char *text, unsigned int length)
{
    return fat16_write_stream_at(vol, directory, name, name_size, length, memory_sector, &text);
}

enum fat16_edit_result fat16_write_new_stream_at(const struct fat16_volume *vol, unsigned int directory,
    const unsigned char *name, unsigned int name_size, unsigned int length,
    fat16_sector_source source, void *context)
{
    return write_source(vol, directory, name, name_size, length, source, context,
        WRITE_EXCLUSIVE | WRITE_ORIGINAL_NAME);
}

enum fat16_edit_result fat16_create(const struct fat16_volume *vol, unsigned int directory,
    const unsigned char *name, unsigned int name_size)
{
    return write_source(vol, directory, name, name_size, 0, 0, 0, WRITE_EXCLUSIVE);
}

enum fat16_edit_result fat16_write(const struct fat16_volume *vol,
    const unsigned char *name, unsigned int name_size, const unsigned char *text, unsigned int length)
{
    return fat16_write_at(vol, FAT16_ROOT, name, name_size, text, length);
}

enum fat16_edit_result fat16_remove_at(const struct fat16_volume *vol, unsigned int directory,
    const unsigned char *text_name, unsigned int name_size)
{
    struct short_name name;
    if (!encode_name(&name, text_name, name_size))
        return FAT16_EDIT_NAME;
    const enum fat16_edit_result access = mutation_allowed(vol, directory, &name);
    if (access != FAT16_EDIT_OK)
        return access;
    struct edit_entry entry;
    enum fat16_edit_result result = find_entry(vol, directory, &name, &entry, 0);
    if (result == FAT16_EDIT_CASE)
        return FAT16_EDIT_MISSING;
    if (result != FAT16_EDIT_OK)
        return result;
    if (!entry.exists)
        return FAT16_EDIT_MISSING;
    if (!valid_chain(vol, &entry) || !update_directory(vol, &entry, 0, 0, 0, 0, 0))
        return FAT16_EDIT_IO;
    return release_chain(vol, entry.first_cluster) ? FAT16_EDIT_OK : FAT16_EDIT_CLEANUP;
}


enum fat16_edit_result fat16_remove(const struct fat16_volume *vol,
    const unsigned char *name, unsigned int name_size)
{
    return fat16_remove_at(vol, FAT16_ROOT, name, name_size);
}

struct file_source {
    const struct fat16_volume *volume;
    unsigned int cluster, sector;
};

static int disk_sector(void *context, unsigned char sector[512], unsigned int size)
{
    struct file_source *source = context;
    const struct fat16_volume *vol = source->volume;
    (void)size;
    if (source->sector == vol->sectors_per_cluster) {
        if (!fat16_get_link(vol, source->cluster, &source->cluster))
            return 0;
        source->sector = 0;
    }
    if (!fat16_cluster_valid(vol, source->cluster))
        return 0;
    const unsigned int lba = fat16_cluster_lba(vol, source->cluster) + source->sector++;
    return ata_read_sector(vol->disk, lba, sector);
}

enum fat16_edit_result fat16_sys64_install(const struct fat16_volume *vol, const struct fat16_file *file,
    const unsigned char *name, unsigned int size, int replace)
{
    struct short_name alias;
    if (file->is_directory || !file->size || !encode_name(&alias, name, size) ||
        !equal_bytes(alias.alias + 8, (const unsigned char *)"APP", 3))
        return FAT16_EDIT_NAME;
    struct fat16_file folder;
    const enum fat16_edit_result status = fat16_sys64_ensure(vol, &folder);
    if (status != FAT16_EDIT_OK)
        return status;
    struct file_source source = { .volume = vol, .cluster = file->first_cluster };
    return write_source(vol, folder.first_cluster, name, size, file->size, disk_sector, &source,
        WRITE_SYS64 | (replace ? 0 : WRITE_EXCLUSIVE));
}

static unsigned int name_length(const unsigned char *name)
{
    unsigned int length = 0;
    while (name[length])
        ++length;
    return length;
}

static int same_alias(const struct short_name *one, const struct short_name *other)
{
    for (unsigned int i = 0; i < sizeof(one->alias); ++i)
        if (one->alias[i] != other->alias[i])
            return 0;
    return 1;
}

static enum fat16_edit_result rename_entry(const struct fat16_volume *vol,
    const struct edit_entry *entry, const struct short_name *name)
{
    unsigned char sector[512];
    if (!ata_read_sector(vol->disk, entry->lba, sector))
        return FAT16_EDIT_IO;
    unsigned char *slot = sector + (entry->index % 16) * 32;
    unsigned char original[13];
    for (unsigned int i = 0; i < sizeof(original); ++i)
        original[i] = slot[i];
    record_change(entry->directory, slot);
    for (unsigned int i = 0; i < sizeof(name->alias); ++i)
        slot[i] = name->alias[i];
    slot[12] = (slot[12] & ~(FAT16_LOWER_BASE | FAT16_LOWER_EXTENSION)) | name->lower;
    record_change(entry->directory, name->alias);
    if (!ata_write_sector(vol->disk, entry->lba, sector)) {
        for (unsigned int i = 0; i < sizeof(original); ++i)
            slot[i] = original[i];
        return ata_write_sector(vol->disk, entry->lba, sector) ?
            FAT16_EDIT_IO : FAT16_EDIT_UNCERTAIN;
    }
    return FAT16_EDIT_OK;
}

static enum fat16_edit_result transfer_file(const struct fat16_volume *vol,
    unsigned int from, const unsigned char *old_name, unsigned int to,
    const unsigned char *new_name, int move, unsigned int flags)
{
    struct short_name old, next;
    const unsigned int old_length = name_length(old_name), new_length = name_length(new_name);
    if (!encode_name(&old, old_name, old_length) || !encode_name(&next, new_name, new_length))
        return FAT16_EDIT_NAME;
    enum fat16_edit_result access = mutation_allowed(vol, to, &next);
    if (access == FAT16_EDIT_OK && move)
        access = mutation_allowed(vol, from, &old);
    if (access != FAT16_EDIT_OK)
        return access;
    if (!(flags & WRITE_ORIGINAL_NAME) && uppercase_txt(&next))
        return FAT16_EDIT_TEXT_EXTENSION;
    struct edit_entry origin, destination;
    enum fat16_edit_result result = find_entry(vol, from, &old, &origin, 0);
    if (result != FAT16_EDIT_OK)
        return result;
    if (!origin.exists)
        return FAT16_EDIT_MISSING;
    if (!valid_chain(vol, &origin))
        return FAT16_EDIT_IO;

    if (move && from == to) {
        if (!same_alias(&old, &next)) {
            result = find_entry(vol, to, &next, &destination, 1);
            if (result != FAT16_EDIT_OK)
                return result;
        }
        return rename_entry(vol, &origin, &next);
    }

    /* Give the destination its own FAT chain before touching the source entry. */
    struct file_source source = { .volume = vol, .cluster = origin.first_cluster };
    result = write_source(vol, to, new_name, new_length, origin.size, disk_sector, &source,
        flags | WRITE_EXCLUSIVE);
    if (result != FAT16_EDIT_OK || !move)
        return result;
    if (!update_directory(vol, &origin, 0, 0, 0, 0, 0))
        return FAT16_EDIT_PARTIAL;
    return release_chain(vol, origin.first_cluster) ? FAT16_EDIT_OK : FAT16_EDIT_CLEANUP;
}

enum fat16_edit_result fat16_transfer(const struct fat16_volume *vol,
    unsigned int from, const unsigned char *old_name, unsigned int to,
    const unsigned char *new_name, int move)
{
    return transfer_file(vol, from, old_name, to, new_name, move, 0);
}

enum fat16_edit_result fat16_restore_file(const struct fat16_volume *vol,
    unsigned int from, const unsigned char *old_name, unsigned int to, const unsigned char *original_name)
{
    return transfer_file(vol, from, old_name, to, original_name, 1, WRITE_ORIGINAL_NAME);
}

int fat16_folder_parent(const struct fat16_volume *vol, unsigned int folder, unsigned int expected)
{
    unsigned int parent;
    return read_parent(vol, folder, &parent) && parent == expected;
}

static enum fat16_edit_result mutable_entry(const struct fat16_volume *vol, unsigned int parent,
    const unsigned char *name, int folder, struct edit_entry *entry)
{
    struct short_name alias;
    if (!encode_name(&alias, name, name_length(name)))
        return FAT16_EDIT_NAME;
    enum fat16_edit_result result = mutation_allowed(vol, parent, &alias);
    if (result != FAT16_EDIT_OK)
        return result;
    result = find_entry_kind(vol, parent, &alias, entry, 0, folder);
    if (result == FAT16_EDIT_OK && !entry->exists)
        return FAT16_EDIT_MISSING;
    if (result == FAT16_EDIT_OK && folder && !fat16_folder_parent(vol, entry->first_cluster, parent))
        return FAT16_EDIT_IO;
    return result;
}

enum fat16_edit_result fat16_check_entry(const struct fat16_volume *vol, unsigned int parent,
    const unsigned char *name, int folder)
{
    struct edit_entry entry;
    return mutable_entry(vol, parent, name, folder, &entry);
}

enum fat16_edit_result fat16_rename_dir(const struct fat16_volume *vol, unsigned int parent,
    const unsigned char *old_name, const unsigned char *new_name)
{
    struct short_name old, next;
    if (!encode_name(&old, old_name, name_length(old_name)) ||
        !encode_name(&next, new_name, name_length(new_name)) || next.alias[8] != ' ')
        return FAT16_EDIT_NAME;
    enum fat16_edit_result result = mutation_allowed(vol, parent, &next);
    if (result != FAT16_EDIT_OK)
        return result;
    struct edit_entry origin, destination;
    result = mutable_entry(vol, parent, old_name, 1, &origin);
    if (result != FAT16_EDIT_OK)
        return result;
    if (!same_alias(&old, &next)) {
        result = find_entry(vol, parent, &next, &destination, 1);
        if (result != FAT16_EDIT_OK)
            return result;
    }
    return rename_entry(vol, &origin, &next);
}

enum fat16_edit_result fat16_remove_empty_dir(const struct fat16_volume *vol, unsigned int parent,
    const unsigned char *name)
{
    struct edit_entry entry;
    enum fat16_edit_result result = mutable_entry(vol, parent, name, 1, &entry);
    if (result != FAT16_EDIT_OK)
        return result;
    struct fat16_dir dir = { .first_cluster = entry.first_cluster };
    const unsigned char *slot;
    int read;
    while ((read = fat16_slot(vol, &dir, &slot)) > 0 && slot[0]) {
        if (dir.index > 2 && slot[0] != DELETED_SLOT)
            return FAT16_EDIT_PROTECTED;
    }
    if (read < 0)
        return FAT16_EDIT_IO;
    /* Validate the whole allocation, including sectors after the logical end. */
    unsigned int cluster = entry.first_cluster;
    unsigned int steps = 0;
    do {
        if (++steps > vol->clusters || !fat16_cluster_valid(vol, cluster) ||
            !fat16_get_link(vol, cluster, &cluster))
            return FAT16_EDIT_IO;
    } while (cluster < 0xfff8);
    int unchanged = 1;
    if (!update_directory(vol, &entry, 0, 0, 0, 0, &unchanged))
        return unchanged ? FAT16_EDIT_IO : FAT16_EDIT_UNCERTAIN;
    return release_chain(vol, entry.first_cluster) ? FAT16_EDIT_OK : FAT16_EDIT_CLEANUP;
}

enum fat16_edit_result fat16_copy_status(const struct fat16_volume *vol, unsigned int directory,
    const unsigned char *text)
{
    struct short_name alias;
    struct edit_entry entry;
    if (!encode_name(&alias, text, name_length(text)))
        return FAT16_EDIT_NAME;
    enum fat16_edit_result result = mutation_allowed(vol, directory, &alias);
    if (result != FAT16_EDIT_OK)
        return result;
    result = find_entry(vol, directory, &alias, &entry, 1);
    return result == FAT16_EDIT_OK && !entry.lba && !entry.tail ? FAT16_EDIT_FULL : result;
}

enum fat16_edit_result fat16_copy_abort(const struct fat16_volume *vol, struct fat16_copy *copy)
{
    const int released = release_chain(vol, copy->first);
    copy->first = 0;
    return released ? FAT16_EDIT_OK : FAT16_EDIT_CLEANUP;
}

enum fat16_edit_result fat16_copy_step(const struct fat16_volume *vol, struct fat16_copy *copy,
    const struct fat16_file *file, unsigned int directory, int *done)
{
    *done = 0;
    if (file->size > (unsigned long long)vol->clusters * vol->sectors_per_cluster * 512)
        return FAT16_EDIT_SIZE;
    unsigned char sector[512];
    struct file_source source = {vol, copy->source, copy->source_sector};
    for (unsigned int budget = 0; budget < 8 && copy->written < file->size; ++budget) {
        if (!copy->sector) {
            unsigned int next;
            if (!find_free_from(vol, copy->tail ? copy->tail + 1 : 2, &next))
                return FAT16_EDIT_IO;
            if (!next)
                return FAT16_EDIT_FULL;
            if (!fat_set(vol, next, 0, FAT16_END))
                return FAT16_EDIT_IO;
            if (copy->tail && !fat_set(vol, copy->tail, FAT16_END, next)) {
                unsigned int link;
                if (fat16_get_link(vol, copy->tail, &link) && link == FAT16_END)
                    fat_set(vol, next, FAT16_END, 0);
                return FAT16_EDIT_IO;
            }
            if (!copy->first)
                copy->first = next;
            copy->tail = next;
        }
        const unsigned int remaining = file->size - copy->written;
        const unsigned int length = remaining < sizeof(sector) ? remaining : sizeof(sector);
        if (!disk_sector(&source, sector, length))
            return FAT16_EDIT_IO;
        for (unsigned int i = length; i < sizeof(sector); ++i)
            sector[i] = 0;
        if (!ata_write_sector(vol->disk, fat16_cluster_lba(vol, copy->tail) + copy->sector, sector))
            return FAT16_EDIT_IO;
        copy->written += length;
        copy->sector = (copy->sector + 1) % vol->sectors_per_cluster;
    }
    copy->source = source.cluster;
    copy->source_sector = source.sector;
    if (copy->written != file->size)
        return FAT16_EDIT_OK;

    unsigned int link;
    if (file->size ? !fat16_get_link(vol, copy->source, &link) || link < 0xfff8 : file->first_cluster != 0)
        return FAT16_EDIT_IO;
    const unsigned char *text = (const unsigned char *)file->name;
    struct short_name alias;
    if (!encode_name(&alias, text, name_length(text)))
        return FAT16_EDIT_NAME;
    enum fat16_edit_result result = mutation_allowed(vol, directory, &alias);
    if (result != FAT16_EDIT_OK)
        return result;
    struct edit_entry entry;
    result = find_entry(vol, directory, &alias, &entry, 1);
    if (result == FAT16_EDIT_OK)
        result = prepare_slot(vol, &entry);
    if (result != FAT16_EDIT_OK)
        return result;
    int unchanged = 1;
    if (!update_directory(vol, &entry, &alias, copy->first, file->size, 0x20, &unchanged)) {
        if (!unchanged) {
            copy->first = 0;
            return FAT16_EDIT_UNCERTAIN;
        }
        discard_extension(vol, &entry);
        return FAT16_EDIT_IO;
    }
    copy->first = 0;
    *done = 1;
    return FAT16_EDIT_OK;
}

enum fat16_edit_result fat16_remove_step(const struct fat16_volume *vol,
    struct fat16_removal *state, unsigned int directory, const struct fat16_file *file, int *done)
{
    *done = 0;
    if (!state->detached) {
        const unsigned int block = vol->sectors_per_cluster * 512;
        const unsigned int needed = file->size / block + (file->size % block != 0);
        if (needed > vol->clusters || (!needed && file->first_cluster))
            return FAT16_EDIT_IO;
        for (unsigned int budget = 0; budget < 16 && state->checked < needed; ++budget) {
            if (!fat16_cluster_valid(vol, state->cluster) ||
                !fat16_get_link(vol, state->cluster, &state->cluster))
                return FAT16_EDIT_IO;
            ++state->checked;
        }
        if (state->checked != needed)
            return FAT16_EDIT_OK;
        if (needed && state->cluster < 0xfff8)
            return FAT16_EDIT_IO;
        struct edit_entry entry;
        enum fat16_edit_result result = mutable_entry(vol, directory,
            (const unsigned char *)file->name, 0, &entry);
        if (result != FAT16_EDIT_OK)
            return result;
        if (entry.first_cluster != file->first_cluster || entry.size != file->size)
            return FAT16_EDIT_IO;
        int unchanged = 1;
        if (!update_directory(vol, &entry, 0, 0, 0, 0, &unchanged))
            return unchanged ? FAT16_EDIT_IO : FAT16_EDIT_UNCERTAIN;
        state->cluster = file->first_cluster;
        state->detached = 1;
    }
    for (unsigned int budget = 0; budget < 8 && fat16_cluster_valid(vol, state->cluster); ++budget) {
        unsigned int next;
        if (!fat16_get_link(vol, state->cluster, &next) ||
            !fat_set(vol, state->cluster, next, 0))
            return FAT16_EDIT_CLEANUP;
        state->cluster = next;
    }
    *done = !state->cluster || state->cluster >= 0xfff8;
    return FAT16_EDIT_OK;
}
