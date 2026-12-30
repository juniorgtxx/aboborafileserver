#include "ftp/ftp_client.h"

#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <stdlib.h>

#include <sys/types.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netdb.h>

#define FTP_TIMEOUT_SECONDS 8
#define FTP_BUFFER_SIZE 512

static int send_all(int sock, const char *data)
{
    size_t length = strlen(data);
    size_t sent = 0;

    while (sent < length) {
        ssize_t n = send(sock, data + sent, length - sent, 0);
        if (n <= 0)
            return -1;
        sent += (size_t)n;
    }

    return 0;
}

static int read_reply(int sock, char *reply, size_t size)
{
    size_t used = 0;
    int code = -1;
    int multiline = 0;

    if (size == 0)
        return -1;

    reply[0] = '\0';

    while (used + 1 < size) {
        char c;
        ssize_t n = recv(sock, &c, 1, 0);

        if (n <= 0)
            return -1;

        reply[used++] = c;
        reply[used] = '\0';

        if (c != '\n' || used < 5 || reply[used - 2] != '\r')
            continue;

        if (reply[0] < '0' || reply[0] > '9' ||
            reply[1] < '0' || reply[1] > '9' ||
            reply[2] < '0' || reply[2] > '9')
            continue;

        int current = (reply[0] - '0') * 100 +
                      (reply[1] - '0') * 10 +
                      (reply[2] - '0');

        if (!multiline && reply[3] == '-') {
            code = current;
            multiline = 1;
            continue;
        }

        if (!multiline)
            return current;

        if (current == code && reply[3] == ' ')
            return code;
    }

    return -1;
}

static int ftp_command(int sock, const char *command,
                       char *reply, size_t size)
{
    if (send_all(sock, command) < 0)
        return -1;

    return read_reply(sock, reply, size);
}

static void set_result(FtpResult *result, int connected,
                       int authenticated, const char *message)
{
    if (!result)
        return;

    result->connected = connected;
    result->authenticated = authenticated;
    snprintf(result->message, sizeof(result->message), "%s", message);
}

void ftp_disconnect(FtpSession *session)
{
    if (!session)
        return;

    if (session->socket_fd >= 0) {
        char reply[FTP_BUFFER_SIZE];
        (void)ftp_command(session->socket_fd, "QUIT\r\n",
                          reply, sizeof(reply));
        close(session->socket_fd);
    }

    memset(session, 0, sizeof(*session));
    session->socket_fd = -1;
}

int ftp_is_connected(const FtpSession *session)
{
    return session && session->connected &&
           session->authenticated && session->socket_fd >= 0;
}

int ftp_connect(const FtpConfig *config, FtpSession *session,
                FtpResult *result)
{
    if (!config || !session || !result) {
        set_result(result, 0, 0, "INVALID FTP CONFIGURATION");
        return -1;
    }

    ftp_disconnect(session);
    set_result(result, 0, 0, "CONNECTING...");

    if (config->host[0] == '\0' || config->port[0] == '\0' ||
        config->username[0] == '\0') {
        set_result(result, 0, 0, "HOST, PORT AND USER REQUIRED");
        return -1;
    }

    struct addrinfo hints;
    struct addrinfo *addresses = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    int error = getaddrinfo(config->host, config->port, &hints, &addresses);
    if (error != 0) {
        char message[128];
        snprintf(message, sizeof(message), "DNS ERROR: %d", error);
        set_result(result, 0, 0, message);
        return -1;
    }

    int sock = -1;
    int last_error = 0;

    for (struct addrinfo *p = addresses; p; p = p->ai_next) {
        sock = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (sock < 0) {
            last_error = errno;
            continue;
        }

        struct timeval timeout = { FTP_TIMEOUT_SECONDS, 0 };
        (void)setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO,
                         &timeout, sizeof(timeout));
        (void)setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO,
                         &timeout, sizeof(timeout));

        if (connect(sock, p->ai_addr, p->ai_addrlen) == 0)
            break;

        last_error = errno;
        close(sock);
        sock = -1;
    }

    freeaddrinfo(addresses);

    if (sock < 0) {
        char message[128];
        snprintf(message, sizeof(message), "CONNECTION FAILED: %d", last_error);
        set_result(result, 0, 0, message);
        return -1;
    }

    char reply[FTP_BUFFER_SIZE];
    int code = read_reply(sock, reply, sizeof(reply));
    if (code != 220) {
        char message[128];
        snprintf(message, sizeof(message), "FTP GREETING ERROR: %d", code);
        close(sock);
        set_result(result, 0, 0, message);
        return -1;
    }

    char command[160];
    snprintf(command, sizeof(command), "USER %.63s\r\n", config->username);
    code = ftp_command(sock, command, reply, sizeof(reply));

    if (code == 331) {
        snprintf(command, sizeof(command), "PASS %.63s\r\n", config->password);
        code = ftp_command(sock, command, reply, sizeof(reply));
    }

    if (code != 230) {
        char message[128];
        snprintf(message, sizeof(message), "AUTHENTICATION FAILED: %d", code);
        (void)ftp_command(sock, "QUIT\r\n", reply, sizeof(reply));
        close(sock);
        set_result(result, 0, 0, message);
        return -1;
    }

    /* Modo binario uma vez por sessao: em ASCII alguns servidores trocam \n por
       \r\n e corrompem arquivos de jogo. O TYPE persiste ate o QUIT. */
    (void)ftp_command(sock, "TYPE I\r\n", reply, sizeof(reply));

    session->socket_fd = sock;
    session->connected = 1;
    session->authenticated = 1;
    snprintf(session->host, sizeof(session->host), "%s", config->host);
    snprintf(session->port, sizeof(session->port), "%s", config->port);
    snprintf(session->username, sizeof(session->username), "%s", config->username);
    snprintf(session->message, sizeof(session->message), "FTP SESSION ACTIVE");

    set_result(result, 1, 1, "FTP SESSION ACTIVE");
    return 0;
}

static int connect_data_socket(const char *host, unsigned short port)
{
    struct addrinfo hints;
    struct addrinfo *addresses = NULL;
    char service[8];
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    snprintf(service, sizeof(service), "%u", (unsigned)port);
    if (getaddrinfo(host, service, &hints, &addresses) != 0)
        return -1;

    int sock = -1;
    for (struct addrinfo *p = addresses; p; p = p->ai_next) {
        sock = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (sock < 0)
            continue;
        struct timeval timeout = { FTP_TIMEOUT_SECONDS, 0 };
        int receive_buffer = 512 * 1024;
        int send_buffer = 256 * 1024;
        (void)setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        (void)setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
        /* Solicita uma janela de recepção maior para transferências LAN. */
        (void)setsockopt(sock, SOL_SOCKET, SO_RCVBUF,
                         &receive_buffer, sizeof(receive_buffer));
        (void)setsockopt(sock, SOL_SOCKET, SO_SNDBUF,
                         &send_buffer, sizeof(send_buffer));
        if (connect(sock, p->ai_addr, p->ai_addrlen) == 0)
            break;
        close(sock);
        sock = -1;
    }
    freeaddrinfo(addresses);
    return sock;
}

int ftp_get_current_directory(FtpSession *session, char *path, size_t path_size)
{
    if (!ftp_is_connected(session) || !path || path_size == 0)
        return -1;
    char reply[FTP_BUFFER_SIZE];
    int code = ftp_command(session->socket_fd, "PWD\r\n", reply, sizeof(reply));
    if (code != 257)
        return -1;
    char *first = strchr(reply, '"');
    if (!first)
        return -1;
    char *last = strchr(first + 1, '"');
    if (!last)
        return -1;
    size_t length = (size_t)(last - first - 1);
    if (length >= path_size)
        length = path_size - 1;
    memcpy(path, first + 1, length);
    path[length] = '\0';
    snprintf(session->current_path, sizeof(session->current_path), "%s", path);
    return 0;
}

int ftp_change_directory(FtpSession *session, const char *path)
{
    if (!ftp_is_connected(session) || !path || !path[0])
        return -1;
    char command[320];
    char reply[FTP_BUFFER_SIZE];
    snprintf(command, sizeof(command), "CWD %.250s\r\n", path);
    int code = ftp_command(session->socket_fd, command, reply, sizeof(reply));
    if (code != 250)
        return -1;
    char current[sizeof(session->current_path)];
    if (ftp_get_current_directory(session, current, sizeof(current)) == 0)
        snprintf(session->current_path, sizeof(session->current_path), "%s", current);
    return 0;
}

static void parse_list_line(char *line, FtpListing *listing)
{
    while (*line == ' ' || *line == '\t') line++;
    size_t length = strlen(line);
    while (length && (line[length - 1] == '\r' || line[length - 1] == '\n'))
        line[--length] = '\0';
    if (!length)
        return;
    if (listing->count >= FTP_MAX_ENTRIES) {
        listing->truncated = 1;
        return;
    }

    char *name = NULL;
    int is_directory = 0;
    unsigned long long size = 0;
    if (line[0] == 'd' || line[0] == '-') {
        char *cursor = line;
        int fields = 0;
        while (*cursor && fields < 8) {
            while (*cursor == ' ') cursor++;
            /* Formato unix: permissoes links dono grupo TAMANHO mes dia hora nome. */
            if (fields == 4)
                size = strtoull(cursor, NULL, 10);
            while (*cursor && *cursor != ' ') cursor++;
            fields++;
        }
        while (*cursor == ' ') cursor++;
        name = cursor;
        is_directory = line[0] == 'd';
    } else {
        char *dir = strstr(line, "<DIR>");
        if (dir) {
            name = dir + 5;
            is_directory = 1;
        } else {
            /* Formato DOS: data hora tamanho nome. */
            char *cursor = line;
            int fields = 0;
            while (*cursor && fields < 3) {
                while (*cursor == ' ') cursor++;
                /* Formato DOS: data hora TAMANHO nome. */
                if (fields == 2 && *cursor >= '0' && *cursor <= '9')
                    size = strtoull(cursor, NULL, 10);
                while (*cursor && *cursor != ' ') cursor++;
                fields++;
            }
            while (*cursor == ' ') cursor++;
            name = cursor;
        }
    }
    if (!name || !name[0])
        return;
    while (*name == ' ') name++;
    if (!strcmp(name, ".") || !strcmp(name, ".."))
        return;
    FtpEntry *entry = &listing->entries[listing->count++];
    snprintf(entry->name, sizeof(entry->name), "%.127s", name);
    entry->is_directory = is_directory;
    entry->size = is_directory ? 0 : size;
}

int ftp_list_directory(FtpSession *session, FtpListing *listing)
{
    if (!ftp_is_connected(session) || !listing)
        return -1;
    memset(listing, 0, sizeof(*listing));

    char reply[FTP_BUFFER_SIZE];
    int code = ftp_command(session->socket_fd, "PASV\r\n", reply, sizeof(reply));
    if (code != 227)
        return -1;
    char *open = strchr(reply, '(');
    if (!open)
        return -1;
    int h1, h2, h3, h4, p1, p2;
    if (sscanf(open, "(%d,%d,%d,%d,%d,%d)", &h1, &h2, &h3, &h4, &p1, &p2) != 6)
        return -1;
    if (p1 < 0 || p1 > 255 || p2 < 0 || p2 > 255)
        return -1;
    unsigned short data_port = (unsigned short)(p1 * 256 + p2);

    /* Usa o mesmo host do canal de controle para evitar IP PASV incorreto. */
    int data_socket = connect_data_socket(session->host, data_port);
    if (data_socket < 0)
        return -1;

    code = ftp_command(session->socket_fd, "LIST\r\n", reply, sizeof(reply));
    if (code != 150 && code != 125) {
        close(data_socket);
        return -1;
    }

    char buffer[512];
    char line[FTP_ENTRY_NAME + 256];
    size_t line_used = 0;
    for (;;) {
        ssize_t received = recv(data_socket, buffer, sizeof(buffer), 0);
        if (received <= 0)
            break;
        for (ssize_t i = 0; i < received; i++) {
            if (buffer[i] == '\n') {
                line[line_used] = '\0';
                parse_list_line(line, listing);
                line_used = 0;
            } else if (line_used + 1 < sizeof(line)) {
                line[line_used++] = buffer[i];
            }
        }
    }
    if (line_used) {
        line[line_used] = '\0';
        parse_list_line(line, listing);
    }
    close(data_socket);

    code = read_reply(session->socket_fd, reply, sizeof(reply));
    if (code != 226 && code != 250)
        return -1;
    return 0;
}


/* Baixa um arquivo do diretório remoto atual para um caminho local. */
int ftp_download_file(FtpSession *session, const char *remote_name,
                      const char *local_path, unsigned long long *bytes_received,
                      FtpProgressCallback progress, void *progress_context)
{
    return ftp_download_file_sized(session, remote_name, local_path,
                                   FTP_SIZE_UNKNOWN, bytes_received,
                                   progress, progress_context);
}

int ftp_download_file_sized(FtpSession *session, const char *remote_name,
                            const char *local_path, unsigned long long size_hint,
                            unsigned long long *bytes_received,
                            FtpProgressCallback progress, void *progress_context)
{
    if (bytes_received)
        *bytes_received = 0;

    if (!ftp_is_connected(session) || !remote_name || !remote_name[0] ||
        !local_path || !local_path[0])
        return -1;

    /* Evita injetar comandos FTP por nomes contendo quebras de linha. */
    if (strchr(remote_name, '\r') || strchr(remote_name, '\n'))
        return -1;

    /* Não sobrescreve um arquivo existente. */
    FILE *existing = fopen(local_path, "rb");
    if (existing) {
        fclose(existing);
        return -2;
    }

    char reply[FTP_BUFFER_SIZE];
    unsigned long long expected_size = 0;
    if (size_hint != FTP_SIZE_UNKNOWN) {
        /* Tamanho ja veio do LIST: economiza uma ida e volta por arquivo. */
        expected_size = size_hint;
    } else {
        char size_command[FTP_ENTRY_NAME + 16];
        int size_length = snprintf(size_command, sizeof(size_command),
                                   "SIZE %.127s\r\n", remote_name);
        if (size_length > 0 && (size_t)size_length < sizeof(size_command)) {
            int size_code = ftp_command(session->socket_fd, size_command,
                                        reply, sizeof(reply));
            if (size_code == 213) {
                unsigned long long parsed = 0;
                if (sscanf(reply, "213 %llu", &parsed) == 1)
                    expected_size = parsed;
            }
        }
    }
    int code = ftp_command(session->socket_fd, "PASV\r\n", reply, sizeof(reply));
    if (code != 227)
        return -1;

    char *open = strchr(reply, '(');
    if (!open)
        return -1;

    int h1, h2, h3, h4, p1, p2;
    if (sscanf(open, "(%d,%d,%d,%d,%d,%d)",
               &h1, &h2, &h3, &h4, &p1, &p2) != 6)
        return -1;
    if (h1 < 0 || h1 > 255 || h2 < 0 || h2 > 255 ||
        h3 < 0 || h3 > 255 || h4 < 0 || h4 > 255 ||
        p1 < 0 || p1 > 255 || p2 < 0 || p2 > 255)
        return -1;

    unsigned short data_port = (unsigned short)(p1 * 256 + p2);
    if (data_port == 0)
        return -1;

    /* Usa o host do canal de controle, ignorando IP PASV incorreto. */
    int data_socket = connect_data_socket(session->host, data_port);
    if (data_socket < 0)
        return -1;

    char command[FTP_ENTRY_NAME + 16];
    int command_length = snprintf(command, sizeof(command),
                                  "RETR %.127s\r\n", remote_name);
    if (command_length < 0 || (size_t)command_length >= sizeof(command)) {
        close(data_socket);
        return -1;
    }

    code = ftp_command(session->socket_fd, command, reply, sizeof(reply));
    if (code != 150 && code != 125) {
        close(data_socket);
        return -1;
    }

    FILE *output = fopen(local_path, "wb");
    if (!output) {
        /* Drena o canal de dados para concluir a operação no servidor. */
        char discard[1024];
        while (recv(data_socket, discard, sizeof(discard), 0) > 0) {
        }
        close(data_socket);
        (void)read_reply(session->socket_fd, reply, sizeof(reply));
        return -1;
    }

    /* Agrupa escritas no disco para evitar milhares de gravações pequenas. */
    (void)setvbuf(output, NULL, _IOFBF, 256 * 1024);

    unsigned long long total = 0;
    int write_error = 0;
    /* Blocos grandes reduzem chamadas recv()/fwrite() durante o download. */
    char small_buffer[16 * 1024];
    size_t chunk_size = 128 * 1024;
    char *buffer = malloc(chunk_size);
    if (!buffer) {
        buffer = small_buffer;
        chunk_size = sizeof(small_buffer);
    }
    for (;;) {
        ssize_t received = recv(data_socket, buffer, chunk_size, 0);
        if (received == 0)
            break;
        if (received < 0) {
            if (errno == EINTR)
                continue;
            write_error = 1;
            break;
        }

        if (!write_error) {
            size_t written = fwrite(buffer, 1, (size_t)received, output);
            total += (unsigned long long)written;
            if (written != (size_t)received)
                write_error = 1;
        }
        if (!write_error && progress && progress(progress_context, total,
                expected_size) != 0) {
            write_error = 2;
            break;
        }
    }

    if (buffer != small_buffer)
        free(buffer);
    close(data_socket);
    if (fflush(output) != 0)
        write_error = 1;
    if (fclose(output) != 0)
        write_error = 1;

    int final_code = read_reply(session->socket_fd, reply, sizeof(reply));
    if (final_code != 226 && final_code != 250)
        write_error = 1;

    if (write_error) {
        (void)unlink(local_path);
        return write_error == 2 ? -3 : -1;
    }

    if (bytes_received)
        *bytes_received = total;
    return 0;
}


/* Envia um bloco binário completo; não usa strlen porque arquivos podem conter NUL. */
static int send_all_bytes(int sock, const char *data, size_t length)
{
    size_t sent = 0;
    while (sent < length) {
        ssize_t n = send(sock, data + sent, length - sent, 0);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return -1;
        sent += (size_t)n;
    }
    return 0;
}

/* Envia um arquivo local para o diretório FTP remoto atual usando STOR. */
int ftp_upload_file(FtpSession *session, const char *local_path,
                    const char *remote_name, unsigned long long *bytes_sent,
                    FtpProgressCallback progress, void *progress_context)
{
    if (bytes_sent)
        *bytes_sent = 0;

    if (!ftp_is_connected(session) || !local_path || !local_path[0] ||
        !remote_name || !remote_name[0])
        return -1;

    /* Impede injeção de comandos FTP pelo nome remoto. */
    if (strchr(remote_name, '\r') || strchr(remote_name, '\n'))
        return -1;

    FILE *input = fopen(local_path, "rb");
    if (!input)
        return -1;
    (void)setvbuf(input, NULL, _IOFBF, 64 * 1024);
    unsigned long long expected_size = 0;
    if (fseek(input, 0, SEEK_END) == 0) {
        long file_size = ftell(input);
        if (file_size >= 0)
            expected_size = (unsigned long long)file_size;
        (void)fseek(input, 0, SEEK_SET);
    }

    char reply[FTP_BUFFER_SIZE];
    char command[FTP_ENTRY_NAME + 16];

    /* Evita sobrescrever arquivos existentes quando o servidor aceita SIZE. */
    int command_length = snprintf(command, sizeof(command),
                                  "SIZE %.127s\r\n", remote_name);
    if (command_length < 0 || (size_t)command_length >= sizeof(command)) {
        fclose(input);
        return -1;
    }
    int code = ftp_command(session->socket_fd, command, reply, sizeof(reply));
    if (code == 213) {
        fclose(input);
        return -2;
    }
    /* Só prossegue quando o servidor confirma que o arquivo não existe.
       Se SIZE não for suportado, falha com segurança em vez de sobrescrever. */
    if (code != 550) {
        fclose(input);
        return -1;
    }

    code = ftp_command(session->socket_fd, "PASV\r\n", reply, sizeof(reply));
    if (code != 227) {
        fclose(input);
        return -1;
    }

    char *open = strchr(reply, '(');
    int h1, h2, h3, h4, p1, p2;
    if (!open || sscanf(open, "(%d,%d,%d,%d,%d,%d)",
            &h1, &h2, &h3, &h4, &p1, &p2) != 6 ||
        h1 < 0 || h1 > 255 || h2 < 0 || h2 > 255 ||
        h3 < 0 || h3 > 255 || h4 < 0 || h4 > 255 ||
        p1 < 0 || p1 > 255 || p2 < 0 || p2 > 255) {
        fclose(input);
        return -1;
    }

    unsigned short data_port = (unsigned short)(p1 * 256 + p2);
    if (data_port == 0) {
        fclose(input);
        return -1;
    }

    /* Usa o host do canal de controle, ignorando IP PASV incorreto. */
    int data_socket = connect_data_socket(session->host, data_port);
    if (data_socket < 0) {
        fclose(input);
        return -1;
    }

    /* Informa o tamanho antes do STOR (ALLO): o monitor do servidor mostra a
     * porcentagem real. Servidores que nao suportam respondem 202/5xx e seguimos. */
    if (expected_size > 0) {
        command_length = snprintf(command, sizeof(command), "ALLO %llu\r\n", expected_size);
        if (command_length > 0 && (size_t)command_length < sizeof(command))
            (void)ftp_command(session->socket_fd, command, reply, sizeof(reply));
    }

    command_length = snprintf(command, sizeof(command),
                              "STOR %.127s\r\n", remote_name);
    if (command_length < 0 || (size_t)command_length >= sizeof(command)) {
        close(data_socket);
        fclose(input);
        return -1;
    }

    code = ftp_command(session->socket_fd, command, reply, sizeof(reply));
    if (code != 150 && code != 125) {
        close(data_socket);
        fclose(input);
        return -1;
    }

    unsigned long long total = 0;
    int transfer_error = 0;
    char buffer[16 * 1024];
    for (;;) {
        size_t count = fread(buffer, 1, sizeof(buffer), input);
        if (count > 0) {
            if (send_all_bytes(data_socket, buffer, count) != 0) {
                transfer_error = 1;
                break;
            }
            total += (unsigned long long)count;
            if (progress && progress(progress_context, total,
                    expected_size) != 0) {
                transfer_error = 2;
                break;
            }
        }
        if (count < sizeof(buffer)) {
            if (ferror(input))
                transfer_error = 1;
            break;
        }
    }

    fclose(input);
    (void)shutdown(data_socket, SHUT_WR);
    close(data_socket);

    int final_code = read_reply(session->socket_fd, reply, sizeof(reply));
    if (final_code != 226 && final_code != 250)
        transfer_error = 1;

    if (transfer_error) {
        /* Remove arquivo remoto parcial, se o servidor permitir DELE. */
        command_length = snprintf(command, sizeof(command),
                                  "DELE %.127s\r\n", remote_name);
        if (command_length > 0 && (size_t)command_length < sizeof(command))
            (void)ftp_command(session->socket_fd, command, reply, sizeof(reply));
        return transfer_error == 2 ? -3 : -1;
    }

    if (bytes_sent)
        *bytes_sent = total;
    return 0;
}
