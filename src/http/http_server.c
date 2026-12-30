#include "http/http_server.h"
#include "filesystem/local_fs.h"
#include "xsdk/log.h"
#include "xsdk/kernel.h"
#include "xsdk/net.h"
#include "xsdk/thread.h"

#include <ctype.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <fcntl.h>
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

#define REQ_MAX 8192
#define HDR_MAX 1536
#define PATH_MAX_HTTP 512
#define FS_PATH_MAX (HTTP_ROOT_MAX + PATH_MAX_HTTP + 2)
#define CHUNK 65536                  /* um fwrite/fread/recv/send de 64 KB */
#define THREAD_BUDGET_MS 20          /* fatia por cliente na thread propria */
#define FALLBACK_BUDGET_MS 8         /* fatia por frame no recuo (sem thread) */
#define BLOCKING_TIMEOUT_MS 30       /* recv/send bloqueantes durante o corpo */
#define SERVER_HW_THREAD 2           /* outro nucleo, longe da thread que desenha */
#define READ_TIMEOUT_S 10
#define XFER_TIMEOUT_S 30
#define DRAIN_MAX (64ULL * 1024 * 1024)
#define SOCKET_BUFFER (255 * 1024)  /* maximo do SO_RCVBUF/SO_SNDBUF no XAM */
#define MAX_CLIENTS_PER_IP 6         /* um IP nao ocupa todas as vagas (navegador abre ate 6) */
#define UPLOAD_RESERVE_BYTES (64ULL * 1024 * 1024)  /* upload nunca enche o disco */
#define MAX_UPLOAD_BYTES (1ULL << 60)
#define AUTH_FAIL_LIMIT 5            /* tentativas erradas ... */
#define AUTH_FAIL_WINDOW_S 120       /* ... dentro desta janela ... */
#define AUTH_LOCK_S 300              /* ... bloqueiam o IP por este tempo */
#define PASSWORD_ROUNDS 256
#define MAX_UPLOADS 3
#define RING_BYTES (8u * 1024u * 1024u)      /* buffer entre a rede e o disco, por upload */
#define WRITE_CHUNK (256u * 1024u)           /* gravacao em blocos de 256 KB */
#define FSYNC_BYTES (2u * 1024u * 1024u)     /* descarrega o disco a cada 2 MB: velocidade real */
#define UPLOAD_IDLE_S 60                     /* upload sem dados nem gravacao por tanto tempo e abortado */
#define KEEPALIVE_S 4                        /* "102 Processing" enquanto grava o final */
#define FATX_NAME_MAX 42                     /* limite de nome no hdd: (FATX) */

typedef enum { C_FREE = 0, C_READ, C_RECV, C_SEND } ClientState;

typedef struct {
    ClientState state;
    int fd;
    char ip[16];
    time_t last_progress;

    char req[REQ_MAX + 1];
    size_t req_len;

    char method[8];
    char path[96];
    int status;
    int is_head;
    int is_put;

    char hdr[HDR_MAX];
    size_t hdr_len, hdr_off;

    /* resposta: corpo em memoria ou arquivo */
    char *mem;
    size_t mem_len, mem_off;
    FILE *file;
    unsigned long long file_remaining;
    unsigned char buf[CHUNK];
    size_t buf_len, buf_off;

    /* upload (PUT) */
    struct Upload *up;           /* buffer + arquivo, gravados por outra thread */
    char up_id[32];              /* id enviado pela pagina (progresso real) */
    unsigned long long body_remaining;
    int after_status;
    char after_text[96];
    char after_extra[160];

    unsigned long long done;     /* bytes do arquivo (envio ou recebimento) */
    unsigned long long total;

    struct timeval win_start;
    unsigned long long win_bytes;
    double speed_mbps;

    int blocking;                /* socket em modo bloqueante (corpo) */
    int finishing;               /* upload recebido, gravando no disco */
    uint64_t t0_us;              /* inicio da transferencia */
    unsigned io_calls;           /* diagnostico: chamadas recv/send */
    uint64_t disk_us;            /* diagnostico: tempo em fread/fwrite */

    /* upload: velocidade confirmada pelo disco e diagnostico */
    unsigned long long net_done; /* bytes recebidos da rede */
    unsigned eagain_count;       /* recv sem dados (cliente/rede lentos) */
    unsigned gap_events;         /* esperas > 100 ms por dados */
    uint64_t gap_max_us;
    unsigned long long ring_peak;
    unsigned long long last_written;
    time_t last_keepalive;
    int backpressure;            /* buffer cheio: disco e o gargalo */
    double ema_speed;            /* MB/s gravados, suavizado */
    uint64_t ema_t_us;
    unsigned long long ema_bytes;
    uint64_t up_disk_us, up_write_max_us, up_fsync_max_us;
} Client;

static int listen_fd = -1;
static Client clients[HTTP_MAX_CLIENTS];
static HttpStats stats;
static HttpOptions options = { "", "", "", 1, 0, 1 };
static HttpLogEntry log_ring[HTTP_LOG_MAX];
static size_t log_total;
static LocalFsListing dir_listing;   /* so a thread do servidor usa */
static unsigned ip_retry;

/* Thread do servidor + estado compartilhado com a interface.
 * A interface so le copias (snapshots) sob state_lock, que e segurado por
 * instantes: nunca espera disco nem rede. */
static pthread_t server_thread;
static int threaded;                  /* 1 = thread propria rodando */
static int thread_stop;               /* acessado so por __atomic_* */
static unsigned activity;             /* sobe a cada byte/evento: detecta progresso */
static unsigned budget_ms = FALLBACK_BUDGET_MS;
static pthread_mutex_t state_lock = PTHREAD_MUTEX_INITIALIZER;
static HttpStats snap_stats;
static HttpClientInfo snap_clients[HTTP_MAX_CLIENTS];
static size_t snap_client_count;
static HttpOptions pending_options = { "", "", "", 1, 0, 1 };
static int options_dirty;
static unsigned cred_generation = 1;  /* sobe quando usuario/senha mudam */

static void publish_snapshot(void);

static uint64_t now_us(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000000ULL + (uint64_t)tv.tv_usec;
}

/* ------------------------------------------------------------------ */
/* uploads: a rede escreve num buffer, outra thread grava no disco     */
/* ------------------------------------------------------------------ */

/* A thread do servidor nunca espera o disco: se o disco (USB, HD) fica lento
 * ou da uma pausa, o buffer absorve e a janela TCP nao fecha. So quando o
 * buffer enche a rede e freada (controle de fluxo normal do TCP). */
typedef struct Upload {
    int in_use;                      /* vaga ocupada (sob up_lock) */
    int file_open;
    FILE *file;
    char path[FS_PATH_MAX];          /* nome final */
    char tmp[FS_PATH_MAX];           /* nome ".part" enquanto grava */
    int use_tmp;
    uint8_t *ring;
    uint64_t total;
    /* sob up_lock */
    uint64_t pushed;                 /* bytes colocados no buffer pela rede */
    uint64_t written;                /* bytes ja entregues ao disco */
    uint64_t synced;                 /* bytes ja descarregados (fsync) */
    int closing;                     /* a rede terminou de enviar */
    int abort_flag;                  /* cliente sumiu: descarta */
    int orphan;                      /* ninguem mais espera pelo resultado */
    int released;                    /* gravador terminou com arquivo e buffer */
    int result;                      /* 1 = ok, -1 = falhou */
    int err;
    uint64_t disk_us, write_max_us, fsync_max_us;
} Upload;

static Upload uploads[MAX_UPLOADS];
static pthread_mutex_t up_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t writer_thread;
static int writer_threaded;          /* so a thread da interface mexe */
static int writer_stop;              /* __atomic_* */
#ifdef HTTP_TEST_SLOW_DISK
unsigned http_test_disk_kbps;        /* testes: simula disco lento */
#endif

static void upload_clear_locked(Upload *u, uint8_t **ring_out)
{
    *ring_out = u->ring;
    memset(u, 0, sizeof(*u));
}

static Upload *upload_alloc(void)
{
    uint8_t *ring = malloc(RING_BYTES);
    if (!ring)
        return NULL;
    Upload *found = NULL;
    pthread_mutex_lock(&up_lock);
    for (size_t i = 0; i < MAX_UPLOADS; i++) {
        if (!uploads[i].in_use) {
            found = &uploads[i];
            memset(found, 0, sizeof(*found));
            found->in_use = 1;
            found->ring = ring;
            break;
        }
    }
    pthread_mutex_unlock(&up_lock);
    if (!found)
        free(ring);
    return found;
}

/* Resultado ja entregue ao cliente: libera a vaga. */
static void upload_free(Upload *u)
{
    uint8_t *ring = NULL;
    pthread_mutex_lock(&up_lock);
    upload_clear_locked(u, &ring);
    pthread_mutex_unlock(&up_lock);
    free(ring);
}

/* Cliente sumiu antes do fim: o gravador descarta e apaga o parcial. */
static void upload_orphan(Upload *u)
{
    uint8_t *ring = NULL;
    pthread_mutex_lock(&up_lock);
    u->abort_flag = 1;
    u->orphan = 1;
    if (u->released)
        upload_clear_locked(u, &ring);
    pthread_mutex_unlock(&up_lock);
    free(ring);
}

static int upload_path_busy(const char *path)
{
    int busy = 0;
    pthread_mutex_lock(&up_lock);
    for (size_t i = 0; i < MAX_UPLOADS; i++)
        if (uploads[i].in_use && strcmp(uploads[i].path, path) == 0)
            busy = 1;
    pthread_mutex_unlock(&up_lock);
    return busy;
}

/* Fecha o arquivo (fsync + rename, ou apaga se falhou) e publica o resultado. */
static void upload_close_file(Upload *u, int ok)
{
    int good = ok, err = 0;
    uint64_t t = now_us();
    if (good && fflush(u->file) != 0) { good = 0; err = errno; }
    if (good)
        (void)fsync(fileno(u->file));
    if (fclose(u->file) != 0 && good) { good = 0; err = errno; }
    u->file = NULL;
    if (good && u->use_tmp && rename(u->tmp, u->path) != 0) {
        good = 0;
        err = errno;
    }
    if (!good)
        (void)unlink(u->use_tmp ? u->tmp : u->path);   /* parcial nunca fica */
    uint64_t dt = now_us() - t;

    uint8_t *ring = NULL;
    pthread_mutex_lock(&up_lock);
    u->disk_us += dt;
    if (dt > u->fsync_max_us)
        u->fsync_max_us = dt;
    u->result = good ? 1 : -1;
    u->err = err;
    u->released = 1;
    if (u->orphan)
        upload_clear_locked(u, &ring);
    pthread_mutex_unlock(&up_lock);
    free(ring);
}

/* Um passo do gravador; 1 se fez algo. */
static int writer_step(void)
{
    int worked = 0;
    for (size_t i = 0; i < MAX_UPLOADS; i++) {
        Upload *u = &uploads[i];
        pthread_mutex_lock(&up_lock);
        int active = u->in_use && u->file_open && !u->released;
        uint64_t pushed = u->pushed, written = u->written, synced = u->synced;
        int closing = u->closing, aborting = u->abort_flag;
        pthread_mutex_unlock(&up_lock);
        if (!active)
            continue;

        if (aborting) {
            upload_close_file(u, 0);
            worked = 1;
        } else if (pushed > written) {
            size_t off = (size_t)(written % RING_BYTES);
            uint64_t avail = pushed - written;
            size_t n = avail < WRITE_CHUNK ? (size_t)avail : WRITE_CHUNK;
            if (n > RING_BYTES - off)
                n = RING_BYTES - off;
            uint64_t t = now_us();
            size_t w = fwrite(u->ring + off, 1, n, u->file);
            uint64_t dt = now_us() - t;
#ifdef HTTP_TEST_SLOW_DISK
            if (http_test_disk_kbps)
                usleep((useconds_t)((uint64_t)n * 1000000ULL / ((uint64_t)http_test_disk_kbps * 1024ULL)));
#endif
            if (w != n) {
                xsdk_log_write("HTTP: write failed on %s: %d", u->path, errno);
                int e = errno;
                upload_close_file(u, 0);
                pthread_mutex_lock(&up_lock);
                u->err = e;
                pthread_mutex_unlock(&up_lock);
                worked = 1;
                continue;
            }
            written += n;
            pthread_mutex_lock(&up_lock);
            u->written = written;
            u->disk_us += dt;
            if (dt > u->write_max_us)
                u->write_max_us = dt;
            pthread_mutex_unlock(&up_lock);
            if (written - synced >= FSYNC_BYTES) {
                t = now_us();
                (void)fflush(u->file);
                (void)fsync(fileno(u->file));
                dt = now_us() - t;
                pthread_mutex_lock(&up_lock);
                u->synced = written;
                u->disk_us += dt;
                if (dt > u->fsync_max_us)
                    u->fsync_max_us = dt;
                pthread_mutex_unlock(&up_lock);
            }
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

/* ------------------------------------------------------------------ */
/* utilitarios                                                         */
/* ------------------------------------------------------------------ */

static void set_error(char *error, size_t size, const char *message)
{
    if (error && size)
        snprintf(error, size, "%s", message);
}

static const char *tx(const char *en, const char *pt)
{
    return options.lang_pt ? pt : en;
}

/* O XSDK nao declara inet_ntoa: o IPv4 e formatado manualmente. */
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

static void log_add(const Client *c, int aborted)
{
    HttpLogEntry entry;
    memset(&entry, 0, sizeof(entry));
    format_time(entry.time);
    snprintf(entry.ip, sizeof(entry.ip), "%s", c->ip);
    snprintf(entry.method, sizeof(entry.method), "%s", c->method);
    snprintf(entry.path, sizeof(entry.path), "%s", c->path);
    entry.status = c->status ? c->status : 499;
    entry.bytes = c->done;
    entry.aborted = aborted;
    entry.seconds = c->t0_us ? (double)(now_us() - c->t0_us) / 1e6 : 0.0;
    entry.avg_mbps = entry.seconds > 0.05 ? (double)c->done / entry.seconds / 1048576.0 : 0.0;

    pthread_mutex_lock(&state_lock);
    log_ring[log_total % HTTP_LOG_MAX] = entry;
    log_total++;
    pthread_mutex_unlock(&state_lock);
    stats.total_requests++;

    xsdk_log_write("HTTP: %s %s %s -> %d (%llu bytes, %.1f s, %.2f MB/s)%s", c->ip,
                   c->method, c->path, entry.status, c->done, entry.seconds,
                   entry.avg_mbps, aborted ? " ABORTED" : "");
    if (c->is_put && c->net_done >= (1ULL << 20)) {          /* onde o tempo foi (upload) */
        double disk_s = (double)c->up_disk_us / 1e6;
        xsdk_log_write("HTTP: upload %s: net %.1f MB, disk %.1f MB in %.1f s | recv %u calls, "
                       "no-data %u x30ms, waits>100ms %u (max %.0f ms) | disk busy %.1f s (%.2f MB/s), "
                       "slowest write %.0f ms, slowest fsync %.0f ms | buffer peak %llu KB",
                       c->path, (double)c->net_done / 1048576.0, (double)c->done / 1048576.0,
                       entry.seconds, c->io_calls, c->eagain_count, c->gap_events,
                       (double)c->gap_max_us / 1000.0, disk_s,
                       disk_s > 0.0 ? (double)c->done / disk_s / 1048576.0 : 0.0,
                       (double)c->up_write_max_us / 1000.0, (double)c->up_fsync_max_us / 1000.0,
                       c->ring_peak / 1024ULL);
    } else if (c->done >= (1ULL << 20) && c->io_calls > 0) {  /* onde o tempo foi (download) */
        xsdk_log_write("HTTP: io %s: %u calls, %llu B/call, disk %.2f s of %.2f s, %s mode",
                       c->path, c->io_calls, c->done / c->io_calls,
                       (double)c->disk_us / 1e6, entry.seconds,
                       c->blocking ? "blocking" : "non-blocking");
    }
}

/* Copia do gravador os totais de disco (para o log e o monitor). */
static void upload_snapshot_stats(Client *c, const Upload *u)
{
    pthread_mutex_lock(&up_lock);
    c->done = u->written;
    c->up_disk_us = u->disk_us;
    c->up_write_max_us = u->write_max_us;
    c->up_fsync_max_us = u->fsync_max_us;
    pthread_mutex_unlock(&up_lock);
}

static void client_close(Client *c, int aborted)
{
    if (c->state == C_FREE)
        return;
    if (c->up) {                       /* upload interrompido: o gravador apaga o parcial */
        upload_snapshot_stats(c, c->up);
        upload_orphan(c->up);
        c->up = NULL;
    }
    if (c->method[0])
        log_add(c, aborted);
    if (c->fd >= 0)
        close(c->fd);
    if (c->file)
        fclose(c->file);
    free(c->mem);
    memset(c, 0, sizeof(*c));
    c->fd = -1;
}

/* ------------------------------------------------------------------ */
/* buffer dinamico                                                     */
/* ------------------------------------------------------------------ */

typedef struct { char *p; size_t len, cap; int failed; } Buf;

static void buf_add(Buf *b, const char *fmt, ...)
{
    if (b->failed)
        return;
    for (;;) {
        va_list ap;
        va_start(ap, fmt);
        int n = vsnprintf(b->p ? b->p + b->len : NULL, b->cap - b->len, fmt, ap);
        va_end(ap);
        if (n < 0) { b->failed = 1; return; }
        if (b->p && (size_t)n < b->cap - b->len) { b->len += (size_t)n; return; }
        size_t need = b->len + (size_t)n + 1;
        size_t cap = b->cap ? b->cap : 4096;
        while (cap < need)
            cap *= 2;
        char *p = realloc(b->p, cap);
        if (!p) { b->failed = 1; return; }
        b->p = p;
        b->cap = cap;
    }
}

static void html_escape(Buf *b, const char *s)
{
    for (; *s; s++) {
        switch (*s) {
            case '&': buf_add(b, "&amp;"); break;
            case '<': buf_add(b, "&lt;"); break;
            case '>': buf_add(b, "&gt;"); break;
            case '"': buf_add(b, "&quot;"); break;
            case '\'': buf_add(b, "&#39;"); break;
            default:  buf_add(b, "%c", *s); break;
        }
    }
}

static void url_encode(Buf *b, const char *s)
{
    for (; *s; s++) {
        unsigned char ch = (unsigned char)*s;
        if (isalnum(ch) || ch == '-' || ch == '_' || ch == '.' || ch == '~')
            buf_add(b, "%c", ch);
        else
            buf_add(b, "%%%02X", ch);
    }
}

/* ------------------------------------------------------------------ */
/* resposta                                                            */
/* ------------------------------------------------------------------ */

static const char *status_text(int code)
{
    switch (code) {
        case 200: return "OK";
        case 201: return "Created";
        case 206: return "Partial Content";
        case 301: return "Moved Permanently";
        case 303: return "See Other";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 409: return "Conflict";
        case 411: return "Length Required";
        case 414: return "URI Too Long";
        case 416: return "Range Not Satisfiable";
        case 429: return "Too Many Requests";
        case 503: return "Service Unavailable";
        case 507: return "Insufficient Storage";
        default:  return "Internal Server Error";
    }
}

/* Durante o corpo de uma transferencia o socket fica bloqueante com timeout
 * curto: e o padrao do laco do FTP, que chega a ~10 MB/s no console. */
static void client_set_blocking(Client *c, int on)
{
    if (!threaded || c->blocking == on)
        return;
    int flags = fcntl(c->fd, F_GETFL);
    if (flags >= 0)
        (void)fcntl(c->fd, F_SETFL, on ? (flags & ~O_NONBLOCK) : (flags | O_NONBLOCK));
    struct timeval timeout = { 0, BLOCKING_TIMEOUT_MS * 1000 };
    (void)setsockopt(c->fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    (void)setsockopt(c->fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    c->blocking = on;
}

static void start_response(Client *c, int status, const char *ctype,
                           unsigned long long length, const char *extra)
{
    c->status = status;
    if (!c->t0_us)
        c->t0_us = now_us();      /* o upload ja marcou o inicio no PUT */
    c->hdr_len = (size_t)snprintf(c->hdr, sizeof(c->hdr),
        "HTTP/1.1 %d %s\r\n"
        "Server: AboboraFileServer\r\n"
        "Connection: close\r\n"
        "Cache-Control: no-store\r\n"
        "X-Content-Type-Options: nosniff\r\n"
        "X-Frame-Options: DENY\r\n"
        "Referrer-Policy: same-origin\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %llu\r\n"
        "%s\r\n",
        status, status_text(status), ctype, length, extra ? extra : "");
    if (c->hdr_len >= sizeof(c->hdr))
        c->hdr_len = sizeof(c->hdr) - 1;
    c->hdr_off = 0;
    c->state = C_SEND;
    c->last_progress = time(NULL);
    c->win_start.tv_sec = 0;
    client_set_blocking(c, 1);
}

static void respond_mem(Client *c, int status, const char *ctype,
                        char *body, size_t len, const char *extra)
{
    start_response(c, status, ctype, len, extra);
    if (c->is_head) {
        free(body);
        return;
    }
    c->mem = body;
    c->mem_len = len;
    c->mem_off = 0;
}

static void respond_text(Client *c, int status, const char *text, const char *extra)
{
    size_t len = strlen(text);
    char *body = malloc(len + 1);
    if (body)
        memcpy(body, text, len + 1);
    else
        len = 0;
    respond_mem(c, status, "text/plain; charset=utf-8", body, len, extra);
}

static void respond_error(Client *c, int status, const char *extra)
{
    char *body = malloc(200);
    size_t len = 0;
    if (body)
        len = (size_t)snprintf(body, 200,
            "<html><body style='font-family:sans-serif;background:#0b121c;color:#dbe6f3'>"
            "<h1>%d %s</h1></body></html>", status, status_text(status));
    respond_mem(c, status, "text/html; charset=utf-8", body, len, extra);
}

/* ------------------------------------------------------------------ */
/* caminho, MIME, cabecalhos, Range, login                             */
/* ------------------------------------------------------------------ */

static int hex_val(int ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

/* Decodifica e valida. 0 ok, -1 invalido/inseguro. */
static int decode_path(const char *in, char *out, size_t size)
{
    size_t n = 0;
    for (; *in && *in != '?' && *in != '#'; in++) {
        int ch = (unsigned char)*in;
        if (ch == '%') {
            int hi = hex_val((unsigned char)in[1]);
            int lo = hi < 0 ? -1 : hex_val((unsigned char)in[2]);
            if (hi < 0 || lo < 0)
                return -1;
            ch = hi * 16 + lo;
            in += 2;
        }
        if (ch == 0 || ch == '\\' || ch == ':' || ch < 0x20)
            return -1;
        if (n + 1 >= size)
            return -1;
        out[n++] = (char)ch;
    }
    out[n] = '\0';
    if (out[0] != '/')
        return -1;

    const char *seg = out;
    while (*seg) {
        while (*seg == '/') seg++;
        const char *end = seg;
        while (*end && *end != '/') end++;
        size_t len = (size_t)(end - seg);
        if ((len == 1 && seg[0] == '.') || (len == 2 && seg[0] == '.' && seg[1] == '.'))
            return -1;
        seg = end;
    }
    return 0;
}

static const char *mime_for(const char *name)
{
    static const struct { const char *ext, *mime; } table[] = {
        { "html", "text/html; charset=utf-8" }, { "htm", "text/html; charset=utf-8" },
        { "txt", "text/plain; charset=utf-8" }, { "log", "text/plain; charset=utf-8" },
        { "css", "text/css" }, { "js", "application/javascript" },
        { "json", "application/json" }, { "xml", "application/xml" },
        { "png", "image/png" }, { "jpg", "image/jpeg" }, { "jpeg", "image/jpeg" },
        { "gif", "image/gif" }, { "bmp", "image/bmp" }, { "ico", "image/x-icon" },
        { "mp3", "audio/mpeg" }, { "ogg", "audio/ogg" }, { "wav", "audio/wav" },
        { "mp4", "video/mp4" }, { "webm", "video/webm" }, { "mkv", "video/x-matroska" },
        { "pdf", "application/pdf" }, { "zip", "application/zip" },
        { "svg", "image/svg+xml" }, { "xhtml", "application/xhtml+xml" },
    };
    const char *dot = strrchr(name, '.');
    if (dot) {
        for (size_t i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
            const char *a = dot + 1, *b = table[i].ext;
            while (*a && *b && tolower((unsigned char)*a) == *b) { a++; b++; }
            if (!*a && !*b)
                return table[i].mime;
        }
    }
    return "application/octet-stream";
}

/* Conteudo que o navegador executaria na origem do servidor (XSS armazenado
 * via upload): sempre entregue como download, nunca renderizado. */
static int is_active_mime(const char *mime)
{
    return strstr(mime, "html") || strstr(mime, "javascript") ||
           strstr(mime, "xml") || strstr(mime, "svg");
}

static const char *icon_for(const char *name, int is_dir)
{
    if (is_dir)
        return "\xF0\x9F\x93\x81";                       /* pasta */
    const char *dot = strrchr(name, '.');
    if (dot) {
        const char *m = mime_for(name);
        if (!strncmp(m, "image/", 6)) return "\xF0\x9F\x96\xBC";
        if (!strncmp(m, "audio/", 6)) return "\xF0\x9F\x8E\xB5";
        if (!strncmp(m, "video/", 6)) return "\xF0\x9F\x8E\xAC";
        if (!strcmp(m, "application/zip")) return "\xF0\x9F\x93\xA6";
        if (!strncmp(m, "text/", 5)) return "\xF0\x9F\x93\x9D";
    }
    return "\xF0\x9F\x93\x84";                           /* arquivo */
}

static int lower_eq(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i]))
            return 0;
    return 1;
}

/* Copia o valor do cabecalho `name` (sem ':') para out. 1 se achou. */
static int find_header(const char *req, const char *name, char *out, size_t size)
{
    size_t nlen = strlen(name);
    const char *line = strstr(req, "\r\n");
    while (line) {
        line += 2;
        if (lower_eq(line, name, nlen) && line[nlen] == ':') {
            const char *v = line + nlen + 1;
            while (*v == ' ' || *v == '\t') v++;
            size_t n = strcspn(v, "\r\n");
            if (n >= size) n = size - 1;
            memcpy(out, v, n);
            out[n] = '\0';
            return 1;
        }
        line = strstr(line, "\r\n");
    }
    return 0;
}

/* 0 = sem Range valido (envia tudo), 1 = ok, -1 = insatisfazivel */
static int parse_range(const char *req, unsigned long long size,
                       unsigned long long *start, unsigned long long *end)
{
    char value[96];
    if (!find_header(req, "Range", value, sizeof(value)))
        return 0;
    if (!lower_eq(value, "bytes=", 6))
        return 0;
    const char *p = value + 6;
    char *stop = NULL;

    if (*p == '-') {
        unsigned long long n = strtoull(p + 1, &stop, 10);
        if (stop == p + 1 || n == 0 || size == 0)
            return -1;
        if (n > size) n = size;
        *start = size - n;
        *end = size - 1;
        return 1;
    }

    unsigned long long a = strtoull(p, &stop, 10);
    if (stop == p || *stop != '-')
        return 0;
    p = stop + 1;
    unsigned long long b = size ? size - 1 : 0;
    if (*p >= '0' && *p <= '9') {
        b = strtoull(p, NULL, 10);
        if (b >= size) b = size ? size - 1 : 0;
    }
    if (size == 0 || a >= size || a > b)
        return -1;
    *start = a;
    *end = b;
    return 1;
}

static int base64_decode(const char *in, char *out, size_t size)
{
    static const char tbl[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t n = 0;
    unsigned acc = 0;
    int bits = 0;
    for (; *in && *in != '='; in++) {
        const char *p = strchr(tbl, *in);
        if (!p || !*in)
            return -1;
        acc = (acc << 6) | (unsigned)(p - tbl);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (n + 1 >= size)
                return -1;
            out[n++] = (char)((acc >> bits) & 0xFF);
        }
    }
    out[n] = '\0';
    return (int)n;
}

/* ------------------------------------------------------------------ */
/* senha: SHA-256 salgado e iterado (a senha em si nunca e guardada)   */
/* ------------------------------------------------------------------ */

static const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

#define ROR32(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha256_block(uint32_t h[8], const uint8_t *p)
{
    uint32_t w[64];
    for (int i = 0; i < 16; i++)
        w[i] = ((uint32_t)p[i * 4] << 24) | ((uint32_t)p[i * 4 + 1] << 16) |
               ((uint32_t)p[i * 4 + 2] << 8) | (uint32_t)p[i * 4 + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ROR32(w[i - 15], 7) ^ ROR32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ROR32(w[i - 2], 17) ^ ROR32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = ROR32(e, 6) ^ ROR32(e, 11) ^ ROR32(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = hh + S1 + ch + K256[i] + w[i];
        uint32_t S0 = ROR32(a, 2) ^ ROR32(a, 13) ^ ROR32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

static void sha256(const uint8_t *data, size_t len, uint8_t out[32])
{
    uint32_t h[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                      0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    size_t i = 0;
    for (; i + 64 <= len; i += 64)
        sha256_block(h, data + i);

    uint8_t tail[128];
    size_t tail_len = len - i;
    memcpy(tail, data + i, tail_len);
    tail[tail_len++] = 0x80;
    size_t total = tail_len + 8 <= 64 ? 64 : 128;
    memset(tail + tail_len, 0, total - tail_len);
    uint64_t bits = (uint64_t)len * 8;
    for (int k = 0; k < 8; k++)
        tail[total - 1 - (size_t)k] = (uint8_t)(bits >> (8 * k));
    for (size_t k = 0; k < total; k += 64)
        sha256_block(h, tail + k);

    for (int k = 0; k < 8; k++) {
        out[k * 4] = (uint8_t)(h[k] >> 24);
        out[k * 4 + 1] = (uint8_t)(h[k] >> 16);
        out[k * 4 + 2] = (uint8_t)(h[k] >> 8);
        out[k * 4 + 3] = (uint8_t)h[k];
    }
}

void http_server_hash_password(const char *salt, const char *password,
                               char out_hex[HTTP_HASH_MAX])
{
    uint8_t msg[HTTP_SALT_MAX + 1 + HTTP_CRED_MAX];
    uint8_t buf[32 + sizeof(msg)];
    uint8_t digest[32];
    size_t sl = strnlen(salt, HTTP_SALT_MAX - 1);
    size_t pl = strnlen(password, HTTP_CRED_MAX - 1);
    size_t n = 0;
    memcpy(msg, salt, sl); n += sl;
    msg[n++] = 0;
    memcpy(msg + n, password, pl); n += pl;

    sha256(msg, n, digest);
    for (int r = 1; r < PASSWORD_ROUNDS; r++) {
        memcpy(buf, digest, 32);
        memcpy(buf + 32, msg, n);
        sha256(buf, 32 + n, digest);
    }
    for (int k = 0; k < 32; k++)
        snprintf(out_hex + k * 2, 3, "%02x", digest[k]);
}

/* ------------------------------------------------------------------ */
/* login (HTTP Basic) com bloqueio de forca bruta                      */
/* ------------------------------------------------------------------ */

typedef struct {
    char ip[16];
    unsigned fails;
    time_t window_start;
    time_t locked_until;
} FailEntry;

static FailEntry fail_table[16];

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

static int ct_equal(const char *a, const char *b, size_t n)
{
    unsigned diff = 0;
    for (size_t i = 0; i < n; i++)
        diff |= (unsigned char)(a[i] ^ b[i]);
    return diff == 0;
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
/* sessoes (cookie): o F5 nao pede login de novo enquanto a sessao valer */
/* ------------------------------------------------------------------ */

#define SESSION_MAX 16
#define SESSION_TTL_S (7 * 24 * 3600)
#define COOKIE_NAME "afs"

typedef struct {
    char token[33];                  /* 128 bits aleatorios em hex */
    time_t expires;
    unsigned generation;             /* troca de usuario/senha invalida */
} Session;

static Session sessions[SESSION_MAX];

static void session_create(char out[33])
{
    time_t now = time(NULL);
    Session *slot = &sessions[0];
    for (size_t i = 0; i < SESSION_MAX; i++) {
        if (!sessions[i].token[0] || sessions[i].expires <= now) {
            slot = &sessions[i];
            break;
        }
        if (sessions[i].expires < slot->expires)
            slot = &sessions[i];
    }
    uint8_t raw[16];
    XeCryptRandom(raw, sizeof(raw));
    for (size_t k = 0; k < sizeof(raw); k++)
        snprintf(slot->token + k * 2, 3, "%02x", raw[k]);
    slot->expires = now + SESSION_TTL_S;
    slot->generation = cred_generation;
    memcpy(out, slot->token, 33);
}

static int session_valid(const char *token)
{
    if (strlen(token) != 32)
        return 0;
    time_t now = time(NULL);
    for (size_t i = 0; i < SESSION_MAX; i++) {
        const Session *e = &sessions[i];
        if (e->token[0] && e->expires > now && e->generation == cred_generation &&
            ct_equal(e->token, token, 32))
            return 1;
    }
    return 0;
}

static void session_destroy(const char *token)
{
    for (size_t i = 0; i < SESSION_MAX; i++)
        if (sessions[i].token[0] && ct_equal(sessions[i].token, token, 32))
            memset(&sessions[i], 0, sizeof(sessions[i]));
}

/* Le o token do cookie "afs=..."; 1 se achou um token com formato valido. */
static int cookie_token(const Client *c, char out[33])
{
    char cookie[512];
    if (!find_header(c->req, "Cookie", cookie, sizeof(cookie)))
        return 0;
    const char *p = cookie;
    while ((p = strstr(p, COOKIE_NAME "=")) != NULL) {
        if (p == cookie || p[-1] == ' ' || p[-1] == ';') {
            p += strlen(COOKIE_NAME "=");
            size_t n = 0;
            while (n < 32 && isxdigit((unsigned char)p[n]))
                n++;
            if (n == 32) {
                memcpy(out, p, 32);
                out[32] = '\0';
                return 1;
            }
            return 0;
        }
        p++;
    }
    return 0;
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
        xsdk_log_write("HTTP: %s blocked for %d s after failed logins", ip, AUTH_LOCK_S);
    }
}

/* 1 = liberado, 0 = negado, -1 = IP bloqueado por tentativas erradas */
static int check_auth(const Client *c)
{
    if (auth_locked(c->ip))
        return -1;
    if (!options.username[0])
        return 1;

    char token[33];
    if (cookie_token(c, token) && session_valid(token))
        return 1;                          /* sessao do navegador */

    char value[200], decoded[96];
    if (!find_header(c->req, "Authorization", value, sizeof(value)))
        return 0;                          /* so pede o login: nao conta como erro */

    int ok = 0;
    if (lower_eq(value, "Basic ", 6)) {
        int n = base64_decode(value + 6, decoded, sizeof(decoded));
        char *colon = n > 0 ? memchr(decoded, ':', (size_t)n) : NULL;
        if (colon) {
            *colon = '\0';
            ok = credentials_match(decoded, colon + 1);
        }
    }
    if (ok) {
        auth_ok(c->ip);
        return 1;
    }
    auth_failed(c->ip);
    return 0;
}

/* Navegador abrindo uma pagina (sem Authorization): mostra a tela de login
 * em vez da janela nativa. curl, players e o JS da pagina recebem 401 normal. */
static int wants_login_page(const Client *c)
{
    char v[256];
    if (find_header(c->req, "Authorization", v, sizeof(v)))
        return 0;
    if (find_header(c->req, "X-AFS", v, sizeof(v)))
        return 0;
    if (!find_header(c->req, "Accept", v, sizeof(v)))
        return 0;
    return strstr(v, "text/html") != NULL;
}

static int str_ieq(const char *a, const char *b)
{
    size_t n = strlen(a);
    return n == strlen(b) && lower_eq(a, b, n);
}

/* Protecao contra DNS rebinding: sem login, so aceita acesso por IP ou
 * localhost (um site malicioso nao consegue usar um nome para chegar aqui). */
static int host_ok(const Client *c)
{
    if (options.username[0])
        return 1;
    char host[96];
    if (!find_header(c->req, "Host", host, sizeof(host)))
        return 1;
    char *colon = strrchr(host, ':');
    if (colon)
        *colon = '\0';
    if (str_ieq(host, "localhost"))
        return 1;
    int dots = 0;
    if (!host[0])
        return 0;
    for (const char *p = host; *p; p++) {
        if (*p == '.') dots++;
        else if (!isdigit((unsigned char)*p)) return 0;
    }
    return dots == 3;
}

/* Contra escrita vinda de outro site: o Origin, se existir, tem de ser o proprio servidor. */
static int origin_ok(const Client *c)
{
    char origin[160], host[96];
    if (!find_header(c->req, "Origin", origin, sizeof(origin)))
        return 1;
    if (!find_header(c->req, "Host", host, sizeof(host)))
        return 0;
    const char *authority = strstr(origin, "://");
    if (!authority)
        return 0;
    return str_ieq(authority + 3, host);
}

/* Pastas de configuracao dos apps Abobora: nunca servidas, listadas nem gravadas
 * (guardam hash de senha e servidores salvos). */
static int is_protected(const char *fs_path)
{
    static const char *const blocked[] = {
        "hdd:/AboboraFileServer", "hdd:/AboboraHTTP", "hdd:/AboboraFTP",
    };
    for (size_t i = 0; i < sizeof(blocked) / sizeof(blocked[0]); i++) {
        size_t n = strlen(blocked[i]);
        if (strlen(fs_path) >= n && lower_eq(fs_path, blocked[i], n) &&
            (fs_path[n] == '\0' || fs_path[n] == '/'))
            return 1;
    }
    return 0;
}

static int parse_content_length(const char *text, unsigned long long *out)
{
    if (!isdigit((unsigned char)*text))
        return 0;
    unsigned long long v = 0;
    for (; isdigit((unsigned char)*text); text++) {
        unsigned d = (unsigned)(*text - '0');
        if (v > (MAX_UPLOAD_BYTES - d) / 10)
            return 0;
        v = v * 10 + d;
    }
    while (*text == ' ' || *text == '\t')
        text++;
    if (*text)
        return 0;
    *out = v;
    return 1;
}

/* Cada segmento: ate 255 chars, sem espaco/ponto no fim nem espaco no comeco. */
static int valid_upload_name(const char *decoded)
{
    const char *seg = decoded;
    while (*seg) {
        while (*seg == '/') seg++;
        const char *end = seg;
        while (*end && *end != '/') end++;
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
/* pagina web                                                          */
/* ------------------------------------------------------------------ */

static const char PAGE_CSS[] =
    ":root{color-scheme:dark}*{box-sizing:border-box;-webkit-tap-highlight-color:transparent}"
    "html{-webkit-text-size-adjust:100%}"
    "body{margin:0;background:#0b121c;color:#dbe6f3;font:16px/1.45 -apple-system,Segoe UI,Roboto,Arial,sans-serif;"
    "padding:env(safe-area-inset-top) env(safe-area-inset-right) env(safe-area-inset-bottom) env(safe-area-inset-left)}"
    ".wrap{max-width:980px;margin:0 auto;padding:16px 12px 40px}.narrow{max-width:420px}"
    ".top{display:flex;align-items:center;justify-content:space-between;gap:12px;margin-bottom:14px}"
    "h1{margin:0;font-size:22px;line-height:1.2;color:#fff}h1 b{color:#45a7ff}"
    ".out{flex:none;color:#9fb1c6;border:1px solid #2b4263;border-radius:10px;padding:9px 14px;font-size:14px}"
    "a{color:#65b9ff;text-decoration:none}a:hover{text-decoration:underline}"
    ".crumbs{display:flex;align-items:center;gap:6px;overflow-x:auto;white-space:nowrap;background:#121c2a;"
    "border:1px solid #1e2c40;border-radius:12px;padding:12px 14px;margin-bottom:12px;-webkit-overflow-scrolling:touch}"
    ".crumbs span{color:#4b5f78}"
    ".list{background:#121c2a;border:1px solid #1e2c40;border-radius:12px;overflow:hidden}"
    ".hd,.row{display:grid;grid-template-columns:1fr 160px 100px;align-items:center;gap:8px;padding:0 14px}"
    ".hd{min-height:40px;font-size:12px;letter-spacing:.06em;text-transform:uppercase;color:#ffd166;background:#16233a}"
    ".hd .m{color:#7f93aa}.hd .s{color:#9fb1c6}"
    ".row{min-height:52px;padding-top:6px;padding-bottom:6px;color:inherit;border-top:1px solid #1b283b}"
    "a.row:hover,a.row:active{background:#16233a;text-decoration:none}"
    ".n{display:flex;align-items:center;gap:10px;min-width:0;color:#65b9ff;overflow-wrap:anywhere}"
    ".i{flex:none;width:26px;font-size:20px;text-align:center}"
    ".m{color:#7f93aa;font-size:13px;white-space:nowrap}"
    ".s{text-align:right;color:#9fb1c6;font-size:14px;white-space:nowrap}"
    ".card{background:#121c2a;border:1px solid #1e2c40;border-radius:12px;padding:16px;margin-bottom:12px}"
    ".drop{border:2px dashed #2b4263;text-align:center}.drop.on{border-color:#45a7ff;background:#15243a}"
    ".drop p{margin:4px 0 12px;color:#9fb1c6;font-size:14px}.mm{display:none}"
    ".btns{display:flex;flex-wrap:wrap;gap:8px;justify-content:center}"
    ".btn{display:inline-flex;align-items:center;justify-content:center;min-height:46px;background:#45a7ff;color:#04121f;"
    "font-weight:600;font-size:16px;padding:0 20px;border:0;border-radius:10px;cursor:pointer}"
    ".btn:hover{background:#7cc0ff;text-decoration:none}"
    ".u{display:flex;flex-wrap:wrap;gap:4px 12px;align-items:center;padding:8px 0;border-top:1px solid #1b283b;font-size:13px;text-align:left}"
    ".u .n{flex:1 1 200px;display:block;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;color:#dbe6f3}"
    ".u .s{flex:0 1 auto;color:#9fb1c6;white-space:normal;text-align:right;font-size:13px}"
    ".u i{display:block;flex:0 0 120px;height:6px;background:#1b283b;border-radius:3px;overflow:hidden}"
    ".u b{display:block;height:100%;width:0;background:#45a7ff}"
    ".u.ok .s{color:#56d69a}.u.bad .s{color:#ff6b6b}.u.warn .s{color:#ffd166}"
    ".rt{margin-left:8px;background:#45a7ff;color:#04121f;border:0;border-radius:6px;padding:4px 12px;"
    "font:inherit;font-weight:600;cursor:pointer}.rt:hover{background:#7cc0ff}"
    ".touch .rt{min-height:40px;padding:6px 16px}"
    ".note{color:#ffd166;background:#2a2412;border:1px solid #4a3f1c;border-radius:12px;padding:10px 14px;margin-bottom:12px;font-size:14px}"
    ".err{color:#ff8a8a;background:#2a1515;border:1px solid #4a2020;border-radius:10px;padding:10px 12px;margin:10px 0;font-size:14px}"
    "footer{color:#5d7189;font-size:12px;text-align:center;margin-top:18px}"
    "label.f{display:block;text-align:left;margin:12px 0 4px;color:#9fb1c6;font-size:14px}"
    "input.t{width:100%;min-height:48px;background:#0b121c;color:#fff;border:1px solid #2b4263;border-radius:10px;padding:0 12px;font-size:16px}"
    "input.t:focus{outline:2px solid #45a7ff;border-color:#45a7ff}"
    ".login{text-align:center}.login .btn{width:100%;margin-top:16px}"
    "@media(pointer:coarse){.dd{display:none}.mm{display:block}.drop{border-style:solid}}"
    ".touch .dd{display:none}.touch .mm{display:block}.touch .drop{border-style:solid}"
    "@media(max-width:640px){"
    "h1{font-size:19px}.wrap{padding:12px 10px 32px}.hd{display:none}"
    ".row{grid-template-columns:1fr auto;grid-template-areas:'n n' 'm s';row-gap:2px;padding:10px 14px}"
    ".row .n{grid-area:n;font-size:16px}.row .m{grid-area:m;padding-left:36px}.row .s{grid-area:s}"
    ".btns .btn{flex:1 1 100%}.u .s{flex:1 1 100%;text-align:left}.u i{flex:1 1 100%}}";

static const char PAGE_JS[] =
    "(function(){"
    "var touch=matchMedia('(pointer:coarse)').matches||(navigator.maxTouchPoints>0&&Math.min(screen.width,screen.height)<=820);"
    "if(touch)document.documentElement.className='touch';"
    "var base=location.pathname,q=[],busy=false,list=document.getElementById('ul');"
    "function fs(b){return b>=1048576?(b/1048576).toFixed(2)+' MB/s':(b/1024).toFixed(0)+' KB/s';}"
    "function ft(s){s=Math.round(s);var m=Math.floor(s/60);s%=60;return (m<10?'0':'')+m+':'+(s<10?'0':'')+s;}"
    "function rid(){return Math.random().toString(36).slice(2,10)+Date.now().toString(36);}"
    "function enc(p){return p.split('/').map(encodeURIComponent).join('/');}"
    "function clean(n){var o='',i,c;for(i=0;i<n.length;i++){c=n.charCodeAt(i);"
    "o+=(c<32||c==60||c==62||c==58||c==34||c==47||c==92||c==124||c==63||c==42)?'_':n.charAt(i);}"
    "return o.replace(/^ +| +$|[.]+$/g,'');}"
    "function row(name){var d=document.createElement('div');d.className='u';"
    "d.innerHTML='<span class=n></span><span class=s>'+T.w+'</span><i><b></b></i>';"
    "d.querySelector('.n').textContent=name;list.appendChild(d);return d;}"
    "function retry(it){it.row.className='u';it.row.querySelector('b').style.width='0';"
    "it.row.querySelector('.s').textContent=T.w;q.push(it);run();}"
    "function mark(it,cls,text){it.row.className='u '+cls;var s=it.row.querySelector('.s');s.textContent=text;"
    "if(cls=='bad'){var b=document.createElement('button');b.type='button';b.className='rt';b.textContent=T.rt;"
    "b.onclick=function(){retry(it);};s.appendChild(document.createTextNode(' '));s.appendChild(b);}}"
    "function ask(m,url,cb){var r=new XMLHttpRequest();r.open(m,url);r.setRequestHeader('X-AFS','1');"
    "r.onload=function(){cb(r.status,r.responseText);};r.onerror=function(){cb(0,'');};r.send();}"
    "function put(it){return new Promise(function(res){"
    "var url=base+enc(it.rel),id=rid(),t0=Date.now(),bar=it.row.querySelector('b'),st=it.row.querySelector('.s'),"
    "timer=null,polled=false,sent=false;"
    "ask('HEAD',url+'?probe=1',function(code){"
    "if(code==401){location.reload();return;}"
    "if(code==200){mark(it,'warn',T.x);return res();}"
    "var x=new XMLHttpRequest();x.open('PUT',url);x.setRequestHeader('X-AFS','1');x.setRequestHeader('X-Upload-Id',id);"
    "function stop(){if(timer){clearInterval(timer);timer=null;}}"
    "function poll(){ask('GET','/__progress?id='+id,function(c,t){"
    "if(c!=200)return;var j;try{j=JSON.parse(t);}catch(e){return;}"
    "if(j.st!='up')return;polled=true;"
    "var pc=j.t?Math.floor(j.d*100/j.t):0,tx=pc+'% - '+fs(j.sp)+' - '+ft(j.el);"
    "if(j.fin)tx+=' - '+T.g;"
    "else{if(j.eta>=0)tx+=' - '+T.l+' '+ft(j.eta);if(j.lim==2)tx+=' - '+T.dk;}"
    "bar.style.width=pc+'%';st.textContent=tx;});}"
    "timer=setInterval(poll,1000);"
    "x.upload.onprogress=function(e){if(!polled&&e.lengthComputable){var pc=Math.round(e.loaded*100/e.total);"
    "bar.style.width=pc+'%';st.textContent=pc+'%';}};"
    "x.upload.onload=function(){sent=true;};"
    "x.onload=function(){stop();var el=(Date.now()-t0)/1000;if(x.status==401){location.reload();return;}"
    "if(x.status==201){bar.style.width='100%';mark(it,'ok',T.d+' - '+ft(el)+' - '+fs(it.file.size/Math.max(el,0.001)));}"
    "else mark(it,'bad',x.responseText||(T.r+x.status));res();};"
    "x.onerror=function(){stop();st.textContent=T.v;var n=0;"
    "(function chk(){ask('GET','/__progress?id='+id,function(c,t){var j=null;try{j=JSON.parse(t);}catch(e){}"
    "if(j&&j.st=='up'&&n++<900){if(j.t)bar.style.width=Math.floor(j.d*100/j.t)+'%';setTimeout(chk,2000);return;}"
    "ask('HEAD',url+'?probe=1',function(code){if(code==200&&sent){bar.style.width='100%';mark(it,'ok',T.d);}"
    "else mark(it,'bad',T.e);res();});});})();};"
    "x.send(it.file);});});}"
    "function run(){if(busy)return;busy=true;(function next(){var it=q.shift();"
    "if(!it){busy=false;document.getElementById('rf').style.display='inline-flex';return;}"
    "put(it).then(next);})();}"
    "function add(f,rel){rel=rel.split('/').map(clean).join('/');q.push({file:f,rel:rel,row:row(rel)});}"
    "document.getElementById('pf').onchange=function(e){var fl=e.target.files;"
    "for(var i=0;i<fl.length;i++)add(fl[i],fl[i].name);run();e.target.value='';};"
    "document.getElementById('pd').onchange=function(e){var fl=e.target.files,i;"
    "if(fl.length&&fl[0].webkitRelativePath){for(i=0;i<fl.length;i++)add(fl[i],fl[i].webkitRelativePath);}"
    "else if(fl.length){var nm=prompt(T.pf,T.pn);if(nm===null){e.target.value='';return;}"
    "nm=clean(nm)||T.pn;for(i=0;i<fl.length;i++)add(fl[i],nm+'/'+fl[i].name);}"
    "run();e.target.value='';};"
    "function walk(en,path){return new Promise(function(res){"
    "if(en.isFile){en.file(function(f){add(f,path+en.name);res();});}"
    "else if(en.isDirectory){var r=en.createReader(),all=[];(function rd(){r.readEntries(function(es){"
    "if(!es.length){Promise.all(all.map(function(x){return walk(x,path+en.name+'/');})).then(res);}"
    "else{all=all.concat([].slice.call(es));rd();}});})();}else res();});}"
    "var dz=document.getElementById('dz');"
    "dz.ondragover=function(e){e.preventDefault();dz.className='card drop on';};"
    "dz.ondragleave=function(){dz.className='card drop';};"
    "dz.ondrop=function(e){e.preventDefault();dz.className='card drop';var items=e.dataTransfer.items,ps=[];"
    "if(items&&items.length&&items[0].webkitGetAsEntry){for(var i=0;i<items.length;i++){"
    "var en=items[i].webkitGetAsEntry();if(en)ps.push(walk(en,''));}Promise.all(ps).then(run);}"
    "else{var fl=e.dataTransfer.files;for(var j=0;j<fl.length;j++)add(fl[j],fl[j].name);run();}};"
    "})();";

static int entry_cmp(const void *pa, const void *pb)
{
    const LocalFsEntry *a = pa, *b = pb;
    if (a->is_directory != b->is_directory)
        return a->is_directory ? -1 : 1;
    const char *x = a->name, *y = b->name;
    while (*x && *y) {
        int d = tolower((unsigned char)*x) - tolower((unsigned char)*y);
        if (d) return d;
        x++; y++;
    }
    return tolower((unsigned char)*x) - tolower((unsigned char)*y);
}

static void human_size(unsigned long long v, char *out, size_t size)
{
    if (v >= (1ULL << 30)) snprintf(out, size, "%.2f GB", (double)v / (double)(1ULL << 30));
    else if (v >= (1ULL << 20)) snprintf(out, size, "%.2f MB", (double)v / (double)(1ULL << 20));
    else if (v >= 1024) snprintf(out, size, "%.1f KB", (double)v / 1024.0);
    else snprintf(out, size, "%llu B", v);
}

static void entry_mtime(const char *dir, const char *name, char *out, size_t size)
{
    char full[FS_PATH_MAX + LOCAL_FS_MAX_NAME + 2];
    struct stat st;
    snprintf(out, size, "-");
    snprintf(full, sizeof(full), "%s/%s", dir, name);
    if (stat(full, &st) == 0 && st.st_mtime > 0) {
        time_t t = st.st_mtime;
        struct tm *tm = localtime(&t);
        if (tm) {
            char tmp[64];
            snprintf(tmp, sizeof(tmp), "%04d-%02d-%02d %02d:%02d", tm->tm_year + 1900,
                     tm->tm_mon + 1, tm->tm_mday, tm->tm_hour, tm->tm_min);
            snprintf(out, size, "%.16s", tmp);
        }
    }
}

static void add_breadcrumbs(Buf *b, const char *url_path)
{
    char href[1024] = "/";
    buf_add(b, "<a href='/'>%s</a>", tx("Home", "Início"));
    const char *p = url_path;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *e = p;
        while (*e && *e != '/') e++;
        char seg[256];
        size_t n = (size_t)(e - p);
        if (n >= sizeof(seg)) n = sizeof(seg) - 1;
        memcpy(seg, p, n);
        seg[n] = '\0';

        Buf enc = { 0 };
        url_encode(&enc, seg);
        if (!enc.failed && enc.p && strlen(href) + enc.len + 2 < sizeof(href)) {
            strcat(href, enc.p);
            strcat(href, "/");
        }
        free(enc.p);

        buf_add(b, "<span>/</span><a href='%s'>", href);
        html_escape(b, seg);
        buf_add(b, "</a>");
        p = e;
    }
}

static void page_head(Buf *b, const char *title_suffix)
{
    buf_add(b, "<!DOCTYPE html><html lang='%s'><head><meta charset='utf-8'>"
        "<meta name='viewport' content='width=device-width,initial-scale=1,viewport-fit=cover'>"
        "<meta name='theme-color' content='#0b121c'>"
        "<title>Abobora File Server Power%s</title><style>%s</style></head><body>",
        options.lang_pt ? "pt-BR" : "en", title_suffix, PAGE_CSS);
}

static void serve_directory(Client *c, const char *fs_path, const char *url_path)
{
    if (!local_fs_list(fs_path, &dir_listing)) {
        respond_error(c, 403, NULL);
        return;
    }
    qsort(dir_listing.entries, dir_listing.count,
          sizeof(dir_listing.entries[0]), entry_cmp);

    Buf b = { 0 };
    {
        Buf suffix = { 0 };
        buf_add(&suffix, " - ");
        html_escape(&suffix, url_path);
        page_head(&b, suffix.p ? suffix.p : "");
        free(suffix.p);
    }
    buf_add(&b, "<div class='wrap'><div class='top'><h1><b>Abobora</b> File Server Power</h1>");
    if (options.username[0])
        buf_add(&b, "<a class='out' href='/__logout'>%s</a>", tx("Log out", "Sair"));
    buf_add(&b, "</div><div class='crumbs'>");
    add_breadcrumbs(&b, url_path);
    buf_add(&b, "</div>");

    if (!options.allow_download)
        buf_add(&b, "<div class='note'>%s</div>",
                tx("Downloads are disabled on this server.",
                   "Os downloads estão desativados neste servidor."));

    if (options.allow_upload)
        buf_add(&b, "<div class='card drop' id='dz'><b>%s</b>"
            "<p class='dd'>%s</p><p class='mm'>%s</p>"
            "<div class='btns'><label class='btn'>%s<input id='pf' type='file' multiple hidden></label>"
            "<label class='btn pdl'>%s<input id='pd' type='file' webkitdirectory multiple hidden></label>"
            "<a class='btn' id='rf' href='' style='display:none'>%s</a></div>"
            "<div id='ul'></div></div>",
            tx("Upload to this folder", "Enviar para esta pasta"),
            tx("Drop files or whole folders here, or choose them below. Existing files are never overwritten.",
               "Arraste arquivos ou pastas inteiras para cá, ou escolha abaixo. Arquivos existentes nunca são sobrescritos."),
            tx("Choose files, or use Send folder. Existing files are never overwritten.",
               "Escolha arquivos ou use Enviar pasta. Arquivos existentes nunca são sobrescritos."),
            tx("Choose files", "Escolher arquivos"),
            tx("Send folder", "Enviar pasta"),
            tx("Refresh list", "Atualizar lista"));

    buf_add(&b, "<div class='list'><div class='hd'><span>%s</span><span class='m'>%s</span><span class='s'>%s</span></div>",
            tx("Name", "Nome"), tx("Modified", "Modificado"), tx("Size", "Tamanho"));
    if (strcmp(url_path, "/") != 0)
        buf_add(&b, "<a class='row' href='../'><span class='n'><span class='i'>&#x21A9;</span>%s</span>"
                    "<span class='m'></span><span class='s'></span></a>",
                tx("Parent folder", "Pasta anterior"));

    size_t dirs = 0, files = 0;
    for (size_t i = 0; i < dir_listing.count; i++) {
        const LocalFsEntry *e = &dir_listing.entries[i];
        if (!e->is_directory && !options.allow_download)
            continue;
        char child[FS_PATH_MAX + LOCAL_FS_MAX_NAME + 2];
        snprintf(child, sizeof(child), "%s/%s", fs_path, e->name);
        if (is_protected(child))
            continue;                    /* configuracao dos apps: invisivel */
        char size[32] = "", when[24];
        entry_mtime(fs_path, e->name, when, sizeof(when));
        if (e->is_directory) dirs++;
        else { files++; human_size(e->size, size, sizeof(size)); }
        buf_add(&b, "<a class='row' href='");
        url_encode(&b, e->name);
        buf_add(&b, e->is_directory ? "/'>" : "'>");
        buf_add(&b, "<span class='n'><span class='i'>%s</span><span>", icon_for(e->name, e->is_directory));
        html_escape(&b, e->name);
        buf_add(&b, "</span></span><span class='m'>%s</span><span class='s'>%s</span></a>", when, size);
    }
    if (dirs + files == 0)
        buf_add(&b, "<div class='row'><span class='n' style='color:#7f93aa'>%s</span><span></span><span></span></div>",
                tx("Empty folder", "Pasta vazia"));
    buf_add(&b, "</div>");
    if (dir_listing.count >= LOCAL_FS_MAX_ENTRIES)
        buf_add(&b, "<div class='note' style='margin-top:12px'>%s %d.</div>",
                tx("List truncated at", "Lista cortada em"), LOCAL_FS_MAX_ENTRIES);
    buf_add(&b, options.lang_pt
            ? "<footer>%u pastas, %u arquivos &middot; Abobora File Server Power</footer></div>"
            : "<footer>%u folders, %u files &middot; Abobora File Server Power</footer></div>",
            (unsigned)dirs, (unsigned)files);
    if (options.allow_upload)
        buf_add(&b, "<script>var T={w:'%s',x:'%s',d:'%s',e:'%s',r:'%s',l:'%s',g:'%s',v:'%s',dk:'%s',rt:'%s',pf:'%s',pn:'%s'};%s</script>",
                tx("waiting", "aguardando"), tx("exists - skipped", "já existe - ignorado"),
                tx("done", "concluído"), tx("connection error", "erro de conexão"),
                tx("error ", "erro "), tx("left", "faltam"),
                tx("saving to the console disk...", "gravando no disco do console..."),
                tx("checking on the console...", "verificando no console..."),
                tx("limited by the disk", "limitado pelo disco"),
                tx("Try again", "Tentar novamente"),
                tx("This browser cannot send whole folders. Name for the new folder that will receive these files:",
                   "Este navegador não envia pastas inteiras. Nome da nova pasta que vai receber estes arquivos:"),
                tx("New folder", "Nova pasta"), PAGE_JS);
    buf_add(&b, "</body></html>");

    if (b.failed) {
        free(b.p);
        respond_error(c, 500, NULL);
        return;
    }
    respond_mem(c, 200, "text/html; charset=utf-8", b.p, b.len,
        "Content-Security-Policy: default-src 'none'; style-src 'unsafe-inline'; "
        "script-src 'unsafe-inline'; connect-src 'self'; img-src data:; "
        "base-uri 'none'; form-action 'none'\r\n");
}

/* ------------------------------------------------------------------ */
/* GET / HEAD                                                          */
/* ------------------------------------------------------------------ */

static void serve_file(Client *c, const char *fs_path, unsigned long long size)
{
    unsigned long long start = 0, end = size ? size - 1 : 0;
    int range = parse_range(c->req, size, &start, &end);

    if (range < 0) {
        char extra[64];
        snprintf(extra, sizeof(extra), "Content-Range: bytes */%llu\r\n", size);
        respond_error(c, 416, extra);
        return;
    }

    FILE *f = c->is_head ? NULL : fopen(fs_path, "rb");
    if (!c->is_head && !f) {
        respond_error(c, 403, NULL);
        return;
    }
    if (f) {
        (void)setvbuf(f, NULL, _IOFBF, 65536);
        if (start > 0 && fseeko(f, (off_t)start, SEEK_SET) != 0) {
            fclose(f);
            respond_error(c, 416, NULL);
            return;
        }
    }

    unsigned long long length = size ? end - start + 1 : 0;
    const char *slash = strrchr(fs_path, '/');
    const char *mime = mime_for(slash ? slash + 1 : fs_path);
    char extra[256];
    int used;
    if (range == 1)
        used = snprintf(extra, sizeof(extra),
                 "Accept-Ranges: bytes\r\nContent-Range: bytes %llu-%llu/%llu\r\n",
                 start, end, size);
    else
        used = snprintf(extra, sizeof(extra), "Accept-Ranges: bytes\r\n");
    if (is_active_mime(mime) && used > 0 && (size_t)used < sizeof(extra))
        snprintf(extra + used, sizeof(extra) - (size_t)used,
                 "Content-Disposition: attachment\r\n");

    start_response(c, range == 1 ? 206 : 200, mime, length, extra);
    c->total = length;
    if (c->is_head)
        return;
    c->file = f;
    c->file_remaining = length;
}

#define AUTH_HEADER "WWW-Authenticate: Basic realm=\"Abobora File Server Power\"\r\n"

/* JS da pagina e players recebem 401 puro; so o navegador ve a tela de login. */
static const char *auth_challenge(const Client *c)
{
    char v[8];
    return find_header(c->req, "X-AFS", v, sizeof(v)) ? NULL : AUTH_HEADER;
}

/* ------------------------------------------------------------------ */
/* tela de login, entrada e saida                                      */
/* ------------------------------------------------------------------ */

/* state: 0 pedir login, 1 usuario/senha errados, 2 IP bloqueado */
static void serve_login(Client *c, const char *next_path, int state)
{
    Buf b = { 0 };
    page_head(&b, "");
    buf_add(&b, "<div class='wrap narrow'><div class='top'><h1><b>Abobora</b> File Server Power</h1></div>"
        "<form class='card login' method='post' action='/__login'><b style='font-size:18px'>%s</b>",
        tx("Sign in", "Entrar"));
    if (state == 1)
        buf_add(&b, "<div class='err'>%s</div>", tx("Wrong username or password.", "Usuário ou senha incorretos."));
    else if (state == 2)
        buf_add(&b, "<div class='err'>%s</div>",
                tx("Too many failed attempts. Try again in a few minutes.",
                   "Muitas tentativas erradas. Tente de novo em alguns minutos."));
    buf_add(&b, "<label class='f' for='u'>%s</label>"
        "<input class='t' id='u' name='u' autocomplete='username' autocapitalize='off' autocorrect='off' "
        "spellcheck='false' maxlength='40' required autofocus>"
        "<label class='f' for='p'>%s</label>"
        "<input class='t' id='p' name='p' type='password' autocomplete='current-password' maxlength='64' required>"
        "<input type='hidden' name='next' value='",
        tx("Username", "Usuário"), tx("Password", "Senha"));
    html_escape(&b, next_path);
    buf_add(&b, "'><button class='btn' type='submit'>%s</button></form></div></body></html>",
            tx("Sign in", "Entrar"));
    if (b.failed) {
        free(b.p);
        respond_error(c, 500, NULL);
        return;
    }
    respond_mem(c, state == 2 ? 429 : 401, "text/html; charset=utf-8", b.p, b.len,
        "Content-Security-Policy: default-src 'none'; style-src 'unsafe-inline'; "
        "form-action 'self'; base-uri 'none'\r\n");
}

/* Valor de um campo de formulario application/x-www-form-urlencoded. */
static int form_get(const char *body, const char *key, char *out, size_t size)
{
    size_t klen = strlen(key);
    const char *p = body;
    while (*p) {
        const char *end = p + strcspn(p, "&");
        if ((size_t)(end - p) > klen && !strncmp(p, key, klen) && p[klen] == '=') {
            size_t n = 0;
            for (const char *v = p + klen + 1; v < end; v++) {
                int ch = (unsigned char)*v;
                if (ch == '+') {
                    ch = ' ';
                } else if (ch == '%') {
                    int hi = v + 2 < end + 0 ? hex_val((unsigned char)v[1]) : -1;
                    int lo = hi < 0 ? -1 : hex_val((unsigned char)v[2]);
                    if (v + 2 >= end || hi < 0 || lo < 0)
                        return 0;
                    ch = hi * 16 + lo;
                    v += 2;
                }
                if (n + 1 >= size)
                    return 0;
                out[n++] = (char)ch;
            }
            out[n] = '\0';
            return 1;
        }
        p = *end ? end + 1 : end;
    }
    out[0] = '\0';
    return 0;
}

static void redirect_to(Client *c, const char *location, const char *set_cookie)
{
    char extra[PATH_MAX_HTTP + 256];
    snprintf(extra, sizeof(extra), "Location: %.*s\r\n%s", PATH_MAX_HTTP - 1, location,
             set_cookie ? set_cookie : "");
    respond_mem(c, 303, "text/plain", NULL, 0, extra);
}

static void handle_login(Client *c)
{
    if (!options.username[0] || !origin_ok(c)) {
        redirect_to(c, "/", NULL);
        return;
    }
    if (auth_locked(c->ip)) {
        serve_login(c, "/", 2);
        return;
    }
    const char *hend = strstr(c->req, "\r\n\r\n");
    const char *body = hend ? hend + 4 : "";
    char user[48], pass[80], next[PATH_MAX_HTTP];
    (void)form_get(body, "u", user, sizeof(user));
    (void)form_get(body, "p", pass, sizeof(pass));
    if (!form_get(body, "next", next, sizeof(next)) || next[0] != '/' || next[1] == '/' ||
        next[1] == '\\' || strpbrk(next, "\r\n") != NULL)
        snprintf(next, sizeof(next), "/");

    if (credentials_match(user, pass)) {
        char token[33];
        auth_ok(c->ip);
        session_create(token);
        char cookie[160];
        snprintf(cookie, sizeof(cookie),
                 "Set-Cookie: " COOKIE_NAME "=%s; Path=/; HttpOnly; SameSite=Strict; Max-Age=%d\r\n",
                 token, SESSION_TTL_S);
        redirect_to(c, next, cookie);
        return;
    }
    auth_failed(c->ip);
    serve_login(c, next, auth_locked(c->ip) ? 2 : 1);
}

static void handle_logout(Client *c)
{
    char token[33];
    if (cookie_token(c, token))
        session_destroy(token);
    redirect_to(c, "/",
        "Set-Cookie: " COOKIE_NAME "=; Path=/; HttpOnly; SameSite=Strict; Max-Age=0\r\n");
}

/* Monta raiz + caminho decodificado. Retorna o tamanho da raiz sem a barra
 * final em *root_len e o caminho sem barra final em *trim. */
static void build_fs_path(const char *decoded, char *fs_path, size_t size,
                          size_t *root_len, size_t *trim)
{
    size_t rl = strlen(stats.root);
    while (rl > 0 && (stats.root[rl - 1] == '/' || stats.root[rl - 1] == '\\'))
        rl--;
    size_t t = strlen(decoded);
    while (t > 0 && decoded[t - 1] == '/')
        t--;
    snprintf(fs_path, size, "%.*s%.*s", (int)rl, stats.root, (int)t, decoded);
    *root_len = rl;
    *trim = t;
}

/* ------------------------------------------------------------------ */
/* PUT (upload)                                                        */
/* ------------------------------------------------------------------ */

static void finish_put_response(Client *c)
{
    respond_text(c, c->after_status, c->after_text,
                 c->after_extra[0] ? c->after_extra : NULL);
}

/* Recusa o upload; le e descarta o corpo (ate DRAIN_MAX) para o navegador
 * receber a resposta em vez de um reset de conexao. */
static void put_reject(Client *c, int status, const char *text, const char *extra)
{
    c->after_status = status;
    snprintf(c->after_text, sizeof(c->after_text), "%s", text);
    snprintf(c->after_extra, sizeof(c->after_extra), "%s", extra ? extra : "");
    c->status = status;
    if (c->body_remaining == 0 || c->body_remaining > DRAIN_MAX) {
        finish_put_response(c);
        return;
    }
    c->state = C_RECV;
    c->last_progress = time(NULL);
    client_set_blocking(c, 1);
}

static int make_parent_dirs(const char *fs_path, size_t root_len)
{
    char tmp[FS_PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%s", fs_path);
    for (size_t i = root_len + 1; tmp[i]; i++) {
        if (tmp[i] != '/')
            continue;
        tmp[i] = '\0';
        struct stat st;
        if (stat(tmp, &st) != 0) {
            if (!local_fs_create_directory(tmp))
                return -1;
        } else if (!S_ISDIR(st.st_mode)) {
            return -1;
        }
        tmp[i] = '/';
    }
    return 0;
}

static void handle_put(Client *c, const char *target)
{
    char len_text[32];
    unsigned long long cl = 0;
    int has_cl = find_header(c->req, "Content-Length", len_text, sizeof(len_text));
    int cl_ok = has_cl && parse_content_length(len_text, &cl);
    const char *hend = strstr(c->req, "\r\n\r\n");
    size_t have = hend ? c->req_len - (size_t)(hend + 4 - c->req) : 0;
    const unsigned char *body = (const unsigned char *)(hend ? hend + 4 : c->req + c->req_len);
    c->total = cl_ok ? cl : 0;
    c->body_remaining = (cl_ok && cl > have) ? cl - have : 0;

    int auth = check_auth(c);
    if (auth < 0) {
        put_reject(c, 429, tx("TOO MANY ATTEMPTS - TRY LATER", "MUITAS TENTATIVAS - TENTE MAIS TARDE"),
                   "Retry-After: 300\r\n");
        return;
    }
    if (!auth) { put_reject(c, 401, tx("LOGIN REQUIRED", "LOGIN NECESSÁRIO"), auth_challenge(c)); return; }
    if (!host_ok(c)) { put_reject(c, 403, tx("INVALID HOST", "HOST INVÁLIDO"), NULL); return; }
    if (!origin_ok(c)) { put_reject(c, 403, tx("FORBIDDEN ORIGIN", "ORIGEM NÃO PERMITIDA"), NULL); return; }
    if (!options.allow_upload) {
        put_reject(c, 403, tx("UPLOAD IS DISABLED ON THIS SERVER", "UPLOAD DESATIVADO NESTE SERVIDOR"), NULL);
        return;
    }
    if (!has_cl) { put_reject(c, 411, tx("CONTENT-LENGTH REQUIRED", "CONTENT-LENGTH OBRIGATÓRIO"), NULL); return; }
    if (!cl_ok) { put_reject(c, 400, tx("INVALID CONTENT-LENGTH", "CONTENT-LENGTH INVÁLIDO"), NULL); return; }

    char decoded[PATH_MAX_HTTP];
    if (decode_path(target, decoded, sizeof(decoded)) != 0 ||
        strpbrk(decoded, "<>\"|*?") != NULL || !valid_upload_name(decoded)) {
        put_reject(c, 400, tx("INVALID FILE NAME", "NOME DE ARQUIVO INVÁLIDO"), NULL);
        return;
    }
    size_t dec_len = strlen(decoded);
    if (decoded[dec_len - 1] == '/') {
        put_reject(c, 400, tx("FILE NAME REQUIRED", "NOME DO ARQUIVO OBRIGATÓRIO"), NULL);
        return;
    }

    char fs_path[FS_PATH_MAX];
    size_t root_len, trim;
    build_fs_path(decoded, fs_path, sizeof(fs_path), &root_len, &trim);
    if (is_protected(fs_path)) {
        put_reject(c, 403, tx("INVALID FILE NAME", "NOME DE ARQUIVO INVÁLIDO"), NULL);
        return;
    }

    struct stat st;
    if (stat(fs_path, &st) == 0) {
        put_reject(c, 409, S_ISDIR(st.st_mode) ? tx("NAME IS A FOLDER", "O NOME É UMA PASTA")
                                              : tx("FILE ALREADY EXISTS", "O ARQUIVO JÁ EXISTE"), NULL);
        return;
    }

    struct statvfs vfs;
    if (statvfs(stats.root, &vfs) == 0 && vfs.f_blocks > 0 && vfs.f_frsize > 0) {
        unsigned long long avail = (unsigned long long)vfs.f_bavail * vfs.f_frsize;
        if (cl + UPLOAD_RESERVE_BYTES > avail) {
            put_reject(c, 507, tx("NOT ENOUGH FREE SPACE", "ESPAÇO LIVRE INSUFICIENTE"), NULL);
            return;
        }
    }

    if (upload_path_busy(fs_path)) {
        put_reject(c, 409, tx("AN UPLOAD OF THIS FILE IS ALREADY RUNNING",
                              "JÁ EXISTE UM ENVIO DESTE ARQUIVO EM ANDAMENTO"), NULL);
        return;
    }
    if (make_parent_dirs(fs_path, root_len) != 0) {
        put_reject(c, 500, tx("CANNOT CREATE FOLDER", "NÃO FOI POSSÍVEL CRIAR A PASTA"), NULL);
        return;
    }
    Upload *u = upload_alloc();
    if (!u) {
        put_reject(c, 503, tx("SERVER BUSY: TOO MANY UPLOADS AT ONCE",
                              "SERVIDOR OCUPADO: ENVIOS DEMAIS AO MESMO TEMPO"), NULL);
        return;
    }

    /* Grava em "nome.part" e renomeia no fim: o nome final so existe com o
     * arquivo completo. O hdd: (FATX) limita nomes a 42 caracteres. */
    const char *slash = strrchr(fs_path, '/');
    size_t name_len = strlen(slash ? slash + 1 : fs_path);
    int use_tmp = name_len + 5 <= FATX_NAME_MAX || strncmp(fs_path, "hdd:", 4) != 0;
    snprintf(u->path, sizeof(u->path), "%s", fs_path);
    if (use_tmp)
        snprintf(u->tmp, sizeof(u->tmp), "%.*s.part", (int)sizeof(u->tmp) - 6, fs_path);
    u->use_tmp = use_tmp;
    u->total = cl;

    FILE *f = fopen(use_tmp ? u->tmp : u->path, "wb");
    if (!f) {
        xsdk_log_write("HTTP: cannot create '%s': %d", use_tmp ? u->tmp : u->path, errno);
        upload_free(u);
        put_reject(c, 500, tx("CANNOT CREATE FILE (NAME NOT ALLOWED OR TOO LONG)",
                              "NÃO FOI POSSÍVEL CRIAR O ARQUIVO (NOME NÃO PERMITIDO OU LONGO)"), NULL);
        return;
    }

    size_t first = (unsigned long long)have < cl ? have : (size_t)cl;
    if (first > 0)
        memcpy(u->ring, body, first);
    pthread_mutex_lock(&up_lock);
    u->file = f;
    u->file_open = 1;
    u->pushed = first;
    pthread_mutex_unlock(&up_lock);

    char idv[48];
    if (find_header(c->req, "X-Upload-Id", idv, sizeof(idv))) {
        size_t n = strspn(idv, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-");
        if (n >= sizeof(c->up_id))
            n = sizeof(c->up_id) - 1;
        memcpy(c->up_id, idv, n);
        c->up_id[n] = '\0';
    }

    c->up = u;
    c->done = 0;
    c->net_done = first;
    stats.total_received += first;
    c->body_remaining = cl - first;
    c->state = C_RECV;
    c->last_progress = time(NULL);
    c->t0_us = now_us();
    client_set_blocking(c, 1);

    char expect[32];
    if (c->body_remaining > 0 && find_header(c->req, "Expect", expect, sizeof(expect)) &&
        lower_eq(expect, "100-continue", 12)) {
        static const char cont[] = "HTTP/1.1 100 Continue\r\n\r\n";
        (void)send_some(c->fd, cont, sizeof(cont) - 1);
    }
}

static void update_speed(Client *c, size_t n)
{
    struct timeval now;
    gettimeofday(&now, NULL);
    if (c->win_start.tv_sec == 0) {
        c->win_start = now;
        c->win_bytes = 0;
    }
    c->win_bytes += n;
    double dt = (double)(now.tv_sec - c->win_start.tv_sec) +
                (double)(now.tv_usec - c->win_start.tv_usec) / 1e6;
    if (dt >= 0.5) {
        c->speed_mbps = (double)c->win_bytes / dt / 1048576.0;
        c->win_start = now;
        c->win_bytes = 0;
    }
}

static void client_recv_body(Client *c)
{
    uint64_t deadline = now_us() + (uint64_t)budget_ms * 1000;
    Upload *u = c->up;

    if (!u) {                              /* corpo de um PUT recusado: so descarta */
        for (;;) {
            if (c->body_remaining == 0) {
                finish_put_response(c);
                return;
            }
            size_t want = c->body_remaining < CHUNK ? (size_t)c->body_remaining : CHUNK;
            ssize_t n = recv(c->fd, c->buf, want, 0);
            if (n < 0 && would_block())
                return;
            if (n <= 0) {
                client_close(c, 1);
                return;
            }
            activity++;
            c->body_remaining -= (unsigned long long)n;
            c->last_progress = time(NULL);
            if (now_us() >= deadline)
                return;
        }
    }

    for (;;) {
        pthread_mutex_lock(&up_lock);
        uint64_t pushed = u->pushed, written = u->written;
        int released = u->released, result = u->result, err = u->err;
        pthread_mutex_unlock(&up_lock);

        if (released && (result != 1 || c->body_remaining == 0)) {
            /* gravador terminou: sucesso, ou falha no meio do envio */
            upload_snapshot_stats(c, u);
            xsdk_log_write("HTTP: upload %s finished by the disk writer: result %d, errno %d",
                           c->path, result, err);
            upload_free(u);
            c->up = NULL;
            c->finishing = 0;
            if (result == 1) {
                c->after_status = 201;
                snprintf(c->after_text, sizeof(c->after_text), "%s", tx("CREATED", "CRIADO"));
                c->after_extra[0] = '\0';
                finish_put_response(c);
            } else {
                put_reject(c, 500, tx("WRITE FAILED (DISK FULL?)", "FALHA AO GRAVAR (DISCO CHEIO?)"), NULL);
            }
            return;
        }

        if (c->body_remaining == 0) {
            /* tudo recebido: o disco termina de gravar o buffer. Mantem o
             * navegador informado ("102 Processing") para a conexao nao parecer morta. */
            if (!c->finishing) {
                pthread_mutex_lock(&up_lock);
                u->closing = 1;
                pthread_mutex_unlock(&up_lock);
                c->finishing = 1;
                activity++;
            }
            time_t now = time(NULL);
            if (now - c->last_keepalive >= KEEPALIVE_S) {
                static const char processing[] = "HTTP/1.1 102 Processing\r\n\r\n";
                c->last_keepalive = now;
                (void)send_some(c->fd, processing, sizeof(processing) - 1);
            }
            c->last_progress = now;
            return;
        }

        if (written != c->last_written) {       /* o disco esta andando */
            c->last_written = written;
            c->last_progress = time(NULL);
        }
        uint64_t used = pushed - written;
        if (used > c->ring_peak)
            c->ring_peak = used;
        uint64_t space = RING_BYTES - used;
        c->backpressure = space == 0;
        if (space == 0)
            return;                        /* buffer cheio: o disco e o gargalo */

        size_t off = (size_t)(pushed % RING_BYTES);
        uint64_t want64 = c->body_remaining < space ? c->body_remaining : space;
        size_t want = want64 < CHUNK ? (size_t)want64 : CHUNK;
        if (want > RING_BYTES - off)
            want = RING_BYTES - off;

        uint64_t t = now_us();
        ssize_t n = recv(c->fd, u->ring + off, want, 0);
        uint64_t waited = now_us() - t;
        c->io_calls++;
        if (n < 0 && would_block()) {
            c->eagain_count++;             /* cliente/rede nao mandou nada agora */
            return;
        }
        if (n <= 0) {                      /* cliente fechou ou erro */
            xsdk_log_write("HTTP: upload %s: recv %s (errno %d) after %llu bytes, %llu left",
                           c->path, n == 0 ? "saw the client close" : "failed", errno,
                           c->net_done, c->body_remaining);
            client_close(c, 1);
            return;
        }
        if (waited > 100000) {
            c->gap_events++;
            if (waited > c->gap_max_us)
                c->gap_max_us = waited;
        }
        activity++;
        pthread_mutex_lock(&up_lock);
        u->pushed += (unsigned long long)n;
        pthread_mutex_unlock(&up_lock);
        c->body_remaining -= (unsigned long long)n;
        c->net_done += (unsigned long long)n;
        stats.total_received += (unsigned long long)n;
        c->last_progress = time(NULL);
        if (now_us() >= deadline)
            return;
    }
}

/* ------------------------------------------------------------------ */
/* despacho da requisicao                                              */
/* ------------------------------------------------------------------ */

static void handle_progress(Client *c, const char *target);

static void handle_request(Client *c)
{
    char method[8], target[PATH_MAX_HTTP], version[16];
    if (sscanf(c->req, "%7s %511s %15s", method, target, version) != 3 ||
        strncmp(version, "HTTP/1.", 7) != 0) {
        snprintf(c->method, sizeof(c->method), "?");
        respond_error(c, 400, NULL);
        return;
    }
    snprintf(c->method, sizeof(c->method), "%s", method);
    snprintf(c->path, sizeof(c->path), "%.95s", target);

    if (strlen(target) >= PATH_MAX_HTTP - 1) {
        respond_error(c, 414, NULL);
        return;
    }
    char route[64];
    snprintf(route, sizeof(route), "%.63s", target);
    route[strcspn(route, "?#")] = '\0';
    if (!strcmp(route, "/__login") && !strcmp(method, "POST")) {
        handle_login(c);
        return;
    }
    if (!strcmp(route, "/__logout")) {
        handle_logout(c);
        return;
    }
    if (!strcmp(route, "/__login")) {
        redirect_to(c, "/", NULL);
        return;
    }

    int is_put = strcmp(method, "PUT") == 0;
    c->is_head = strcmp(method, "HEAD") == 0;
    c->is_put = is_put;
    if (!is_put && !c->is_head && strcmp(method, "GET") != 0) {
        respond_error(c, 405, "Allow: GET, HEAD, PUT\r\n");
        return;
    }
    if (is_put) {
        handle_put(c, target);
        return;
    }

    int auth = check_auth(c);
    if (auth <= 0) {
        if (wants_login_page(c)) {
            char pnext[PATH_MAX_HTTP];
            snprintf(pnext, sizeof(pnext), "%s", target);
            pnext[strcspn(pnext, "?#")] = '\0';
            serve_login(c, pnext, auth < 0 ? 2 : 0);
        } else if (auth < 0) {
            respond_error(c, 429, "Retry-After: 300\r\n");
        } else {
            respond_error(c, 401, auth_challenge(c));
        }
        return;
    }
    if (!host_ok(c)) {
        respond_error(c, 403, NULL);
        return;
    }
    if (!strcmp(route, "/__progress")) {
        handle_progress(c, target);
        return;
    }

    char decoded[PATH_MAX_HTTP];
    if (decode_path(target, decoded, sizeof(decoded)) != 0) {
        respond_error(c, 403, NULL);
        return;
    }
    const char *query = strchr(target, '?');
    int probe = query && strstr(query, "probe=1") != NULL;

    char fs_path[FS_PATH_MAX];
    size_t root_len, trim;
    build_fs_path(decoded, fs_path, sizeof(fs_path), &root_len, &trim);
    int ends_slash = decoded[strlen(decoded) - 1] == '/';

    if (is_protected(fs_path)) {         /* parece nao existir */
        respond_error(c, 404, NULL);
        return;
    }

    /* HEAD ?probe=1: o cliente de upload pergunta se o arquivo ja existe */
    if (probe && c->is_head && options.allow_upload) {
        struct stat pst;
        int exists = trim > 0 && stat(fs_path, &pst) == 0;
        start_response(c, exists ? 200 : 404, "text/plain", 0, NULL);
        return;
    }

    if (trim == 0) {                      /* raiz compartilhada */
        serve_directory(c, fs_path, "/");
        return;
    }

    struct stat st;
    if (stat(fs_path, &st) != 0) {
        respond_error(c, 404, NULL);
        return;
    }
    if (S_ISDIR(st.st_mode)) {
        if (!ends_slash) {
            char path_only[PATH_MAX_HTTP];
            snprintf(path_only, sizeof(path_only), "%s", target);
            path_only[strcspn(path_only, "?#")] = '\0';
            char extra[PATH_MAX_HTTP + 32];
            snprintf(extra, sizeof(extra), "Location: %s/\r\n", path_only);
            respond_error(c, 301, extra);
            return;
        }
        serve_directory(c, fs_path, decoded);
        return;
    }
    if (!options.allow_download) {
        respond_error(c, 403, NULL);
        return;
    }
    serve_file(c, fs_path, (unsigned long long)st.st_size);
}

/* ------------------------------------------------------------------ */
/* laco principal                                                      */
/* ------------------------------------------------------------------ */

static void client_read(Client *c)
{
    ssize_t n = recv(c->fd, c->req + c->req_len, REQ_MAX - c->req_len, 0);
    if (n < 0 && would_block())
        return;
    if (n <= 0) {
        c->method[0] = '\0';              /* nada a registrar */
        client_close(c, 1);
        return;
    }
    activity++;
    c->req_len += (size_t)n;
    c->req[c->req_len] = '\0';
    c->last_progress = time(NULL);

    const char *hend = strstr(c->req, "\r\n\r\n");
    if (hend) {
        if (!strncmp(c->req, "POST ", 5)) {       /* espera o corpo do formulario de login */
            char len_text[32];
            unsigned long long cl = 0;
            size_t have = c->req_len - (size_t)(hend + 4 - c->req);
            if (find_header(c->req, "Content-Length", len_text, sizeof(len_text)) &&
                parse_content_length(len_text, &cl) && cl <= 2048 && have < cl &&
                c->req_len < REQ_MAX)
                return;
        }
        handle_request(c);
    } else if (c->req_len >= REQ_MAX) {
        snprintf(c->method, sizeof(c->method), "?");
        respond_error(c, 400, NULL);
    }
}

static void client_send(Client *c)
{
    uint64_t deadline = now_us() + (uint64_t)budget_ms * 1000;
    for (;;) {
        const void *data = NULL;
        size_t len = 0;
        int is_body = 0;

        if (c->hdr_off < c->hdr_len) {
            data = c->hdr + c->hdr_off;
            len = c->hdr_len - c->hdr_off;
        } else if (c->mem) {
            if (c->mem_off >= c->mem_len) { client_close(c, 0); return; }
            data = c->mem + c->mem_off;
            len = c->mem_len - c->mem_off;
        } else if (c->file) {
            if (c->buf_off >= c->buf_len) {
                if (c->file_remaining == 0) { client_close(c, 0); return; }
                size_t want = c->file_remaining < CHUNK ? (size_t)c->file_remaining : CHUNK;
                uint64_t t = now_us();
                size_t got = fread(c->buf, 1, want, c->file);
                c->disk_us += now_us() - t;
                if (got == 0) {
                    xsdk_log_write("HTTP: read error on %s", c->path);
                    client_close(c, 1);
                    return;
                }
                c->buf_len = got;
                c->buf_off = 0;
                c->file_remaining -= got;
            }
            data = c->buf + c->buf_off;
            len = c->buf_len - c->buf_off;
            is_body = 1;
        } else {
            client_close(c, 0);          /* HEAD ou corpo vazio */
            return;
        }

        ssize_t n = send_some(c->fd, data, len);
        c->io_calls++;
        if (n < 0) { client_close(c, 1); return; }
        if (n == 0) return;              /* socket cheio: tenta de novo */

        activity++;
        c->last_progress = time(NULL);
        stats.total_sent += (unsigned long long)n;
        if (c->hdr_off < c->hdr_len) {
            c->hdr_off += (size_t)n;
        } else if (c->mem) {
            c->mem_off += (size_t)n;
        } else if (is_body) {
            c->buf_off += (size_t)n;
            c->done += (unsigned long long)n;
            update_speed(c, (size_t)n);
        }
        if (now_us() >= deadline)
            return;
    }
}

static void accept_clients(void)
{
    for (int i = 0; i < 4; i++) {
        struct sockaddr_in addr;
        socklen_t addr_len = sizeof(addr);
        int fd = accept(listen_fd, (struct sockaddr *)&addr, &addr_len);
        if (fd < 0)
            return;                      /* EAGAIN: nenhuma conexao esperando */
        activity++;

        char peer[16];
        format_ipv4(addr.sin_addr.s_addr, peer);
        Client *slot = NULL;
        size_t same_ip = 0;
        for (size_t k = 0; k < HTTP_MAX_CLIENTS; k++) {
            if (clients[k].state == C_FREE) {
                if (!slot) slot = &clients[k];
            } else if (strcmp(clients[k].ip, peer) == 0) {
                same_ip++;
            }
        }
        if (same_ip >= MAX_CLIENTS_PER_IP)
            slot = NULL;                 /* um IP so nao ocupa todas as vagas */
        if (!slot || set_nonblocking(fd) != 0) {
            static const char busy[] =
                "HTTP/1.1 503 Service Unavailable\r\nConnection: close\r\n"
                "Content-Length: 0\r\n\r\n";
            (void)send_some(fd, busy, sizeof(busy) - 1);
            close(fd);
            continue;
        }

        int buffer = SOCKET_BUFFER;
        (void)setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &buffer, sizeof(buffer));
        (void)setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &buffer, sizeof(buffer));
        {
            static int logged;
            if (!logged) {                    /* uma vez: o que o XAM realmente aceitou */
                int got_rcv = 0, got_snd = 0;
                socklen_t len = sizeof(int);
                (void)getsockopt(fd, SOL_SOCKET, SO_RCVBUF, &got_rcv, &len);
                len = sizeof(int);
                (void)getsockopt(fd, SOL_SOCKET, SO_SNDBUF, &got_snd, &len);
                xsdk_log_write("HTTP: accepted socket buffers: rcv %d snd %d", got_rcv, got_snd);
                logged = 1;
            }
        }

        memset(slot, 0, sizeof(*slot));
        slot->fd = fd;
        slot->state = C_READ;
        slot->last_progress = time(NULL);
        snprintf(slot->ip, sizeof(slot->ip), "%s", peer);
    }
}

/* ------------------------------------------------------------------ */
/* estado visto pela interface (snapshots)                             */
/* ------------------------------------------------------------------ */

static void apply_pending_options(void)
{
    pthread_mutex_lock(&state_lock);
    if (options_dirty) {
        if (strcmp(options.username, pending_options.username) != 0 ||
            strcmp(options.pass_salt, pending_options.pass_salt) != 0 ||
            strcmp(options.pass_hash, pending_options.pass_hash) != 0)
            cred_generation++;           /* sessoes antigas deixam de valer */
        options = pending_options;
        options_dirty = 0;
    }
    pthread_mutex_unlock(&state_lock);
}

/* Numeros de uma transferencia. No upload tudo e "confirmado pelo disco": a
 * barra e a velocidade seguem o que o gravador entregou ao disco, nao o que o
 * navegador conseguiu empurrar para a rede. */
static void fill_client_info(Client *c, HttpClientInfo *o, uint64_t now, time_t tnow)
{
    memset(o, 0, sizeof(*o));
    snprintf(o->ip, sizeof(o->ip), "%s", c->ip);
    snprintf(o->path, sizeof(o->path), "%s", c->path);
    o->upload = c->is_put;
    o->total = c->total;
    o->finishing = c->finishing;
    o->elapsed_s = c->t0_us ? (double)(now - c->t0_us) / 1e6 : 0.0;

    if (c->is_put && c->up) {
        uint64_t pushed, written;
        pthread_mutex_lock(&up_lock);
        pushed = c->up->pushed;
        written = c->up->written;
        pthread_mutex_unlock(&up_lock);
        o->done = written;
        o->net_done = pushed;
        o->buffer_used = pushed - written;
        o->buffer_cap = RING_BYTES;

        if (!c->ema_t_us) {
            c->ema_t_us = now;
            c->ema_bytes = written;
        } else if (now - c->ema_t_us >= 1000000) {
            double inst = (double)(written - c->ema_bytes) /
                          ((double)(now - c->ema_t_us) / 1e6) / 1048576.0;
            c->ema_speed = c->ema_speed > 0.0 ? 0.5 * c->ema_speed + 0.5 * inst : inst;
            c->ema_t_us = now;
            c->ema_bytes = written;
        }
        o->avg_mbps = o->elapsed_s > 0.05 ? (double)written / o->elapsed_s / 1048576.0 : 0.0;
        o->speed_mbps = c->ema_speed;
        double sp = o->speed_mbps > 0.01 ? o->speed_mbps : o->avg_mbps;
        o->eta_s = (sp > 0.001 && c->total > written)
                       ? (double)(c->total - written) / (sp * 1048576.0) : -1.0;
        if (o->buffer_used * 4 >= o->buffer_cap * 3)
            o->limit = 2;                              /* buffer quase cheio: o disco e o gargalo */
        else if (!c->finishing && o->buffer_used * 8 <= o->buffer_cap && tnow - c->last_progress >= 3)
            o->limit = 1;                              /* buffer vazio E sem dados ha 3 s: o cliente parou de mandar */
        return;
    }

    o->done = c->done;
    o->avg_mbps = o->elapsed_s > 0.05 ? (double)c->done / o->elapsed_s / 1048576.0 : 0.0;
    if (tnow - c->last_progress >= 2)
        o->speed_mbps = 0.0;                           /* parado */
    else
        o->speed_mbps = c->speed_mbps > 0.0 ? c->speed_mbps
                      : (o->elapsed_s > 0.5 ? o->avg_mbps : 0.0);
    o->eta_s = (o->avg_mbps > 0.001 && c->total > c->done)
                   ? (double)(c->total - c->done) / (o->avg_mbps * 1048576.0) : -1.0;
}

/* GET /__progress?id=...: a pagina pergunta aqui o andamento REAL do upload. */
static void handle_progress(Client *c, const char *target)
{
    char id[40] = "";
    const char *q = strchr(target, '?');
    const char *p = q ? strstr(q, "id=") : NULL;
    if (p) {
        p += 3;
        size_t n = strspn(p, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-");
        if (n >= sizeof(id))
            n = sizeof(id) - 1;
        memcpy(id, p, n);
        id[n] = '\0';
    }
    char *body = malloc(320);
    size_t len = 0;
    Client *found = NULL;
    if (id[0])
        for (size_t i = 0; i < HTTP_MAX_CLIENTS; i++)
            if (clients[i].state == C_RECV && clients[i].up && !strcmp(clients[i].up_id, id))
                found = &clients[i];
    if (body) {
        if (found) {
            HttpClientInfo info;
            fill_client_info(found, &info, now_us(), time(NULL));
            len = (size_t)snprintf(body, 320,
                "{\"st\":\"up\",\"d\":%llu,\"n\":%llu,\"t\":%llu,\"sp\":%.0f,\"el\":%.1f,"
                "\"eta\":%.0f,\"fin\":%d,\"lim\":%d}",
                info.done, info.net_done, info.total, info.speed_mbps * 1048576.0,
                info.elapsed_s, info.eta_s, info.finishing, info.limit);
        } else {
            len = (size_t)snprintf(body, 320, "{\"st\":\"none\"}");
        }
    }
    respond_mem(c, 200, "application/json", body, len, NULL);
}

/* Chamada so pela thread do servidor (ou pela interface com a thread parada). */
static void publish_snapshot(void)
{
    HttpClientInfo info[HTTP_MAX_CLIENTS];
    size_t n = 0;
    double speed_sum = 0.0;
    uint64_t now = now_us();
    time_t tnow = time(NULL);

    for (size_t i = 0; i < HTTP_MAX_CLIENTS; i++) {
        Client *c = &clients[i];
        if ((c->state != C_SEND && c->state != C_RECV) || !c->method[0])
            continue;
        if (c->state == C_SEND && c->is_put)
            continue;                    /* resposta curta do upload */
        if (c->state == C_RECV && !c->up)
            continue;                    /* descartando um PUT recusado */
        fill_client_info(c, &info[n], now, tnow);
        speed_sum += info[n].speed_mbps;
        n++;
    }
    size_t active = 0;
    for (size_t i = 0; i < HTTP_MAX_CLIENTS; i++)
        if (clients[i].state != C_FREE)
            active++;
    stats.active = active;
    stats.speed_mbps = speed_sum;

    pthread_mutex_lock(&state_lock);
    snap_stats = stats;
    memcpy(snap_clients, info, n * sizeof(info[0]));
    snap_client_count = n;
    pthread_mutex_unlock(&state_lock);
}

/* ------------------------------------------------------------------ */
/* laco do servidor                                                    */
/* ------------------------------------------------------------------ */

static void server_pass(void)
{
    apply_pending_options();
    if (strcmp(stats.local_ip, "0.0.0.0") == 0 && (++ip_retry % 200) == 0)
        refresh_local_ip();
    if (!writer_threaded)                    /* sem thread de gravacao: grava aqui mesmo */
        for (int k = 0; k < 8 && writer_step(); k++)
            ;
    accept_clients();

    time_t now = time(NULL);
    for (size_t i = 0; i < HTTP_MAX_CLIENTS; i++) {
        Client *c = &clients[i];
        if (c->state == C_READ) {
            client_read(c);
            if (c->state == C_READ && now - c->last_progress > READ_TIMEOUT_S) {
                c->method[0] = '\0';
                client_close(c, 1);
            }
        }
        if (c->state == C_RECV) {
            client_recv_body(c);
            if (c->state == C_RECV && !c->finishing && now - c->last_progress > UPLOAD_IDLE_S)
                client_close(c, 1);
        }
        if (c->state == C_SEND) {
            client_send(c);
            if (c->state == C_SEND && now - c->last_progress > XFER_TIMEOUT_S)
                client_close(c, 1);
        }
    }
}

/* Dorme ate haver conexao nova ou requisicao chegando. Clientes em corpo de
 * transferencia ja bloqueiam sozinhos em recv/send, entao nao ha o que esperar. */
static void wait_for_work(int ms)
{
    struct pollfd fds[HTTP_MAX_CLIENTS + 1];
    nfds_t n = 0;
    fds[n].fd = listen_fd;
    fds[n].events = POLLIN;
    fds[n].revents = 0;
    n++;
    for (size_t i = 0; i < HTTP_MAX_CLIENTS; i++) {
        const Client *c = &clients[i];
        if (c->state == C_SEND || c->state == C_RECV) {
            if (c->backpressure || c->finishing)
                (void)xsdk_thread_sleep(1);     /* esperando o disco: nao gira a toa */
            return;
        }
        if (c->state == C_READ) {
            fds[n].fd = c->fd;
            fds[n].events = POLLIN;
            fds[n].revents = 0;
            n++;
        }
    }
    if (poll(fds, n, ms) < 0)
        (void)xsdk_thread_sleep((uint32_t)ms);
}

static void *server_main(void *arg)
{
    (void)arg;
    unsigned idle = 0;
    while (!__atomic_load_n(&thread_stop, __ATOMIC_ACQUIRE)) {
        unsigned before = activity;
        server_pass();
        publish_snapshot();
        if (activity != before) {
            idle = 0;
            continue;
        }
        idle++;
        wait_for_work(idle < 100 ? 1 : 10);
    }
    return NULL;
}

/* Recuo: sem thread, a interface chama isto uma vez por frame. */
void http_server_poll(void)
{
    if (listen_fd < 0 || threaded)
        return;
    server_pass();
    publish_snapshot();
}

/* ------------------------------------------------------------------ */
/* inicio / parada / consulta                                          */
/* ------------------------------------------------------------------ */

int http_server_start(const char *root, unsigned short port,
                      char *error, size_t error_size)
{
    http_server_stop();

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
        xsdk_log_write("HTTP: socket failed: %d", errno);
        set_error(error, error_size, "SOCKET FAILED");
        return -1;
    }
    int yes = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    {
        /* A janela TCP anunciada no handshake vem do socket de escuta: o buffer
         * grande tem de estar nele, nao so nos sockets ja aceitos. */
        int buffer = SOCKET_BUFFER;
        int rc_rcv = setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &buffer, sizeof(buffer));
        int rc_snd = setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &buffer, sizeof(buffer));
        int got_rcv = 0, got_snd = 0;
        socklen_t len = sizeof(int);
        (void)getsockopt(fd, SOL_SOCKET, SO_RCVBUF, &got_rcv, &len);
        len = sizeof(int);
        (void)getsockopt(fd, SOL_SOCKET, SO_SNDBUF, &got_snd, &len);
        xsdk_log_write("HTTP: listener buffers: rcv %d snd %d (set rc %d/%d)", got_rcv, got_snd, rc_rcv, rc_snd);
    }

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        xsdk_log_write("HTTP: bind failed on port %u: %d", (unsigned)port, errno);
        close(fd);
        set_error(error, error_size, "BIND FAILED - PORT IN USE?");
        return -1;
    }
    if (listen(fd, 8) != 0 || set_nonblocking(fd) != 0) {
        xsdk_log_write("HTTP: listen/nonblock failed: %d", errno);
        close(fd);
        set_error(error, error_size, "LISTEN FAILED");
        return -1;
    }

    listen_fd = fd;
    memset(&stats, 0, sizeof(stats));
    stats.running = 1;
    stats.port = port;
    snprintf(stats.root, sizeof(stats.root), "%s", root);
    refresh_local_ip();
    apply_pending_options();

    publish_snapshot();
    xsdk_log_write("HTTP: listening on %s:%u, root='%s' (login %s, download %d, upload %d)",
                   stats.local_ip, (unsigned)port, root,
                   options.username[0] ? "on" : "off",
                   options.allow_download, options.allow_upload);

    if (!writer_threaded) {                  /* thread que grava os uploads no disco */
        __atomic_store_n(&writer_stop, 0, __ATOMIC_RELEASE);
#ifdef HTTP_NO_THREAD
        int writer_rc = -1;
#else
        int writer_rc = pthread_create(&writer_thread, NULL, writer_main, NULL);
#endif
        if (writer_rc == 0) {
            writer_threaded = 1;
            NTSTATUS wp = xsdk_thread_place(xsdk_pthread_handle(writer_thread), SERVER_HW_THREAD + 2);
            if (!NT_SUCCESS(wp))
                xsdk_log_write("HTTP: writer placement failed: 0x%08X", (unsigned)wp);
            xsdk_log_write("HTTP: disk writer on its own thread");
        } else {
            xsdk_log_write("HTTP: disk writer thread failed: uploads are written by the server thread");
        }
    }

    /* Daqui em diante estado e opcoes pertencem a thread do servidor. */
    __atomic_store_n(&thread_stop, 0, __ATOMIC_RELEASE);
    threaded = 1;
    budget_ms = THREAD_BUDGET_MS;
#ifdef HTTP_NO_THREAD                    /* so para testar o recuo sem thread */
    int created = -1;
#else
    int created = pthread_create(&server_thread, NULL, server_main, NULL);
#endif
    if (created == 0) {
        NTSTATUS placed = xsdk_thread_place(xsdk_pthread_handle(server_thread), SERVER_HW_THREAD);
        if (!NT_SUCCESS(placed))
            xsdk_log_write("HTTP: thread placement failed: 0x%08X", (unsigned)placed);
        xsdk_log_write("HTTP: server running on its own thread");
    } else {
        xsdk_log_write("HTTP: thread start failed (%d): polling once per frame", errno);
        threaded = 0;
        budget_ms = FALLBACK_BUDGET_MS;
    }
    return 0;
}

void http_server_stop(void)
{
    if (threaded) {
        __atomic_store_n(&thread_stop, 1, __ATOMIC_RELEASE);
        pthread_join(server_thread, NULL);
        threaded = 0;
    }
    for (size_t i = 0; i < HTTP_MAX_CLIENTS; i++)
        client_close(&clients[i], 1);
    if (listen_fd >= 0) {
        close(listen_fd);
        listen_fd = -1;
        xsdk_log_write("HTTP: server stopped");
    }
    stats.running = 0;
    stats.active = 0;
    stats.speed_mbps = 0.0;
    publish_snapshot();
}

int http_server_running(void)
{
    return listen_fd >= 0;
}

void http_server_set_options(const HttpOptions *new_options)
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
        apply_pending_options();         /* servidor parado: vale ja */
}

void http_server_get_stats(HttpStats *out)
{
    if (!out)
        return;
    pthread_mutex_lock(&state_lock);
    *out = snap_stats;
    pthread_mutex_unlock(&state_lock);
}

size_t http_server_get_clients(HttpClientInfo *out, size_t max)
{
    pthread_mutex_lock(&state_lock);
    size_t n = snap_client_count < max ? snap_client_count : max;
    memcpy(out, snap_clients, n * sizeof(out[0]));
    pthread_mutex_unlock(&state_lock);
    return n;
}

size_t http_server_log_count(void)
{
    pthread_mutex_lock(&state_lock);
    size_t n = log_total < HTTP_LOG_MAX ? log_total : HTTP_LOG_MAX;
    pthread_mutex_unlock(&state_lock);
    return n;
}

int http_server_log_get(size_t newest_index, HttpLogEntry *out)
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

void http_server_log_clear(void)
{
    pthread_mutex_lock(&state_lock);
    log_total = 0;
    memset(log_ring, 0, sizeof(log_ring));
    pthread_mutex_unlock(&state_lock);
}
