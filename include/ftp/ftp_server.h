#ifndef XFTP_FTP_SERVER_H
#define XFTP_FTP_SERVER_H

/* Servidor FTP do Abobora Server File.
 *
 * Mesmo molde do servidor HTTP: roda numa thread propria (outro nucleo), usa as
 * mesmas opcoes (login, senha com hash, download/upload) e os mesmos tipos de
 * estatistica, entao a interface do monitor serve para os dois. Os tipos vem de
 * http/http_server.h (HttpOptions, HttpStats, HttpClientInfo, HttpLogEntry) e o
 * hash da senha e o mesmo http_server_hash_password().
 *
 * Passivo (PASV/EPSV) apenas. As portas de dados ficam logo depois da porta de
 * controle (porta+1 ... porta+64): e esse intervalo que se libera no roteador.
 *
 * Permissoes: download = RETR; upload = STOR/APPE/MKD. Apagar e renomear
 * (DELE/RMD/RNFR/RNTO) so existem com upload ligado E login configurado. */

#include "http/http_server.h"

int ftp_server_start(const char *root, unsigned short port,
                     char *error, size_t error_size);
void ftp_server_stop(void);
void ftp_server_poll(void);        /* so faz algo se a thread nao pode ser criada */
int ftp_server_running(void);

void ftp_server_set_options(const HttpOptions *options);

void ftp_server_get_stats(HttpStats *stats);
size_t ftp_server_get_clients(HttpClientInfo *out, size_t max);

/* Historico: indice 0 = acesso mais recente. */
size_t ftp_server_log_count(void);
int ftp_server_log_get(size_t newest_index, HttpLogEntry *out);
void ftp_server_log_clear(void);

#endif
