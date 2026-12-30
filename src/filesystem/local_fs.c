
#include "filesystem/local_fs.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Verifica se uma string cabe no destino */
static bool copy_string(
    const char *source,
    char *destination,
    size_t destination_size
) {
    size_t length;

    if (source == NULL || destination == NULL || destination_size == 0) {
        return false;
    }

    length = strlen(source);

    if (length >= destination_size) {
        return false;
    }

    memcpy(destination, source, length + 1);
    return true;
}

/* Monta um caminho completo */
bool local_fs_join_path(
    const char *base,
    const char *name,
    char *output,
    size_t output_size
) {
    size_t base_length;
    size_t name_length;
    bool needs_separator;

    if (base == NULL || name == NULL || output == NULL || output_size == 0) {
        return false;
    }

    base_length = strlen(base);
    name_length = strlen(name);

    if (base_length == 0 || name_length == 0) {
        return false;
    }

    needs_separator = (
        base[base_length - 1] != '/' &&
        base[base_length - 1] != '\\'
    );

    if (base_length + name_length + (needs_separator ? 2 : 1) > output_size) {
        return false;
    }

    memcpy(output, base, base_length);

    if (needs_separator) {
        output[base_length++] = '/';
    }

    memcpy(output + base_length, name, name_length);
    output[base_length + name_length] = '\0';

    return true;
}

/* Retorna o diretório pai */
bool local_fs_parent_path(
    const char *path,
    char *output,
    size_t output_size
) {
    size_t length;
    size_t end;

    if (path == NULL || output == NULL || output_size == 0) {
        return false;
    }

    length = strlen(path);

    if (length == 0) {
        return false;
    }

    if (!copy_string(path, output, output_size)) {
        return false;
    }

    /* Remove separadores no final, preservando a raiz */
    end = length;

    while (
        end > 0 &&
        (output[end - 1] == '/' || output[end - 1] == '\\')
    ) {
        output[--end] = '\0';
    }

    /* A raiz hdd: permanece hdd: */
    if (strcmp(output, "hdd:") == 0 ||
        strcmp(output, "usb:") == 0 ||
        strcmp(output, "game:") == 0) {
        return true;
    }

    /* Procura o último separador */
    while (end > 0 &&
           output[end - 1] != '/' &&
           output[end - 1] != '\\') {
        end--;
    }

    if (end == 0) {
        return copy_string("hdd:", output, output_size);
    }

    /* Preserva a raiz do dispositivo, como hdd:/ */
    if (end == 1) {
        output[1] = '\0';
        return true;
    }

    if (end == 4 &&
        output[3] == ':') {
        output[4] = '\0';
        return true;
    }

    output[end - 1] = '\0';

    return true;
}

/* Lista arquivos e pastas */
bool local_fs_list(
    const char *path,
    LocalFsListing *listing
) {
    DIR *directory;
    struct dirent *entry;
    struct stat file_stat;
    char full_path[LOCAL_FS_MAX_PATH];

    if (path == NULL || listing == NULL) {
        return false;
    }

    memset(listing, 0, sizeof(LocalFsListing));

    directory = opendir(path);

    if (directory == NULL) {
        return false;
    }

    while ((entry = readdir(directory)) != NULL) {
        LocalFsEntry *item;

        /* Ignora diretório atual e diretório pai */
        if (strcmp(entry->d_name, ".") == 0 ||
            strcmp(entry->d_name, "..") == 0) {
            continue;
        }

        if (listing->count >= LOCAL_FS_MAX_ENTRIES) {
            break;
        }

        if (strlen(entry->d_name) >= LOCAL_FS_MAX_NAME) {
            continue;
        }

        if (!local_fs_join_path(
                path,
                entry->d_name,
                full_path,
                sizeof(full_path))) {
            continue;
        }

        item = &listing->entries[listing->count];

        memset(item, 0, sizeof(LocalFsEntry));

        if (!copy_string(
                entry->d_name,
                item->name,
                sizeof(item->name))) {
            continue;
        }

        if (stat(full_path, &file_stat) == 0) {
            item->is_directory = S_ISDIR(file_stat.st_mode);

            if (!item->is_directory) {
                item->size = (unsigned long long)file_stat.st_size;
            }
        } else {
            item->is_directory = false;
            item->size = 0;
        }

        listing->count++;
    }

    closedir(directory);

    return true;
}

/* Cria um diretório */
bool local_fs_create_directory(const char *path) {
    if (path == NULL || path[0] == '\0') {
        return false;
    }

    if (mkdir(path, 0777) == 0) {
        return true;
    }

    return false;
}

/* Exclui um arquivo */
bool local_fs_delete_file(const char *path) {
    struct stat file_stat;

    if (path == NULL || path[0] == '\0') {
        return false;
    }

    if (stat(path, &file_stat) != 0) {
        return false;
    }

    if (S_ISDIR(file_stat.st_mode)) {
        return false;
    }

    return unlink(path) == 0;
}

/* Exclui um diretório vazio */
bool local_fs_delete_directory(const char *path) {
    struct stat file_stat;

    if (path == NULL || path[0] == '\0') {
        return false;
    }

    if (strcmp(path, "hdd:") == 0 ||
        strcmp(path, "usb:") == 0 ||
        strcmp(path, "game:") == 0) {
        return false;
    }

    if (stat(path, &file_stat) != 0) {
        return false;
    }

    if (!S_ISDIR(file_stat.st_mode)) {
        return false;
    }

    return rmdir(path) == 0;
}

/* Renomeia ou move um arquivo/diretório */
bool local_fs_rename(
    const char *old_path,
    const char *new_path
) {
    if (old_path == NULL || new_path == NULL ||
        old_path[0] == '\0' || new_path[0] == '\0') {
        return false;
    }

    if (strcmp(old_path, new_path) == 0) {
        return false;
    }

    return rename(old_path, new_path) == 0;
}
