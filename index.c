// index.c — Staging area implementation
//
// Text format of .pes/index (one entry per line, sorted by path):
//
//   <mode-octal> <64-char-hex-hash> <mtime-seconds> <size> <path>
//
// Example:
//   100644 a1b2c3d4e5f6...  1699900000 42 README.md
//   100644 f7e8d9c0b1a2...  1699900100 128 src/main.c
//
// This. is intentionally a simple text format. No magic numbers, no
// binary parsing. The focus is on the staging area CONCEPT (tracking
// what will go into the next commit) and ATOMIC WRITES (temp+rename).
//
// PROVIDED functions: index_find, index_remove, index_status
// TODO functions:     index_load, index_save, index_add

#include "index.h"
#include "pes.h"
#include "object.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>

static int compare_index(const void *a, const void *b) {
    return strcmp(((IndexEntry*)a)->path, ((IndexEntry*)b)->path);
}

IndexEntry* index_find(Index *index, const char *path) {
    for (int i = 0; i < index->count; i++) {
        if (strcmp(index->entries[i].path, path) == 0)
            return &index->entries[i];
    }
    return NULL;
}

int index_remove(Index *index, const char *path) {
    for (int i = 0; i < index->count; i++) {
        if (strcmp(index->entries[i].path, path) == 0) {
            int remaining = index->count - i - 1;
            if (remaining > 0)
                memmove(&index->entries[i], &index->entries[i + 1],
                        remaining * sizeof(IndexEntry));
            index->count--;
            return index_save(index);
        }
    }
    fprintf(stderr, "error: '%s' is not in the index\n", path);
    return -1;
}

int index_status(const Index *index) {
    printf("Staged changes:\n");
    for (int i = 0; i < index->count; i++) {
        printf("  staged:     %s\n", index->entries[i].path);
    }
    if (index->count == 0) printf("  (nothing to show)\n");
    printf("\n");

    printf("Unstaged changes:\n");
    int unstaged = 0;

    for (int i = 0; i < index->count; i++) {
        struct stat st;
        if (stat(index->entries[i].path, &st) != 0) {
            printf("  deleted:    %s\n", index->entries[i].path);
            unstaged++;
        } else if (st.st_mtime != (time_t)index->entries[i].mtime_sec ||
                   st.st_size != (off_t)index->entries[i].size) {
            printf("  modified:   %s\n", index->entries[i].path);
            unstaged++;
        }
    }

    if (!unstaged) printf("  (nothing to show)\n");
    printf("\n");

    printf("Untracked files:\n");
    int untracked = 0;

    DIR *dir = opendir(".");
    if (dir) {
        struct dirent *ent;
        while ((ent = readdir(dir))) {
            if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
            if (strcmp(ent->d_name, ".pes") == 0) continue;
            if (strcmp(ent->d_name, "pes") == 0) continue;
            if (strstr(ent->d_name, ".o")) continue;

            int found = 0;
            for (int i = 0; i < index->count; i++) {
                if (strcmp(index->entries[i].path, ent->d_name) == 0) {
                    found = 1;
                    break;
                }
            }

            if (!found) {
                struct stat st;
                stat(ent->d_name, &st);
                if (S_ISREG(st.st_mode)) {
                    printf("  untracked:  %s\n", ent->d_name);
                    untracked++;
                }
            }
        }
        closedir(dir);
    }

    if (!untracked) printf("  (nothing to show)\n");
    printf("\n");

    return 0;
}

int index_load(Index *index) {
    index->count = 0;

    FILE *f = fopen(".pes/index", "r");
    if (!f) return 0;

    char line[512];

    while (fgets(line, sizeof(line), f)) {
        if (index->count >= MAX_INDEX_ENTRIES) break;

        IndexEntry *e = &index->entries[index->count];

        char hash_hex[65] = {0};
        char path[256] = {0};

        int ret = sscanf(line, "%o %64s %lu %u %[^\n]",
                         &e->mode,
                         hash_hex,
                         &e->mtime_sec,
                         &e->size,
                         path);

        if (ret != 5) continue;

        strncpy(e->path, path, sizeof(e->path) - 1);
        e->path[sizeof(e->path) - 1] = '\0';

        for (int i = 0; i < HASH_SIZE; i++) {
            sscanf(hash_hex + i * 2, "%2hhx", &e->hash.hash[i]);
        }

        index->count++;
    }

    fclose(f);
    return 0;
}

int index_save(const Index *index) {
    if (!index) return -1;

    Index *temp = malloc(sizeof(Index));
    if (!temp) return -1;

    temp->count = index->count;

    for (int i = 0; i < index->count; i++) {
        temp->entries[i] = index->entries[i];
    }

    qsort(temp->entries, temp->count, sizeof(IndexEntry), compare_index);

    FILE *f = fopen(".pes/index.tmp", "w");
    if (!f) {
        free(temp);
        return -1;
    }

    for (int i = 0; i < temp->count; i++) {
        char hex[65];
        for (int j = 0; j < HASH_SIZE; j++) {
            sprintf(hex + j * 2, "%02x", temp->entries[i].hash.hash[j]);
        }
        hex[64] = '\0';

        fprintf(f, "%o %s %lu %u %s\n",
                temp->entries[i].mode,
                hex,
                temp->entries[i].mtime_sec,
                temp->entries[i].size,
                temp->entries[i].path);
    }

    fflush(f);
    fsync(fileno(f));
    fclose(f);

    rename(".pes/index.tmp", ".pes/index");

    free(temp);
    return 0;
}

int index_add(Index *index, const char *path) {
    if (!index || !path) return -1;

    struct stat st;
    if (stat(path, &st) != 0) return -1;

    FILE *f = fopen(path, "rb");
    if (!f) return -1;

    size_t size = st.st_size;

    void *data = malloc(size ? size : 1);
    if (!data) {
        fclose(f);
        return -1;
    }

    if (size > 0 && fread(data, 1, size, f) != size) {
        fclose(f);
        free(data);
        return -1;
    }

    fclose(f);

    ObjectID id;
    if (object_write(OBJ_BLOB, data, size, &id) != 0) {
        free(data);
        return -1;
    }

    free(data);

    IndexEntry *e = index_find(index, path);

    if (!e) {
        if (index->count >= MAX_INDEX_ENTRIES) return -1;
        e = &index->entries[index->count++];
    }

    strncpy(e->path, path, sizeof(e->path) - 1);
    e->path[sizeof(e->path) - 1] = '\0';

    e->mode = 0100644;
    e->mtime_sec = st.st_mtime;
    e->size = st.st_size;

    memcpy(e->hash.hash, id.hash, HASH_SIZE);

    return index_save(index);
}
// init index load
// parse index entries
// index save logic
// index add logic
// final index integration
