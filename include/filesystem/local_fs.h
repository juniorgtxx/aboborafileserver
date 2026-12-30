#ifndef XFTP_LOCAL_FS_H
#define XFTP_LOCAL_FS_H

#include <stddef.h>
#include <stdbool.h>

#define LOCAL_FS_MAX_ENTRIES 256
#define LOCAL_FS_MAX_NAME 256
#define LOCAL_FS_MAX_PATH 512

typedef struct {
    char name[LOCAL_FS_MAX_NAME];
    bool is_directory;
    unsigned long long size;
} LocalFsEntry;

typedef struct {
    LocalFsEntry entries[LOCAL_FS_MAX_ENTRIES];
    size_t count;
} LocalFsListing;

/* Lista arquivos e pastas de um diretório */
bool local_fs_list(const char *path, LocalFsListing *listing);

/* Manipulação de caminhos */
bool local_fs_join_path(
    const char *base,
    const char *name,
    char *output,
    size_t output_size
);

bool local_fs_parent_path(
    const char *path,
    char *output,
    size_t output_size
);

/* Operações com diretórios e arquivos */
bool local_fs_create_directory(const char *path);
bool local_fs_delete_file(const char *path);
bool local_fs_delete_directory(const char *path);

bool local_fs_rename(
    const char *old_path,
    const char *new_path
);

#endif