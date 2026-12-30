#include "ftp/ftp_server.h"
#include "filesystem/local_fs.h"
#include "xsdk/log.h"
#include "xsdk/kernel.h"
#include "xsdk/net.h"
#include "xsdk/thread.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <sys/types.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/time.h>
#include <netinet/in.h>

#define FTPS_MAX_CLIENTS 8
#define FTPS_MAX_PER_IP 6
#define FTPS_PATH_MAX 512            /* caminho virtual do cliente */
#define FTPS_FS_MAX (HTTP_ROOT_MAX + FTPS_PATH_MAX + 2)
#define CHUNK 65536                  /* um fread/fwrite/recv/send de 64 KB */
#define FILE_BUFFER (256 * 1024)     /* buffer do stdio */
#define SOCKET_BUFFER (255 * 1024)   /* maximo do SO_RCVBUF/SO_SNDBUF no XAM */
#define SERVER_HW_THREAD 3           /* HTTP usa 2 e 4; este fica entre eles */
#define WRITER_HW_THREAD 5           /* gravador de uploads: nucleo livre */
#define READ_CHUNK (256 * 1024)      /* leitura em blocos grandes: menos "seeks" com 2 downloads ao mesmo tempo */
#define MAX_UPLOADS 3                /* uploads com buffer proprio (o resto grava direto) */
#define RING_BYTES (2u * 1024u * 1024u)  /* buffer entre a rede e o disco, por upload */
#define WRITE_CHUNK (256u * 1024u)   /* gravacao em blocos de 256 KB */
#define UPLOAD_SLOTS (MAX_UPLOADS + FTPS_MAX_CLIENTS)
#define PASV_RANGE 64
#define CTRL_IDLE_S 300
#define DATA_ACCEPT_S 15
#define XFER_STALL_S 60
#define PASS_TRIES 3
#define AUTH_FAIL_LIMIT 5
#define AUTH_FAIL_WINDOW_S 120
#define AUTH_LOCK_S 300
#define LIST_MAX_BYTES (4u * 1024u * 1024u)
#define UPLOAD_RESERVE_BYTES (64ULL * 1024 * 1024)
#define BANNER "Abobora Server File FTP"

typedef enum { K_NONE = 0, K_MEM, K_RETR, K_STOR } Kind;

/* Upload com gravador proprio: a thread da rede so escreve no anel e a thread
 * de gravacao leva ao disco. Assim uma pausa do disco nao trava a
 * rede nem os outros clientes, e dois uploads simultaneos andam juntos. */
typedef struct {
    int in_use;
    FILE *file;
    uint8_t *ring;
    uint64_t cap;
    /* sob up_lock */
    uint64_t pushed;                 /* bytes colocados no anel pela rede */
    uint64_t written;                /* bytes ja entregues ao disco */
    int closing;                     /* a rede terminou de enviar */
    int abort_flag;                  /* transferencia cancelada */
    int orphan;                      /* ninguem mais espera pelo resultado */
    int released;                    /* gravador terminou com o arquivo */
    int result;                      /* 1 = ok, -1 = falhou */
} Upload;

typedef struct {
    int in_use;
    int ctrl;
    char ip[16];
    uint32_t ip_addr;                /* par, ordem de rede */
    time_t last_cmd;

    char line[1100];
    size_t line_len;
    int line_overflow;
    char out[4096];
    size_t out_len, out_off;
    int closing;                     /* fecha depois de enviar a resposta */

    int authed;
    int have_user;
    int bad_logins;
    char user[HTTP_CRED_MAX];

    char cwd[FTPS_PATH_MAX];
    char rnfr[FTPS_PATH_MAX];
    int have_rnfr;
    unsigned long long rest;
    unsigned long long alloc_hint;   /* ALLO: tamanho que o cliente vai enviar (0 = nao informado) */

    int pasv_fd;
    int data_fd;
    int wait_accept;
    time_t accept_deadline;

    Kind kind;
    char method[8];
    char xpath[96];
    FILE *file;
    unsigned char buf[READ_CHUNK];
    size_t buf_len, buf_off;
    Upload *up;                      /* upload com gravador proprio (ou NULL) */
    int recv_eof;                    /* o cliente terminou de enviar; falta o disco */
    unsigned long long last_written;
    char *mem;
    size_t mem_len, mem_off;
    unsigned long long done, total;
    int upload;
    uint64_t t0_us;
    struct timeval win_start;
    unsigned long long win_bytes;
    double speed_mbps;
    time_t last_progress;
} Client;

typedef struct {
    char ip[16];
    unsigned fails;
    time_t window_start;
    time_t locked_until;
} FailEntry;

static int listen_fd = -1;
static unsigned short ctrl_port;
static Client clients[FTPS_MAX_CLIENTS];
static HttpStats stats;
static HttpOptions options = { "", "", "", 1, 0, 1 };
static HttpLogEntry log_ring[HTTP_LOG_MAX];
static size_t log_total;
static FailEntry fail_table[16];
static unsigned pasv_rotor;

static Upload uploads[UPLOAD_SLOTS];
static pthread_mutex_t up_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t writer_thread;
static int writer_threaded;
static int writer_stop;
#ifdef FTP_TEST_SLOW_DISK
unsigned ftp_test_disk_kbps;         /* testes: simula disco lento */
unsigned ftp_test_no_writer;         /* testes: forca o caminho direto (sem gravador) */
#endif

static pthread_t server_thread;
static int threaded;
static int thread_stop;
static pthread_mutex_t state_lock = PTHREAD_MUTEX_INITIALIZER;
static HttpStats snap_stats;
static HttpClientInfo snap_clients[HTTP_MAX_CLIENTS];
static size_t snap_client_count;
static HttpOptions pending_options = { "", "", "", 1, 0, 1 };
static int options_dirty;
static uint64_t last_publish_us;

/* ------------------------------------------------------------------ */
/* utilitarios                                                         */
/* ------------------------------------------------------------------ */

static uint64_t now_us(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000000ULL + (uint64_t)tv.tv_usec;
}

static void set_error(char *error, size_t size, const char *message)
{
    if (error && size)
        snprintf(error, size, "%s", message);
}

static void format_ipv4(uint32_t network_order_addr, char out[16])
{
    uint32_t a = ntohl(network_order_addr);
    snprintf(out, 16, "%u.%u.%u.%u", (unsigned)((a >> 24) & 255u),
             (unsigned)((a >> 16) & 255u), (unsigned)((a >> 8) & 255u),
             (unsigned)(a & 255u));
}

static int would_block(void)
{
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
}

static int set_nonblocking(int fd)
{
    int flags = fcntl(fd, F_GETFL);
    if (flags < 0)
        return -1;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

static void set_buffers(int fd)
{
    int buffer = SOCKET_BUFFER;
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &buffer, sizeof(buffer));
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &buffer, sizeof(buffer));
}

/* >0 bytes enviados, 0 socket cheio, -1 erro */
static ssize_t send_some(int fd, const void *data, size_t len)
{
    int flags = 0;
#ifdef MSG_NOSIGNAL
    flags |= MSG_NOSIGNAL;
#endif
    ssize_t n = send(fd, data, len, flags);
    if (n > 0)
        return n;
    if (n == 0 || (n < 0 && would_block()))
        return 0;
    return -1;
}

static void refresh_local_ip(void)
{
    struct in_addr address;
    if (xsdk_net_address(&address) == 0)
        format_ipv4(address.s_addr, stats.local_ip);
    else
        snprintf(stats.local_ip, sizeof(stats.local_ip), "0.0.0.0");
}

static void format_time(char out[9])
{
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    if (tm)
        snprintf(out, 9, "%02d:%02d:%02d", tm->tm_hour, tm->tm_min, tm->tm_sec);
    else
        snprintf(out, 9, "--:--:--");
}

static int lower_eq(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i]))
            return 0;
    return 1;
}

static int ct_equal(const char *a, const char *b, size_t n)
{
    unsigned diff = 0;
    for (size_t i = 0; i < n; i++)
        diff |= (unsigned char)(a[i] ^ b[i]);
    return diff == 0;
}

/* Pastas de configuracao do proprio app nunca saem pela rede. */
static int is_protected(const char *fs_path)
{
    static const char *const blocked[] = {
        "hdd:/AboboraFileServer", "hdd:/AboboraHTTP", "hdd:/AboboraFTP",
    };
    size_t len = strlen(fs_path);
    for (size_t i = 0; i < sizeof(blocked) / sizeof(blocked[0]); i++) {
        size_t n = strlen(blocked[i]);
        if (len >= n && lower_eq(fs_path, blocked[i], n) &&
            (fs_path[n] == '\0' || fs_path[n] == '/'))
            return 1;
    }
    return 0;
}

static void publish_snapshot(void);

/* ------------------------------------------------------------------ */
/* historico e login                                                   */
/* ------------------------------------------------------------------ */

static void log_add(const Client *c, int status, int aborted)
{
    HttpLogEntry entry;
    memset(&entry, 0, sizeof(entry));
    format_time(entry.time);
    snprintf(entry.ip, sizeof(entry.ip), "%s", c->ip);
    snprintf(entry.method, sizeof(entry.method), "%s", c->method);
    snprintf(entry.path, sizeof(entry.path), "%s", c->xpath);
    entry.status = status;
    entry.bytes = c->done;
    entry.aborted = aborted;
    entry.seconds = c->t0_us ? (double)(now_us() - c->t0_us) / 1e6 : 0.0;
    entry.avg_mbps = entry.seconds > 0.05 ? (double)c->done / entry.seconds / 1048576.0 : 0.0;

    pthread_mutex_lock(&state_lock);
    log_ring[log_total % HTTP_LOG_MAX] = entry;
    log_total++;
    pthread_mutex_unlock(&state_lock);
    stats.total_requests++;

    xsdk_log_write("FTP: %s %s %s -> %d (%llu bytes, %.1f s, %.2f MB/s)%s", c->ip,
                   c->method, c->xpath, status, c->done, entry.seconds,
                   entry.avg_mbps, aborted ? " ABORTED" : "");
}

static FailEntry *fail_entry(const char *ip, int create)
{
    FailEntry *oldest = &fail_table[0];
    for (size_t i = 0; i < sizeof(fail_table) / sizeof(fail_table[0]); i++) {
        FailEntry *e = &fail_table[i];
        if (e->ip[0] && strcmp(e->ip, ip) == 0)
            return e;
        if (!e->ip[0] || e->window_start < oldest->window_start)
            oldest = e;
    }
    if (!create)
        return NULL;
    memset(oldest, 0, sizeof(*oldest));
    snprintf(oldest->ip, sizeof(oldest->ip), "%s", ip);
    return oldest;
}

static int auth_locked(const char *ip)
{
    FailEntry *fe = fail_entry(ip, 0);
    return fe && fe->locked_until > time(NULL);
}

static void auth_ok(const char *ip)
{
    FailEntry *fe = fail_entry(ip, 0);
    if (fe)
        memset(fe, 0, sizeof(*fe));
}

static void auth_failed(const char *ip)
{
    time_t now = time(NULL);
    FailEntry *fe = fail_entry(ip, 1);
    if (!fe)
        return;
    if (fe->fails == 0 || now - fe->window_start > AUTH_FAIL_WINDOW_S) {
        fe->fails = 0;
        fe->window_start = now;
    }
    if (++fe->fails >= AUTH_FAIL_LIMIT) {
        fe->locked_until = now + AUTH_LOCK_S;
        fe->fails = 0;
        xsdk_log_write("FTP: %s blocked for %d s after failed logins", ip, AUTH_LOCK_S);
    }
}

static int credentials_match(const char *user, const char *pass)
{
    size_t ul = strlen(options.username);
    int user_ok = strlen(user) == ul && ct_equal(user, options.username, ul);
    int pass_ok;
    if (strlen(pass) >= HTTP_CRED_MAX) {
        pass_ok = 0;
    } else if (!options.pass_hash[0]) {
        pass_ok = pass[0] == '\0';
    } else {
        char hex[HTTP_HASH_MAX];
        http_server_hash_password(options.pass_salt, pass, hex);
        pass_ok = ct_equal(hex, options.pass_hash, HTTP_HASH_MAX - 1);
    }
    return user_ok & pass_ok;
}

/* ------------------------------------------------------------------ */
/* caminhos: o cliente so enxerga a pasta compartilhada                */
/* ------------------------------------------------------------------ */

static int bad_component_char(unsigned char ch)
{
    return ch < 0x20 || ch == 0x7f || ch == '\\' || ch == ':' || ch == '*' ||
           ch == '?' || ch == '"' || ch == '<' || ch == '>' || ch == '|';
}

/* Resolve "." e ".." sem nunca sair da raiz virtual "/". 0 = ok */
static int resolve_path(const Client *c, const char *arg, char *out, size_t size)
{
    char work[FTPS_PATH_MAX * 2];
    const char *start = arg;
    if (arg[0] == '/') {
        work[0] = '\0';
    } else {
        snprintf(work, sizeof(work), "%s", c->cwd);
        if (strcmp(work, "/") == 0)
            work[0] = '\0';
    }
    size_t len = strlen(work);
    const char *p = start;
    while (*p) {
        while (*p == '/')
            p++;
        const char *end = p;
        while (*end && *end != '/')
            end++;
        size_t n = (size_t)(end - p);
        if (n == 0)
            break;
        if (n == 1 && p[0] == '.') {
            /* nada */
        } else if (n == 2 && p[0] == '.' && p[1] == '.') {
            while (len > 0 && work[len - 1] != '/')
                len--;
            if (len > 0)
                len--;
            work[len] = '\0';
        } else {
            if (n > 255)
                return -1;
            for (size_t i = 0; i < n; i++)
                if (bad_component_char((unsigned char)p[i]))
                    return -1;
            if (len + 1 + n >= sizeof(work))
                return -1;
            work[len++] = '/';
            memcpy(work + len, p, n);
            len += n;
            work[len] = '\0';
        }
        p = end;
    }
    if (len == 0)
        snprintf(work, sizeof(work), "/");
    if (strlen(work) >= size || strlen(work) >= FTPS_PATH_MAX)
        return -1;
    snprintf(out, size, "%s", work);
    return 0;
}

static int fs_from_virtual(const char *vpath, char *out, size_t size)
{
    int n = snprintf(out, size, "%s%s", stats.root, strcmp(vpath, "/") == 0 ? "" : vpath);
    return n > 0 && (size_t)n < size ? 0 : -1;
}

/* Nome novo (STOR/MKD/RNTO): mesmas regras do upload do HTTP + limite FATX. */
static int valid_new_name(const char *vpath)
{
    const char *seg = vpath;
    while (*seg) {
        while (*seg == '/')
            seg++;
        const char *end = seg;
        while (*end && *end != '/')
            end++;
        size_t len = (size_t)(end - seg);
        if (len > 255)
            return 0;
        if (len > 0 && (seg[len - 1] == '.' || seg[len - 1] == ' ' || seg[0] == ' '))
            return 0;
        seg = end;
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* respostas de controle                                               */
/* ------------------------------------------------------------------ */

static void say(Client *c, const char *fmt, ...)
{
    char tmp[1200];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp) - 2, fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    if ((size_t)n > sizeof(tmp) - 3)
        n = (int)sizeof(tmp) - 3;
    tmp[n++] = '\r';
    tmp[n++] = '\n';
    if (c->out_len + (size_t)n > sizeof(c->out)) {
        c->closing = 1;               /* cliente nao esta lendo as respostas */
        return;
    }
    memcpy(c->out + c->out_len, tmp, (size_t)n);
    c->out_len += (size_t)n;
}

static void flush_out(Client *c)
{
    while (c->out_off < c->out_len) {
        ssize_t n = send_some(c->ctrl, c->out + c->out_off, c->out_len - c->out_off);
        if (n < 0) {
            c->closing = 1;
            c->out_off = c->out_len = 0;
            return;
        }
        if (n == 0)
            return;
        c->out_off += (size_t)n;
    }
    c->out_off = c->out_len = 0;
}

/* ------------------------------------------------------------------ */
/* gravador de uploads (thread propria)                                */
/* ------------------------------------------------------------------ */

/* Fecha o arquivo do upload e publica o resultado. O que ja foi gravado fica
 * (um parcial pode ser retomado com REST). */
static void upload_close_file(Upload *u, int ok)
{
    int good = ok;
    if (u->file) {
        if (fflush(u->file) != 0)
            good = 0;
        if (fclose(u->file) != 0)
            good = 0;
        u->file = NULL;
    }
    pthread_mutex_lock(&up_lock);
    u->result = good ? 1 : -1;
    u->released = 1;
    pthread_mutex_unlock(&up_lock);
}

/* Um passo do gravador: 1 se fez algo. Revezam 256 KB por upload. */
static int writer_step(void)
{
    int worked = 0;
    for (size_t i = 0; i < UPLOAD_SLOTS; i++) {
        Upload *u = &uploads[i];
        pthread_mutex_lock(&up_lock);
        int active = u->in_use && u->file && !u->released;
        uint64_t pushed = u->pushed, written = u->written;
        int closing = u->closing, aborting = u->abort_flag;
        pthread_mutex_unlock(&up_lock);
        if (!active)
            continue;

        if (aborting) {
            upload_close_file(u, 0);
            worked = 1;
        } else if (pushed > written) {
            size_t off = (size_t)(written % u->cap);
            uint64_t avail = pushed - written;
            size_t n = avail < WRITE_CHUNK ? (size_t)avail : WRITE_CHUNK;
            if (n > u->cap - off)
                n = (size_t)(u->cap - off);
            size_t w = fwrite(u->ring + off, 1, n, u->file);
#ifdef FTP_TEST_SLOW_DISK
            if (ftp_test_disk_kbps)
                usleep((useconds_t)((uint64_t)n * 1000000ULL / ((uint64_t)ftp_test_disk_kbps * 1024ULL)));
#endif
            if (w != n) {
                xsdk_log_write("FTP: write failed: %d", errno);
                upload_close_file(u, 0);
                worked = 1;
                continue;
            }
            written += n;
            pthread_mutex_lock(&up_lock);
            u->written = written;
            pthread_mutex_unlock(&up_lock);
            worked = 1;
        } else if (closing) {
            upload_close_file(u, 1);
            worked = 1;
        }
    }
    return worked;
}

static void *writer_main(void *arg)
{
    (void)arg;
    while (!__atomic_load_n(&writer_stop, __ATOMIC_ACQUIRE)) {
        if (!writer_step())
            (void)xsdk_thread_sleep(1);
    }
    return NULL;
}

/* Entrega o arquivo a um gravador. NULL = sem vaga/memoria: o chamador grava direto. */
static Upload *upload_open(FILE *file)
{
    if (!__atomic_load_n(&writer_threaded, __ATOMIC_ACQUIRE))
        return NULL;
#ifdef FTP_TEST_SLOW_DISK
    if (ftp_test_no_writer)
        return NULL;
#endif
    Upload *slot = NULL;
    int active = 0;
    pthread_mutex_lock(&up_lock);
    for (size_t i = 0; i < UPLOAD_SLOTS; i++) {
        if (uploads[i].in_use) {
            if (!uploads[i].orphan)
                active++;
        } else if (!slot) {
            slot = &uploads[i];
        }
    }
    pthread_mutex_unlock(&up_lock);
    if (!slot || active >= MAX_UPLOADS)
        return NULL;
    uint64_t cap = RING_BYTES;
    uint8_t *ring = malloc((size_t)cap);
    if (!ring) {
        cap = RING_BYTES / 4;
        ring = malloc((size_t)cap);
    }
    if (!ring)
        return NULL;
    pthread_mutex_lock(&up_lock);
    memset(slot, 0, sizeof(*slot));
    slot->file = file;
    slot->ring = ring;
    slot->cap = cap;
    slot->in_use = 1;
    pthread_mutex_unlock(&up_lock);
    return slot;
}

/* Libera os uploads cancelados que o gravador ja terminou de fechar. */
static void uploads_reap(void)
{
    for (size_t i = 0; i < UPLOAD_SLOTS; i++) {
        uint8_t *ring = NULL;
        pthread_mutex_lock(&up_lock);
        if (uploads[i].in_use && uploads[i].orphan && uploads[i].released) {
            ring = uploads[i].ring;
            memset(&uploads[i], 0, sizeof(uploads[i]));
        }
        pthread_mutex_unlock(&up_lock);
        free(ring);
    }
}

/* ------------------------------------------------------------------ */
/* transferencias de dados                                             */
/* ------------------------------------------------------------------ */

static void close_data(Client *c)
{
    if (c->pasv_fd >= 0) {
        close(c->pasv_fd);
        c->pasv_fd = -1;
    }
    if (c->data_fd >= 0) {
        close(c->data_fd);
        c->data_fd = -1;
    }
    if (c->file) {
        fclose(c->file);
        c->file = NULL;
    }
    if (c->up) {                       /* o gravador termina e libera sozinho */
        pthread_mutex_lock(&up_lock);
        if (!c->up->released)
            c->up->abort_flag = 1;
        c->up->orphan = 1;
        pthread_mutex_unlock(&up_lock);
        c->up = NULL;
    }
    c->recv_eof = 0;
    free(c->mem);
    c->mem = NULL;
    c->mem_len = c->mem_off = 0;
    c->buf_len = c->buf_off = 0;
    c->wait_accept = 0;
    c->kind = K_NONE;
}

static void reset_transfer_stats(Client *c)
{
    c->done = c->total = 0;
    c->upload = 0;
    c->t0_us = 0;
    c->win_bytes = 0;
    c->speed_mbps = 0.0;
    c->method[0] = '\0';
    c->xpath[0] = '\0';
}

/* Termina a transferencia em andamento: registra no historico e responde. */
static void finish_transfer(Client *c, int ok, int code, const char *text)
{
    if (c->kind == K_NONE)
        return;
    if (c->up) {
        pthread_mutex_lock(&up_lock);
        c->done = c->up->written;
        pthread_mutex_unlock(&up_lock);
    }
    if (c->kind == K_STOR && c->file) {
        if (fflush(c->file) != 0 && ok) {
            ok = 0;
            code = 552;
            text = "Could not write the file";
        }
    }
    int aborted = !ok;
    log_add(c, ok ? 226 : code, aborted);
    if (ok) {
        if (c->upload)
            stats.total_received += c->done;
        else
            stats.total_sent += c->done;
    }
    close_data(c);
    reset_transfer_stats(c);
    say(c, "%d %s", ok ? 226 : code, text);
}

static void update_speed(Client *c, size_t n)
{
    struct timeval now;
    gettimeofday(&now, NULL);
    if (c->win_start.tv_sec == 0 && c->win_start.tv_usec == 0)
        c->win_start = now;
    c->win_bytes += n;
    double dt = (double)(now.tv_sec - c->win_start.tv_sec) +
                (double)(now.tv_usec - c->win_start.tv_usec) / 1e6;
    if (dt >= 0.5) {
        c->speed_mbps = (double)c->win_bytes / dt / 1048576.0;
        c->win_start = now;
        c->win_bytes = 0;
    }
}

static void begin_transfer(Client *c, Kind kind, const char *method, const char *vpath,
                           unsigned long long total, int upload)
{
    c->kind = kind;
    c->wait_accept = 1;
    c->accept_deadline = time(NULL) + DATA_ACCEPT_S;
    snprintf(c->method, sizeof(c->method), "%s", method);
    snprintf(c->xpath, sizeof(c->xpath), "%.95s", vpath);
    c->done = 0;
    c->total = total;
    c->upload = upload;
    c->t0_us = 0;
    c->win_bytes = 0;
    c->win_start.tv_sec = c->win_start.tv_usec = 0;
    c->speed_mbps = 0.0;
    c->last_progress = time(NULL);
    c->buf_len = c->buf_off = 0;
    c->recv_eof = 0;
    c->last_written = 0;
    say(c, "150 Opening data connection");
}

/* 1 = progresso, 0 = nada a fazer agora */
static int accept_data(Client *c)
{
    struct sockaddr_in peer;
    socklen_t len = sizeof(peer);
    memset(&peer, 0, sizeof(peer));
    int fd = accept(c->pasv_fd, (struct sockaddr *)&peer, &len);
    if (fd < 0) {
        if (!would_block()) {
            finish_transfer(c, 0, 425, "Can't open data connection");
            return 1;
        }
        if (time(NULL) > c->accept_deadline) {
            finish_transfer(c, 0, 425, "Can't open data connection (timeout)");
            return 1;
        }
        return 0;
    }
    if (peer.sin_addr.s_addr != c->ip_addr) {      /* so o proprio cliente de controle */
        close(fd);
        return 1;
    }
    (void)set_nonblocking(fd);
    set_buffers(fd);
    close(c->pasv_fd);
    c->pasv_fd = -1;
    c->data_fd = fd;
    c->wait_accept = 0;
    c->t0_us = now_us();
    c->last_progress = time(NULL);
    return 1;
}

static int step_send(Client *c)
{
    int progress = 0;
    for (int iter = 0; iter < 16; iter++) {
        const char *src;
        size_t n;
        if (c->kind == K_MEM) {
            src = c->mem + c->mem_off;
            n = c->mem_len - c->mem_off;
            if (n == 0) {
                finish_transfer(c, 1, 226, "Transfer complete");
                return 1;
            }
        } else {
            if (c->buf_off >= c->buf_len) {
                size_t r = fread(c->buf, 1, READ_CHUNK, c->file);
                if (r == 0) {
                    if (ferror(c->file))
                        finish_transfer(c, 0, 451, "Read error");
                    else
                        finish_transfer(c, 1, 226, "Transfer complete");
                    return 1;
                }
                c->buf_len = r;
                c->buf_off = 0;
            }
            src = (const char *)c->buf + c->buf_off;
            n = c->buf_len - c->buf_off;
        }
        ssize_t sent = send_some(c->data_fd, src, n);
        if (sent < 0) {
            finish_transfer(c, 0, 426, "Connection closed; transfer aborted");
            return 1;
        }
        if (sent == 0)
            break;
        if (c->kind == K_MEM)
            c->mem_off += (size_t)sent;
        else
            c->buf_off += (size_t)sent;
        c->done += (unsigned long long)sent;
        update_speed(c, (size_t)sent);
        c->last_progress = time(NULL);
        progress = 1;
    }
    return progress;
}

/* Upload com gravador: a rede so enche o anel; o disco e com a outra thread. */
static int step_recv_ring(Client *c)
{
    Upload *u = c->up;
    int progress = 0;

    pthread_mutex_lock(&up_lock);
    uint64_t pushed = u->pushed, written = u->written;
    int released = u->released, result = u->result;
    pthread_mutex_unlock(&up_lock);

    /* andamento real = o que o disco ja confirmou */
    if (written > c->last_written) {
        update_speed(c, (size_t)(written - c->last_written));
        c->last_written = written;
        c->last_progress = time(NULL);
        progress = 1;
    }
    c->done = written;

    if (released) {                    /* o gravador fechou o arquivo: fim ou falha */
        if (c->recv_eof && result == 1)
            finish_transfer(c, 1, 226, "Transfer complete");
        else
            finish_transfer(c, 0, 552, "Could not write the file (disk full?)");
        return 1;
    }
    if (c->recv_eof)
        return progress;               /* so falta o disco terminar */

    for (int iter = 0; iter < 8; iter++) {
        uint64_t used = pushed - written;
        if (used >= u->cap)
            break;                     /* anel cheio: o disco e o gargalo (o TCP segura o cliente) */
        size_t off = (size_t)(pushed % u->cap);
        size_t n = (size_t)(u->cap - used);
        if (n > (size_t)(u->cap - off))
            n = (size_t)(u->cap - off);
        if (n > READ_CHUNK)
            n = READ_CHUNK;
        ssize_t r = recv(c->data_fd, u->ring + off, n, 0);
        if (r > 0) {
            pushed += (uint64_t)r;
            pthread_mutex_lock(&up_lock);
            u->pushed = pushed;
            pthread_mutex_unlock(&up_lock);
            c->last_progress = time(NULL);
            progress = 1;
        } else if (r == 0) {
            pthread_mutex_lock(&up_lock);
            u->closing = 1;
            pthread_mutex_unlock(&up_lock);
            c->recv_eof = 1;
            return 1;
        } else if (would_block()) {
            break;
        } else {
            finish_transfer(c, 0, 426, "Connection closed; transfer aborted");
            return 1;
        }
    }
    return progress;
}

static int step_recv(Client *c)
{
    if (c->up)
        return step_recv_ring(c);
    int progress = 0;
    for (int iter = 0; iter < 16; iter++) {
        ssize_t n = recv(c->data_fd, c->buf, CHUNK, 0);
        if (n > 0) {
            if (fwrite(c->buf, 1, (size_t)n, c->file) != (size_t)n) {
                finish_transfer(c, 0, 552, "Could not write the file (disk full?)");
                return 1;
            }
#ifdef FTP_TEST_SLOW_DISK
            if (ftp_test_disk_kbps)
                usleep((useconds_t)((uint64_t)n * 1000000ULL / ((uint64_t)ftp_test_disk_kbps * 1024ULL)));
#endif
            c->done += (unsigned long long)n;
            update_speed(c, (size_t)n);
            c->last_progress = time(NULL);
            progress = 1;
        } else if (n == 0) {
            finish_transfer(c, 1, 226, "Transfer complete");
            return 1;
        } else if (would_block()) {
            break;
        } else {
            finish_transfer(c, 0, 426, "Connection closed; transfer aborted");
            return 1;
        }
    }
    return progress;
}

static int step_transfer(Client *c)
{
    if (c->kind == K_NONE)
        return 0;
    if (c->wait_accept)
        return accept_data(c);
    if (c->kind == K_STOR)
        return step_recv(c);
    return step_send(c);
}

/* ------------------------------------------------------------------ */
/* listagem de diretorio                                               */
/* ------------------------------------------------------------------ */

static const char *const MONTHS[12] = {
    "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec",
};

/* mode: 0 = LIST, 1 = NLST, 2 = MLSD */
static int append_entry(char **buf, size_t *len, size_t *cap, const char *name,
                        const struct stat *st, int mode)
{
    char line[FTPS_PATH_MAX];
    int n;
    int is_dir = S_ISDIR(st->st_mode);
    time_t mtime = st->st_mtime;
    struct tm tmv;
    struct tm *tm = gmtime(&mtime);
    if (tm)
        tmv = *tm;
    else
        memset(&tmv, 0, sizeof(tmv));

    if (mode == 1) {
        n = snprintf(line, sizeof(line), "%s\r\n", name);
    } else if (mode == 2) {
        n = snprintf(line, sizeof(line), "type=%s;size=%llu;modify=%04d%02d%02d%02d%02d%02d; %s\r\n",
                     is_dir ? "dir" : "file", is_dir ? 0ULL : (unsigned long long)st->st_size,
                     tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday, tmv.tm_hour,
                     tmv.tm_min, tmv.tm_sec, name);
    } else {
        time_t now = time(NULL);
        char when[16];
        if (mtime > now || now - mtime > 180 * 24 * 3600)
            snprintf(when, sizeof(when), " %04d", tmv.tm_year + 1900);
        else
            snprintf(when, sizeof(when), "%02d:%02d", tmv.tm_hour, tmv.tm_min);
        n = snprintf(line, sizeof(line), "%s 1 xbox xbox %10llu %s %2d %s %s\r\n",
                     is_dir ? "drwxr-xr-x" : "-rw-r--r--",
                     is_dir ? 4096ULL : (unsigned long long)st->st_size,
                     MONTHS[tmv.tm_mon >= 0 && tmv.tm_mon < 12 ? tmv.tm_mon : 0],
                     tmv.tm_mday, when, name);
    }
    if (n <= 0 || (size_t)n >= sizeof(line))
        return 0;                          /* nome grande demais: ignora */
    if (*len + (size_t)n + 1 > *cap) {
        size_t ncap = *cap ? *cap * 2 : 16384;
        while (ncap < *len + (size_t)n + 1)
            ncap *= 2;
        if (ncap > LIST_MAX_BYTES + FTPS_PATH_MAX)
            return -1;
        char *p = realloc(*buf, ncap);
        if (!p)
            return -1;
        *buf = p;
        *cap = ncap;
    }
    memcpy(*buf + *len, line, (size_t)n);
    *len += (size_t)n;
    (*buf)[*len] = '\0';
    return 0;
}

static int build_listing(Client *c, const char *fs_path, int mode)
{
    struct stat st;
    char *buf = NULL;
    size_t len = 0, cap = 0;

    if (stat(fs_path, &st) != 0 && !(strchr(fs_path, '/') == NULL && strchr(fs_path, ':')))
        return -1;
    if (S_ISREG(st.st_mode)) {             /* LIST de um arquivo: so a linha dele */
        const char *slash = strrchr(fs_path, '/');
        if (append_entry(&buf, &len, &cap, slash ? slash + 1 : fs_path, &st, mode) != 0) {
            free(buf);
            return -1;
        }
    } else {
        DIR *dir = opendir(fs_path);
        if (!dir)
            return -1;
        struct dirent *ent;
        while ((ent = readdir(dir)) != NULL) {
            if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
                continue;
            char child[FTPS_FS_MAX];
            int n = snprintf(child, sizeof(child), "%s%s%s", fs_path,
                             fs_path[strlen(fs_path) - 1] == '/' ? "" : "/", ent->d_name);
            if (n <= 0 || (size_t)n >= sizeof(child) || is_protected(child))
                continue;
            if (stat(child, &st) != 0)
                continue;
            if (append_entry(&buf, &len, &cap, ent->d_name, &st, mode) != 0)
                break;
        }
        closedir(dir);
    }
    if (!buf) {                            /* pasta vazia: lista vazia */
        buf = malloc(1);
        if (!buf)
            return -1;
        buf[0] = '\0';
    }
    c->mem = buf;
    c->mem_len = len;
    c->mem_off = 0;
    return 0;
}

/* ------------------------------------------------------------------ */
/* comandos                                                            */
/* ------------------------------------------------------------------ */

static int open_passive(Client *c, int extended)
{
    close_data(c);
    reset_transfer_stats(c);

    unsigned base = (unsigned)ctrl_port + 1u;
    if (base + PASV_RANGE > 65535u)
        base = 50000u;
    int fd = -1;
    unsigned port = 0;
    for (unsigned i = 0; i < PASV_RANGE && fd < 0; i++) {
        port = base + (pasv_rotor++ % PASV_RANGE);
        int s = socket(AF_INET, SOCK_STREAM, 0);
        if (s < 0)
            break;
        int yes = 1;
        (void)setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        set_buffers(s);                    /* a janela TCP vem do socket de escuta */
        struct sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        addr.sin_port = htons((unsigned short)port);
        if (bind(s, (struct sockaddr *)&addr, sizeof(addr)) == 0 &&
            listen(s, 1) == 0 && set_nonblocking(s) == 0) {
            fd = s;
        } else {
            close(s);
        }
    }
    if (fd < 0) {
        say(c, "425 Can't open a passive port");
        return -1;
    }
    c->pasv_fd = fd;
    if (extended) {
        say(c, "229 Entering Extended Passive Mode (|||%u|)", port);
    } else {
        unsigned a = 0, b = 0, d = 0, e = 0;
        if (sscanf(stats.local_ip, "%u.%u.%u.%u", &a, &b, &d, &e) != 4)
            a = b = d = e = 0;
        say(c, "227 Entering Passive Mode (%u,%u,%u,%u,%u,%u)", a, b, d, e,
            port / 256u, port % 256u);
    }
    return 0;
}

static int writes_allowed(Client *c)
{
    if (!options.allow_upload) {
        say(c, "550 Upload is disabled on this server");
        return 0;
    }
    return 1;
}

/* Apagar/renomear: upload ligado E login configurado. */
static int changes_allowed(Client *c)
{
    if (!options.allow_upload || !options.username[0]) {
        say(c, "550 Delete and rename need upload on and a login configured");
        return 0;
    }
    return 1;
}

static void cmd_list(Client *c, const char *arg, const char *method, int mode)
{
    if (c->kind != K_NONE) {
        say(c, "425 A transfer is already in progress");
        return;
    }
    if (c->pasv_fd < 0) {
        say(c, "425 Use PASV or EPSV first");
        return;
    }
    while (arg[0] == '-') {                /* ignora opcoes como -a e -la */
        while (*arg && *arg != ' ')
            arg++;
        while (*arg == ' ')
            arg++;
    }
    char vpath[FTPS_PATH_MAX], fs[FTPS_FS_MAX];
    if (resolve_path(c, arg[0] ? arg : ".", vpath, sizeof(vpath)) != 0 ||
        fs_from_virtual(vpath, fs, sizeof(fs)) != 0 || is_protected(fs)) {
        say(c, "550 Invalid path");
        return;
    }
    if (build_listing(c, fs, mode) != 0) {
        say(c, "550 Cannot list this folder");
        return;
    }
    begin_transfer(c, K_MEM, method, vpath, (unsigned long long)c->mem_len, 0);
}

static void cmd_retr(Client *c, const char *arg)
{
    if (c->kind != K_NONE) {
        say(c, "425 A transfer is already in progress");
        return;
    }
    if (!options.allow_download) {
        say(c, "550 Download is disabled on this server");
        return;
    }
    if (c->pasv_fd < 0) {
        say(c, "425 Use PASV or EPSV first");
        return;
    }
    char vpath[FTPS_PATH_MAX], fs[FTPS_FS_MAX];
    struct stat st;
    if (!arg[0] || resolve_path(c, arg, vpath, sizeof(vpath)) != 0 ||
        fs_from_virtual(vpath, fs, sizeof(fs)) != 0 || is_protected(fs) ||
        stat(fs, &st) != 0 || !S_ISREG(st.st_mode)) {
        say(c, "550 File not found");
        return;
    }
    FILE *f = fopen(fs, "rb");
    if (!f) {
        say(c, "550 Cannot open the file");
        return;
    }
    (void)setvbuf(f, NULL, _IOFBF, FILE_BUFFER);
    unsigned long long size = (unsigned long long)st.st_size;
    unsigned long long start = c->rest < size ? c->rest : size;
    if (start > 0 && fseeko(f, (off_t)start, SEEK_SET) != 0) {
        fclose(f);
        say(c, "550 Cannot seek in the file");
        return;
    }
    c->file = f;
    c->rest = 0;
    begin_transfer(c, K_RETR, "RETR", vpath, size, 0);
    c->done = 0;
    c->total = size - start;
}

static void cmd_stor(Client *c, const char *arg, int append)
{
    if (c->kind != K_NONE) {
        say(c, "425 A transfer is already in progress");
        return;
    }
    if (!writes_allowed(c))
        return;
    if (c->pasv_fd < 0) {
        say(c, "425 Use PASV or EPSV first");
        return;
    }
    char vpath[FTPS_PATH_MAX], fs[FTPS_FS_MAX];
    if (!arg[0] || resolve_path(c, arg, vpath, sizeof(vpath)) != 0 ||
        strcmp(vpath, "/") == 0 || !valid_new_name(vpath) ||
        fs_from_virtual(vpath, fs, sizeof(fs)) != 0 || is_protected(fs)) {
        say(c, "553 Invalid file name");
        return;
    }
    struct stat st;
    if (stat(fs, &st) == 0 && S_ISDIR(st.st_mode)) {
        say(c, "553 That name is a folder");
        return;
    }
    struct statvfs vfs;
    if (statvfs(stats.root, &vfs) == 0 && vfs.f_frsize > 0) {
        unsigned long long avail = (unsigned long long)vfs.f_bavail * (unsigned long long)vfs.f_frsize;
        if (avail < UPLOAD_RESERVE_BYTES) {
            say(c, "552 Not enough free disk space");
            return;
        }
    }
    FILE *f = NULL;
    if (append) {
        f = fopen(fs, "ab");
    } else if (c->rest > 0) {
        f = fopen(fs, "r+b");
        if (f && fseeko(f, (off_t)c->rest, SEEK_SET) != 0) {
            fclose(f);
            f = NULL;
        }
    }
    if (!f && !append && c->rest == 0)
        f = fopen(fs, "wb");
    if (!f && !append && c->rest > 0) {    /* REST sem arquivo anterior: recomeca */
        f = fopen(fs, "wb");
    }
    if (!f) {
        say(c, "553 Cannot create the file");
        return;
    }
    (void)setvbuf(f, NULL, _IOFBF, FILE_BUFFER);
    c->up = upload_open(f);
    c->file = c->up ? NULL : f;        /* sem gravador livre: grava direto */
    unsigned long long expected = 0;
    if (c->alloc_hint > 0 && !append)
        expected = c->alloc_hint > c->rest ? c->alloc_hint - c->rest : 0;
    c->alloc_hint = 0;
    c->rest = 0;
    begin_transfer(c, K_STOR, append ? "APPE" : "STOR", vpath, expected, 1);
}

static void cmd_cwd(Client *c, const char *arg)
{
    char vpath[FTPS_PATH_MAX], fs[FTPS_FS_MAX];
    struct stat st;
    if (resolve_path(c, arg[0] ? arg : "/", vpath, sizeof(vpath)) != 0 ||
        fs_from_virtual(vpath, fs, sizeof(fs)) != 0 || is_protected(fs)) {
        say(c, "550 Invalid path");
        return;
    }
    int ok = stat(fs, &st) == 0 && S_ISDIR(st.st_mode);
    if (!ok && strcmp(vpath, "/") == 0)
        ok = 1;                            /* raiz de unidade ("hdd:") nem sempre tem stat */
    if (!ok) {
        say(c, "550 Folder not found");
        return;
    }
    snprintf(c->cwd, sizeof(c->cwd), "%s", vpath);
    say(c, "250 Directory changed to %s", vpath);
}

static void cmd_pwd(Client *c)
{
    char quoted[FTPS_PATH_MAX * 2];
    size_t n = 0;
    for (const char *p = c->cwd; *p && n + 2 < sizeof(quoted); p++) {
        if (*p == '"')
            quoted[n++] = '"';
        quoted[n++] = *p;
    }
    quoted[n] = '\0';
    say(c, "257 \"%s\" is the current directory", quoted);
}

static void cmd_size_mdtm(Client *c, const char *arg, int mdtm)
{
    char vpath[FTPS_PATH_MAX], fs[FTPS_FS_MAX];
    struct stat st;
    if (!arg[0] || resolve_path(c, arg, vpath, sizeof(vpath)) != 0 ||
        fs_from_virtual(vpath, fs, sizeof(fs)) != 0 || is_protected(fs) ||
        stat(fs, &st) != 0 || (!mdtm && !S_ISREG(st.st_mode))) {
        say(c, "550 File not found");
        return;
    }
    if (mdtm) {
        time_t t = st.st_mtime;
        struct tm *tm = gmtime(&t);
        if (!tm) {
            say(c, "550 No date available");
            return;
        }
        say(c, "213 %04d%02d%02d%02d%02d%02d", tm->tm_year + 1900, tm->tm_mon + 1,
            tm->tm_mday, tm->tm_hour, tm->tm_min, tm->tm_sec);
    } else {
        say(c, "213 %llu", (unsigned long long)st.st_size);
    }
}

static void cmd_mkd(Client *c, const char *arg)
{
    char vpath[FTPS_PATH_MAX], fs[FTPS_FS_MAX];
    if (!writes_allowed(c))
        return;
    if (!arg[0] || resolve_path(c, arg, vpath, sizeof(vpath)) != 0 ||
        strcmp(vpath, "/") == 0 || !valid_new_name(vpath) ||
        fs_from_virtual(vpath, fs, sizeof(fs)) != 0 || is_protected(fs)) {
        say(c, "553 Invalid folder name");
        return;
    }
    if (mkdir(fs, 0777) != 0 && errno != EEXIST) {
        say(c, "550 Cannot create the folder");
        return;
    }
    say(c, "257 \"%s\" created", vpath);
}

static void cmd_remove(Client *c, const char *arg, int is_dir)
{
    char vpath[FTPS_PATH_MAX], fs[FTPS_FS_MAX];
    struct stat st;
    if (!changes_allowed(c))
        return;
    if (!arg[0] || resolve_path(c, arg, vpath, sizeof(vpath)) != 0 ||
        strcmp(vpath, "/") == 0 || fs_from_virtual(vpath, fs, sizeof(fs)) != 0 ||
        is_protected(fs) || stat(fs, &st) != 0 || S_ISDIR(st.st_mode) != is_dir) {
        say(c, "550 Not found");
        return;
    }
    int rc = is_dir ? rmdir(fs) : unlink(fs);
    if (rc != 0) {
        say(c, "550 Cannot remove it (folder not empty?)");
        return;
    }
    say(c, "250 Removed");
}

static void cmd_rnfr(Client *c, const char *arg)
{
    char vpath[FTPS_PATH_MAX], fs[FTPS_FS_MAX];
    struct stat st;
    c->have_rnfr = 0;
    if (!changes_allowed(c))
        return;
    if (!arg[0] || resolve_path(c, arg, vpath, sizeof(vpath)) != 0 ||
        strcmp(vpath, "/") == 0 || fs_from_virtual(vpath, fs, sizeof(fs)) != 0 ||
        is_protected(fs) || stat(fs, &st) != 0) {
        say(c, "550 Not found");
        return;
    }
    snprintf(c->rnfr, sizeof(c->rnfr), "%s", vpath);
    c->have_rnfr = 1;
    say(c, "350 Ready for the new name");
}

static void cmd_rnto(Client *c, const char *arg)
{
    char vpath[FTPS_PATH_MAX], from[FTPS_FS_MAX], to[FTPS_FS_MAX];
    if (!c->have_rnfr) {
        say(c, "503 Send RNFR first");
        return;
    }
    c->have_rnfr = 0;
    if (!changes_allowed(c))
        return;
    struct stat st;
    if (!arg[0] || resolve_path(c, arg, vpath, sizeof(vpath)) != 0 ||
        strcmp(vpath, "/") == 0 || !valid_new_name(vpath) ||
        fs_from_virtual(c->rnfr, from, sizeof(from)) != 0 ||
        fs_from_virtual(vpath, to, sizeof(to)) != 0 || is_protected(to) ||
        stat(to, &st) == 0) {
        say(c, "553 Invalid or already existing name");
        return;
    }
    if (rename(from, to) != 0) {
        say(c, "550 Cannot rename");
        return;
    }
    say(c, "250 Renamed");
}

static void handle_command(Client *c, char *cmd, char *arg)
{
    for (char *p = cmd; *p; p++)
        *p = (char)toupper((unsigned char)*p);

    if (!strcmp(cmd, "QUIT")) {
        say(c, "221 Goodbye");
        c->closing = 1;
        return;
    }
    if (!strcmp(cmd, "NOOP")) { say(c, "200 OK"); return; }
    if (!strcmp(cmd, "SYST")) { say(c, "215 UNIX Type: L8"); return; }
    if (!strcmp(cmd, "FEAT")) {
        say(c, "211-Features:");
        say(c, " MLST type*;size*;modify*;");
        say(c, " SIZE");
        say(c, " MDTM");
        say(c, " REST STREAM");
        say(c, " UTF8");
        say(c, " EPSV");
        say(c, "211 End");
        return;
    }
    if (!strcmp(cmd, "OPTS")) {
        if (strlen(arg) >= 4 && lower_eq(arg, "UTF8", 4))
            say(c, "200 UTF8 is always on");
        else
            say(c, "501 Option not supported");
        return;
    }

    if (!strcmp(cmd, "USER")) {
        c->authed = 0;
        c->have_user = 1;
        snprintf(c->user, sizeof(c->user), "%.31s", arg);
        say(c, options.username[0] ? "331 Password required" : "331 Any password will do");
        return;
    }
    if (!strcmp(cmd, "PASS")) {
        if (!c->have_user) {
            say(c, "503 Send USER first");
            return;
        }
        if (auth_locked(c->ip)) {
            say(c, "421 Too many failed logins; try again later");
            c->closing = 1;
            return;
        }
        if (!options.username[0] || credentials_match(c->user, arg)) {
            c->authed = 1;
            auth_ok(c->ip);
            say(c, "230 Logged in");
        } else {
            auth_failed(c->ip);
            xsdk_log_write("FTP: %s failed login as '%.31s'", c->ip, c->user);
            c->have_user = 0;
            say(c, "530 Login incorrect");
            if (++c->bad_logins >= PASS_TRIES)
                c->closing = 1;
        }
        return;
    }
    if (!c->authed) {
        say(c, "530 Please log in with USER and PASS");
        return;
    }

    if (!strcmp(cmd, "PWD") || !strcmp(cmd, "XPWD")) { cmd_pwd(c); return; }
    if (!strcmp(cmd, "CWD") || !strcmp(cmd, "XCWD")) { cmd_cwd(c, arg); return; }
    if (!strcmp(cmd, "CDUP") || !strcmp(cmd, "XCUP")) { cmd_cwd(c, ".."); return; }
    if (!strcmp(cmd, "TYPE")) { say(c, "200 Type set"); return; }
    if (!strcmp(cmd, "MODE")) { say(c, toupper((unsigned char)arg[0]) == 'S' ? "200 Mode S" : "504 Only stream mode"); return; }
    if (!strcmp(cmd, "STRU")) { say(c, toupper((unsigned char)arg[0]) == 'F' ? "200 Structure F" : "504 Only file structure"); return; }
    if (!strcmp(cmd, "ALLO")) {
        /* Alguns clientes informam o tamanho antes do STOR: da para mostrar progresso real. */
        char *end = NULL;
        unsigned long long v = strtoull(arg, &end, 10);
        c->alloc_hint = (end != arg) ? v : 0;
        say(c, "202 Not needed");
        return;
    }
    if (!strcmp(cmd, "PASV")) { (void)open_passive(c, 0); return; }
    if (!strcmp(cmd, "EPSV")) {
        if (arg[0] && strcmp(arg, "1") != 0 && !(strlen(arg) == 3 && lower_eq(arg, "all", 3))) {
            say(c, "522 Only IPv4 is supported (use 1)");
            return;
        }
        (void)open_passive(c, 1);
        return;
    }
    if (!strcmp(cmd, "PORT") || !strcmp(cmd, "EPRT")) {
        say(c, "502 Active mode is off; use passive mode (PASV/EPSV)");
        return;
    }
    if (!strcmp(cmd, "LIST")) { cmd_list(c, arg, "LIST", 0); return; }
    if (!strcmp(cmd, "NLST")) { cmd_list(c, arg, "NLST", 1); return; }
    if (!strcmp(cmd, "MLSD")) { cmd_list(c, arg, "MLSD", 2); return; }
    if (!strcmp(cmd, "RETR")) { cmd_retr(c, arg); return; }
    if (!strcmp(cmd, "STOR")) { cmd_stor(c, arg, 0); return; }
    if (!strcmp(cmd, "APPE")) { cmd_stor(c, arg, 1); return; }
    if (!strcmp(cmd, "REST")) {
        char *end = NULL;
        unsigned long long v = strtoull(arg, &end, 10);
        if (end == arg || *end != '\0') {
            say(c, "501 Bad offset");
            return;
        }
        c->rest = v;
        say(c, "350 Restarting at %llu", v);
        return;
    }
    if (!strcmp(cmd, "SIZE")) { cmd_size_mdtm(c, arg, 0); return; }
    if (!strcmp(cmd, "MDTM")) { cmd_size_mdtm(c, arg, 1); return; }
    if (!strcmp(cmd, "MKD") || !strcmp(cmd, "XMKD")) { cmd_mkd(c, arg); return; }
    if (!strcmp(cmd, "RMD") || !strcmp(cmd, "XRMD")) { cmd_remove(c, arg, 1); return; }
    if (!strcmp(cmd, "DELE")) { cmd_remove(c, arg, 0); return; }
    if (!strcmp(cmd, "RNFR")) { cmd_rnfr(c, arg); return; }
    if (!strcmp(cmd, "RNTO")) { cmd_rnto(c, arg); return; }
    if (!strcmp(cmd, "ABOR")) {
        if (c->kind != K_NONE)
            finish_transfer(c, 0, 426, "Transfer aborted");
        say(c, "226 Abort successful");
        return;
    }
    say(c, "502 Command not implemented");
}

/* ------------------------------------------------------------------ */
/* clientes                                                            */
/* ------------------------------------------------------------------ */

static void client_close(Client *c)
{
    if (!c->in_use)
        return;
    if (c->kind != K_NONE) {
        log_add(c, 499, 1);
    }
    close_data(c);
    if (c->ctrl >= 0)
        close(c->ctrl);
    memset(c, 0, sizeof(*c));
    c->ctrl = c->pasv_fd = c->data_fd = -1;
}

static void client_read(Client *c)
{
    char tmp[512];
    for (int iter = 0; iter < 8 && !c->closing; iter++) {
        ssize_t n = recv(c->ctrl, tmp, sizeof(tmp), 0);
        if (n == 0) {
            c->closing = 1;
            return;
        }
        if (n < 0) {
            if (!would_block())
                c->closing = 1;
            return;
        }
        c->last_cmd = time(NULL);
        for (ssize_t i = 0; i < n; i++) {
            unsigned char ch = (unsigned char)tmp[i];
            if (ch == '\n') {
                if (c->line_overflow) {
                    c->line_overflow = 0;
                    c->line_len = 0;
                    say(c, "500 Line too long");
                    continue;
                }
                c->line[c->line_len] = '\0';
                while (c->line_len > 0 && c->line[c->line_len - 1] == '\r')
                    c->line[--c->line_len] = '\0';
                c->line_len = 0;
                char *cmd = c->line;
                while (*cmd == ' ')
                    cmd++;
                if (!*cmd)
                    continue;
                char *arg = cmd;
                while (*arg && *arg != ' ')
                    arg++;
                if (*arg) {
                    *arg++ = '\0';
                    while (*arg == ' ')
                        arg++;
                }
                handle_command(c, cmd, arg);
            } else if (ch >= 0x20 || ch == '\t') {
                if (c->line_len + 1 < sizeof(c->line))
                    c->line[c->line_len++] = (char)ch;
                else
                    c->line_overflow = 1;
            }
        }
    }
}

static int count_ip(uint32_t addr)
{
    int n = 0;
    for (size_t i = 0; i < FTPS_MAX_CLIENTS; i++)
        if (clients[i].in_use && clients[i].ip_addr == addr)
            n++;
    return n;
}

static void accept_clients(void)
{
    for (int iter = 0; iter < 4; iter++) {
        struct sockaddr_in peer;
        socklen_t len = sizeof(peer);
        memset(&peer, 0, sizeof(peer));
        int fd = accept(listen_fd, (struct sockaddr *)&peer, &len);
        if (fd < 0)
            return;
        char ip[16];
        format_ipv4(peer.sin_addr.s_addr, ip);
        Client *slot = NULL;
        for (size_t i = 0; i < FTPS_MAX_CLIENTS; i++) {
            if (!clients[i].in_use) {
                slot = &clients[i];
                break;
            }
        }
        if (!slot || count_ip(peer.sin_addr.s_addr) >= FTPS_MAX_PER_IP || auth_locked(ip)) {
            static const char busy[] = "421 Too many connections\r\n";
            (void)send_some(fd, busy, sizeof(busy) - 1);
            close(fd);
            continue;
        }
        (void)set_nonblocking(fd);
        set_buffers(fd);
        memset(slot, 0, sizeof(*slot));
        slot->in_use = 1;
        slot->ctrl = fd;
        slot->pasv_fd = slot->data_fd = -1;
        slot->ip_addr = peer.sin_addr.s_addr;
        snprintf(slot->ip, sizeof(slot->ip), "%s", ip);
        slot->last_cmd = time(NULL);
        snprintf(slot->cwd, sizeof(slot->cwd), "/");
        say(slot, "220 %s ready", BANNER);
    }
}

static void apply_pending_options(void)
{
    pthread_mutex_lock(&state_lock);
    if (options_dirty) {
        options = pending_options;
        options_dirty = 0;
    }
    pthread_mutex_unlock(&state_lock);
}

static void server_pass(void)
{
    uploads_reap();
    apply_pending_options();
    accept_clients();
    time_t now = time(NULL);
    for (size_t i = 0; i < FTPS_MAX_CLIENTS; i++) {
        Client *c = &clients[i];
        if (!c->in_use)
            continue;
        if (!c->closing) {
            client_read(c);
            if (!c->closing)
                (void)step_transfer(c);
        }
        flush_out(c);
        if (c->closing) {
            /* Depois de entregar a ultima resposta (221, 421...), fecha tudo;
             * uma transferencia ainda aberta e registrada como abortada. */
            if (c->out_len == c->out_off)
                client_close(c);
            continue;
        }
        if (c->kind != K_NONE && !c->wait_accept && now - c->last_progress > XFER_STALL_S)
            finish_transfer(c, 0, 426, "Transfer timed out");
        if (c->kind == K_NONE && now - c->last_cmd > CTRL_IDLE_S) {
            say(c, "421 Idle timeout");
            c->closing = 1;
        }
    }
}

/* ------------------------------------------------------------------ */
/* estatisticas para a interface                                       */
/* ------------------------------------------------------------------ */

static void publish_snapshot(void)
{
    HttpStats st = stats;
    HttpClientInfo list[HTTP_MAX_CLIENTS];
    size_t count = 0;
    double total_speed = 0.0;
    uint64_t now = now_us();

    for (size_t i = 0; i < FTPS_MAX_CLIENTS && count < HTTP_MAX_CLIENTS; i++) {
        const Client *c = &clients[i];
        if (!c->in_use || c->kind == K_NONE || c->wait_accept)
            continue;
        HttpClientInfo *info = &list[count++];
        memset(info, 0, sizeof(*info));
        snprintf(info->ip, sizeof(info->ip), "%s", c->ip);
        snprintf(info->path, sizeof(info->path), "%s", c->xpath);
        info->upload = c->upload;
        info->done = c->done;
        info->total = c->total;
        info->net_done = c->done;
        if (c->up) {                       /* upload: disco x rede x buffer */
            pthread_mutex_lock(&up_lock);
            uint64_t w = c->up->written, pu = c->up->pushed, cap = c->up->cap;
            int released = c->up->released;
            pthread_mutex_unlock(&up_lock);
            info->done = w;
            info->net_done = pu;
            info->buffer_used = pu - w;
            info->buffer_cap = cap;
            info->limit = (pu - w) > (cap / 4) * 3 ? 2 : 0;
            info->finishing = c->recv_eof && !released;
        }
        info->speed_mbps = c->speed_mbps;
        info->elapsed_s = c->t0_us ? (double)(now - c->t0_us) / 1e6 : 0.0;
        info->avg_mbps = info->elapsed_s > 0.05 ? (double)c->done / info->elapsed_s / 1048576.0 : 0.0;
        info->eta_s = -1.0;
        if (c->total > c->done && info->avg_mbps > 0.0)
            info->eta_s = (double)(c->total - c->done) / (info->avg_mbps * 1048576.0);
        total_speed += c->speed_mbps;
        if (c->upload)
            st.total_received += info->done;
        else
            st.total_sent += c->done;
    }
    st.active = count;
    st.speed_mbps = total_speed;

    pthread_mutex_lock(&state_lock);
    snap_stats = st;
    snap_client_count = count;
    memcpy(snap_clients, list, count * sizeof(list[0]));
    pthread_mutex_unlock(&state_lock);
    last_publish_us = now;
}

/* ------------------------------------------------------------------ */
/* thread do servidor                                                  */
/* ------------------------------------------------------------------ */

static void wait_for_work(void)
{
    struct pollfd fds[1 + FTPS_MAX_CLIENTS * 3];
    nfds_t n = 0;
    int transferring = 0;

    fds[n].fd = listen_fd;
    fds[n].events = POLLIN;
    fds[n].revents = 0;
    n++;
    for (size_t i = 0; i < FTPS_MAX_CLIENTS; i++) {
        const Client *c = &clients[i];
        if (!c->in_use)
            continue;
        fds[n].fd = c->ctrl;
        fds[n].events = (short)(POLLIN | (c->out_len > c->out_off ? POLLOUT : 0));
        fds[n].revents = 0;
        n++;
        if (c->kind != K_NONE) {
            transferring = 1;
            if (c->wait_accept && c->pasv_fd >= 0) {
                fds[n].fd = c->pasv_fd;
                fds[n].events = POLLIN;
            } else if (c->data_fd >= 0) {
                if (c->kind == K_STOR && c->recv_eof)
                    continue;                  /* so falta o disco: o timeout cobre */
                fds[n].fd = c->data_fd;
                fds[n].events = c->kind == K_STOR ? POLLIN : POLLOUT;
            } else {
                continue;
            }
            fds[n].revents = 0;
            n++;
        }
    }
    int ms = transferring ? 5 : 20;
    if (poll(fds, n, ms) < 0)
        (void)xsdk_thread_sleep((uint32_t)ms);
}

static void *server_main(void *arg)
{
    (void)arg;
    while (!__atomic_load_n(&thread_stop, __ATOMIC_ACQUIRE)) {
        server_pass();
        if (now_us() - last_publish_us > 100000ULL)
            publish_snapshot();
        wait_for_work();
    }
    return NULL;
}

void ftp_server_poll(void)
{
    if (threaded || listen_fd < 0)
        return;
    server_pass();
    if (now_us() - last_publish_us > 100000ULL)
        publish_snapshot();
}

int ftp_server_start(const char *root, unsigned short port,
                     char *error, size_t error_size)
{
    ftp_server_stop();

    if (!root || !root[0] || port == 0) {
        set_error(error, error_size, "INVALID FOLDER OR PORT (USE 1-65535)");
        return -1;
    }
    if (strlen(root) >= HTTP_ROOT_MAX) {
        set_error(error, error_size, "SHARED PATH IS TOO LONG");
        return -1;
    }

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        xsdk_log_write("FTP: socket failed: %d", errno);
        set_error(error, error_size, "SOCKET FAILED");
        return -1;
    }
    int yes = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    set_buffers(fd);

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        xsdk_log_write("FTP: bind failed on port %u: %d", (unsigned)port, errno);
        close(fd);
        set_error(error, error_size, "BIND FAILED - PORT IN USE?");
        return -1;
    }
    if (listen(fd, 8) != 0 || set_nonblocking(fd) != 0) {
        xsdk_log_write("FTP: listen/nonblock failed: %d", errno);
        close(fd);
        set_error(error, error_size, "LISTEN FAILED");
        return -1;
    }

    listen_fd = fd;
    ctrl_port = port;
    for (size_t i = 0; i < FTPS_MAX_CLIENTS; i++) {
        memset(&clients[i], 0, sizeof(clients[i]));
        clients[i].ctrl = clients[i].pasv_fd = clients[i].data_fd = -1;
    }
    memset(&stats, 0, sizeof(stats));
    stats.running = 1;
    stats.port = port;
    snprintf(stats.root, sizeof(stats.root), "%s", root);
    /* raiz sem barra final: "hdd:/Jogos/" -> "hdd:/Jogos" */
    size_t rl = strlen(stats.root);
    while (rl > 1 && (stats.root[rl - 1] == '/' || stats.root[rl - 1] == '\\'))
        stats.root[--rl] = '\0';
    refresh_local_ip();
    apply_pending_options();
    publish_snapshot();
    xsdk_log_write("FTP: listening on %s:%u, root='%s' (login %s, download %d, upload %d)",
                   stats.local_ip, (unsigned)port, stats.root,
                   options.username[0] ? "on" : "off",
                   options.allow_download, options.allow_upload);

    /* Gravador de uploads: se nao subir, os uploads gravam direto (caminho antigo). */
    __atomic_store_n(&writer_stop, 0, __ATOMIC_RELEASE);
    if (pthread_create(&writer_thread, NULL, writer_main, NULL) == 0) {
        __atomic_store_n(&writer_threaded, 1, __ATOMIC_RELEASE);
        NTSTATUS wp = xsdk_thread_place(xsdk_pthread_handle(writer_thread), WRITER_HW_THREAD);
        if (!NT_SUCCESS(wp))
            xsdk_log_write("FTP: writer placement failed: 0x%08X", (unsigned)wp);
    } else {
        __atomic_store_n(&writer_threaded, 0, __ATOMIC_RELEASE);
        xsdk_log_write("FTP: writer thread start failed (%d): uploads write directly", errno);
    }

    __atomic_store_n(&thread_stop, 0, __ATOMIC_RELEASE);
    threaded = 1;
    int created = pthread_create(&server_thread, NULL, server_main, NULL);
    if (created == 0) {
        NTSTATUS placed = xsdk_thread_place(xsdk_pthread_handle(server_thread), SERVER_HW_THREAD);
        if (!NT_SUCCESS(placed))
            xsdk_log_write("FTP: thread placement failed: 0x%08X", (unsigned)placed);
        xsdk_log_write("FTP: server running on its own thread");
    } else {
        xsdk_log_write("FTP: thread start failed (%d): polling once per frame", errno);
        threaded = 0;
    }

    return 0;
}

/* Cancela o que ainda esta aberto, espera o gravador fechar os arquivos e o encerra. */
static void uploads_shutdown(void)
{
    if (!__atomic_load_n(&writer_threaded, __ATOMIC_ACQUIRE))
        return;
    pthread_mutex_lock(&up_lock);
    for (size_t i = 0; i < UPLOAD_SLOTS; i++) {
        if (uploads[i].in_use && !uploads[i].released) {
            uploads[i].abort_flag = 1;
            uploads[i].orphan = 1;
        }
    }
    pthread_mutex_unlock(&up_lock);
    for (int wait = 0; wait < 300; wait++) {       /* ate 3 s */
        int pending = 0;
        pthread_mutex_lock(&up_lock);
        for (size_t i = 0; i < UPLOAD_SLOTS; i++)
            if (uploads[i].in_use && !uploads[i].released)
                pending = 1;
        pthread_mutex_unlock(&up_lock);
        if (!pending)
            break;
        (void)xsdk_thread_sleep(10);
    }
    __atomic_store_n(&writer_stop, 1, __ATOMIC_RELEASE);
    pthread_join(writer_thread, NULL);
    __atomic_store_n(&writer_threaded, 0, __ATOMIC_RELEASE);
    for (size_t i = 0; i < UPLOAD_SLOTS; i++) {
        if (uploads[i].file)
            fclose(uploads[i].file);
        free(uploads[i].ring);
        memset(&uploads[i], 0, sizeof(uploads[i]));
    }
}

void ftp_server_stop(void)
{
    if (threaded) {
        __atomic_store_n(&thread_stop, 1, __ATOMIC_RELEASE);
        pthread_join(server_thread, NULL);
        threaded = 0;
    }
    for (size_t i = 0; i < FTPS_MAX_CLIENTS; i++)
        client_close(&clients[i]);
    uploads_shutdown();
    if (listen_fd >= 0) {
        close(listen_fd);
        listen_fd = -1;
        xsdk_log_write("FTP: server stopped");
    }
    stats.running = 0;
    stats.active = 0;
    stats.speed_mbps = 0.0;
    publish_snapshot();
}

int ftp_server_running(void)
{
    return listen_fd >= 0;
}

void ftp_server_set_options(const HttpOptions *new_options)
{
    if (!new_options)
        return;
    pthread_mutex_lock(&state_lock);
    pending_options = *new_options;
    pending_options.username[HTTP_CRED_MAX - 1] = '\0';
    pending_options.pass_salt[HTTP_SALT_MAX - 1] = '\0';
    pending_options.pass_hash[HTTP_HASH_MAX - 1] = '\0';
    options_dirty = 1;
    pthread_mutex_unlock(&state_lock);
    if (!threaded && listen_fd < 0)
        apply_pending_options();           /* servidor parado: vale ja */
}

void ftp_server_get_stats(HttpStats *out)
{
    if (!out)
        return;
    pthread_mutex_lock(&state_lock);
    *out = snap_stats;
    pthread_mutex_unlock(&state_lock);
}

size_t ftp_server_get_clients(HttpClientInfo *out, size_t max)
{
    pthread_mutex_lock(&state_lock);
    size_t n = snap_client_count < max ? snap_client_count : max;
    memcpy(out, snap_clients, n * sizeof(out[0]));
    pthread_mutex_unlock(&state_lock);
    return n;
}

size_t ftp_server_log_count(void)
{
    pthread_mutex_lock(&state_lock);
    size_t n = log_total < HTTP_LOG_MAX ? log_total : HTTP_LOG_MAX;
    pthread_mutex_unlock(&state_lock);
    return n;
}

int ftp_server_log_get(size_t newest_index, HttpLogEntry *out)
{
    int ok = 0;
    pthread_mutex_lock(&state_lock);
    size_t count = log_total < HTTP_LOG_MAX ? log_total : HTTP_LOG_MAX;
    if (out && newest_index < count) {
        *out = log_ring[(log_total - 1 - newest_index) % HTTP_LOG_MAX];
        ok = 1;
    }
    pthread_mutex_unlock(&state_lock);
    return ok;
}

void ftp_server_log_clear(void)
{
    pthread_mutex_lock(&state_lock);
    log_total = 0;
    memset(log_ring, 0, sizeof(log_ring));
    pthread_mutex_unlock(&state_lock);
}
