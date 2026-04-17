// .tree.c  Tree object serialization and construction
//
// Binary tree format (per entry, concatenated with no separators):
//   "<mode-as-ascii-octal> <name>\0<32-byte-binary-hash>"

#include "tree.h"
#include "index.h"
#include "object.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define MODE_FILE  0100644
#define MODE_EXEC  0100755
#define MODE_DIR   0040000

uint32_t get_file_mode(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return 0;
    if (S_ISDIR(st.st_mode))   return MODE_DIR;
    if (st.st_mode & S_IXUSR)  return MODE_EXEC;
    return MODE_FILE;
}

int tree_parse(const void *data, size_t len, Tree *tree_out) {
    tree_out->count = 0;
    const uint8_t *ptr = (const uint8_t *)data;
    const uint8_t *end = ptr + len;

    while (ptr < end && tree_out->count < MAX_TREE_ENTRIES) {
        TreeEntry *entry = &tree_out->entries[tree_out->count];

        const uint8_t *space = memchr(ptr, ' ', end - ptr);
        if (!space) return -1;

        char mode_str[16] = {0};
        size_t mode_len = space - ptr;
        if (mode_len >= sizeof(mode_str)) return -1;
        memcpy(mode_str, ptr, mode_len);
        entry->mode = strtol(mode_str, NULL, 8);

        ptr = space + 1;

        const uint8_t *null_byte = memchr(ptr, '\0', end - ptr);
        if (!null_byte) return -1;

        size_t name_len = null_byte - ptr;
        if (name_len >= sizeof(entry->name)) return -1;
        memcpy(entry->name, ptr, name_len);
        entry->name[name_len] = '\0';

        ptr = null_byte + 1;

        if (ptr + HASH_SIZE > end) return -1;
        memcpy(entry->hash.hash, ptr, HASH_SIZE);
        ptr += HASH_SIZE;

        tree_out->count++;
    }
    return 0;
}

static int compare_tree_entries(const void *a, const void *b) {
    return strcmp(((const TreeEntry *)a)->name, ((const TreeEntry *)b)->name);
}

int tree_serialize(const Tree *tree, void **data_out, size_t *len_out) {
    size_t max_size = tree->count * 296;
    uint8_t *buffer = malloc(max_size);
    if (!buffer) return -1;

    Tree sorted = *tree;
    qsort(sorted.entries, sorted.count, sizeof(TreeEntry), compare_tree_entries);

    size_t offset = 0;
    for (int i = 0; i < sorted.count; i++) {
        const TreeEntry *e = &sorted.entries[i];
        int written = sprintf((char *)buffer + offset, "%o %s", e->mode, e->name);
        offset += written + 1;
        memcpy(buffer + offset, e->hash.hash, HASH_SIZE);
        offset += HASH_SIZE;
    }

    *data_out = buffer;
    *len_out  = offset;
    return 0;
}

// Recursive builder
static int build_tree(IndexEntry *entries, int count, const char *prefix, ObjectID *out_id) {
    Tree tree;
    tree.count = 0;

    size_t prefix_len = prefix ? strlen(prefix) : 0;

    for (int i = 0; i < count; i++) {
        const char *path = entries[i].path;

        if (prefix_len > 0 && strncmp(path, prefix, prefix_len) != 0)
            continue;

        const char *rel = path + prefix_len;
        if (rel[0] == '\0') continue;

        const char *slash = strchr(rel, '/');

        if (!slash) {
            TreeEntry *e = &tree.entries[tree.count++];
            e->mode = entries[i].mode;
            snprintf(e->name, sizeof(e->name), "%s", rel);
            memcpy(e->hash.hash, entries[i].hash.hash, HASH_SIZE);
        } else {
            char dirname[256];
            size_t dir_len = slash - rel;
            if (dir_len >= sizeof(dirname)) continue;
            memcpy(dirname, rel, dir_len);
            dirname[dir_len] = '\0';

            int exists = 0;
            for (int j = 0; j < tree.count; j++) {
                if (strcmp(tree.entries[j].name, dirname) == 0) {
                    exists = 1;
                    break;
                }
            }
            if (exists) continue;

            char new_prefix[512];
            if (prefix_len > 0)
                snprintf(new_prefix, sizeof(new_prefix), "%s%s/", prefix, dirname);
            else
                snprintf(new_prefix, sizeof(new_prefix), "%s/", dirname);

            ObjectID sub_id;
            if (build_tree(entries, count, new_prefix, &sub_id) != 0)
                return -1;

            TreeEntry *e = &tree.entries[tree.count++];
            e->mode = MODE_DIR;
            snprintf(e->name, sizeof(e->name), "%s", dirname);
            memcpy(e->hash.hash, sub_id.hash, HASH_SIZE);
        }
    }

    void *data;
    size_t len;
    if (tree_serialize(&tree, &data, &len) != 0) return -1;

    int rc = object_write(OBJ_TREE, data, len, out_id);
    free(data);
    return rc;
}

int tree_from_index(ObjectID *id_out) {
    Index index;
    if (index_load(&index) != 0)
        return -1;

    return build_tree(index.entries, index.count, NULL, id_out);
}
// tree update
// tree update
// tree update
// serialization logic
// final integration
