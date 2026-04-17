// object.c -— Content-addressable object store

#include "pes.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <openssl/evp.h>
#include <openssl/sha.h>

// ─── PROVIDED ────────────────────────────────────────────────────────────────

void hash_to_hex(const ObjectID *id, char *hex_out) {
    for (int i = 0; i < HASH_SIZE; i++) {
        sprintf(hex_out + i * 2, "%02x", id->hash[i]);
    }
    hex_out[HASH_HEX_SIZE] = '\0';
}

int hex_to_hash(const char *hex, ObjectID *id_out) {
    if (strlen(hex) < HASH_HEX_SIZE) return -1;
    for (int i = 0; i < HASH_SIZE; i++) {
        unsigned int byte;
        if (sscanf(hex + i * 2, "%2x", &byte) != 1) return -1;
        id_out->hash[i] = (uint8_t)byte;
    }
    return 0;
}

void compute_hash(const void *data, size_t len, ObjectID *id_out) {
    unsigned int hash_len;
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    EVP_DigestInit_ex(ctx, EVP_sha256(), NULL);
    EVP_DigestUpdate(ctx, data, len);
    EVP_DigestFinal_ex(ctx, id_out->hash, &hash_len);
    EVP_MD_CTX_free(ctx);
}

void object_path(const ObjectID *id, char *path_out, size_t path_size) {
    char hex[HASH_HEX_SIZE + 1];
    hash_to_hex(id, hex);
    snprintf(path_out, path_size, "%s/%.2s/%s", OBJECTS_DIR, hex, hex + 2);
}

int object_exists(const ObjectID *id) {
    char path[512];
    object_path(id, path, sizeof(path));
    return access(path, F_OK) == 0;
}

// ─── IMPLEMENTED ─────────────────────────────────────────────────────────────

int object_write(ObjectType type, const void *data, size_t len, ObjectID *id_out) {
    char header[64];
    const char *type_str;
    if      (type == OBJ_BLOB)   type_str = "blob";
    else if (type == OBJ_TREE)   type_str = "tree";
    else                         type_str = "commit";

    int header_len = snprintf(header, sizeof(header), "%s %zu", type_str, len);

    size_t total_size = header_len + 1 + len;
    unsigned char *buffer = malloc(total_size);
    if (!buffer) return -1;

    memcpy(buffer, header, header_len);
    buffer[header_len] = '\0';
    memcpy(buffer + header_len + 1, data, len);

    SHA256(buffer, total_size, id_out->hash);

    if (object_exists(id_out)) {
        free(buffer);
        return 0;
    }

    char hex[HASH_HEX_SIZE + 1];
    hash_to_hex(id_out, hex);

    char shard_dir[512];
    if (snprintf(shard_dir, sizeof(shard_dir), "%s/%.2s", OBJECTS_DIR, hex) >= (int)sizeof(shard_dir)) {
        free(buffer);
        return -1;
    }

    mkdir(PES_DIR,     0755);
    mkdir(OBJECTS_DIR, 0755);
    mkdir(shard_dir,   0755);

    char final_path[512];
    if (snprintf(final_path, sizeof(final_path), "%s/%s", shard_dir, hex + 2) >= (int)sizeof(final_path)) {
        free(buffer);
        return -1;
    }

    char tmp_path[512];
    if (snprintf(tmp_path, sizeof(tmp_path), "%s.tmpXXXXXX", final_path) >= (int)sizeof(tmp_path)) {
        free(buffer);
        return -1;
    }

    int fd = mkstemp(tmp_path);
    if (fd < 0) {
        free(buffer);
        return -1;
    }

    ssize_t written = write(fd, buffer, total_size);
    if (written < 0 || (size_t)written != total_size) {
        close(fd);
        unlink(tmp_path);
        free(buffer);
        return -1;
    }

    fsync(fd);
    close(fd);

    if (rename(tmp_path, final_path) != 0) {
        unlink(tmp_path);
        free(buffer);
        return -1;
    }

    int dir_fd = open(shard_dir, O_RDONLY);
    if (dir_fd >= 0) {
        fsync(dir_fd);
        close(dir_fd);
    }

    free(buffer);
    return 0;
}

int object_read(const ObjectID *id, ObjectType *type_out, void **data_out, size_t *len_out) {
    char path[512];
    object_path(id, path, sizeof(path));

    FILE *f = fopen(path, "rb");
    if (!f) return -1;

    fseek(f, 0, SEEK_END);
    long file_size = ftell(f);
    rewind(f);

    if (file_size <= 0) {
        fclose(f);
        return -1;
    }

    unsigned char *buffer = malloc((size_t)file_size);
    if (!buffer) {
        fclose(f);
        return -1;
    }

    if (fread(buffer, 1, (size_t)file_size, f) != (size_t)file_size) {
        fclose(f);
        free(buffer);
        return -1;
    }
    fclose(f);

    unsigned char computed_hash[HASH_SIZE];
    SHA256(buffer, (size_t)file_size, computed_hash);

    if (memcmp(computed_hash, id->hash, HASH_SIZE) != 0) {
        free(buffer);
        return -1;
    }

    unsigned char *null_ptr = memchr(buffer, '\0', (size_t)file_size);
    if (!null_ptr) {
        free(buffer);
        return -1;
    }

    size_t header_len = null_ptr - buffer;
    char header_buf[64];
    if (header_len >= sizeof(header_buf)) {
        free(buffer);
        return -1;
    }

    memcpy(header_buf, buffer, header_len);
    header_buf[header_len] = '\0';

    char type_str[16];
    size_t data_size = 0;
    if (sscanf(header_buf, "%15s %zu", type_str, &data_size) != 2) {
        free(buffer);
        return -1;
    }

    if      (strcmp(type_str, "blob") == 0)   *type_out = OBJ_BLOB;
    else if (strcmp(type_str, "tree") == 0)   *type_out = OBJ_TREE;
    else if (strcmp(type_str, "commit") == 0) *type_out = OBJ_COMMIT;
    else {
        free(buffer);
        return -1;
    }

    *data_out = malloc(data_size + 1);
    if (!*data_out) {
        free(buffer);
        return -1;
    }

    memcpy(*data_out, null_ptr + 1, data_size);
    ((char *)*data_out)[data_size] = '\0';
    *len_out = data_size;

    free(buffer);
    return 0;
}
