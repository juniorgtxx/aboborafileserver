#ifndef XFTP_HTTP_SERVER_H
#define XFTP_HTTP_SERVER_H

#include <stddef.h>

#define HTTP_LOG_MAX 64
#define HTTP_MAX_CLIENTS 8
#define HTTP_ROOT_MAX 512
#define HTTP_CRED_MAX 32
#define HTTP_SALT_MAX 17      /* 16 caracteres hex + NUL */
#define HTTP_HASH_MAX 65      /* SHA-256 em hex + NUL */

typedef struct {
    char username[HTTP_CRED_MAX];   /* vazio = sem login */
    char pass_salt[HTTP_SALT_MAX];
    char pass_hash[HTTP_HASH_MAX];  /* vazio = senha vazia; a senha nunca e guardada */
    int allow_download;
    int allow_upload;
    int lang_pt;                    /* 1 = portugues (BR), 0 = ingles */
} HttpOptions;

typedef struct {
    char time[9];          /* HH:MM:SS */
    char ip[16];
    char method[8];
    char path[96];
    int status;
    unsigned long long bytes;
    int aborted;           /* cliente fechou antes do fim */
    double seconds;        /* duracao da transferencia */
    double avg_mbps;       /* velocidade media */
} HttpLogEntry;

typedef struct {
    char ip[16];
    char path[96];
    int upload;            /* 1 = recebendo, 0 = enviando */
    unsigned long long done;
    unsigned long long total;
    double speed_mbps;     /* velocidade agora (janela de 0,5 s) */
    double avg_mbps;       /* media desde o inicio */
    double elapsed_s;      /* tempo decorrido */
    double eta_s;          /* tempo restante; negativo = desconhecido */
    int finishing;         /* tudo recebido, gravando no disco */
    unsigned long long net_done;     /* bytes ja recebidos da rede (upload) */
    unsigned long long buffer_used;  /* bytes no buffer aguardando o disco */
    unsigned long long buffer_cap;
    int limit;             /* 0 = equilibrado, 1 = limitado pela rede/aparelho, 2 = limitado pelo disco */
} HttpClientInfo;

typedef struct {
    int running;
    unsigned short port;
    char root[HTTP_ROOT_MAX];
    char local_ip[16];
    unsigned long long total_requests;
    unsigned long long total_sent;
    unsigned long long total_received;
    double speed_mbps;     /* soma das transferencias em andamento */
    size_t active;
} HttpStats;

/* O servidor roda numa thread propria (em outro nucleo), entao a rede nao
 * depende da taxa de quadros. http_server_poll() so faz algo se a thread nao
 * pode ser criada (recuo): nesse caso chame uma vez por frame. */
int http_server_start(const char *root, unsigned short port,
                      char *error, size_t error_size);
void http_server_stop(void);
void http_server_poll(void);
int http_server_running(void);

/* Login, permissoes e idioma; valem na hora, inclusive com o servidor ligado. */
void http_server_set_options(const HttpOptions *options);

/* Hash da senha (SHA-256 salgado, iterado): e isso que vai para o arquivo de
 * configuracao no lugar da senha. */
void http_server_hash_password(const char *salt, const char *password,
                               char out_hex[HTTP_HASH_MAX]);

void http_server_get_stats(HttpStats *stats);
size_t http_server_get_clients(HttpClientInfo *out, size_t max);

/* Historico: indice 0 = acesso mais recente. */
size_t http_server_log_count(void);
int http_server_log_get(size_t newest_index, HttpLogEntry *out);
void http_server_log_clear(void);

#endif
