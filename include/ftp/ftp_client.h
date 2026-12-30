#ifndef XFTP_CLIENT_H
#define XFTP_CLIENT_H

#include <stddef.h>

#define FTP_MAX_ENTRIES 512
#define FTP_ENTRY_NAME 128

typedef struct {
    char host[128];
    char port[8];
    char username[64];
    char password[64];
    int passive;
} FtpConfig;

typedef struct {
    int socket_fd;
    int connected;
    int authenticated;
    char host[128];
    char port[8];
    char username[64];
    char message[128];
    char current_path[256];
} FtpSession;

typedef struct {
    char name[FTP_ENTRY_NAME];
    int is_directory;
    unsigned long long size; /* 0 = desconhecido (formato de LIST sem tamanho) */
} FtpEntry;

typedef struct {
    FtpEntry entries[FTP_MAX_ENTRIES];
    size_t count;
    int truncated; /* 1 = a pasta tem mais de FTP_MAX_ENTRIES itens */
} FtpListing;

/* size_hint desconhecido: o cliente pergunta o tamanho ao servidor (SIZE). */
#define FTP_SIZE_UNKNOWN (~0ULL)

typedef struct {
    int connected;
    int authenticated;
    char message[128];
} FtpResult;

typedef int (*FtpProgressCallback)(void *context,
    unsigned long long transferred, unsigned long long total);

int ftp_connect(const FtpConfig *config, FtpSession *session, FtpResult *result);
void ftp_disconnect(FtpSession *session);
int ftp_is_connected(const FtpSession *session);
int ftp_get_current_directory(FtpSession *session, char *path, size_t path_size);
int ftp_change_directory(FtpSession *session, const char *path);
int ftp_list_directory(FtpSession *session, FtpListing *listing);
int ftp_download_file(FtpSession *session, const char *remote_name,
                      const char *local_path, unsigned long long *bytes_received,
                      FtpProgressCallback progress, void *progress_context);
/* Igual a ftp_download_file, mas aceita o tamanho vindo do LIST e evita o SIZE. */
int ftp_download_file_sized(FtpSession *session, const char *remote_name,
                            const char *local_path, unsigned long long size_hint,
                            unsigned long long *bytes_received,
                            FtpProgressCallback progress, void *progress_context);
int ftp_upload_file(FtpSession *session, const char *local_path,
                    const char *remote_name, unsigned long long *bytes_sent,
                    FtpProgressCallback progress, void *progress_context);

#endif
