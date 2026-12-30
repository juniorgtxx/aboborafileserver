
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <errno.h>
#include <string.h>
#include <stdlib.h>
#include <poll.h>
#include <time.h>
#include <sys/time.h>
#include <sys/stat.h>
#include <unistd.h>

#include "xsdk/gpu.h"
#include "xsdk/kernel.h"
#include "xsdk/log.h"
#include "xsdk/net.h"
#include "xsdk/present.h"
#include "xsdk/splash.h"
#include "xsdk/text.h"
#include "xsdk/xam.h"

#include "ftp/ftp_client.h"
#include "filesystem/local_fs.h"
#include "http/http_server.h"
#include "ftp/ftp_server.h"

/* O padrao do XAM (buffers de 16 KB) limita cada transferencia a uma fracao do
 * que a rede aguenta; 63 KB e o maximo. Vale para o cliente FTP e o servidor HTTP. */
const XsdkNetworkLimits xsdk_network_limits = {
    .stream_sockets = 32, .datagram_sockets = 8, .receive_kb = 63, .send_kb = 63,
};

/* RB: se o xam.h do xsdk nao definir o nome, usa o bit padrao do XInput. */
#ifndef INPUT_GAMEPAD_RIGHT_SHOULDER
#define INPUT_GAMEPAD_RIGHT_SHOULDER 0x0200
#endif

enum {
    SPLASH_MS = 1200,
    BUFFERS = 2,
    SWAP_INTERVAL = 1,
    BEGIN_TIMEOUT_MS = 5000,

    BACKGROUND = 0xFF101722
};

static uint32_t theme_primary = 0xFF45A7FF;
static uint32_t theme_text = 0xFFFFFFFF;
static uint32_t theme_muted = 0xFF9AA9BA;
static uint32_t theme_success = 0xFF56D69A;
static uint32_t theme_selected = 0xFF65B9FF;
static uint32_t theme_accent = 0xFFFFD166;
#define WHITE theme_text
#define BLUE theme_primary
#define GRAY theme_muted
#define GREEN theme_success
#define SELECTED theme_selected
#define YELLOW theme_accent

static const char *menu_items[] = {
    "FTP SERVER",
    "HTTP SERVER",
    "FTP CLIENT",
    "SETTINGS"
};

static const char *menu_descriptions[] = {
    "Share a folder of this console over FTP, with login and permissions.",
    "Share a folder of this console in the browser (HTTP), with login and permissions.",
    "Connect to servers, browse files, manage transfers and favorites.",
    "Customize download folder, theme and language."
};

#define MENU_COUNT (sizeof(menu_items) / sizeof(menu_items[0]))


typedef struct {
    const char *button;
    const char *label;
    uint32_t color;
} ButtonHint;

/* Legenda visual dos botoes frontais do controle Xbox 360. */
static unsigned int language_index = 1; /* padrao: portugues do Brasil */

/* Frases do portugues do Brasil para textos montados em tempo de execucao
 * (status, contadores, dicas). '*' casa qualquer trecho e e repetido, na mesma
 * ordem, no texto traduzido. Vale so para language_index == 1 (PT-BR). */
typedef struct { const char *en, *pt; } PhrasePair;

static const PhrasePair pt_phrases[] = {
    /* menu principal */
    { "FTP SERVER", "SERVIDOR FTP" },
    { "HTTP SERVER", "SERVIDOR HTTP" },
    { "FTP CLIENT", "CLIENTE FTP" },
    { "Share a folder of this console over FTP, with login and permissions.",
      "Compartilhe uma pasta deste console por FTP, com login e permissões." },
    { "Share a folder of this console in the browser (HTTP), with login and permissions.",
      "Compartilhe uma pasta deste console no navegador (HTTP), com login e permissões." },
    { "Connect to servers, browse files, manage transfers and favorites.",
      "Conecte a servidores, navegue nos arquivos, gerencie transferências e favoritos." },
    { "FTP CLIENT MENU", "MENU DO CLIENTE FTP" },
    { "FTP SERVER: ON  ftp://*", "SERVIDOR FTP: LIGADO  ftp://*" },
    { "HTTP SERVER: ON  http://*", "SERVIDOR HTTP: LIGADO  http://*" },
    { "READY - SELECT AN OPTION", "PRONTO - SELECIONE UMA OPÇÃO" },
    { "SERVER RESTARTED: *", "SERVIDOR REINICIADO: *" },
    { "PORT UPDATED - APPLIED WHEN THE SERVER STARTS", "PORTA ATUALIZADA - VALE QUANDO O SERVIDOR INICIAR" },
    { "KEYBOARD CANCELLED - PORT NOT CHANGED", "TECLADO CANCELADO - A PORTA NÃO MUDOU" },
    { "FTP SERVER: OFF", "SERVIDOR FTP: DESLIGADO" },
    { "HTTP SERVER: OFF", "SERVIDOR HTTP: DESLIGADO" },
    { "FTP CLIENT: CONNECTED  *", "CLIENTE FTP: CONECTADO  *" },
    { "FTP CLIENT: DISCONNECTED", "CLIENTE FTP: DESCONECTADO" },
    { "FTP SERVER CLOSED", "SERVIDOR FTP FECHADO" },
    { "HTTP SERVER CLOSED", "SERVIDOR HTTP FECHADO" },
    { "FTP CLIENT CLOSED", "CLIENTE FTP FECHADO" },
    { "SETTINGS UPDATED", "CONFIGURAÇÕES ATUALIZADAS" },
    { "TRANSFER MANAGER", "GERENCIADOR DE TRANSFERÊNCIAS" },
    { "SAVED SERVERS CLOSED", "SERVIDORES FAVORITOS FECHADO" },
    { "EXPLORER FTP CLOSED", "EXPLORER FTP FECHADO" },
    { "FTP ACTIVE: *", "FTP ATIVO: *" },
    { "SELECT A SERVER", "SELECIONE UM SERVIDOR" },
    { "NARUTO SERVER", "NARUTO SERVER" },
    /* explorer ftp */
    { "ALREADY AT THE FTP ROOT", "JÁ ESTÁ NA RAIZ DO SERVIDOR FTP" },
    { "ALREADY AT THE ROOT OF THE DRIVE", "JÁ ESTÁ NA RAIZ DA UNIDADE" },
    { "B: CANCEL", "B: CANCELAR" },
    { "CANCEL CURRENT TRANSFER", "CANCELAR TRANSFERÊNCIA ATUAL" },
    { "CANNOT CREATE DOWNLOAD LOCATION", "NÃO FOI POSSÍVEL CRIAR A PASTA DE DOWNLOAD" },
    { "CANNOT CREATE DOWNLOADS FOLDER", "NÃO FOI POSSÍVEL CRIAR A PASTA DOWNLOADS" },
    { "CANNOT OPEN REMOTE FOLDER", "NÃO FOI POSSÍVEL ABRIR A PASTA REMOTA" },
    { "CANNOT READ FOLDER", "NÃO FOI POSSÍVEL LER A PASTA" },
    { "CHANGE DRIVE", "TROCAR UNIDADE" },
    { "CREATE CANCELLED", "CRIAÇÃO CANCELADA" },
    { "CREATE FAILED / NAME EXISTS", "FALHA AO CRIAR / O NOME JÁ EXISTE" },
    { "CURRENT TRANSFER CANCELLED", "TRANSFERÊNCIA ATUAL CANCELADA" },
    { "DESTINATION NOT AVAILABLE", "DESTINO INDISPONÍVEL" },
    { "DIRECTORY OPENED", "PASTA ABERTA" },
    { "DISCONNECT BEFORE EDITING", "DESCONECTE ANTES DE EDITAR" },
    { "DOWNLOAD CANCELLED", "DOWNLOAD CANCELADO" },
    { "DOWNLOAD FAILED - CHECK FTP / DISK", "DOWNLOAD FALHOU - VERIFIQUE O FTP E O DISCO" },
    { "DOWNLOAD LOCATION NOT AVAILABLE", "PASTA DE DOWNLOAD INDISPONÍVEL" },
    { "DOWNLOAD OK: * BYTES", "DOWNLOAD CONCLUÍDO: * BYTES" },
    { "DOWNLOAD PATH IS TOO LONG", "O CAMINHO DE DOWNLOAD É LONGO DEMAIS" },
    { "DOWNLOAD QUEUE CLEARED", "FILA DE DOWNLOAD LIMPA" },
    { "DOWNLOADING - PLEASE WAIT", "BAIXANDO - AGUARDE" },
    { "DRIVE: *", "UNIDADE: *" },
    { "ERROR READING LOCAL DIRECTORY", "ERRO AO LER A PASTA LOCAL" },
    { "FILE ALREADY EXISTS IN DOWNLOADS", "O ARQUIVO JÁ EXISTE EM DOWNLOADS" },
    { "FILE ALREADY EXISTS ON FTP SERVER", "O ARQUIVO JÁ EXISTE NO SERVIDOR FTP" },
    { "FILE SELECTED - OPEN NOT SUPPORTED", "ARQUIVO SELECIONADO - ABRIR NÃO É SUPORTADO" },
    { "FOLDER CREATED", "PASTA CRIADA" },
    { "FTP CONNECTION LOST", "CONEXÃO FTP PERDIDA" },
    { "FTP DISCONNECTED", "FTP DESCONECTADO" },
    { "FTP LIST FAILED", "FALHA AO LISTAR O FTP" },
    { "FTP LIST FAILED - CHECK SERVER LOG", "FALHA AO LISTAR O FTP - VEJA O LOG DO SERVIDOR" },
    { "INVALID PATH", "CAMINHO INVÁLIDO" },
    { "ITEM DELETED", "ITEM EXCLUÍDO" },
    { "ITEM RENAMED", "ITEM RENOMEADO" },
    { "LANGUAGE: *", "IDIOMA: *" },
    { "LOCAL DESTINATION PATH TOO LONG", "CAMINHO LOCAL DE DESTINO LONGO DEMAIS" },
    { "LOCAL FILE PATH TOO LONG", "CAMINHO DO ARQUIVO LOCAL LONGO DEMAIS" },
    { "LOCAL PATH TOO LONG", "CAMINHO LOCAL LONGO DEMAIS" },
    { "MARK ITEMS WITH Y ON THE REMOTE PANEL FIRST", "MARQUE ITENS COM Y NO PAINEL REMOTO PRIMEIRO" },
    { "NO OTHER STORAGE UNIT FOUND", "NENHUMA OUTRA UNIDADE ENCONTRADA" },
    { "OPEN / DOWNLOAD", "ABRIR / BAIXAR" },
    { "PARENT DIRECTORY FAILED", "FALHA AO VOLTAR UMA PASTA" },
    { "PARENT DIRECTORY LOADED", "PASTA ANTERIOR CARREGADA" },
    { "PATH TOO LONG", "CAMINHO LONGO DEMAIS" },
    { "PLEASE WAIT...", "AGUARDE..." },
    { "QUEUE FINISHED: * COMPLETED", "FILA CONCLUÍDA: * CONCLUÍDOS" },
    { "QUEUE MANAGEMENT CLOSED", "GERENCIAR FILA FECHADO" },
    { "REMOTE DIRECTORY LOADED", "PASTA REMOTA CARREGADA" },
    { "RENAME CANCELLED", "RENOMEAÇÃO CANCELADA" },
    { "RENAME CANCELLED: SAME NAME", "RENOMEAÇÃO CANCELADA: MESMO NOME" },
    { "RENAME ERROR: *", "ERRO AO RENOMEAR: *" },
    { "RENAME FAILED: PATH TOO LONG", "FALHA AO RENOMEAR: CAMINHO LONGO DEMAIS" },
    { "SELECT A DIRECTORY", "SELECIONE UMA PASTA" },
    { "SELECT A FILE FIRST", "SELECIONE UM ARQUIVO PRIMEIRO" },
    { "SELECT AN ITEM FIRST", "SELECIONE UM ITEM PRIMEIRO" },
    { "SELECT FILE AND CONNECT FTP FIRST", "SELECIONE UM ARQUIVO E CONECTE AO FTP PRIMEIRO" },
    { "SELECTED QUEUE ITEM REMOVED", "ITEM DA FILA REMOVIDO" },
    { "SWITCH TO THE REMOTE PANEL (RIGHT) TO MARK ITEMS", "VÁ PARA O PAINEL REMOTO (DIREITA) PARA MARCAR ITENS" },
    { "THEME UPDATED", "TEMA ATUALIZADO" },
    { "TRANSFER QUEUE IS FULL", "A FILA DE TRANSFERÊNCIAS ESTÁ CHEIA" },
    { "TYPE     NAME", "TIPO      NOME" },
    { "UPLOAD ADDED TO TRANSFER QUEUE", "UPLOAD ADICIONADO À FILA" },
    { "UPLOAD CANCELLED", "UPLOAD CANCELADO" },
    { "UPLOAD FAILED - CHECK FTP SERVER LOG", "UPLOAD FALHOU - VEJA O LOG DO SERVIDOR FTP" },
    { "UPLOAD FOLDERS NOT SUPPORTED YET", "ENVIO DE PASTAS AINDA NÃO É SUPORTADO" },
    { "UPLOAD OK: * BYTES", "UPLOAD CONCLUÍDO: * BYTES" },
    { "UPLOAD QUEUE CLEARED", "FILA DE UPLOAD LIMPA" },
    { "UPLOADING - PLEASE WAIT", "ENVIANDO - AGUARDE" },
    { "WAITING FOR XBOX SYSTEM KEYBOARD...", "AGUARDANDO O TECLADO DO XBOX..." },
    { "XEX LAUNCH FAILED: *", "FALHA AO ABRIR O XEX: *" },
    { "XEX PATH TOO LONG", "CAMINHO DO XEX LONGO DEMAIS" },
    { "Y: mark on the REMOTE panel   >   LEFT: go to LOCAL and pick the folder   >   RB: download",
      "Y: marcar no painel REMOTO   >   ESQUERDA: ir ao LOCAL e escolher a pasta   >   RB: baixar" },
    { "MARKED: *", "MARCADO: *" },
    { "UNMARKED: *", "DESMARCADO: *" },
    { "DONE: * OK, * SKIPPED, * FAILED  (* FILES)", "CONCLUÍDO: * OK, * IGNORADOS, * COM FALHA  (* ARQUIVOS)" },
    { "CANCELLED: * OK, * SKIPPED, * FAILED  (* FILES)", "CANCELADO: * OK, * IGNORADOS, * COM FALHA  (* ARQUIVOS)" },
    { "ITEMS: *+ (LIST TRUNCATED)", "ITENS: *+ (LISTA TRUNCADA)" },
    { "ITEMS: *", "ITENS: *" },
    { "* ITEMS", "* ITENS" },
    { "* FILES", "* ARQUIVOS" },
    { "DESTINATION NOT AVAILABLE", "DESTINO INDISPONÍVEL" },
    { "[FILE]", "[ARQ]" },
    { "CONNECTING...", "CONECTANDO..." },
};

static const char *translate_phrase_pt(const char *text)
{
    static char outputs[4][320];
    static unsigned next_output;
    for (size_t i = 0; i < sizeof(pt_phrases) / sizeof(pt_phrases[0]); i++) {
        const char *pattern = pt_phrases[i].en;
        if (!strchr(pattern, '*')) {
            if (strcmp(text, pattern) == 0)
                return pt_phrases[i].pt;
            continue;
        }
        /* casamento com curingas: capturas em ordem */
        const char *caps[8];
        size_t cap_len[8];
        int cap_count = 0;
        const char *p = pattern, *t = text;
        int ok = 1;
        while (*p && *p != '*') {
            if (*p != *t) { ok = 0; break; }
            p++; t++;
        }
        while (ok && *p == '*') {
            p++;
            const char *seg = p;
            size_t seg_len = 0;
            while (seg[seg_len] && seg[seg_len] != '*')
                seg_len++;
            if (cap_count >= 8) { ok = 0; break; }
            caps[cap_count] = t;
            if (seg_len == 0) {
                cap_len[cap_count++] = strlen(t);
                t += strlen(t);
                p = seg;
                break;
            }
            char literal[64];
            if (seg_len >= sizeof(literal)) { ok = 0; break; }
            memcpy(literal, seg, seg_len);
            literal[seg_len] = '\0';
            const char *found;
            if (seg[seg_len] == '\0') {              /* ultimo trecho: precisa ser o fim */
                size_t tl = strlen(t);
                if (tl < seg_len || strcmp(t + tl - seg_len, literal) != 0) { ok = 0; break; }
                found = t + tl - seg_len;
            } else {
                found = strstr(t, literal);
                if (!found) { ok = 0; break; }
            }
            cap_len[cap_count++] = (size_t)(found - t);
            t = found + seg_len;
            p = seg + seg_len;
        }
        if (!ok || *p != '\0' || *t != '\0')
            continue;
        char *out = outputs[next_output++ % 4];
        size_t used = 0;
        int used_caps = 0;
        for (const char *q = pt_phrases[i].pt; *q && used + 1 < sizeof(outputs[0]); q++) {
            if (*q == '*' && used_caps < cap_count) {
                size_t n = cap_len[used_caps];
                if (used + n + 1 > sizeof(outputs[0]))
                    n = sizeof(outputs[0]) - used - 1;
                memcpy(out + used, caps[used_caps], n);
                used += n;
                used_caps++;
            } else {
                out[used++] = *q;
            }
        }
        out[used] = '\0';
        return out;
    }
    return text;
}

static const char *translate_text(const char *source)
{
    if (!source || language_index == 0) return source;
    struct Translation { const char *en, *pt, *es, *it, *zh; };
    static const struct Translation words[] = {
        {"MAIN MENU", "MENU PRINCIPAL", "MENU PRINCIPAL", "MENU PRINCIPALE", "主菜单"},
        {"Configure an FTP connection and access a server.", "Configure uma conexão FTP e acesse um servidor.", "Configure una conexion FTP y acceda a un servidor.", "Configura una connessione FTP e accedi a un server.", "配置FTP连接并访问服务器。"},
        {"Browse local Xbox storage and remote FTP files.", "Navegue no armazenamento local do Xbox e nos arquivos FTP remotos.", "Explore el almacenamiento local de Xbox y los archivos FTP remotos.", "Esplora la memoria Xbox locale e i file FTP remoti.", "浏览Xbox本地存储和远程FTP文件。"},
        {"Connect quickly to one of your saved FTP servers.", "Conecte rapidamente a um servidor FTP favorito.", "Conéctese rápidamente a un servidor FTP favorito.", "Connettiti rapidamente a un server FTP preferito.", "快速连接到收藏的FTP服务器。"},
        {"View, start and manage queued file transfers.", "Visualize, inicie e gerencie transferências na fila.", "Vea, inicie y gestione las transferencias en cola.", "Visualizza, avvia e gestisci i trasferimenti in coda.", "查看、启动和管理排队的文件传输。"},
        {"Customize download folder, theme and language.", "Personalize a pasta de download, o tema e o idioma.", "Personalice la carpeta de descarga, el tema y el idioma.", "Personalizza la cartella di download, il tema e la lingua.", "自定义下载文件夹、主题和语言。"},
        {"EXPLORER FTP", "EXPLORER FTP", "EXPLORER FTP", "EXPLORER FTP", "FTP资源管理器"},
        {"BACK TO PREVIOUS FOLDER", "VOLTAR PARA PASTA ANTERIOR", "VOLVER A LA CARPETA ANTERIOR", "TORNA ALLA CARTELLA PRECEDENTE", "返回上一级文件夹"},
        {"LOCAL PANEL", "PAINEL LOCAL", "PANEL LOCAL", "PANNELLO LOCALE", "本地面板"},
        {"REMOTE PANEL", "PAINEL REMOTO", "PANEL REMOTO", "PANNELLO REMOTO", "远程面板"},
        {"SAVED SERVERS", "SERVIDORES FAVORITOS", "SERVIDORES FAVORITOS", "SERVER PREFERITI", "收藏服务器"},
        {"CONNECT", "CONECTAR", "CONECTAR", "CONNETTI", "连接"},
        {"OPEN PANEL", "ABRIR PAINEL", "ABRIR PANEL", "APRI PANNELLO", "打开面板"},
        {"CONNECT TO SERVER", "CONECTAR AO SERVIDOR", "CONECTAR AL SERVIDOR", "CONNETTI AL SERVER", "连接服务器"},
        {"FILE MANAGER", "GERENCIADOR DE ARQUIVOS", "GESTOR DE ARCHIVOS", "GESTIONE FILE", "文件管理器"},
        {"SAVED SERVERS", "SERVIDORES SALVOS", "SERVIDORES GUARDADOS", "SERVER SALVATI", "已保存服务器"},
        {"TRANSFERS", "TRANSFERÊNCIAS", "TRANSFERENCIAS", "TRASFERIMENTI", "传输"},
        {"SETTINGS", "CONFIGURAÇÕES", "AJUSTES", "IMPOSTAZIONI", "设置"},
        {"REMOTE FILE MANAGER", "ARQUIVOS REMOTOS", "ARCHIVOS REMOTOS", "FILE REMOTI", "远程文件"},
        {"DOWNLOAD LOCATION", "PASTA DE DOWNLOAD", "CARPETA DE DESCARGA", "CARTELLA DOWNLOAD", "下载目录"},
        {"COLOR THEME", "TEMA DE CORES", "TEMA DE COLOR", "TEMA COLORE", "颜色主题"},
        {"LANGUAGE", "IDIOMA", "IDIOMA", "LINGUA", "语言"},
        {"QUEUE MANAGEMENT", "GERENCIAR FILA", "GESTIONAR COLA", "GESTIONE CODA", "队列管理"},
        {"SELECT DOWNLOAD FOLDER", "ESCOLHER PASTA DE DOWNLOAD", "ELEGIR CARPETA DE DESCARGA", "SCEGLI CARTELLA DOWNLOAD", "选择下载文件夹"},
        {"QUEUE IS EMPTY", "FILA VAZIA", "COLA VACIA", "CODA VUOTA", "队列为空"},
        {"PENDING ITEMS:", "ITENS PENDENTES:", "ELEMENTOS PENDIENTES:", "ELEMENTI IN ATTESA:", "待处理项目："},
        {"DOWNLOAD", "DOWNLOAD", "DESCARGA", "DOWNLOAD", "下载"},
        {"UPLOAD", "UPLOAD", "SUBIDA", "CARICAMENTO", "上传"},
        {"BACK", "VOLTAR", "VOLVER", "INDIETRO", "返回"},
        {"OPEN FOLDER", "ABRIR PASTA", "ABRIR CARPETA", "APRI CARTELLA", "打开文件夹"},
        {"SELECT FOLDER", "CONFIRMAR PASTA", "SELECCIONAR CARPETA", "SELEZIONA CARTELLA", "选择文件夹"},
        {"EMPTY FOLDER - PRESS A TO SELECT", "PASTA VAZIA - A CONFIRMA", "CARPETA VACIA - A SELECCIONA", "CARTELLA VUOTA - A SELEZIONA", "空文件夹 - 按A选择"},
        {"CONFIGURATION READY", "CONFIGURAÇÕES PRONTAS", "CONFIGURACION LISTA", "CONFIGURAZIONE PRONTA", "配置就绪"},
        {"STORAGE:", "ARMAZENAMENTO:", "ALMACENAMIENTO:", "ARCHIVIAZIONE:", "存储："},
        {"[HDD] INTERNAL", "[HDD] INTERNO", "[HDD] INTERNO", "[HDD] INTERNO", "[硬盘] 内置"},
        {"[USB] EXTERNAL", "[USB] EXTERNO", "[USB] EXTERNO", "[USB] ESTERNO", "[USB] 外置"},
        {"[GAME] SYSTEM", "[GAME] SISTEMA", "[GAME] SISTEMA", "[GAME] SISTEMA", "[游戏] 系统"},
        {"SELECT", "SELECIONAR", "SELECCIONAR", "SELEZIONA", "选择"},
        {"EDIT / SELECT", "EDITAR / SELECIONAR", "EDITAR / SELECCIONAR", "MODIFICA / SELEZIONA", "编辑/选择"},
        {"OPEN / CHANGE", "ABRIR / ALTERAR", "ABRIR / CAMBIAR", "APRI / MODIFICA", "打开/更改"},
        {"REMOVE ITEM", "REMOVER ITEM", "ELIMINAR ELEMENTO", "RIMUOVI ELEMENTO", "移除项目"},
        {"CLEAR DOWNLOADS", "LIMPAR DOWNLOADS", "BORRAR DESCARGAS", "SVUOTA DOWNLOAD", "清除下载"},
        {"CLEAR UPLOADS", "LIMPAR UPLOADS", "BORRAR SUBIDAS", "SVUOTA UPLOAD", "清除上传"},
        {"QUEUE DOWNLOAD", "ADICIONAR DOWNLOAD", "AÑADIR DESCARGA", "AGGIUNGI DOWNLOAD", "加入下载队列"},
        {"QUEUE UPLOAD", "ADICIONAR UPLOAD", "AÑADIR SUBIDA", "AGGIUNGI UPLOAD", "加入上传队列"},
        {"QUEUE FILES / FOLDERS", "ENFILEIRAR ARQUIVOS / PASTAS", "ENCOLAR ARCHIVOS / CARPETAS", "METTI IN CODA FILE / CARTELLE", "文件/文件夹入队"},
        {"PARENT / CANCEL", "VOLTAR / CANCELAR", "PADRE / CANCELAR", "INDIETRO / ANNULLA", "上级/取消"},
        {"PARENT", "VOLTAR", "PADRE", "INDIETRO", "上级"},
        {"OPEN FOLDER", "ABRIR PASTA", "ABRIR CARPETA", "APRI CARTELLA", "打开文件夹"},
        {"SELECT FOLDER", "CONFIRMAR PASTA", "SELECCIONAR CARPETA", "SELEZIONA CARTELLA", "选择文件夹"},
        {"DOWNLOAD LOCATION UPDATED", "PASTA DE DOWNLOAD ATUALIZADA", "CARPETA DE DESCARGA ACTUALIZADA", "CARTELLA DOWNLOAD AGGIORNATA", "下载目录已更新"},
        {"INVALID DOWNLOAD LOCATION", "PASTA DE DOWNLOAD INVÁLIDA", "CARPETA DE DESCARGA NO VALIDA", "CARTELLA DOWNLOAD NON VALIDA", "下载目录无效"},
        {"CONNECTING...", "CONECTANDO...", "CONECTANDO...", "CONNESSIONE...", "正在连接..."},
        {"DISCONNECT", "DESCONECTAR", "DESCONECTAR", "DISCONNETTI", "断开连接"},
        {"STATUS:", "ESTADO:", "ESTADO:", "STATO:", "状态："},
        {"PATH:", "CAMINHO:", "RUTA:", "PERCORSO:", "路径："},
        {"EMPTY DIRECTORY", "PASTA VAZIA", "CARPETA VACIA", "CARTELLA VUOTA", "目录为空"},
        {"DIRECTORY UPDATED", "PASTA ATUALIZADA", "DIRECTORIO ACTUALIZADO", "CARTELLA AGGIORNATA", "目录已更新"},
        {"TRANSFER MANAGER", "GERENCIADOR DE TRANSFERÊNCIAS", "GESTOR DE TRANSFERENCIAS", "GESTIONE TRASFERIMENTI", "传输管理器"},
        {"TRANSFER IN PROGRESS", "TRANSFERÊNCIA EM ANDAMENTO", "TRANSFERENCIA EN CURSO", "TRASFERIMENTO IN CORSO", "传输进行中"},
        {"RECENT HISTORY:", "HISTÓRICO RECENTE:", "HISTORIAL RECIENTE:", "CRONOLOGIA RECENTE:", "最近记录："},
        {"START QUEUE", "INICIAR FILA", "INICIAR COLA", "AVVIA CODA", "开始队列"},
        {"PENDING TRANSFERS:", "TRANSFERÊNCIAS PENDENTES:", "TRANSFERENCIAS PENDIENTES:", "TRASFERIMENTI IN ATTESA:", "待处理传输："},
        {"BACK: EXIT", "BACK: SAIR", "BACK: SALIR", "BACK: ESCI", "BACK: 退出"},
        {"SYSTEM: INITIALIZED", "SISTEMA: INICIALIZADO", "SISTEMA: INICIALIZADO", "SISTEMA: INIZIALIZZATO", "系统：已初始化"},
        {"READY - SELECT AN OPTION", "PRONTO - SELECIONE UMA OPÇÃO", "LISTO - ELIJA UNA OPCION", "PRONTO - SELEZIONA UN'OPZIONE", "就绪 - 请选择选项"},
        {"DOWNLOAD TARGET:", "DESTINO DO DOWNLOAD:", "DESTINO DE DESCARGA:", "DESTINAZIONE DOWNLOAD:", "下载目标："},
        {"LOCAL FILE MANAGER", "GERENCIADOR LOCAL", "GESTOR LOCAL", "GESTIONE LOCALE", "本地文件管理器"},
        {"OPEN", "ABRIR", "ABRIR", "APRI", "打开"},
        {"NEW FOLDER", "NOVA PASTA", "NUEVA CARPETA", "NUOVA CARTELLA", "新建文件夹"},
        {"RENAME", "RENOMEAR", "RENOMBRAR", "RINOMINA", "重命名"},
        {"DELETE", "EXCLUIR", "ELIMINAR", "ELIMINA", "删除"},
        {"UPLOAD TO FTP", "ENVIAR AO FTP", "SUBIR AL FTP", "CARICA SU FTP", "上传到FTP"},
        {"EXECUTE", "EXECUTAR", "EJECUTAR", "ESEGUI", "执行"},
        {"QUEUE UPLOAD", "ENFILEIRAR ENVIO", "ENCOLAR SUBIDA", "ACCODA UPLOAD", "加入上传队列"},
        {"CONNECT TO FTP SERVER FIRST", "CONECTE AO SERVIDOR FTP PRIMEIRO", "CONECTE PRIMERO AL SERVIDOR FTP", "CONNETTERSI PRIMA AL SERVER FTP", "请先连接FTP服务器"},
        {"DUAL PANEL", "PAINEL DUPLO", "PANEL DOBLE", "PANNELLO DOPPIO", "双面板"},
        {"LOCAL", "LOCAL", "LOCAL", "LOCALE", "本地"},
        {"REMOTE", "REMOTO", "REMOTO", "REMOTO", "远程"},
        {"NAME", "NOME", "NOMBRE", "NOME", "名称"},
        {"SIZE", "TAMANHO", "TAMAÑO", "DIMENSIONE", "大小"},
        {"MARK", "MARCAR", "MARCAR", "SEGNA", "标记"},
        {"DOWNLOAD MARKED", "BAIXAR MARCADOS", "DESCARGAR MARCADOS", "SCARICA SEGNATI", "下载已标记"},
        {"DRIVE", "UNIDADE", "UNIDAD", "UNITA", "驱动器"},
        {"DOWNLOADING", "BAIXANDO", "DESCARGANDO", "DOWNLOAD IN CORSO", "正在下载"},
        {"MARKED:", "MARCADOS:", "MARCADOS:", "SEGNATI:", "已标记："},
        {"DESTINATION:", "DESTINO:", "DESTINO:", "DESTINAZIONE:", "目标："},
        {"DPAD: MOVE   LEFT/RIGHT: SWITCH PANEL", "DPAD: MOVER   ESQ/DIR: TROCAR PAINEL", "DPAD: MOVER   IZQ/DER: CAMBIAR PANEL", "DPAD: MUOVI   SX/DX: CAMBIA PANNELLO", "方向键：移动   左右：切换面板"},
        {"TURN ON HTTP SERVER", "LIGAR SERVIDOR HTTP", "ENCENDER SERVIDOR HTTP", "AVVIA SERVER HTTP", "启动HTTP服务器"},
        {"HTTP SERVER SETTINGS", "CONFIGURAÇÕES DO SERVIDOR HTTP", "AJUSTES DEL SERVIDOR HTTP", "IMPOSTAZIONI SERVER HTTP", "HTTP服务器设置"},
        {"ON", "LIGADO", "ACTIVADO", "ACCESO", "开"},
        {"OFF", "DESLIGADO", "DESACTIVADO", "SPENTO", "关"},
        {"CHANGE", "ALTERAR", "CAMBIAR", "MODIFICA", "更改"},
        {"CLEAR LOG", "LIMPAR LOG", "BORRAR REGISTRO", "CANCELLA LOG", "清除日志"},
        {"SHARE THIS FOLDER", "COMPARTILHAR ESTA PASTA", "COMPARTIR ESTA CARPETA", "CONDIVIDI QUESTA CARTELLA", "共享此文件夹"}
    };
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
        if (strcmp(source, words[i].en) == 0) {
            if (language_index == 1) return words[i].pt;
            if (language_index == 2) return words[i].es;
            return words[i].it;
        }
    }
    if (language_index == 1)
        return translate_phrase_pt(source);
    return source;
}

/* Todo texto desenhado passa pela traducao (tabela + frases com curinga). */
static void app_text_draw(uint32_t x, uint32_t y, uint32_t scale, uint32_t color, const char *text)
{
    xsdk_text_draw(x, y, scale, color, translate_text(text));
}
#define xsdk_text_draw app_text_draw

/* Titulo do programa com os creditos logo abaixo. */
static void draw_app_title(uint32_t x, uint32_t y)
{
    xsdk_text_draw(x, y, 2, BLUE, "ABOBORA SERVER FILE");
    xsdk_text_draw(x, y + 32, 1, GRAY, "POWER BY JUNIORHDK");
}

static void draw_button_legend(int x, int y, const ButtonHint *hints,
                               size_t count)
{
    int cursor_x = x;
    int cursor_y = y;
    const int right_limit = 1200;
    for (size_t i = 0; i < count; i++) {
        const int key_width = 30;
        const int gap_after_key = 14;
        const int gap_after_item = 24;
        int label_width = (int)strlen(translate_text(hints[i].label)) * XSDK_TEXT_CELL_WIDTH;
        int item_width = key_width + gap_after_key + label_width + gap_after_item;
        if (cursor_x + item_width > right_limit && cursor_x != x) {
            cursor_x = x;
            cursor_y += 25;
        }
        /* O "O" ampliado forma o aro do botao; a letra branca fica centralizada. */
        xsdk_text_draw(cursor_x, cursor_y - 3, 2, hints[i].color, translate_text("O"));
        xsdk_text_draw(cursor_x + 5, cursor_y + 3, 1, WHITE, hints[i].button);
        xsdk_text_draw(cursor_x + key_width + gap_after_key, cursor_y, 1, GRAY, translate_text(hints[i].label));
        cursor_x += item_width;
    }
}

#define HINT_A(label) { "A", label, GREEN }
#define HINT_B(label) { "B", label, 0xFFFF5555 }
#define HINT_X(label) { "X", label, 0xFF4D9DFF }
#define HINT_Y(label) { "Y", label, YELLOW }
#define HINT_RB(label) { "RB", label, 0xFFC8C8C8 }

static char host[32] = "192.168.1.10"; /* IPv4 ou DNS/DDNS com ate 30 caracteres */
static char port[8] = "2121";
static char username[64] = "xbox";
static char password[64] = "xbox";
static FtpSession ftp_session = { .socket_fd = -1 };

#define TRANSFER_QUEUE_MAX 16
#define TRANSFER_HISTORY_MAX 8

typedef enum { TRANSFER_DOWNLOAD = 0, TRANSFER_UPLOAD = 1 } TransferDirection;
typedef struct {
    TransferDirection direction;
    int is_directory;
    char local_path[LOCAL_FS_MAX_PATH];
    char remote_path[256];
    char name[FTP_ENTRY_NAME];
    unsigned long long size; /* tamanho conhecido pelo LIST; 0 = desconhecido (nao persiste) */
} TransferItem;

typedef struct {
    char text[128];
} TransferHistoryEntry;

static TransferItem transfer_queue[TRANSFER_QUEUE_MAX];
static size_t transfer_queue_count;
static TransferHistoryEntry transfer_history[TRANSFER_HISTORY_MAX];
static size_t transfer_history_count;
#define TRANSFER_QUEUE_FILE "hdd:/AboboraFTP/transfer_queue.cfg"
static void save_transfer_queue(void);
static void load_transfer_queue(void);

static bool ensure_local_directory(const char *path);
static size_t storage_index_for_path(const char *path);
static size_t storage_find_available(size_t start, int direction);
static int storage_unit_available(size_t index);
static const char *storage_units[] = { "hdd:", "usb:", "game:" };
#define STORAGE_UNIT_COUNT (sizeof(storage_units) / sizeof(storage_units[0]))

#define SETTINGS_FILE "hdd:/AboboraFTP/settings.cfg"
#define SETTINGS_DIR  "hdd:/AboboraFTP"
static char download_path[LOCAL_FS_MAX_PATH] = "hdd:/Downloads";
static unsigned int theme_index;
static const char *language_names[] = { "ENGLISH", "PORTUGUES-BR", "ESPANOL", "ITALIANO" };
static const char *theme_names[] = { "XBOX BLUE", "AURORA PURPLE", "DARK GREEN", "AMBER" };
static const uint32_t theme_palettes[][6] = {
    { 0xFF45A7FF, 0xFFFFFFFF, 0xFF9AA9BA, 0xFF56D69A, 0xFF65B9FF, 0xFFFFD166 },
    { 0xFFB18CFF, 0xFFFFFFFF, 0xFFAAA0BC, 0xFF69D6B0, 0xFFD0B7FF, 0xFFFFC978 },
    { 0xFF67D69A, 0xFFFFFFFF, 0xFFA0B7AA, 0xFF7FE0A8, 0xFF8BE6B1, 0xFFE0D27A },
    { 0xFFFFB84D, 0xFFFFFFFF, 0xFFB8A995, 0xFF8DD6A2, 0xFFFFCE7A, 0xFFFF8C69 }
};

/* =========================================================
   TELA PRINCIPAL
   ========================================================= */

static void draw_main(
    uint32_t width,
    uint32_t height,
    uint32_t selected,
    const char *status)
{
    char line[160];
    HttpStats stats;

    xsdk_gpu_set_target(width, height);

    draw_app_title(65, 45);
    xsdk_text_draw(65, 145, 1, WHITE, "MAIN MENU");

    for (uint32_t i = 0; i < MENU_COUNT; i++) {
        uint32_t y = 185 + i * 78;

        if (i == selected) {
            xsdk_text_draw(65, y, 2, SELECTED, ">");
            xsdk_text_draw(105, y, 2, WHITE, menu_items[i]);
            xsdk_text_draw(105, y + 27, 1, GRAY, menu_descriptions[i]);
        } else {
            xsdk_text_draw(105, y, 2, GRAY, menu_items[i]);
        }
    }

    xsdk_text_draw(65, 500, 1, YELLOW, status);

    /* Estado dos tres modulos, sempre visivel: ligado (verde) ou desligado (cinza). */
    if (ftp_server_running()) {
        ftp_server_get_stats(&stats);
        snprintf(line, sizeof(line), "FTP SERVER: ON  ftp://%s:%u/", stats.local_ip, (unsigned)stats.port);
        xsdk_text_draw(65, 530, 1, GREEN, line);
    } else {
        xsdk_text_draw(65, 530, 1, GRAY, "FTP SERVER: OFF");
    }
    if (http_server_running()) {
        http_server_get_stats(&stats);
        snprintf(line, sizeof(line), "HTTP SERVER: ON  http://%s:%u/", stats.local_ip, (unsigned)stats.port);
        xsdk_text_draw(65, 554, 1, GREEN, line);
    } else {
        xsdk_text_draw(65, 554, 1, GRAY, "HTTP SERVER: OFF");
    }
    if (ftp_is_connected(&ftp_session)) {
        snprintf(line, sizeof(line), "FTP CLIENT: CONNECTED  %.96s:%.7s", ftp_session.host, ftp_session.port);
        xsdk_text_draw(65, 578, 1, GREEN, line);
    } else {
        xsdk_text_draw(65, 578, 1, GRAY, "FTP CLIENT: DISCONNECTED");
    }
    xsdk_text_draw(65, 612, 1, GREEN, "SYSTEM: INITIALIZED");

    const ButtonHint hints[] = { HINT_A("SELECT"), HINT_B("BACK") };
    draw_button_legend(65, 650, hints, sizeof(hints) / sizeof(hints[0]));
    xsdk_text_draw(430, 650, 1, GRAY, "BACK: EXIT");
}

/* =========================================================
   CAMPOS DA CONEXAO FTP
   ========================================================= */

static void draw_field(
    int y,
    const char *label,
    const char *value,
    bool selected,
    bool editing,
    size_t cursor,
    bool hidden)
{
    uint32_t color = selected ? SELECTED : GRAY;

    xsdk_text_draw(85, y, 1, color, label);

    char display[128];
    size_t length = strlen(value);

    if (hidden) {
        if (length >= sizeof(display))
            length = sizeof(display) - 1;

        for (size_t i = 0; i < length; i++)
            display[i] = '*';

        display[length] = '\0';
    } else {
        snprintf(display, sizeof(display), "%s", value);
    }

    xsdk_text_draw(350, y, 2, selected ? WHITE : GRAY, display);

    if (selected && editing) {
        char marker[2] = { '^', '\0' };

        xsdk_text_draw(
            350 + (uint32_t)cursor * 16,
            y + 25,
            1,
            YELLOW,
            marker
        );
    }
}

static void draw_connection(
    uint32_t width,
    uint32_t height,
    int selected,
    bool editing,
    size_t cursor,
    const char *status,
    bool connected)
{
    xsdk_gpu_set_target(width, height);

    draw_app_title(65, 45);
    xsdk_text_draw(65, 105, 2, WHITE, translate_text("CONNECT TO SERVER"));

    draw_field(190, "SERVER / DDNS HOST:", host,
        selected == 0, editing, cursor, false);

    draw_field(265, "PORT:", port,
        selected == 1, editing, cursor, false);

    draw_field(340, "USERNAME:", username,
        selected == 2, editing, cursor, false);

    draw_field(415, "PASSWORD:", password,
        selected == 3, editing, cursor, true);

    const char *action_label = connected ? "DISCONNECT" : "CONNECT";
    if (selected == 4) {
        xsdk_text_draw(85, 500, 2, SELECTED, ">");
        xsdk_text_draw(120, 500, 2, WHITE, action_label);
    } else {
        xsdk_text_draw(105, 500, 2, GRAY, action_label);
    }

    xsdk_text_draw(65, 560, 1, GREEN, translate_text("STATUS:"));
    xsdk_text_draw(155, 560, 1, WHITE, status);

    xsdk_text_draw(65, 650, 1, GRAY, translate_text("DPAD: NAVIGATE"));
    const ButtonHint hints[] = { HINT_A("EDIT / SELECT"), HINT_B("BACK") };
    draw_button_legend(210, 650, hints, sizeof(hints) / sizeof(hints[0]));
}

/* =========================================================
   TECLADO NATIVO DO XBOX PARA OS CAMPOS DE CONEXAO
   ========================================================= */

static void ascii_to_utf16(const char *source, uint16_t *destination,
                           size_t destination_chars)
{
    if (destination_chars == 0)
        return;

    size_t i = 0;
    while (source[i] != '\0' && i + 1 < destination_chars) {
        destination[i] = (uint8_t)source[i];
        i++;
    }
    destination[i] = 0;
}

static void utf16_to_ascii(const uint16_t *source, char *destination,
                           size_t destination_bytes, size_t max_chars)
{
    if (destination_bytes == 0)
        return;

    size_t i = 0;
    while (source[i] != 0 && i < max_chars && i + 1 < destination_bytes) {
        /* Host, porta, usuário e senha são campos ASCII no cliente FTP. */
        uint16_t character = source[i];
        if (character >= 0x20 && character <= 0x7E)
            destination[i] = (char)character;
        else
            destination[i] = '?';
        i++;
    }
    destination[i] = '\0';
}

static bool run_native_connection_keyboard(
    uint32_t width,
    uint32_t height,
    int selected,
    char *status,
    size_t status_size)
{
    char *value = NULL;
    size_t value_size = 0;
    size_t max_chars = 0;
    const char *title_ascii = "Edit FTP field";
    const char *description_ascii = "Enter the value using the Xbox keyboard";

    switch (selected) {
        case 0:
            value = host;
            value_size = sizeof(host);
            max_chars = 30;
            title_ascii = "FTP server / DDNS";
            description_ascii = "Enter IP address or DDNS hostname";
            break;
        case 1:
            value = port;
            value_size = sizeof(port);
            max_chars = value_size - 1;
            title_ascii = "FTP port";
            description_ascii = "Enter the FTP server port";
            break;
        case 2:
            value = username;
            value_size = sizeof(username);
            max_chars = value_size - 1;
            title_ascii = "FTP username";
            description_ascii = "Enter the FTP username";
            break;
        case 3:
            value = password;
            value_size = sizeof(password);
            max_chars = value_size - 1;
            title_ascii = "FTP password";
            description_ascii = "Enter the FTP password";
            break;
        default:
            return false;
    }

    uint16_t title[64] = { 0 };
    uint16_t description[96] = { 0 };
    uint16_t default_text[128] = { 0 };
    uint16_t result_text[128] = { 0 };
    ascii_to_utf16(title_ascii, title, sizeof(title) / sizeof(title[0]));
    ascii_to_utf16(description_ascii, description,
                   sizeof(description) / sizeof(description[0]));
    ascii_to_utf16(value, default_text,
                   sizeof(default_text) / sizeof(default_text[0]));

    uint32_t user_index = XSDK_XAM_USER_NONE;
    char gamertag[XSDK_XAM_GAMERTAG_BYTES] = { 0 };
    if (xsdk_xam_signed_in_user(&user_index, gamertag) != ERROR_SUCCESS)
        user_index = XSDK_XAM_USER_NONE;

    XAM_OVERLAPPED overlapped;
    xsdk_xam_prepare(&overlapped);
    uint32_t returned = xsdk_xam_keyboard(
        user_index,
        title,
        description,
        default_text,
        result_text,
        (uint32_t)(sizeof(result_text) / sizeof(result_text[0])),
        &overlapped
    );
    uint32_t keyboard_result = xsdk_xam_returned(&overlapped, returned);

    /* XAM's dialog must be polled once per presented frame. Do not block here. */
    while (keyboard_result == ERROR_IO_PENDING ||
           keyboard_result == ERROR_IO_INCOMPLETE) {
        uint32_t address = 0;
        NTSTATUS present_result = xsdk_present_begin(&address, BEGIN_TIMEOUT_MS);
        if (!NT_SUCCESS(present_result)) {
            snprintf(status, status_size, "KEYBOARD DISPLAY FAILED");
            return false;
        }

        draw_connection(width, height, selected, false, 0, status,
                        ftp_is_connected(&ftp_session) != 0);
        xsdk_gpu_resolve(address, width, height, BACKGROUND);
        xsdk_present_end();

        keyboard_result = xsdk_xam_wait(&overlapped, 0, NULL);
    }

    if (keyboard_result != ERROR_SUCCESS) {
        snprintf(status, status_size, "KEYBOARD CANCELLED");
        return false;
    }

    utf16_to_ascii(result_text, value, value_size, max_chars);
    snprintf(status, status_size, "FIELD UPDATED");
    return true;
}

/* =========================================================
   TELA DE CONEXAO FTP
   ========================================================= */

static void run_connection_screen(
    uint32_t width,
    uint32_t height)
{
    /* A tela abre no campo Host selecionado; o teclado só abre após pressionar A. */
    int selected = ftp_is_connected(&ftp_session) ? 4 : 0;
    /* Ignora o A que abriu esta tela; exige soltar e pressionar novamente. */
    uint16_t previous_buttons = INPUT_GAMEPAD_A;

    char status[128];
    snprintf(status, sizeof(status), "%s",
        ftp_is_connected(&ftp_session) ? "FTP SESSION ACTIVE" : "EDIT SERVER DETAILS");

    for (;;) {
        INPUT_STATE input = { 0 };

        if (XamInputGetState(0, 0, &input) == ERROR_SUCCESS) {
            uint16_t buttons = input.gamepad.buttons;
            uint16_t pressed = buttons & (uint16_t)~previous_buttons;
            previous_buttons = buttons;

            if (pressed & INPUT_GAMEPAD_BACK)
                return;

            if (pressed & INPUT_GAMEPAD_B)
                return;

            if (pressed & INPUT_GAMEPAD_DPAD_UP) {
                if (selected > 0)
                    selected--;
            }

            if (pressed & INPUT_GAMEPAD_DPAD_DOWN) {
                if (selected < 4)
                    selected++;
            }

            if (pressed & INPUT_GAMEPAD_A) {
                if (selected < 4 && ftp_is_connected(&ftp_session)) {
                    snprintf(status, sizeof(status), "DISCONNECT BEFORE EDITING");
                } else if (selected < 4) {
                    run_native_connection_keyboard(
                        width, height, selected, status, sizeof(status));
                    /* Aguarda o botão A ser solto para não reutilizá-lo no menu. */
                    previous_buttons = INPUT_GAMEPAD_A;
                } else if (ftp_is_connected(&ftp_session)) {
                    ftp_disconnect(&ftp_session);
                    snprintf(status, sizeof(status), "FTP DISCONNECTED");
                    xsdk_log_write("XFTP: FTP session disconnected by user");
                } else {
                    FtpConfig config = { 0 };
                    FtpResult result = { 0 };

                    snprintf(config.host, sizeof(config.host), "%s", host);
                    snprintf(config.port, sizeof(config.port), "%s", port);
                    snprintf(config.username, sizeof(config.username), "%s", username);
                    snprintf(config.password, sizeof(config.password), "%s", password);
                    config.passive = 1;

                    snprintf(status, sizeof(status), "CONNECTING...");
                    xsdk_log_write("XFTP: opening persistent FTP session to %s:%s",
                        config.host, config.port);

                    int connected = ftp_connect(&config, &ftp_session, &result);
                    snprintf(status, sizeof(status), "%s", result.message);

                    if (connected == 0) {
                        selected = 4;
                        xsdk_log_write("XFTP: persistent FTP session active; socket=%d",
                            ftp_session.socket_fd);
                    } else {
                        xsdk_log_write("XFTP: connection failed: %s", status);
                    }
                }
            }
        }

        uint32_t address = 0;
        NTSTATUS result = xsdk_present_begin(&address, BEGIN_TIMEOUT_MS);
        if (!NT_SUCCESS(result))
            break;

        draw_connection(
            width, height, selected, false, 0, status,
            ftp_is_connected(&ftp_session) != 0
        );
        xsdk_gpu_resolve(address, width, height, BACKGROUND);
        xsdk_present_end();
    }
}

/* =========================================================
   EDITOR DE NOME DE ARQUIVO / PASTA
   ========================================================= */

static bool valid_entry_name(const char *name)
{
    if (name == NULL || name[0] == '\0')
        return false;

    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
        return false;

    if (strchr(name, '/') != NULL || strchr(name, '\\') != NULL ||
        strchr(name, ':') != NULL)
        return false;

    return true;
}

static bool run_name_editor(
    uint32_t width,
    uint32_t height,
    const char *title_ascii,
    char *value,
    size_t value_size)
{
    if (value == NULL || value_size < 2 || title_ascii == NULL)
        return false;

    /* O teclado XAM retorna texto UTF-16; os nomes usados pelo FTP/FS
       permanecem ASCII para manter compatibilidade com as APIs atuais. */
    uint16_t title[64] = { 0 };
    uint16_t description[96] = { 0 };
    uint16_t default_text[256] = { 0 };
    uint16_t result_text[256] = { 0 };

    ascii_to_utf16(title_ascii, title, sizeof(title) / sizeof(title[0]));
    ascii_to_utf16("Enter the new file or folder name", description,
                   sizeof(description) / sizeof(description[0]));
    ascii_to_utf16(value, default_text,
                   sizeof(default_text) / sizeof(default_text[0]));

    uint32_t user_index = XSDK_XAM_USER_NONE;
    char gamertag[XSDK_XAM_GAMERTAG_BYTES] = { 0 };
    if (xsdk_xam_signed_in_user(&user_index, gamertag) != ERROR_SUCCESS)
        user_index = XSDK_XAM_USER_NONE;

    XAM_OVERLAPPED overlapped;
    xsdk_xam_prepare(&overlapped);
    uint32_t returned = xsdk_xam_keyboard(
        user_index,
        title,
        description,
        default_text,
        result_text,
        (uint32_t)(sizeof(result_text) / sizeof(result_text[0])),
        &overlapped
    );
    uint32_t keyboard_result = xsdk_xam_returned(&overlapped, returned);

    /* O diálogo XAM é assíncrono: apresenta frames enquanto aguarda o usuário. */
    while (keyboard_result == ERROR_IO_PENDING ||
           keyboard_result == ERROR_IO_INCOMPLETE) {
        uint32_t address = 0;
        NTSTATUS present_result = xsdk_present_begin(&address, BEGIN_TIMEOUT_MS);
        if (!NT_SUCCESS(present_result))
            return false;

        xsdk_gpu_set_target(width, height);
        draw_app_title(65, 45);
        xsdk_text_draw(65, 115, 2, WHITE, title_ascii);
        xsdk_text_draw(65, 180, 1, GRAY,
            "WAITING FOR XBOX SYSTEM KEYBOARD...");
        xsdk_text_draw(65, 650, 1, GRAY,
            translate_text("USE THE XBOX ON-SCREEN KEYBOARD TO ENTER THE NAME"));
        xsdk_gpu_resolve(address, width, height, BACKGROUND);
        xsdk_present_end();

        keyboard_result = xsdk_xam_wait(&overlapped, 0, NULL);
    }

    if (keyboard_result != ERROR_SUCCESS)
        return false;

    utf16_to_ascii(result_text, value, value_size, value_size - 1);
    if (!valid_entry_name(value))
        return false;

    return true;
}

/* =========================================================
   GERENCIADOR DE TRANSFERENCIAS
   ========================================================= */

/* Dados que a tela de dois paineis mostra na barra de progresso inferior. */
typedef struct {
    int active;
    const char *item_name;
    const char *file_name;
    unsigned item_index;
    unsigned item_count;
    unsigned files_done;
    unsigned percent;
    unsigned long long batch_bytes;
    double speed;
} CommanderProgress;

static void commander_present_progress(uint32_t width, uint32_t height,
    const CommanderProgress *progress);

typedef struct {
    uint32_t width;
    uint32_t height;
    const char *name;                 /* item de topo (arquivo ou pasta) */
    char current_file[FTP_ENTRY_NAME];/* arquivo sendo transferido agora */
    struct timeval started;
    struct timeval last_draw;
    unsigned long long base_bytes;    /* bytes dos arquivos ja concluidos */
    unsigned long long last_bytes;    /* total acumulado no ultimo desenho */
    double speed;                     /* bytes/s suavizado */
    unsigned files_done;
    unsigned item_index;
    unsigned item_count;
    int timer_started;
    int cancelled;
    int commander_mode;               /* 1 = desenha sobre a tela de dois paineis */
} TransferProgressContext;

static void add_transfer_history(const char *name, const char *result)
{
    if (transfer_history_count == TRANSFER_HISTORY_MAX) {
        for (size_t i = 1; i < TRANSFER_HISTORY_MAX; i++)
            transfer_history[i - 1] = transfer_history[i];
        transfer_history_count--;
    }
    snprintf(transfer_history[transfer_history_count].text,
        sizeof(transfer_history[transfer_history_count].text), "%.72s: %.48s",
        name, result);
    transfer_history_count++;
}

static void save_transfer_queue(void)
{
    (void)ensure_local_directory("hdd:/AboboraFTP");
    FILE *file = fopen(TRANSFER_QUEUE_FILE, "w");
    if (!file) {
        xsdk_log_write("Abobora Server File: ERROR saving transfer queue");
        return;
    }
    fprintf(file, "%u\n", (unsigned)transfer_queue_count);
    for (size_t i = 0; i < transfer_queue_count; i++) {
        TransferItem *item = &transfer_queue[i];
        fprintf(file, "%u|%d|%s|%s|%s\n", (unsigned)item->direction,
            item->is_directory, item->local_path, item->remote_path, item->name);
    }
    fclose(file);
    xsdk_log_write("Abobora Server File: queue persisted; count=%u",
        (unsigned)transfer_queue_count);
}

static void load_transfer_queue(void)
{
    FILE *file = fopen(TRANSFER_QUEUE_FILE, "r");
    if (!file) return;
    char line[LOCAL_FS_MAX_PATH + 512];
    unsigned count = 0;
    if (!fgets(line, sizeof(line), file)) { fclose(file); return; }
    count = (unsigned)strtoul(line, NULL, 10);
    if (count > TRANSFER_QUEUE_MAX) count = TRANSFER_QUEUE_MAX;
    TransferItem loaded[TRANSFER_QUEUE_MAX];
    memset(loaded, 0, sizeof(loaded));
    size_t actual = 0;
    while (actual < count && fgets(line, sizeof(line), file)) {
        char *direction = strtok(line, "|\r\n");
        char *directory = strtok(NULL, "|\r\n");
        char *local = strtok(NULL, "|\r\n");
        char *remote = strtok(NULL, "|\r\n");
        char *name = strtok(NULL, "|\r\n");
        if (!direction || !directory || !local || !remote || !name) continue;
        loaded[actual].direction = (TransferDirection)strtoul(direction, NULL, 10);
        loaded[actual].is_directory = (int)strtol(directory, NULL, 10);
        snprintf(loaded[actual].local_path, sizeof(loaded[actual].local_path), "%s", local);
        snprintf(loaded[actual].remote_path, sizeof(loaded[actual].remote_path), "%s", remote);
        snprintf(loaded[actual].name, sizeof(loaded[actual].name), "%s", name);
        actual++;
    }
    fclose(file);
    memcpy(transfer_queue, loaded, sizeof(loaded));
    transfer_queue_count = actual;
    xsdk_log_write("Abobora Server File: queue restored from disk; count=%u", (unsigned)actual);
}

static int enqueue_transfer(TransferDirection direction, const char *local_path,
                            const char *remote_path, const char *name,
                            int is_directory)
{
    for (size_t i = 0; i < transfer_queue_count; i++) {
        const TransferItem *queued = &transfer_queue[i];
        if (queued->direction == direction &&
            strcmp(queued->name, name) == 0 &&
            strcmp(queued->remote_path, remote_path) == 0 &&
            strcmp(queued->local_path, local_path) == 0) {
            xsdk_log_write("Abobora Server File: '%s' already queued; duplicate ignored", name);
            return 1;
        }
    }
    if (transfer_queue_count >= TRANSFER_QUEUE_MAX)
        return 0;
    TransferItem *item = &transfer_queue[transfer_queue_count++];
    memset(item, 0, sizeof(*item));
    item->direction = direction;
    item->is_directory = is_directory;
    snprintf(item->local_path, sizeof(item->local_path), "%s", local_path);
    snprintf(item->remote_path, sizeof(item->remote_path), "%s", remote_path);
    snprintf(item->name, sizeof(item->name), "%s", name);
    save_transfer_queue();
    xsdk_log_write("Abobora Server File: queued %s '%s' (count=%u, local='%s', remote='%s')",
        direction == TRANSFER_DOWNLOAD ? "DOWNLOAD" : "UPLOAD",
        item->name, (unsigned)transfer_queue_count, item->local_path, item->remote_path);
    return 1;
}

/* Baixa uma árvore remota inteira. Diretórios já existentes são reutilizados;
   arquivos existentes são preservados e ignorados, sem sobrescrita.
   A sessão FTP deve estar DENTRO da pasta que será baixada. */
static int transfer_progress_callback(void *opaque,
    unsigned long long transferred, unsigned long long total);

static int download_remote_directory_recursive(FtpSession *session,
    const char *local_directory, TransferProgressContext *progress,
    unsigned int depth, unsigned long long *total_bytes)
{
    if (!session || !local_directory || depth > 12 ||
        !ftp_is_connected(session))
        return -1;
    if (!ensure_local_directory(local_directory))
        return -1;

    /* Listagem no heap: com 512 entradas ela é grande demais para a pilha. */
    FtpListing *remote_listing = malloc(sizeof(*remote_listing));
    if (!remote_listing)
        return -1;
    if (ftp_list_directory(session, remote_listing) != 0) {
        free(remote_listing);
        return -1;
    }
    if (remote_listing->truncated)
        xsdk_log_write("Abobora Server File: remote listing truncated at %u entries",
            (unsigned)FTP_MAX_ENTRIES);

    char parent_remote[256];
    snprintf(parent_remote, sizeof(parent_remote), "%s",
        session->current_path[0] ? session->current_path : "/");

    int result = 0;
    for (size_t i = 0; i < remote_listing->count && result == 0; i++) {
        const FtpEntry *entry = &remote_listing->entries[i];
        char local_child[LOCAL_FS_MAX_PATH];
        if (!local_fs_join_path(local_directory, entry->name,
                local_child, sizeof(local_child))) {
            result = -1;
            break;
        }

        if (entry->is_directory) {
            if (ftp_change_directory(session, entry->name) != 0) {
                result = -1;
                break;
            }
            int child_result = download_remote_directory_recursive(session,
                local_child, progress, depth + 1, total_bytes);
            if (ftp_change_directory(session, parent_remote) != 0) {
                result = -1;
                break;
            }
            if (child_result != 0)
                result = child_result;
        } else {
            unsigned long long received = 0;
            snprintf(progress->current_file, sizeof(progress->current_file),
                "%s", entry->name);
            int file_result = ftp_download_file_sized(session, entry->name,
                local_child, entry->size > 0 ? entry->size : FTP_SIZE_UNKNOWN,
                &received, transfer_progress_callback, progress);
            if (file_result == -2) {
                /* Arquivo já baixado: permite repetir uma pasta interrompida. */
                continue;
            }
            if (file_result != 0) {
                result = file_result;
                break;
            }
            if (total_bytes)
                *total_bytes += received;
            progress->base_bytes += received;
            progress->files_done++;
        }
    }

    free(remote_listing);
    return result;
}

static int transfer_progress_callback(void *opaque,
    unsigned long long transferred, unsigned long long total)
{
    TransferProgressContext *context = (TransferProgressContext *)opaque;
    INPUT_STATE input = { 0 };
    if (XamInputGetState(0, 0, &input) == ERROR_SUCCESS) {
        if (input.gamepad.buttons & INPUT_GAMEPAD_B) {
            context->cancelled = 1;
            return 1;
        }
    }

    struct timeval now;
    gettimeofday(&now, NULL);
    unsigned long long batch_bytes = context->base_bytes + transferred;
    if (!context->timer_started) {
        context->started = now;
        context->last_draw = now;
        context->last_bytes = batch_bytes;
        context->timer_started = 1;
    }
    double since_draw = (double)(now.tv_sec - context->last_draw.tv_sec) +
        (double)(now.tv_usec - context->last_draw.tv_usec) / 1000000.0;
    /* Redesenha a cada 0,25 s no maximo: desenhar a cada arquivo pequeno
       custava um vsync por arquivo e derrubava a velocidade. */
    if (since_draw < 0.25)
        return 0;

    /* Velocidade da janela recente (suavizada), nao a media desde o inicio:
       a media acumulada ficava errada ao trocar de arquivo na pasta. */
    double delta = batch_bytes > context->last_bytes
        ? (double)(batch_bytes - context->last_bytes) : 0.0;
    double instant = delta / since_draw;
    context->speed = context->speed > 0.0
        ? context->speed * 0.6 + instant * 0.4 : instant;
    context->last_bytes = batch_bytes;
    context->last_draw = now;

    unsigned int percent = total > 0
        ? (unsigned int)((transferred >= total) ? 100 : (transferred * 100ULL) / total)
        : 0;

    if (context->commander_mode) {
        CommanderProgress progress;
        memset(&progress, 0, sizeof(progress));
        progress.active = 1;
        progress.item_name = context->name;
        progress.file_name = context->current_file;
        progress.item_index = context->item_index;
        progress.item_count = context->item_count;
        progress.files_done = context->files_done;
        progress.percent = percent;
        progress.batch_bytes = batch_bytes;
        progress.speed = context->speed;
        commander_present_progress(context->width, context->height, &progress);
        return 0;
    }

    unsigned long long remaining = total > transferred ? total - transferred : 0;
    unsigned long long eta = context->speed > 0.0
        ? (unsigned long long)((double)remaining / context->speed) : 0;
    char line[128];
    char detail[128];
    snprintf(line, sizeof(line), "PROGRESS: %u%%  %llu / %llu bytes",
        percent, transferred, total);
    snprintf(detail, sizeof(detail), "SPEED: %.2f MB/s   ETA: %llu sec",
        context->speed / (1024.0 * 1024.0), eta);

    uint32_t address = 0;
    NTSTATUS result = xsdk_present_begin(&address, BEGIN_TIMEOUT_MS);
    if (NT_SUCCESS(result)) {
        xsdk_gpu_set_target(context->width, context->height);
        draw_app_title(65, 55);
        xsdk_text_draw(65, 120, 2, WHITE, translate_text("TRANSFER IN PROGRESS"));
        xsdk_text_draw(65, 190, 1, YELLOW, context->name);
        xsdk_text_draw(65, 235, 1, GRAY, context->current_file);
        xsdk_text_draw(65, 280, 1, GREEN, line);
        xsdk_text_draw(65, 325, 1, WHITE, detail);
        const ButtonHint hints[] = { HINT_B("CANCEL CURRENT TRANSFER") };
        draw_button_legend(65, 410, hints, sizeof(hints) / sizeof(hints[0]));
        xsdk_text_draw(65, 455, 1, GRAY, "PLEASE WAIT...");
        xsdk_gpu_resolve(address, context->width, context->height, BACKGROUND);
        xsdk_present_end();
    }
    return 0;
}

/* Executa um item (arquivo ou pasta). O item guarda a pasta que CONTÉM o
   arquivo/pasta marcado; para pastas é preciso entrar nela antes de baixar.
   (Antes a pasta marcada nunca era aberta: baixava o conteúdo do pai inteiro,
   inclusive a própria pasta de novo - era o "baixa tudo e depois baixa de novo".) */
static int execute_transfer_item(const TransferItem *item,
    TransferProgressContext *progress, unsigned long long *bytes)
{
    int result = -1;
    unsigned long long done_bytes = 0;
    char original_remote[256];
    snprintf(original_remote, sizeof(original_remote), "%s",
        ftp_session.current_path[0] ? ftp_session.current_path : "/");
    snprintf(progress->current_file, sizeof(progress->current_file), "%s", item->name);

    if (ftp_change_directory(&ftp_session, item->remote_path) == 0) {
        if (item->direction == TRANSFER_DOWNLOAD) {
            if (item->is_directory) {
                if (ftp_change_directory(&ftp_session, item->name) == 0)
                    result = download_remote_directory_recursive(&ftp_session,
                        item->local_path, progress, 0, &done_bytes);
            } else {
                result = ftp_download_file_sized(&ftp_session, item->name,
                    item->local_path,
                    item->size > 0 ? item->size : FTP_SIZE_UNKNOWN,
                    &done_bytes, transfer_progress_callback, progress);
                if (result == 0) {
                    progress->base_bytes += done_bytes;
                    progress->files_done++;
                }
            }
        } else {
            result = ftp_upload_file(&ftp_session, item->local_path, item->name,
                &done_bytes, transfer_progress_callback, progress);
            if (result == 0) {
                progress->base_bytes += done_bytes;
                progress->files_done++;
            }
        }
    }
    (void)ftp_change_directory(&ftp_session, original_remote);
    if (bytes)
        *bytes = done_bytes;
    return result;
}

static void draw_transfer_center(uint32_t width, uint32_t height,
                                 const char *status)
{
    xsdk_gpu_set_target(width, height);
    draw_app_title(65, 35);
    xsdk_text_draw(65, 85, 2, WHITE, translate_text("TRANSFER MANAGER"));
    char line[128];
    snprintf(line, sizeof(line), "QUEUE: %u / %u", (unsigned)transfer_queue_count,
        (unsigned)TRANSFER_QUEUE_MAX);
    xsdk_text_draw(65, 145, 1, GREEN, line);
    xsdk_text_draw(65, 190, 1, YELLOW, translate_text("PENDING TRANSFERS:"));
    for (size_t i = 0; i < transfer_queue_count && i < 10; i++) {
        snprintf(line, sizeof(line), "%s%s: %.72s",
            transfer_queue[i].direction == TRANSFER_DOWNLOAD ? "DOWNLOAD" : "UPLOAD",
            transfer_queue[i].is_directory ? " [DIR]" : "",
            transfer_queue[i].name);
        xsdk_text_draw(85, 225 + (uint32_t)i * 25, 1, GRAY, line);
    }
    xsdk_text_draw(65, 485, 1, YELLOW, translate_text("RECENT HISTORY:"));
    for (size_t i = 0; i < transfer_history_count && i < 4; i++)
        xsdk_text_draw(85, 510 + (uint32_t)i * 22, 1, GRAY,
            transfer_history[transfer_history_count - 1 - i].text);
    xsdk_text_draw(65, 570, 1, GREEN, status);
    const ButtonHint hints[] = { HINT_A("START QUEUE"), HINT_B("BACK"),
        HINT_Y("QUEUE FILES / FOLDERS") };
    draw_button_legend(65, 635, hints, sizeof(hints) / sizeof(hints[0]));
}

static void remove_first_queued_transfer(void)
{
    if (!transfer_queue_count)
        return;
    for (size_t i = 1; i < transfer_queue_count; i++)
        transfer_queue[i - 1] = transfer_queue[i];
    transfer_queue_count--;
    save_transfer_queue();
}

static void run_transfer_manager(uint32_t width, uint32_t height)
{
    load_transfer_queue();
    char status[128] = "READY";
    uint16_t previous_buttons = 0;
    for (;;) {
        INPUT_STATE input = { 0 };
        if (XamInputGetState(0, 0, &input) == ERROR_SUCCESS) {
            uint16_t buttons = input.gamepad.buttons;
            uint16_t pressed = buttons & (uint16_t)~previous_buttons;
            previous_buttons = buttons;
            if (pressed & (INPUT_GAMEPAD_B | INPUT_GAMEPAD_BACK))
                return;
            if (pressed & INPUT_GAMEPAD_A) {
                if (!transfer_queue_count) {
                    snprintf(status, sizeof(status), "QUEUE IS EMPTY");
                } else if (!ftp_is_connected(&ftp_session)) {
                    snprintf(status, sizeof(status), "CONNECT TO FTP SERVER FIRST");
                } else {
                    size_t completed = 0;
                    while (transfer_queue_count > 0) {
                        TransferItem item = transfer_queue[0];
                        TransferProgressContext progress = { 0 };
                        progress.width = width;
                        progress.height = height;
                        progress.name = item.name;
                        unsigned long long bytes = 0;
                        int transfer_result = execute_transfer_item(&item, &progress, &bytes);
                        remove_first_queued_transfer();
                        if (transfer_result == 0) {
                            add_transfer_history(item.name,
                                item.is_directory ? "FOLDER DOWNLOAD COMPLETED" : "COMPLETED");
                            completed++;
                        } else if (transfer_result == -3 || progress.cancelled) {
                            add_transfer_history(item.name, "CANCELLED");
                            snprintf(status, sizeof(status), "CURRENT TRANSFER CANCELLED");
                            break;
                        } else if (transfer_result == -2) {
                            add_transfer_history(item.name, "ALREADY EXISTS");
                        } else {
                            add_transfer_history(item.name, "FAILED");
                        }
                    }
                    if (transfer_queue_count == 0)
                        snprintf(status, sizeof(status), "QUEUE FINISHED: %u COMPLETED",
                            (unsigned)completed);
                }
            }
        }
        uint32_t address = 0;
        NTSTATUS result = xsdk_present_begin(&address, BEGIN_TIMEOUT_MS);
        if (!NT_SUCCESS(result))
            break;
        draw_transfer_center(width, height, status);
        xsdk_gpu_resolve(address, width, height, BACKGROUND);
        xsdk_present_end();
    }
}

/* =========================================================
   NAVEGADOR DE ARQUIVOS LOCAIS - INTERFACE
   ========================================================= */

typedef enum {
    LOCAL_ACTION_OPEN = 0,
    LOCAL_ACTION_NEW_FOLDER,
    LOCAL_ACTION_RENAME,
    LOCAL_ACTION_DELETE,
    LOCAL_ACTION_UPLOAD,
    LOCAL_ACTION_COUNT
} LocalAction;

static const char *local_action_names[LOCAL_ACTION_COUNT] = {
    "OPEN",
    "NEW FOLDER",
    "RENAME",
    "DELETE",
    "UPLOAD TO FTP"
};

static void draw_local_manager(
    uint32_t width,
    uint32_t height,
    const char *current_path,
    const LocalFsListing *listing,
    size_t selected,
    size_t scroll,
    LocalAction action,
    const char *status)
{
    xsdk_gpu_set_target(width, height);
    draw_app_title(65, 30);
    xsdk_text_draw(65, 75, 2, WHITE, translate_text("LOCAL FILE MANAGER"));
    xsdk_text_draw(65, 120, 1, GREEN, translate_text("PATH:"));
    xsdk_text_draw(130, 120, 1, WHITE, current_path);
    bool at_root = strcmp(current_path, "hdd:") == 0 ||
        strcmp(current_path, "usb:") == 0 || strcmp(current_path, "game:") == 0;
    if (at_root) {
        /* Seletor compacto de unidades inspirado no layout commander do Aurora. */
        static const char *drive_labels[] = { "HDD [INTERNAL]", "USB [EXTERNAL]", "GAME [SYSTEM]" };
        int drive_x = 65;
        for (size_t drive = 0; drive < STORAGE_UNIT_COUNT; drive++) {
            if (!storage_unit_available(drive)) continue;
            bool active = strcmp(current_path, storage_units[drive]) == 0;
            xsdk_text_draw(drive_x, 153, 1, active ? SELECTED : GRAY,
                drive_labels[drive]);
            drive_x += 205;
        }
        xsdk_text_draw(65, 180, 1, YELLOW, translate_text("X: NEXT DRIVE"));
    }
    xsdk_text_draw(65, 205, 1, GRAY, "------------------------------------------------------------");
    xsdk_text_draw(82, 218, 1, YELLOW, "TYPE     NAME");
    xsdk_text_draw(65, 238, 1, GRAY, "------------------------------------------------------------");

    const size_t visible = 9;
    for (size_t i = 0; i < visible; i++) {
        size_t index = scroll + i;
        if (index >= listing->count)
            break;

        const LocalFsEntry *entry = &listing->entries[index];
        uint32_t y = 258 + (uint32_t)i * 27;
        uint32_t row_color = index == selected ? WHITE : GRAY;
        if (index == selected)
            xsdk_text_draw(65, y, 1, SELECTED, ">");
        /* Marcadores ASCII evitam depender de fontes externas no XDK. */
        xsdk_text_draw(88, y, 1, entry->is_directory ? YELLOW : BLUE,
            entry->is_directory ? "[+]" : "[.]" );
        xsdk_text_draw(145, y, 1, row_color, entry->name);
    }

    if (listing->count == 0)
        xsdk_text_draw(95, 285, 1, GRAY, translate_text("EMPTY DIRECTORY"));

    xsdk_text_draw(65, 520, 1, GREEN, translate_text("ACTION:"));
    xsdk_text_draw(155, 520, 1, YELLOW, translate_text(local_action_names[action]));
    xsdk_text_draw(65, 557, 1, WHITE, status);
    char item_count[64];
    snprintf(item_count, sizeof(item_count), "ITEMS: %u", (unsigned)listing->count);
    xsdk_text_draw(65, 590, 1, GRAY, item_count);
    const ButtonHint hints[] = { HINT_A("EXECUTE"), HINT_Y("QUEUE UPLOAD"),
        HINT_X("CHANGE DRIVE"), HINT_B("PARENT") };
    draw_button_legend(65, 635, hints, sizeof(hints) / sizeof(hints[0]));
}

static void reload_local_directory(
    const char *path,
    LocalFsListing *listing,
    char *status,
    size_t status_size)
{
    if (local_fs_list(path, listing)) {
        snprintf(status, status_size, "DIRECTORY UPDATED");
    } else {
        snprintf(status, status_size, "ERROR READING DIRECTORY");
        xsdk_log_write("XFTP: cannot list local path: %s", path);
    }
}

/* =========================================================
   NAVEGADOR DE ARQUIVOS LOCAIS - CONTROLES E OPERACOES
   ========================================================= */

/* Sem entrada no menu desde a etapa 16 (Explorer FTP); mantido para reaproveitar
   renomear/excluir/nova pasta/upload. */
__attribute__((unused)) static void run_local_manager(uint32_t width, uint32_t height)
{
    LocalFsListing listing = { 0 };
    char current_path[LOCAL_FS_MAX_PATH] = "hdd:";
    char next_path[LOCAL_FS_MAX_PATH];
    char new_name[LOCAL_FS_MAX_NAME];
    char status[128] = "LOADING XBOX STORAGE";
    size_t selected = 0;
    size_t scroll = 0;
    LocalAction action = LOCAL_ACTION_OPEN;
    uint16_t previous_buttons = 0;

    reload_local_directory(current_path, &listing, status, sizeof(status));

    for (;;) {
        INPUT_STATE input = { 0 };
        if (XamInputGetState(0, 0, &input) == ERROR_SUCCESS) {
            uint16_t buttons = input.gamepad.buttons;
            uint16_t pressed = buttons & (uint16_t)~previous_buttons;
            previous_buttons = buttons;

            if (pressed & INPUT_GAMEPAD_BACK)
                return;

            if (pressed & INPUT_GAMEPAD_B) {
                if (local_fs_parent_path(current_path, next_path,
                        sizeof(next_path)) &&
                    strcmp(current_path, next_path) != 0) {
                    snprintf(current_path, sizeof(current_path), "%s", next_path);
                    selected = 0;
                    scroll = 0;
                    reload_local_directory(current_path, &listing,
                        status, sizeof(status));
                } else {
                    /* B na raiz fecha o gerenciador e retorna ao menu principal. */
                    return;
                }
            }

            if (pressed & INPUT_GAMEPAD_Y) {
                if (selected < listing.count && !listing.entries[selected].is_directory &&
                    ftp_is_connected(&ftp_session) &&
                    local_fs_join_path(current_path, listing.entries[selected].name,
                        next_path, sizeof(next_path))) {
                    if (enqueue_transfer(TRANSFER_UPLOAD, next_path,
                            ftp_session.current_path[0] ? ftp_session.current_path : "/",
                            listing.entries[selected].name, 0))
                        snprintf(status, sizeof(status), "UPLOAD ADDED TO TRANSFER QUEUE");
                    else
                        snprintf(status, sizeof(status), "TRANSFER QUEUE IS FULL");
                } else {
                    snprintf(status, sizeof(status), "SELECT FILE AND CONNECT FTP FIRST");
                }
            }
            if (pressed & INPUT_GAMEPAD_DPAD_UP) {
                if (selected > 0)
                    selected--;
                if (selected < scroll)
                    scroll = selected;
            }

            if (pressed & INPUT_GAMEPAD_DPAD_DOWN) {
                if (selected + 1 < listing.count)
                    selected++;
                if (selected >= scroll + 10)
                    scroll = selected - 9;
            }

            bool at_storage_root = strcmp(current_path, "hdd:") == 0 ||
                strcmp(current_path, "usb:") == 0 || strcmp(current_path, "game:") == 0;
            if (pressed & INPUT_GAMEPAD_DPAD_LEFT) {
                action = (LocalAction)((action + LOCAL_ACTION_COUNT - 1) % LOCAL_ACTION_COUNT);
            }
            if (pressed & INPUT_GAMEPAD_DPAD_RIGHT) {
                action = (LocalAction)((action + 1) % LOCAL_ACTION_COUNT);
            }
            if ((pressed & INPUT_GAMEPAD_X) && at_storage_root) {
                size_t drive = storage_index_for_path(current_path);
                size_t next_drive = storage_find_available(drive, 1);
                if (next_drive != drive) {
                    snprintf(current_path, sizeof(current_path), "%s", storage_units[next_drive]);
                    selected = scroll = 0;
                    reload_local_directory(current_path, &listing, status, sizeof(status));
                } else {
                    snprintf(status, sizeof(status), "NO OTHER STORAGE UNIT FOUND");
                }
            }

            if (pressed & INPUT_GAMEPAD_A) {
                bool has_selection = listing.count > 0 && selected < listing.count;
                const LocalFsEntry *entry = has_selection
                    ? &listing.entries[selected] : NULL;

                if (action == LOCAL_ACTION_OPEN) {
                    if (entry != NULL && entry->is_directory) {
                        if (local_fs_join_path(current_path, entry->name,
                                next_path, sizeof(next_path))) {
                            snprintf(current_path, sizeof(current_path),
                                "%s", next_path);
                            selected = 0;
                            scroll = 0;
                            reload_local_directory(current_path, &listing,
                                status, sizeof(status));
                        } else {
                            snprintf(status, sizeof(status), "PATH TOO LONG");
                        }
                    } else if (entry != NULL) {
                        size_t name_length = strlen(entry->name);
                        bool is_xex = name_length >= 4 &&
                            (entry->name[name_length - 4] == '.') &&
                            (entry->name[name_length - 3] == 'x' ||
                             entry->name[name_length - 3] == 'X') &&
                            (entry->name[name_length - 2] == 'e' ||
                             entry->name[name_length - 2] == 'E') &&
                            (entry->name[name_length - 1] == 'x' ||
                             entry->name[name_length - 1] == 'X');
                        if (is_xex) {
                            /*
                             * xsdk_launch() inicia outro XEX. Se a chamada
                             * retornar, o lançamento falhou; em caso de
                             * sucesso, o controle não deve voltar para cá.
                             */
                            if (!local_fs_join_path(current_path, entry->name,
                                    next_path, sizeof(next_path))) {
                                snprintf(status, sizeof(status), "XEX PATH TOO LONG");
                            } else {
                                xsdk_log_write("XFTP: launching XEX: %s", next_path);
                                (void)xsdk_launch(next_path, NULL, 0);
                                int launch_error = errno;
                                snprintf(status, sizeof(status), "XEX LAUNCH FAILED: %d",
                                    launch_error);
                                xsdk_log_write("XFTP: xsdk_launch failed: %s errno=%d",
                                    next_path, launch_error);
                            }
                        } else {
                            snprintf(status, sizeof(status),
                                "FILE SELECTED - OPEN NOT SUPPORTED");
                        }
                    } else {
                        snprintf(status, sizeof(status), "SELECT A DIRECTORY");
                    }
                } else if (action == LOCAL_ACTION_NEW_FOLDER) {
                    new_name[0] = '\0';
                    if (run_name_editor(width, height, "CREATE FOLDER",
                            new_name, sizeof(new_name))) {
                        if (local_fs_join_path(current_path, new_name,
                                next_path, sizeof(next_path)) &&
                            local_fs_create_directory(next_path)) {
                            snprintf(status, sizeof(status), "FOLDER CREATED");
                            reload_local_directory(current_path, &listing,
                                status, sizeof(status));
                        } else {
                            snprintf(status, sizeof(status), "CREATE FAILED / NAME EXISTS");
                        }
                    } else {
                        snprintf(status, sizeof(status), "CREATE CANCELLED");
                    }
                } else if (action == LOCAL_ACTION_RENAME) {
                    if (entry == NULL) {
                        snprintf(status, sizeof(status), "SELECT AN ITEM FIRST");
                    } else {
                        snprintf(new_name, sizeof(new_name), "%s", entry->name);
                        if (run_name_editor(width, height, "RENAME ITEM",
                                new_name, sizeof(new_name))) {
                            if (local_fs_join_path(current_path, entry->name,
                                    next_path, sizeof(next_path))) {
                                char renamed_path[LOCAL_FS_MAX_PATH];
                                if (!local_fs_join_path(current_path, new_name,
                                        renamed_path, sizeof(renamed_path))) {
                                    snprintf(status, sizeof(status), "RENAME FAILED: PATH TOO LONG");
                                } else if (strcmp(next_path, renamed_path) == 0) {
                                    snprintf(status, sizeof(status), "RENAME CANCELLED: SAME NAME");
                                } else if (local_fs_rename(next_path, renamed_path)) {
                                    snprintf(status, sizeof(status), "ITEM RENAMED");
                                    xsdk_log_write("XFTP: rename OK: %s -> %s",
                                        next_path, renamed_path);
                                    reload_local_directory(current_path, &listing,
                                        status, sizeof(status));
                                    if (selected >= listing.count && listing.count > 0)
                                        selected = listing.count - 1;
                                } else {
                                    int rename_error = errno;
                                    snprintf(status, sizeof(status), "RENAME ERROR: %d",
                                        rename_error);
                                    xsdk_log_write("XFTP: rename failed: %s -> %s errno=%d",
                                        next_path, renamed_path, rename_error);
                                }
                            }
                        } else {
                            snprintf(status, sizeof(status), "RENAME CANCELLED");
                        }
                    }
                } else if (action == LOCAL_ACTION_DELETE) {
                    if (entry == NULL) {
                        snprintf(status, sizeof(status), "SELECT AN ITEM FIRST");
                    } else if (local_fs_join_path(current_path, entry->name,
                            next_path, sizeof(next_path))) {
                        bool deleted = entry->is_directory
                            ? local_fs_delete_directory(next_path)
                            : local_fs_delete_file(next_path);
                        if (deleted) {
                            snprintf(status, sizeof(status), "ITEM DELETED");
                            if (selected > 0)
                                selected--;
                            reload_local_directory(current_path, &listing,
                                status, sizeof(status));
                            if (selected >= listing.count && listing.count > 0)
                                selected = listing.count - 1;
                        } else {
                            snprintf(status, sizeof(status), entry->is_directory
                                ? "DELETE FAILED: FOLDER NOT EMPTY"
                                : "DELETE FAILED");
                        }
                    } else {
                        snprintf(status, sizeof(status), "INVALID PATH");
                    }
                } else if (action == LOCAL_ACTION_UPLOAD) {
                    if (entry == NULL) {
                        snprintf(status, sizeof(status), "SELECT A FILE FIRST");
                    } else if (entry->is_directory) {
                        snprintf(status, sizeof(status), "UPLOAD FOLDERS NOT SUPPORTED YET");
                    } else if (!ftp_is_connected(&ftp_session)) {
                        snprintf(status, sizeof(status), "CONNECT TO FTP SERVER FIRST");
                    } else if (!local_fs_join_path(current_path, entry->name,
                            next_path, sizeof(next_path))) {
                        snprintf(status, sizeof(status), "LOCAL FILE PATH TOO LONG");
                    } else {
                        unsigned long long sent = 0;
                        snprintf(status, sizeof(status), "UPLOADING - PLEASE WAIT");
                        xsdk_log_write("XFTP: upload started: %s", entry->name);
                        TransferProgressContext progress = { 0 };
                        progress.width = width;
                        progress.height = height;
                        progress.name = entry->name;
                        int upload_result = ftp_upload_file(&ftp_session,
                            next_path, entry->name, &sent,
                            transfer_progress_callback, &progress);
                        if (upload_result == 0) {
                            add_transfer_history(entry->name, "UPLOAD COMPLETED");
                            snprintf(status, sizeof(status), "UPLOAD OK: %llu BYTES", sent);
                            xsdk_log_write("XFTP: upload complete: %s (%llu bytes)",
                                entry->name, sent);
                        } else if (upload_result == -2) {
                            add_transfer_history(entry->name, "ALREADY EXISTS");
                            snprintf(status, sizeof(status), "FILE ALREADY EXISTS ON FTP SERVER");
                        } else if (upload_result == -3) {
                            add_transfer_history(entry->name, "UPLOAD CANCELLED");
                            snprintf(status, sizeof(status), "UPLOAD CANCELLED");
                        } else {
                            add_transfer_history(entry->name, "UPLOAD FAILED");
                            snprintf(status, sizeof(status), "UPLOAD FAILED - CHECK FTP SERVER LOG");
                            xsdk_log_write("XFTP: upload failed: %s", entry->name);
                        }
                    }
                }
            }
        }

        uint32_t address = 0;
        NTSTATUS result = xsdk_present_begin(&address, BEGIN_TIMEOUT_MS);
        if (!NT_SUCCESS(result))
            break;

        draw_local_manager(width, height, current_path, &listing,
            selected, scroll, action, status);
        xsdk_gpu_resolve(address, width, height, BACKGROUND);
        xsdk_present_end();
    }
}

/* =========================================================
   NAVEGADOR FTP REMOTO
   ========================================================= */

static void draw_remote_manager(uint32_t width, uint32_t height,
    const char *path, const FtpListing *listing, size_t selected,
    size_t scroll, const char *status)
{
    xsdk_gpu_set_target(width, height);
    draw_app_title(65, 30);
    xsdk_text_draw(65, 75, 2, WHITE, translate_text("REMOTE FTP FILE MANAGER"));
    xsdk_text_draw(65, 115, 1, GREEN, translate_text("PATH:"));
    xsdk_text_draw(130, 115, 1, WHITE, path);

    for (size_t i = 0; i < 10; i++) {
        size_t index = scroll + i;
        if (index >= listing->count) break;
        const FtpEntry *entry = &listing->entries[index];
        char line[FTP_ENTRY_NAME + 12];
        snprintf(line, sizeof(line), "%s %s",
            entry->is_directory ? "[DIR]" : "[FILE]", entry->name);
        uint32_t y = 155 + (uint32_t)i * 35;
        xsdk_text_draw(65, y, 1, index == selected ? SELECTED : GRAY,
            index == selected ? ">" : " ");
        xsdk_text_draw(95, y, 1, index == selected ? WHITE : GRAY, line);
    }
    if (!listing->count)
        xsdk_text_draw(95, 165, 1, GRAY, translate_text("EMPTY DIRECTORY"));

    xsdk_text_draw(65, 555, 1, GREEN, status);
    xsdk_text_draw(65, 600, 1, GRAY, translate_text("DPAD: SELECT"));
    const ButtonHint hints[] = { HINT_A("OPEN / DOWNLOAD"), HINT_Y("QUEUE DOWNLOAD"),
        HINT_B("PARENT") };
    draw_button_legend(65, 630, hints, sizeof(hints) / sizeof(hints[0]));
    char destination_line[LOCAL_FS_MAX_PATH + 32];
    snprintf(destination_line, sizeof(destination_line), "DOWNLOAD TARGET: %.480s", download_path);
    xsdk_text_draw(65, 675, 1, GRAY, destination_line);
}

__attribute__((unused)) static void run_remote_manager(uint32_t width, uint32_t height)
{
    FtpListing listing;
    char path[256] = "/";
    char status[128] = "READING REMOTE DIRECTORY";
    size_t selected = 0;
    size_t scroll = 0;
    uint16_t previous_buttons = 0;

    if (!ftp_is_connected(&ftp_session))
        return;
    if (!ensure_local_directory(download_path))
        snprintf(status, sizeof(status), "DOWNLOAD LOCATION NOT AVAILABLE");
    if (ftp_get_current_directory(&ftp_session, path, sizeof(path)) != 0)
        snprintf(path, sizeof(path), "/");
    if (ftp_list_directory(&ftp_session, &listing) != 0) {
        snprintf(status, sizeof(status), "FTP LIST FAILED - CHECK SERVER LOG");
        memset(&listing, 0, sizeof(listing));
    } else {
        snprintf(status, sizeof(status), "REMOTE DIRECTORY LOADED");
    }

    for (;;) {
        INPUT_STATE input = { 0 };
        if (XamInputGetState(0, 0, &input) == ERROR_SUCCESS) {
            uint16_t buttons = input.gamepad.buttons;
            uint16_t pressed = buttons & (uint16_t)~previous_buttons;
            previous_buttons = buttons;

            if (pressed & INPUT_GAMEPAD_BACK)
                return;
            if (!ftp_is_connected(&ftp_session)) {
                snprintf(status, sizeof(status), "FTP CONNECTION LOST");
                return;
            }
            if (pressed & INPUT_GAMEPAD_Y) {
                if (selected < listing.count) {
                    const char *download_directory = download_path;
                    LocalFsListing destination_listing;
                    char local_path[LOCAL_FS_MAX_PATH];
                    const FtpEntry *selected_entry = &listing.entries[selected];
                    if (!local_fs_list(download_directory, &destination_listing) &&
                        !local_fs_create_directory(download_directory)) {
                        snprintf(status, sizeof(status), "CANNOT CREATE DOWNLOADS FOLDER");
                    } else if (!local_fs_join_path(download_directory,
                            selected_entry->name, local_path, sizeof(local_path))) {
                        snprintf(status, sizeof(status), "LOCAL PATH TOO LONG");
                    } else if (enqueue_transfer(TRANSFER_DOWNLOAD, local_path,
                            ftp_session.current_path, selected_entry->name,
                            selected_entry->is_directory)) {
                        snprintf(status, sizeof(status), selected_entry->is_directory
                            ? "FOLDER DOWNLOAD ADDED TO QUEUE"
                            : "DOWNLOAD ADDED TO TRANSFER QUEUE");
                    } else {
                        snprintf(status, sizeof(status), "TRANSFER QUEUE IS FULL");
                    }
                }
            }
            if (pressed & INPUT_GAMEPAD_DPAD_UP) {
                if (selected > 0) selected--;
                if (selected < scroll) scroll = selected;
            }
            if (pressed & INPUT_GAMEPAD_DPAD_DOWN) {
                if (selected + 1 < listing.count) selected++;
                if (selected >= scroll + 10) scroll = selected - 9;
            }
            if (pressed & INPUT_GAMEPAD_B) {
                /* Na raiz FTP, B retorna ao menu; nas subpastas, sobe um nível. */
                if (strcmp(path, "/") == 0 || path[0] == '\0') {
                    return;
                }
                if (ftp_change_directory(&ftp_session, "..") == 0 &&
                    ftp_list_directory(&ftp_session, &listing) == 0) {
                    (void)ftp_get_current_directory(&ftp_session, path, sizeof(path));
                    selected = scroll = 0;
                    snprintf(status, sizeof(status), "PARENT DIRECTORY LOADED");
                } else {
                    snprintf(status, sizeof(status), "PARENT DIRECTORY FAILED");
                }
            }
            if (pressed & INPUT_GAMEPAD_A) {
                if (listing.count && selected < listing.count) {
                    FtpEntry *entry = &listing.entries[selected];
                    if (entry->is_directory) {
                        if (ftp_change_directory(&ftp_session, entry->name) == 0 &&
                            ftp_list_directory(&ftp_session, &listing) == 0) {
                            (void)ftp_get_current_directory(&ftp_session, path, sizeof(path));
                            selected = scroll = 0;
                            snprintf(status, sizeof(status), "DIRECTORY OPENED");
                        } else {
                            snprintf(status, sizeof(status), "CANNOT OPEN REMOTE FOLDER");
                        }
                    } else {
                        const char *download_directory = download_path;
                        LocalFsListing destination_listing;
                        char local_path[LOCAL_FS_MAX_PATH];
                        unsigned long long received = 0;

                        /* Cria a pasta padrão na primeira utilização. */
                        if (!local_fs_list(download_directory, &destination_listing) &&
                            !local_fs_create_directory(download_directory)) {
                            snprintf(status, sizeof(status), "CANNOT CREATE DOWNLOAD LOCATION");
                        } else if (!local_fs_join_path(download_directory,
                                       entry->name, local_path, sizeof(local_path))) {
                            snprintf(status, sizeof(status), "LOCAL DESTINATION PATH TOO LONG");
                        } else {
                            snprintf(status, sizeof(status), "DOWNLOADING - PLEASE WAIT");
                            xsdk_log_write("XFTP: download started: %s", entry->name);
                            TransferProgressContext progress = { 0 };
                            progress.width = width;
                            progress.height = height;
                            progress.name = entry->name;
                            int download_result = ftp_download_file(&ftp_session,
                                entry->name, local_path, &received,
                                transfer_progress_callback, &progress);
                            if (download_result == 0) {
                                add_transfer_history(entry->name, "DOWNLOAD COMPLETED");
                                snprintf(status, sizeof(status), "DOWNLOAD OK: %llu BYTES",
                                    received);
                                xsdk_log_write("XFTP: download complete: %s (%llu bytes)",
                                    entry->name, received);
                            } else if (download_result == -2) {
                                add_transfer_history(entry->name, "ALREADY EXISTS");
                                snprintf(status, sizeof(status), "FILE ALREADY EXISTS IN DOWNLOADS");
                            } else if (download_result == -3) {
                                add_transfer_history(entry->name, "DOWNLOAD CANCELLED");
                                snprintf(status, sizeof(status), "DOWNLOAD CANCELLED");
                            } else {
                                add_transfer_history(entry->name, "DOWNLOAD FAILED");
                                snprintf(status, sizeof(status), "DOWNLOAD FAILED - CHECK FTP / DISK");
                                xsdk_log_write("XFTP: download failed: %s", entry->name);
                            }
                        }
                    }
                }
            }
        }

        uint32_t address = 0;
        NTSTATUS result = xsdk_present_begin(&address, BEGIN_TIMEOUT_MS);
        if (!NT_SUCCESS(result)) break;
        draw_remote_manager(width, height, path, &listing,
            selected, scroll, status);
        xsdk_gpu_resolve(address, width, height, BACKGROUND);
        xsdk_present_end();
    }
}

/* =========================================================
   CONFIGURACOES PERSISTENTES E GERENCIAMENTO DE FILA
   ========================================================= */

static void apply_theme(unsigned int index)
{
    if (index >= sizeof(theme_palettes) / sizeof(theme_palettes[0]))
        index = 0;
    theme_index = index;
    theme_primary = theme_palettes[index][0];
    theme_text = theme_palettes[index][1];
    theme_muted = theme_palettes[index][2];
    theme_success = theme_palettes[index][3];
    theme_selected = theme_palettes[index][4];
    theme_accent = theme_palettes[index][5];
}

static void settings_save(void)
{
    FILE *file = fopen(SETTINGS_FILE, "w");
    if (!file) {
        (void)mkdir(SETTINGS_DIR, 0777);
        file = fopen(SETTINGS_FILE, "w");
    }
    if (!file) {
        xsdk_log_write("Abobora Server File: cannot save settings to %s", SETTINGS_FILE);
        return;
    }
    fprintf(file, "%u\n%s\n%u\n", theme_index, download_path, language_index);
    fclose(file);
    xsdk_log_write("Abobora Server File: settings saved (download_path='%s', language=%u)",
        download_path, language_index);
}

static void settings_load(void)
{
    FILE *file = fopen(SETTINGS_FILE, "r");
    if (!file)
        return;
    char line[LOCAL_FS_MAX_PATH + 16];
    unsigned int saved_theme = 0;
    if (fgets(line, sizeof(line), file))
        saved_theme = (unsigned int)strtoul(line, NULL, 10);
    if (fgets(line, sizeof(line), file)) {
        size_t length = strcspn(line, "\r\n");
        line[length] = '\0';
        if (length > 0 && length < sizeof(download_path))
            memcpy(download_path, line, length + 1);
    }
    if (fgets(line, sizeof(line), file))
        language_index = (unsigned int)strtoul(line, NULL, 10);
    if (language_index > 3) language_index = 0;
    fclose(file);
    apply_theme(saved_theme);
}

static bool ensure_local_directory(const char *path)
{
    if (!path || !path[0])
        return false;
    char partial[LOCAL_FS_MAX_PATH];
    size_t length = strlen(path);
    if (length >= sizeof(partial))
        return false;
    memcpy(partial, path, length + 1);

    /* Cria cada nivel ausente, preservando o prefixo de dispositivo (hdd:). */
    for (size_t i = 0; i < length; i++) {
        if (partial[i] != '/' && partial[i] != '\\')
            continue;
        if (i == 0 || (i == 4 && partial[3] == ':'))
            continue;
        char saved = partial[i];
        partial[i] = '\0';
        LocalFsListing listing;
        if (!local_fs_list(partial, &listing) && !local_fs_create_directory(partial)) {
            partial[i] = saved;
            return false;
        }
        partial[i] = saved;
    }
    LocalFsListing listing;
    if (local_fs_list(partial, &listing))
        return true;
    return local_fs_create_directory(partial) != 0;
}

static void remove_queue_at(size_t index)
{
    if (index >= transfer_queue_count)
        return;
    for (size_t i = index + 1; i < transfer_queue_count; i++)
        transfer_queue[i - 1] = transfer_queue[i];
    transfer_queue_count--;
    memset(&transfer_queue[transfer_queue_count], 0, sizeof(transfer_queue[0]));
    save_transfer_queue();
}

static void clear_queue_direction(TransferDirection direction)
{
    size_t i = 0;
    while (i < transfer_queue_count) {
        if (transfer_queue[i].direction == direction)
            remove_queue_at(i);
        else
            i++;
    }
}

static void run_queue_settings(uint32_t width, uint32_t height)
{
    load_transfer_queue();
    size_t initial_downloads = 0, initial_uploads = 0;
    for (size_t q = 0; q < transfer_queue_count; q++) {
        if (transfer_queue[q].direction == TRANSFER_DOWNLOAD) initial_downloads++;
        else initial_uploads++;
    }
    xsdk_log_write("Abobora Server File: queue settings opened; total=%u downloads=%u uploads=%u",
        (unsigned)transfer_queue_count, (unsigned)initial_downloads, (unsigned)initial_uploads);
    size_t selected = 0;
    size_t scroll = 0;
    uint16_t previous_buttons = 0;
    char status[96] = "A REMOVE ITEM  X CLEAR DOWNLOADS  Y CLEAR UPLOADS";
    for (;;) {
        INPUT_STATE input = { 0 };
        if (XamInputGetState(0, 0, &input) == ERROR_SUCCESS) {
            uint16_t buttons = input.gamepad.buttons;
            uint16_t pressed = buttons & (uint16_t)~previous_buttons;
            previous_buttons = buttons;
            if (pressed & (INPUT_GAMEPAD_B | INPUT_GAMEPAD_BACK))
                return;
            if (pressed & INPUT_GAMEPAD_DPAD_UP) {
                if (selected > 0) selected--;
                if (selected < scroll) scroll = selected;
            }
            if (pressed & INPUT_GAMEPAD_DPAD_DOWN) {
                if (selected + 1 < transfer_queue_count) selected++;
                if (selected >= scroll + 12) scroll = selected - 11;
            }
            if ((pressed & INPUT_GAMEPAD_A) && transfer_queue_count) {
                remove_queue_at(selected);
                if (selected >= transfer_queue_count && selected > 0) selected--;
                if (selected < scroll) scroll = selected;
                snprintf(status, sizeof(status), "SELECTED QUEUE ITEM REMOVED");
            }
            if (pressed & INPUT_GAMEPAD_X) {
                clear_queue_direction(TRANSFER_DOWNLOAD);
                selected = scroll = 0;
                snprintf(status, sizeof(status), "DOWNLOAD QUEUE CLEARED");
            }
            if (pressed & INPUT_GAMEPAD_Y) {
                clear_queue_direction(TRANSFER_UPLOAD);
                selected = scroll = 0;
                snprintf(status, sizeof(status), "UPLOAD QUEUE CLEARED");
            }
        }
        uint32_t address = 0;
        NTSTATUS result = xsdk_present_begin(&address, BEGIN_TIMEOUT_MS);
        if (!NT_SUCCESS(result)) return;
        xsdk_gpu_set_target(width, height);
        draw_app_title(65, 35);
        xsdk_text_draw(65, 85, 2, WHITE, translate_text("QUEUE MANAGEMENT"));
        char line[160];
        size_t downloads = 0, uploads = 0;
        for (size_t q = 0; q < transfer_queue_count; q++) {
            if (transfer_queue[q].direction == TRANSFER_DOWNLOAD) downloads++;
            else uploads++;
        }
        snprintf(line, sizeof(line), "PENDING: %u   DOWNLOADS: %u   UPLOADS: %u",
            (unsigned)transfer_queue_count, (unsigned)downloads, (unsigned)uploads);
        xsdk_text_draw(65, 135, 1, GREEN, line);
        for (size_t i = 0; i < 12; i++) {
            size_t index = scroll + i;
            if (index >= transfer_queue_count) break;
            snprintf(line, sizeof(line), "%s %s%s",
                index == selected ? ">" : " ",
                transfer_queue[index].direction == TRANSFER_DOWNLOAD ? "DOWNLOAD " : "UPLOAD ",
                transfer_queue[index].name);
            xsdk_text_draw(85, 175 + (uint32_t)i * 30, 1,
                index == selected ? SELECTED : GRAY, line);
        }
        if (!transfer_queue_count)
            xsdk_text_draw(85, 180, 1, GRAY, translate_text("QUEUE IS EMPTY"));
        xsdk_text_draw(65, 560, 1, YELLOW, status);
        const ButtonHint hints[] = { HINT_A("REMOVE ITEM"), HINT_X("CLEAR DOWNLOADS"),
            HINT_Y("CLEAR UPLOADS"), HINT_B("BACK") };
        draw_button_legend(65, 620, hints, sizeof(hints) / sizeof(hints[0]));
        xsdk_gpu_resolve(address, width, height, BACKGROUND);
        xsdk_present_end();
    }
}

static bool choose_download_directory(uint32_t width, uint32_t height,
                                      char *chosen, size_t chosen_size)
{
    char path[LOCAL_FS_MAX_PATH];
    char parent[LOCAL_FS_MAX_PATH];
    snprintf(path, sizeof(path), "%s", download_path);
    LocalFsListing listing = { 0 };
    size_t selected = 0, scroll = 0;
    uint16_t previous_buttons = 0;
    char status[96] = "A SELECT FOLDER   X OPEN FOLDER   B PARENT";
    if (!local_fs_list(path, &listing)) {
        snprintf(path, sizeof(path), "hdd:");
        if (!local_fs_list(path, &listing)) {
            snprintf(path, sizeof(path), "usb:");
            if (!local_fs_list(path, &listing)) return false;
        }
    }
    for (;;) {
        INPUT_STATE input = { 0 };
        if (XamInputGetState(0, 0, &input) == ERROR_SUCCESS) {
            uint16_t pressed = input.gamepad.buttons;
            uint16_t just = pressed & (uint16_t)~previous_buttons;
            previous_buttons = pressed;
            if (just & INPUT_GAMEPAD_BACK) return false;
            if (just & INPUT_GAMEPAD_B) {
                if (local_fs_parent_path(path, parent, sizeof(parent)) && strcmp(path, parent)) {
                    snprintf(path, sizeof(path), "%s", parent);
                    selected = scroll = 0;
                    if (!local_fs_list(path, &listing)) snprintf(status, sizeof(status), "CANNOT READ FOLDER");
                } else return false;
            }
            if (just & INPUT_GAMEPAD_DPAD_UP) { if (selected) selected--; if (selected < scroll) scroll = selected; }
            if (just & INPUT_GAMEPAD_DPAD_DOWN) { if (selected + 1 < listing.count) selected++; if (selected >= scroll + 12) scroll = selected - 11; }
            if (just & INPUT_GAMEPAD_X) {
                if (selected < listing.count && listing.entries[selected].is_directory) {
                    char next[LOCAL_FS_MAX_PATH];
                    if (local_fs_join_path(path, listing.entries[selected].name, next, sizeof(next)) && local_fs_list(next, &listing)) {
                        snprintf(path, sizeof(path), "%s", next); selected = scroll = 0;
                    }
                }
            }
            if (just & INPUT_GAMEPAD_A) {
                /* A confirma exatamente a pasta aberta; X e usado para entrar nela. */
                size_t n = strlen(path);
                if (n < chosen_size) {
                    memcpy(chosen, path, n + 1);
                    xsdk_log_write("Abobora Server File: download folder selected: %s", chosen);
                    return true;
                }
                snprintf(status, sizeof(status), "DOWNLOAD PATH IS TOO LONG");
            }
        }
        uint32_t address = 0;
        if (!NT_SUCCESS(xsdk_present_begin(&address, BEGIN_TIMEOUT_MS))) return false;
        xsdk_gpu_set_target(width, height);
        draw_app_title(65, 35);
        xsdk_text_draw(65, 85, 2, WHITE, translate_text("SELECT DOWNLOAD FOLDER"));
        xsdk_text_draw(65, 125, 1, GREEN, path);
        for (size_t i = 0; i < 12 && scroll + i < listing.count; i++) {
            size_t k = scroll + i;
            char line[300];
            snprintf(line, sizeof(line), "%s %s%s", k == selected ? ">" : " ", listing.entries[k].name,
                listing.entries[k].is_directory ? "/" : "");
            xsdk_text_draw(85, 170 + (uint32_t)i * 29, 1, k == selected ? SELECTED : GRAY, line);
        }
        if (!listing.count) xsdk_text_draw(85, 175, 1, GRAY, translate_text("EMPTY FOLDER - PRESS A TO SELECT"));
        xsdk_text_draw(65, 555, 1, YELLOW, status);
        const ButtonHint hints[] = { HINT_A("SELECT FOLDER"), HINT_X("OPEN FOLDER"), HINT_B("PARENT / CANCEL") };
        draw_button_legend(65, 620, hints, sizeof(hints) / sizeof(hints[0]));
        xsdk_gpu_resolve(address, width, height, BACKGROUND); xsdk_present_end();
    }
}

/* =========================================================
   SERVIDOR HTTP (Abobora File Server Power embutido)
   Ligado em Configuracoes > "Ligar servidor HTTP"; o menu
   "Configuracoes do Servidor HTTP" aparece quando ligado.
   O servidor roda em thread propria (src/http/http_server.c).
   ========================================================= */

#define HS_CFG_DIR "hdd:/AboboraFileServer"
#define HS_RED 0xFFFF6B6Bu
#define HS_SOFT 0xFFC9D6E3u
#define HS_BAR_GREEN 0xFF2EE6A0u
#define HS_BAR_TEXT 0xFF04121Fu
#define HS_BAR_EMPTY 0xFF2B3A4Eu

typedef struct { const char *en, *pt; } HsTrEntry;

static const HsTrEntry hs_tr_table[] = {
    { "START SERVER", "INICIAR SERVIDOR" },
    { "STOP SERVER", "PARAR SERVIDOR" },
    { "MONITOR", "MONITOR" },
    { "SHARE FOLDER", "PASTA COMPARTILHADA" },
    { "HTTP SERVER SETTINGS", "CONFIGURAÇÕES DO SERVIDOR HTTP" },
    { "Starts sharing the folder on your network.", "Inicia o compartilhamento da pasta na sua rede." },
    { "Stops sharing and disconnects every client.", "Para o compartilhamento e desconecta todos os clientes." },
    { "See who is connected, live transfers and the access log.", "Veja quem está conectado, as transferências ao vivo e o histórico de acessos." },
    { "Choose the folder to share. A running server restarts by itself.", "Escolha a pasta a compartilhar. Com o servidor ligado ele reinicia sozinho." },
    { "SERVER: RUNNING", "SERVIDOR: ATIVO" },
    { "SERVER: STOPPED", "SERVIDOR: PARADO" },
    { "CLIENTS: %u   REQUESTS: %llu   SENT: %s   RECEIVED: %s   SPEED: %.2f MB/s",
      "CLIENTES: %u   REQUISIÇÕES: %llu   ENVIADO: %s   RECEBIDO: %s   VELOCIDADE: %.2f MB/s" },
    { "SHARING: %.100s", "COMPARTILHANDO: %.100s" },
    { "WARNING: UPLOAD IS ON WITHOUT LOGIN - ANYONE ON THE NETWORK CAN SEND FILES",
      "AVISO: UPLOAD LIGADO SEM LOGIN - QUALQUER UM NA REDE PODE ENVIAR ARQUIVOS" },
    { "WARNING: A WHOLE DRIVE IS SHARED - CONSIDER SHARING A SUBFOLDER",
      "AVISO: A UNIDADE INTEIRA ESTÁ COMPARTILHADA - PREFIRA UMA SUBPASTA" },
    { "ON", "LIGADO" },
    { "OFF", "DESLIGADO" },
    { "RUNNING", "ATIVO" },
    { "STOPPED", "PARADO" },
    { "READY", "PRONTO" },
    { "SERVER STARTED", "SERVIDOR INICIADO" },
    { "SERVER STOPPED", "SERVIDOR PARADO" },
    { "SERVER RESTARTED", "SERVIDOR REINICIADO" },
    { "SHARED FOLDER NOT FOUND - CHOOSE ANOTHER", "PASTA COMPARTILHADA NÃO ENCONTRADA - ESCOLHA OUTRA" },
    { "SHARED FOLDER UPDATED", "PASTA COMPARTILHADA ATUALIZADA" },
    { "NO STORAGE DEVICE FOUND", "NENHUMA UNIDADE DE ARMAZENAMENTO ENCONTRADA" },
    { "INVALID FOLDER OR PORT (USE 1-65535)", "PASTA OU PORTA INVÁLIDA (USE 1-65535)" },
    { "SHARED PATH IS TOO LONG", "O CAMINHO COMPARTILHADO É LONGO DEMAIS" },
    { "SOCKET FAILED", "FALHA AO CRIAR O SOCKET" },
    { "BIND FAILED - PORT IN USE?", "FALHA NA PORTA - ELA ESTÁ EM USO?" },
    { "LISTEN FAILED", "FALHA AO ESCUTAR NA PORTA" },
    { "SELECT SHARED FOLDER", "SELECIONAR PASTA COMPARTILHADA" },
    { "PATH:", "CAMINHO:" },
    { "[DIR]", "[PASTA]" },
    { "[FILE]", "[ARQ]" },
    { "[DRV]", "[UNID]" },
    { "(EMPTY)", "(VAZIA)" },
    { "CANNOT OPEN THIS FOLDER", "NÃO FOI POSSÍVEL ABRIR ESTA PASTA" },
    { "SELECT A FOLDER", "SELECIONE UMA PASTA" },
    { "%s   CONNECTIONS: %u   REQUESTS: %llu   SENT: %s   RECEIVED: %s   SPEED: %.2f MB/s",
      "%s   CONEXÕES: %u   REQUISIÇÕES: %llu   ENVIADO: %s   RECEBIDO: %s   VELOCIDADE: %.2f MB/s" },
    { "LIVE TRANSFERS", "TRANSFERÊNCIAS AO VIVO" },
    { "ACCESS LOG", "HISTÓRICO DE ACESSOS" },
    { "NOW %.2f MB/s   AVG %.2f MB/s   TIME %s   LEFT %s", "AGORA %.2f MB/s   MÉDIA %.2f MB/s   TEMPO %s   FALTAM %s" },
    { "WRITING TO DISK...", "GRAVANDO NO DISCO..." },
    { "BUFFER %s / %s", "BUFFER %s / %s" },
    { "LIMITED BY THE DISK", "LIMITADO PELO DISCO" },
    { "TIME", "TEMPO" },
    { "+%u MORE TRANSFERS", "+%u TRANSFERÊNCIAS" },
    { "%s RECEIVED", "%s RECEBIDOS" },
    { "%s   (LISTENING ON %u)", "%s   (ESCUTANDO NA PORTA %u)" },
    { "PORT", "PORTA" },
    { "USERNAME", "USUÁRIO" },
    { "PASSWORD", "SENHA" },
    { "ALLOW DOWNLOAD", "PERMITIR DOWNLOAD" },
    { "ALLOW UPLOAD", "PERMITIR UPLOAD" },
    { "(NONE - OPEN ACCESS)", "(NENHUM - ACESSO LIVRE)" },
    { "(NONE)", "(NENHUMA)" },
    { "Control port (1-65535). Data uses the next 64 ports: open them for outside access.",
      "Porta de controle (1-65535). Os dados usam as 64 portas seguintes: libere-as para acesso externo." },
    { "Let visitors send files and create folders. With a login they can also rename and delete.",
      "Permite enviar arquivos e criar pastas. Com login, os visitantes também podem renomear e excluir." },
    { "Port the server listens on (1-65535). A running server restarts by itself.",
      "Porta em que o servidor escuta (1-65535). Com o servidor ligado ele reinicia sozinho." },
    { "Login name the browser asks for. Empty = open access.",
      "Nome de login pedido pelo navegador. Vazio = acesso livre." },
    { "Password for that login. Only a hash of it is stored.",
      "Senha desse login. Só um hash dela é guardado." },
    { "Let visitors download files from the shared folder.",
      "Permite que os visitantes baixem arquivos da pasta compartilhada." },
    { "Let visitors send files and whole folders to this console.",
      "Permite que os visitantes enviem arquivos e pastas inteiras para este console." },
    { "PASSWORDS TRAVEL AS PLAIN TEXT (HTTP): USE ONLY ON A TRUSTED NETWORK.",
      "SENHAS VIAJAM EM TEXTO PURO (HTTP): USE SÓ EM UMA REDE DE CONFIANÇA." },
    { "INVALID PORT (1-65535)", "PORTA INVÁLIDA (1-65535)" },
    { "PORT UPDATED", "PORTA ATUALIZADA" },
    { "USERNAME CANNOT CONTAIN ':'", "O USUÁRIO NÃO PODE TER ':'" },
    { "USERNAME UPDATED - LOGIN ENABLED", "USUÁRIO ATUALIZADO - LOGIN ATIVADO" },
    { "LOGIN DISABLED", "LOGIN DESATIVADO" },
    { "PASSWORD UPDATED", "SENHA ATUALIZADA" },
    { "PASSWORD REMOVED", "SENHA REMOVIDA" },
    { "ONE OF DOWNLOAD / UPLOAD MUST STAY ON", "DOWNLOAD OU UPLOAD PRECISA FICAR LIGADO" },
    { "DOWNLOAD ENABLED", "DOWNLOAD LIGADO" },
    { "DOWNLOAD DISABLED (UPLOAD ONLY)", "DOWNLOAD DESLIGADO (SÓ UPLOAD)" },
    { "UPLOAD ENABLED", "UPLOAD LIGADO" },
    { "UPLOAD DISABLED (DOWNLOAD ONLY)", "UPLOAD DESLIGADO (SÓ DOWNLOAD)" },
};

static int hs_lang_pt(void)
{
    return language_index == 1;
}

static const char *hs_tr(const char *text)
{
    if (!hs_lang_pt())
        return text;
    for (size_t i = 0; i < sizeof(hs_tr_table) / sizeof(hs_tr_table[0]); i++)
        if (strcmp(text, hs_tr_table[i].en) == 0)
            return hs_tr_table[i].pt;
    return text;
}

static void hs_draw_text(int32_t x, int32_t y, uint32_t scale, uint32_t color, const char *text)
{
    xsdk_text_draw((uint32_t)x, (uint32_t)y, scale, color, hs_tr(text));
}

typedef struct {
    const char *title;      /* "HTTP SERVER" / "FTP SERVER" */
    const char *scheme;     /* "http" / "ftp" */
    const char *cfg_file;
    char port[8];
    char root[HTTP_ROOT_MAX];
    HttpOptions opt;
    int enabled;            /* ligado pelo usuario: sobe sozinho ao abrir o app */
    int (*start)(const char *, unsigned short, char *, size_t);
    void (*stop)(void);
    void (*poll)(void);
    int (*running)(void);
    void (*set_options)(const HttpOptions *);
    void (*get_stats)(HttpStats *);
    size_t (*get_clients)(HttpClientInfo *, size_t);
    size_t (*log_count)(void);
    int (*log_get)(size_t, HttpLogEntry *);
    void (*log_clear)(void);
} HsBackend;

static HsBackend hs_http = {
    "HTTP SERVER", "http", HS_CFG_DIR "/http.cfg", "8080", "hdd:/Downloads", { "", "", "", 1, 0, 1 }, 0,
    http_server_start, http_server_stop, http_server_poll, http_server_running,
    http_server_set_options, http_server_get_stats, http_server_get_clients,
    http_server_log_count, http_server_log_get, http_server_log_clear,
};
static HsBackend hs_ftp = {
    "FTP SERVER", "ftp", HS_CFG_DIR "/ftp.cfg", "2121", "hdd:/Downloads", { "", "", "", 1, 0, 1 }, 0,
    ftp_server_start, ftp_server_stop, ftp_server_poll, ftp_server_running,
    ftp_server_set_options, ftp_server_get_stats, ftp_server_get_clients,
    ftp_server_log_count, ftp_server_log_get, ftp_server_log_clear,
};
static HsBackend *hs_cur = &hs_http;   /* servidor que a tela aberta esta editando */
static char hs_status[160] = "READY";

static void hs_set_status(const char *text)
{
    snprintf(hs_status, sizeof(hs_status), "%s", text);
}

/* Login, permissoes e idioma da pagina web valem na hora. */
static void hs_cfg_apply(void)
{
    hs_cur->opt.lang_pt = hs_lang_pt();
    hs_cur->set_options(&hs_cur->opt);
}

static void hs_make_salt(char out[HTTP_SALT_MAX])
{
    uint8_t raw[8];
    XeCryptRandom(raw, sizeof(raw));
    for (size_t i = 0; i < sizeof(raw); i++)
        snprintf(out + i * 2, 3, "%02x", raw[i]);
}

/* A senha nunca e guardada: so sal + hash. Vazia = sem senha. */
static void hs_set_password(const char *plain)
{
    if (!plain[0]) {
        hs_cur->opt.pass_salt[0] = '\0';
        hs_cur->opt.pass_hash[0] = '\0';
        return;
    }
    hs_make_salt(hs_cur->opt.pass_salt);
    http_server_hash_password(hs_cur->opt.pass_salt, plain, hs_cur->opt.pass_hash);
}

static bool hs_cfg_save(void)
{
    FILE *file = fopen(hs_cur->cfg_file, "w");
    if (!file) {
        (void)mkdir(HS_CFG_DIR, 0777);
        file = fopen(hs_cur->cfg_file, "w");
    }
    if (!file) {
        xsdk_log_write("%s: cannot save settings to %s", hs_cur->scheme, hs_cur->cfg_file);
        return false;
    }
    fprintf(file, "port=%s\nroot=%s\nuser=%s\nsalt=%s\nhash=%s\ndownload=%d\nupload=%d\nlang=%s\nenabled=%d\n",
            hs_cur->port, hs_cur->root, hs_cur->opt.username, hs_cur->opt.pass_salt, hs_cur->opt.pass_hash,
            hs_cur->opt.allow_download, hs_cur->opt.allow_upload, hs_lang_pt() ? "pt" : "en", hs_cur->enabled);
    return fclose(file) == 0;
}

/* Le o mesmo http.cfg do Abobora File Server Power (o idioma segue o do app). */
static void hs_cfg_load(void)
{
    FILE *file = fopen(hs_cur->cfg_file, "r");
    if (!file)
        return;
    char line[HTTP_ROOT_MAX + 16];
    while (fgets(line, sizeof(line), file)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *eq = strchr(line, '=');
        if (!eq)
            continue;
        *eq = '\0';
        const char *key = line, *value = eq + 1;
        if (!strcmp(key, "port") && value[0] && strlen(value) < sizeof(hs_cur->port))
            snprintf(hs_cur->port, sizeof(hs_cur->port), "%.7s", value);
        else if (!strcmp(key, "root") && value[0])
            snprintf(hs_cur->root, sizeof(hs_cur->root), "%.*s", HTTP_ROOT_MAX - 1, value);
        else if (!strcmp(key, "user") && strlen(value) < HTTP_CRED_MAX)
            snprintf(hs_cur->opt.username, sizeof(hs_cur->opt.username), "%.31s", value);
        else if (!strcmp(key, "salt") && strlen(value) < HTTP_SALT_MAX)
            snprintf(hs_cur->opt.pass_salt, sizeof(hs_cur->opt.pass_salt), "%.16s", value);
        else if (!strcmp(key, "hash") && strlen(value) < HTTP_HASH_MAX)
            snprintf(hs_cur->opt.pass_hash, sizeof(hs_cur->opt.pass_hash), "%.64s", value);
        else if (!strcmp(key, "download"))
            hs_cur->opt.allow_download = atoi(value) != 0;
        else if (!strcmp(key, "upload"))
            hs_cur->opt.allow_upload = atoi(value) != 0;
        else if (!strcmp(key, "enabled"))
            hs_cur->enabled = atoi(value) != 0;
    }
    fclose(file);
    if (!hs_cur->opt.allow_download && !hs_cur->opt.allow_upload)
        hs_cur->opt.allow_download = 1;
}

/* ---------- utilitarios de tela ---------- */

typedef void (*HsDrawFn)(uint32_t width, uint32_t height);

static uint16_t hs_buttons_now(void)
{
    INPUT_STATE input = { 0 };
    if (XamInputGetState(0, 0, &input) == ERROR_SUCCESS)
        return input.gamepad.buttons;
    return 0;
}

static bool hs_present_frame(uint32_t width, uint32_t height, HsDrawFn draw)
{
    uint32_t address = 0;
    if (!NT_SUCCESS(xsdk_present_begin(&address, BEGIN_TIMEOUT_MS)))
        return false;
    draw(width, height);
    xsdk_gpu_resolve(address, width, height, BACKGROUND);
    xsdk_present_end();
    return true;
}

static void hs_format_bytes(unsigned long long v, char *out, size_t size)
{
    if (v >= (1ULL << 30)) snprintf(out, size, "%.2f GB", (double)v / (double)(1ULL << 30));
    else if (v >= (1ULL << 20)) snprintf(out, size, "%.1f MB", (double)v / (double)(1ULL << 20));
    else if (v >= 1024) snprintf(out, size, "%.1f KB", (double)v / 1024.0);
    else snprintf(out, size, "%llu B", v);
}

/* mm:ss (ou h:mm:ss); negativo = desconhecido */
static void hs_format_duration(double seconds, char *out, size_t size)
{
    if (seconds < 0.0) {
        snprintf(out, size, "--:--");
        return;
    }
    unsigned total = (unsigned)(seconds + 0.5);
    if (total >= 3600)
        snprintf(out, size, "%u:%02u:%02u", total / 3600, (total / 60) % 60, total % 60);
    else
        snprintf(out, size, "%02u:%02u", total / 60, total % 60);
}

/* Barra de progresso com blocos da fonte (cheio/vazio). */
static void hs_draw_progress_bar(int x, int y, double fraction, int cells)
{
    char full[160] = "", empty[160] = "";
    if (fraction < 0.0) fraction = 0.0;
    if (fraction > 1.0) fraction = 1.0;
    int filled = (int)(fraction * cells + 0.5);
    for (int i = 0; i < cells && i < 50; i++)
        strcat(i < filled ? full : empty, i < filled ? "\xE2\x96\x88" : "\xE2\x96\x91");
    if (filled > 0)
        xsdk_text_draw((uint32_t)x, (uint32_t)y, 1, GREEN, full);
    if (filled < cells)
        xsdk_text_draw((uint32_t)(x + filled * XSDK_TEXT_CELL_WIDTH), (uint32_t)y, 1,
            HS_BAR_EMPTY, empty);
}

/* Tamanho total desconhecido (upload FTP sem ALLO): faixa que vai e volta. */
static void hs_draw_marquee_bar(int x, int y, int cells)
{
    const int window = 8;
    char left[160] = "", mid[64] = "", right[160] = "";
    int travel = cells > window ? cells - window : 1;
    int phase = (int)((time(NULL) * 3) % (2 * travel));
    int pos = phase <= travel ? phase : 2 * travel - phase;
    for (int i = 0; i < pos && i < 50; i++)
        strcat(left, "\xE2\x96\x91");
    for (int i = 0; i < window; i++)
        strcat(mid, "\xE2\x96\x88");
    for (int i = pos + window; i < cells && i < 50; i++)
        strcat(right, "\xE2\x96\x91");
    if (pos > 0)
        xsdk_text_draw((uint32_t)x, (uint32_t)y, 1, HS_BAR_EMPTY, left);
    xsdk_text_draw((uint32_t)(x + pos * XSDK_TEXT_CELL_WIDTH), (uint32_t)y, 1, GREEN, mid);
    if (pos + window < cells)
        xsdk_text_draw((uint32_t)(x + (pos + window) * XSDK_TEXT_CELL_WIDTH), (uint32_t)y, 1, HS_BAR_EMPTY, right);
}

/* Teclado nativo (mesmo fluxo assincrono do FTP). Titulos so em ASCII. */
static bool hs_text_input(uint32_t width, uint32_t height,
                          const char *title_ascii, const char *description_ascii,
                          char *value, size_t value_size, size_t max_chars,
                          HsDrawFn draw)
{
    uint16_t title[64] = { 0 };
    uint16_t description[96] = { 0 };
    uint16_t default_text[128] = { 0 };
    uint16_t result_text[128] = { 0 };
    ascii_to_utf16(title_ascii, title, sizeof(title) / sizeof(title[0]));
    ascii_to_utf16(description_ascii, description, sizeof(description) / sizeof(description[0]));
    ascii_to_utf16(value, default_text, sizeof(default_text) / sizeof(default_text[0]));

    uint32_t user_index = XSDK_XAM_USER_NONE;
    char gamertag[XSDK_XAM_GAMERTAG_BYTES] = { 0 };
    if (xsdk_xam_signed_in_user(&user_index, gamertag) != ERROR_SUCCESS)
        user_index = XSDK_XAM_USER_NONE;

    XAM_OVERLAPPED overlapped;
    xsdk_xam_prepare(&overlapped);
    uint32_t returned = xsdk_xam_keyboard(user_index, title, description, default_text,
        result_text, (uint32_t)(sizeof(result_text) / sizeof(result_text[0])), &overlapped);
    uint32_t keyboard_result = xsdk_xam_returned(&overlapped, returned);

    while (keyboard_result == ERROR_IO_PENDING || keyboard_result == ERROR_IO_INCOMPLETE) {
        hs_cur->poll();
        if (!hs_present_frame(width, height, draw))
            return false;
        keyboard_result = xsdk_xam_wait(&overlapped, 0, NULL);
    }
    if (keyboard_result != ERROR_SUCCESS)
        return false;
    utf16_to_ascii(result_text, value, value_size, max_chars);
    return true;
}

/* ---------- seletor de pasta: unidades -> pastas, com data/hora ----------
   A abre, B volta, X seleciona o item marcado, Y seleciona a pasta atual */

#define HS_CH_VISIBLE 10
#define HS_CH_ROW_H 44

typedef struct {
    char name[LOCAL_FS_MAX_NAME];
    char full[LOCAL_FS_MAX_PATH];
    bool is_dir;
    time_t mtime;
} HsChooserRow;

static HsChooserRow hs_ch_rows[LOCAL_FS_MAX_ENTRIES];
static size_t hs_ch_count, hs_ch_selected, hs_ch_scroll;
static char hs_ch_path[LOCAL_FS_MAX_PATH];     /* vazio = lista de unidades */
static char hs_ch_status[96];
static LocalFsListing hs_ch_listing;

static int hs_ch_cmp(const void *pa, const void *pb)
{
    const LocalFsEntry *a = pa, *b = pb;
    if (a->is_directory != b->is_directory)
        return a->is_directory ? -1 : 1;
    const char *x = a->name, *y = b->name;
    while (*x && *y) {
        int d = (*x >= 'A' && *x <= 'Z' ? *x + 32 : *x) - (*y >= 'A' && *y <= 'Z' ? *y + 32 : *y);
        if (d) return d;
        x++; y++;
    }
    return (unsigned char)*x - (unsigned char)*y;
}

static bool hs_ch_load_drives(void)
{
    static const struct { const char *label, *root; } drives[] = {
        { "HDD", "hdd:" }, { "USB", "usb:" }, { "GAME", "game:" },
    };
    hs_ch_count = 0;
    for (size_t i = 0; i < sizeof(drives) / sizeof(drives[0]); i++) {
        if (!local_fs_list(drives[i].root, &hs_ch_listing))
            continue;
        HsChooserRow *row = &hs_ch_rows[hs_ch_count++];
        memset(row, 0, sizeof(*row));
        snprintf(row->name, sizeof(row->name), "%s  (%s)", drives[i].label, drives[i].root);
        snprintf(row->full, sizeof(row->full), "%s", drives[i].root);
        row->is_dir = true;
    }
    hs_ch_path[0] = '\0';
    hs_ch_selected = hs_ch_scroll = 0;
    return hs_ch_count > 0;
}

static bool hs_ch_load_dir(const char *path)
{
    if (!local_fs_list(path, &hs_ch_listing))
        return false;
    qsort(hs_ch_listing.entries, hs_ch_listing.count, sizeof(hs_ch_listing.entries[0]), hs_ch_cmp);
    hs_ch_count = 0;
    for (size_t i = 0; i < hs_ch_listing.count && hs_ch_count < LOCAL_FS_MAX_ENTRIES; i++) {
        const LocalFsEntry *e = &hs_ch_listing.entries[i];
        HsChooserRow *row = &hs_ch_rows[hs_ch_count];
        memset(row, 0, sizeof(*row));
        snprintf(row->name, sizeof(row->name), "%s", e->name);
        if (!local_fs_join_path(path, e->name, row->full, sizeof(row->full)))
            continue;
        row->is_dir = e->is_directory;
        struct stat st;
        if (stat(row->full, &st) == 0)
            row->mtime = st.st_mtime;
        hs_ch_count++;
    }
    snprintf(hs_ch_path, sizeof(hs_ch_path), "%s", path);
    hs_ch_selected = hs_ch_scroll = 0;
    return true;
}

/* hdd:/Jogos -> \Xbox360\Hdd1\Jogos */
static void hs_ch_display_path(char *out, size_t size)
{
    snprintf(out, size, "\\Xbox360");
    if (!hs_ch_path[0])
        return;
    const char *colon = strchr(hs_ch_path, ':');
    if (!colon) {
        snprintf(out, size, "\\Xbox360\\%s", hs_ch_path);
        return;
    }
    size_t n = (size_t)(colon - hs_ch_path);
    char drive[16];
    if (n == 3 && !strncmp(hs_ch_path, "hdd", 3)) snprintf(drive, sizeof(drive), "Hdd1");
    else if (n == 3 && !strncmp(hs_ch_path, "usb", 3)) snprintf(drive, sizeof(drive), "Usb0");
    else if (n == 4 && !strncmp(hs_ch_path, "game", 4)) snprintf(drive, sizeof(drive), "Game");
    else snprintf(drive, sizeof(drive), "%.*s", (int)(n < 15 ? n : 15), hs_ch_path);
    char rest[LOCAL_FS_MAX_PATH];
    snprintf(rest, sizeof(rest), "%s", colon + 1);
    for (char *p = rest; *p; p++)
        if (*p == '/') *p = '\\';
    snprintf(out, size, "\\Xbox360\\%s%s%s", drive,
             (rest[0] && rest[0] != '\\') ? "\\" : "", rest);
}

static void hs_draw_chooser(uint32_t width, uint32_t height)
{
    static const char BAR[] =
        "████████████████████████████████████████████████████████";
    char path[LOCAL_FS_MAX_PATH + 40];

    xsdk_gpu_set_target(width, height);
    hs_draw_text(65, 20, 2, BLUE, "SELECT SHARED FOLDER");
    hs_ch_display_path(path, sizeof(path));
    hs_draw_text(65, 72, 1, GRAY, "PATH:");
    xsdk_text_draw(175, 72, 1, WHITE, path);

    for (size_t i = 0; i < HS_CH_VISIBLE; i++) {
        size_t index = hs_ch_scroll + i;
        if (index >= hs_ch_count)
            break;
        const HsChooserRow *row = &hs_ch_rows[index];
        uint32_t y = 112 + (uint32_t)i * HS_CH_ROW_H;
        bool selected = index == hs_ch_selected;
        uint32_t color = selected ? HS_BAR_TEXT : (row->is_dir ? WHITE : GRAY);
        char tag[16], text[80];

        if (selected)
            xsdk_text_draw(60, y, 2, HS_BAR_GREEN, BAR);
        snprintf(tag, sizeof(tag), "%.7s", hs_tr(hs_ch_path[0] ? (row->is_dir ? "[DIR]" : "[FILE]") : "[DRV]"));
        xsdk_text_draw(80, y + 10, 1, color, tag);
        snprintf(text, sizeof(text), "%.60s", row->name);
        xsdk_text_draw(170, y + 10, 1, color, text);
        if (row->mtime > 0) {
            time_t t = row->mtime;
            struct tm *tm = localtime(&t);
            if (tm) {
                snprintf(text, sizeof(text), "%04d-%02d-%02d", tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday);
                xsdk_text_draw(900, y + 10, 1, color, text);
                snprintf(text, sizeof(text), "%02d:%02d", tm->tm_hour, tm->tm_min);
                xsdk_text_draw(1040, y + 10, 1, color, text);
            }
        }
    }
    if (hs_ch_count == 0)
        hs_draw_text(80, 122, 1, GRAY, "(EMPTY)");
    if (hs_ch_scroll > 0)
        xsdk_text_draw(1195, 112, 1, WHITE, "\xE2\x96\xB2");
    if (hs_ch_scroll + HS_CH_VISIBLE < hs_ch_count)
        xsdk_text_draw(1195, 112 + (HS_CH_VISIBLE - 1) * HS_CH_ROW_H + 10, 1, WHITE, "\xE2\x96\xBC");

    hs_draw_text(65, 566, 1, YELLOW, hs_ch_status);
    const ButtonHint hints[] = {
        HINT_A("OPEN"), HINT_B("BACK"), HINT_X("SELECT"), HINT_Y("SHARE THIS FOLDER"),
    };
    draw_button_legend(65, 630, hints, sizeof(hints) / sizeof(hints[0]));
}

static bool hs_choose_share_folder(uint32_t width, uint32_t height, const char *start,
                                   char *chosen, size_t chosen_size)
{
    hs_ch_status[0] = '\0';
    if (!(start && start[0] && hs_ch_load_dir(start)) && !hs_ch_load_drives()) {
        hs_set_status("NO STORAGE DEVICE FOUND");
        return false;
    }
    uint16_t previous = hs_buttons_now();
    unsigned hold = 0;

    for (;;) {
        uint16_t now = hs_buttons_now();
        uint16_t pressed = now & (uint16_t)~previous;
        previous = now;
        const uint16_t vertical = INPUT_GAMEPAD_DPAD_UP | INPUT_GAMEPAD_DPAD_DOWN;
        if (now & vertical) {
            hold++;
            if (hold > 18 && hold % 3 == 0)
                pressed |= now & vertical;
        } else {
            hold = 0;
        }

        if (pressed & INPUT_GAMEPAD_BACK)
            return false;
        if (hs_ch_count > 0) {
            if (pressed & INPUT_GAMEPAD_DPAD_UP)
                hs_ch_selected = (hs_ch_selected + hs_ch_count - 1) % hs_ch_count;
            if (pressed & INPUT_GAMEPAD_DPAD_DOWN)
                hs_ch_selected = (hs_ch_selected + 1) % hs_ch_count;
            if (pressed & INPUT_GAMEPAD_DPAD_LEFT)
                hs_ch_selected = hs_ch_selected > 10 ? hs_ch_selected - 10 : 0;
            if (pressed & INPUT_GAMEPAD_DPAD_RIGHT)
                hs_ch_selected = hs_ch_selected + 10 < hs_ch_count ? hs_ch_selected + 10 : hs_ch_count - 1;
            if (hs_ch_selected < hs_ch_scroll)
                hs_ch_scroll = hs_ch_selected;
            if (hs_ch_selected >= hs_ch_scroll + HS_CH_VISIBLE)
                hs_ch_scroll = hs_ch_selected - HS_CH_VISIBLE + 1;
        }

        if (pressed & INPUT_GAMEPAD_A) {
            if (hs_ch_count > 0 && hs_ch_rows[hs_ch_selected].is_dir) {
                char target[LOCAL_FS_MAX_PATH];
                snprintf(target, sizeof(target), "%s", hs_ch_rows[hs_ch_selected].full);
                if (hs_ch_load_dir(target))
                    hs_ch_status[0] = '\0';
                else
                    snprintf(hs_ch_status, sizeof(hs_ch_status), "CANNOT OPEN THIS FOLDER");
            }
        }
        if (pressed & INPUT_GAMEPAD_B) {
            if (!hs_ch_path[0])
                return false;                      /* lista de unidades: cancela */
            char parent[LOCAL_FS_MAX_PATH];
            if (!strchr(hs_ch_path, '/') && !strchr(hs_ch_path, '\\')) {
                (void)hs_ch_load_drives();         /* raiz da unidade: volta as unidades */
            } else if (local_fs_parent_path(hs_ch_path, parent, sizeof(parent)) && hs_ch_load_dir(parent)) {
                hs_ch_status[0] = '\0';
            } else {
                (void)hs_ch_load_drives();
            }
        }
        if (pressed & INPUT_GAMEPAD_X) {
            if (hs_ch_count > 0 && hs_ch_rows[hs_ch_selected].is_dir) {
                snprintf(chosen, chosen_size, "%s", hs_ch_rows[hs_ch_selected].full);
                return true;
            }
            snprintf(hs_ch_status, sizeof(hs_ch_status), "SELECT A FOLDER");
        }
        if (pressed & INPUT_GAMEPAD_Y) {
            if (hs_ch_path[0]) {
                snprintf(chosen, chosen_size, "%s", hs_ch_path);
                return true;
            }
            if (hs_ch_count > 0) {
                snprintf(chosen, chosen_size, "%s", hs_ch_rows[hs_ch_selected].full);
                return true;
            }
        }

        hs_cur->poll();
        if (!hs_present_frame(width, height, hs_draw_chooser))
            return false;
    }
}

/* ---------- monitor (tempo real) ---------- */

static void hs_draw_monitor(uint32_t width, uint32_t height)
{
    HttpStats st;
    hs_cur->get_stats(&st);
    char line[400], a[32], b[32], c[32], d[32];

    xsdk_gpu_set_target(width, height);
    draw_app_title(65, 25);
    hs_draw_text(65, 78, 2, WHITE, "MONITOR");
    hs_format_bytes(st.total_sent, a, sizeof(a));
    hs_format_bytes(st.total_received, b, sizeof(b));
    snprintf(line, sizeof(line), hs_tr("%s   CONNECTIONS: %u   REQUESTS: %llu   SENT: %s   RECEIVED: %s   SPEED: %.2f MB/s"),
             hs_tr(st.running ? "RUNNING" : "STOPPED"), (unsigned)st.active,
             st.total_requests, a, b, st.speed_mbps);
    xsdk_text_draw(65, 130, 1, st.running ? GREEN : GRAY, line);

    hs_draw_text(65, 168, 1, YELLOW, "LIVE TRANSFERS");
    HttpClientInfo clients[HTTP_MAX_CLIENTS];
    size_t n = hs_cur->get_clients(clients, HTTP_MAX_CLIENTS);
    size_t shown = n < 2 ? n : 2;
    for (size_t i = 0; i < shown; i++) {
        const HttpClientInfo *ci = &clients[i];
        int y = 192 + (int)i * 96;
        double fraction = ci->total ? (double)ci->done / (double)ci->total : 0.0;
        uint32_t color = ci->upload ? YELLOW : WHITE;

        snprintf(line, sizeof(line), "%-2s %-15.15s  %.80s", ci->upload ? "UP" : "DN", ci->ip, ci->path);
        xsdk_text_draw(85, (uint32_t)y, 1, color, line);

        hs_format_bytes(ci->done, a, sizeof(a));
        if (ci->total > 0) {
            hs_draw_progress_bar(85, y + 26, fraction, 40);
            hs_format_bytes(ci->total, b, sizeof(b));
            snprintf(line, sizeof(line), "%3u%%   %s / %s", (unsigned)(fraction * 100.0 + 0.5), a, b);
        } else {
            /* O cliente nao informou o tamanho: nada de "100%" falso. */
            hs_draw_marquee_bar(85, y + 26, 40);
            snprintf(line, sizeof(line), hs_tr("%s RECEIVED"), a);
        }
        xsdk_text_draw(505, (uint32_t)(y + 26), 1, WHITE, line);

        hs_format_duration(ci->elapsed_s, c, sizeof(c));
        hs_format_duration(ci->eta_s, d, sizeof(d));
        if (ci->finishing) {
            snprintf(line, sizeof(line), "%s   %s %s", hs_tr("WRITING TO DISK..."), hs_tr("TIME"), c);
            xsdk_text_draw(85, (uint32_t)(y + 52), 1, YELLOW, line);
        } else {
            snprintf(line, sizeof(line), hs_tr("NOW %.2f MB/s   AVG %.2f MB/s   TIME %s   LEFT %s"),
                     ci->speed_mbps, ci->avg_mbps, c, d);
            xsdk_text_draw(85, (uint32_t)(y + 52), 1, GREEN, line);
        }
        if (ci->upload && ci->buffer_cap) {         /* quem e o gargalo: rede/aparelho ou disco */
            char lim[96] = "";
            if (ci->limit == 2)
                snprintf(lim, sizeof(lim), "   %s", hs_tr("LIMITED BY THE DISK"));
            hs_format_bytes(ci->buffer_used, a, sizeof(a));
            hs_format_bytes(ci->buffer_cap, b, sizeof(b));
            snprintf(line, sizeof(line), hs_tr("BUFFER %s / %s"), a, b);
            strncat(line, lim, sizeof(line) - strlen(line) - 1);
            xsdk_text_draw(85, (uint32_t)(y + 74), 1, ci->limit == 2 ? YELLOW : GRAY, line);
        }
    }
    if (!n)
        xsdk_text_draw(85, 196, 1, GRAY, "-");
    if (n > shown) {
        snprintf(line, sizeof(line), hs_tr("+%u MORE TRANSFERS"), (unsigned)(n - shown));
        xsdk_text_draw(85, 192 + 2 * 96 - 18, 1, GRAY, line);
    }

    hs_draw_text(65, 392, 1, YELLOW, "ACCESS LOG");
    for (size_t i = 0; i < 8; i++) {
        HttpLogEntry e;
        if (!hs_cur->log_get(i, &e))
            break;
        hs_format_bytes(e.bytes, a, sizeof(a));
        hs_format_duration(e.seconds, c, sizeof(c));
        snprintf(line, sizeof(line), "%.8s %-15.15s %-4.7s %3d %9.31s %-6.6s %6.2f MB/s %.34s%s",
                 e.time, e.ip, e.method, e.status, a, c, e.avg_mbps, e.path, e.aborted ? " *" : "");
        xsdk_text_draw(85, 422 + (uint32_t)i * 24, 1, e.status >= 400 ? HS_RED : GRAY, line);
    }
    const ButtonHint hints[] = { HINT_Y("CLEAR LOG"), HINT_B("BACK") };
    draw_button_legend(65, 650, hints, sizeof(hints) / sizeof(hints[0]));
}

/* O monitor so redesenha quando algo muda (novo acesso, conexao, inicio/parada)
 * ou, com transferencia ativa, a cada 0,5 s para a barra andar. Parado, dorme. */
static void hs_run_monitor(uint32_t width, uint32_t height)
{
    uint16_t previous = hs_buttons_now();
    uint64_t last_draw_us = 0;
    size_t last_log = (size_t)-1;
    size_t last_active = (size_t)-1;
    int last_running = -1;
    int force = 1;
    for (;;) {
        uint16_t now = hs_buttons_now();
        uint16_t pressed = now & (uint16_t)~previous;
        previous = now;
        if (pressed & (INPUT_GAMEPAD_B | INPUT_GAMEPAD_BACK))
            return;
        if (pressed & INPUT_GAMEPAD_Y) {
            hs_cur->log_clear();
            force = 1;
        }
        hs_cur->poll();

        HttpStats st;
        hs_cur->get_stats(&st);
        size_t log_now = hs_cur->log_count();
        struct timeval tv;
        gettimeofday(&tv, NULL);
        uint64_t now_us = (uint64_t)tv.tv_sec * 1000000ULL + (uint64_t)tv.tv_usec;
        int changed = force || log_now != last_log || st.active != last_active ||
                      st.running != last_running;
        int ticking = st.active > 0 && now_us - last_draw_us >= 500000ULL;
        if (changed || ticking) {
            if (!hs_present_frame(width, height, hs_draw_monitor))
                return;
            last_draw_us = now_us;
            last_log = log_now;
            last_active = st.active;
            last_running = st.running;
            force = 0;
        } else {
            (void)poll(NULL, 0, 50);      /* nada novo: nao gasta CPU nem GPU */
        }
    }
}

/* ---------- servidor: ligar / desligar / reiniciar ---------- */

static int hs_start_server(char *error, size_t error_size)
{
    if (!local_fs_list(hs_cur->root, &hs_ch_listing)) {
        snprintf(error, error_size, "SHARED FOLDER NOT FOUND - CHOOSE ANOTHER");
        return -1;
    }
    unsigned long port = strtoul(hs_cur->port, NULL, 10);
    hs_cfg_apply();
    return hs_cur->start(hs_cur->root, (unsigned short)port, error, error_size);
}

/* Troca de porta/pasta com o servidor ligado: reinicia sozinho. */
static void hs_restart_if_running(void)
{
    if (!hs_cur->running())
        return;
    char error[96] = "";
    hs_cur->stop();
    if (hs_start_server(error, sizeof(error)) == 0) {
        HttpStats st;
        char text[160];
        hs_cur->get_stats(&st);
        snprintf(text, sizeof(text), "SERVER RESTARTED: %s://%s:%u/", hs_cur->scheme,
                 st.local_ip, (unsigned)st.port);
        hs_set_status(text);
    } else {
        hs_set_status(error);
    }
}

/* ---------- menu "Configuracoes do Servidor HTTP" ---------- */

enum { HS_ITEM_SERVER, HS_ITEM_MONITOR, HS_ITEM_FOLDER, HS_ITEM_PORT, HS_ITEM_USER,
       HS_ITEM_PASS, HS_ITEM_DOWNLOAD, HS_ITEM_UPLOAD, HS_ITEM_COUNT };
static uint32_t hs_selected;

static const char *const hs_descriptions[HS_ITEM_COUNT] = {
    "Starts sharing the folder on your network.",
    "See who is connected, live transfers and the access log.",
    "Choose the folder to share. A running server restarts by itself.",
    "Port the server listens on (1-65535). A running server restarts by itself.",
    "Login name the browser asks for. Empty = open access.",
    "Password for that login. Only a hash of it is stored.",
    "Let visitors download files from the shared folder.",
    "Let visitors send files and whole folders to this console.",
};

static void hs_draw_menu(uint32_t width, uint32_t height)
{
    HttpStats st;
    hs_cur->get_stats(&st);
    const bool running = hs_cur->running() != 0;
    const char *labels[HS_ITEM_COUNT] = {
        running ? "STOP SERVER" : "START SERVER", "MONITOR", "SHARE FOLDER",
        "PORT", "USERNAME", "PASSWORD", "ALLOW DOWNLOAD", "ALLOW UPLOAD",
    };
    char line[400], a[32], b[32], value[160];

    xsdk_gpu_set_target(width, height);
    draw_app_title(65, 20);
    hs_draw_text(65, 70, 2, WHITE, hs_cur->title);

    for (uint32_t i = 0; i < HS_ITEM_COUNT; i++) {
        uint32_t y = 122 + i * 42;
        uint32_t value_color = GREEN;
        value[0] = '\0';
        switch (i) {
            case HS_ITEM_SERVER:
                snprintf(value, sizeof(value), "%s", hs_tr(running ? "RUNNING" : "STOPPED"));
                value_color = running ? GREEN : GRAY;
                break;
            case HS_ITEM_FOLDER:
                snprintf(value, sizeof(value), "%.60s", hs_cur->root);
                break;
            case HS_ITEM_PORT:
                if (running && st.port != (unsigned)strtoul(hs_cur->port, NULL, 10))
                    snprintf(value, sizeof(value), hs_tr("%s   (LISTENING ON %u)"), hs_cur->port, (unsigned)st.port);
                else
                    snprintf(value, sizeof(value), "%s", hs_cur->port);
                break;
            case HS_ITEM_USER:
                if (hs_cur->opt.username[0]) snprintf(value, sizeof(value), "%s", hs_cur->opt.username);
                else { snprintf(value, sizeof(value), "%s", hs_tr("(NONE - OPEN ACCESS)")); value_color = GRAY; }
                break;
            case HS_ITEM_PASS:
                if (hs_cur->opt.pass_hash[0]) snprintf(value, sizeof(value), "********");
                else { snprintf(value, sizeof(value), "%s", hs_tr("(NONE)")); value_color = GRAY; }
                break;
            case HS_ITEM_DOWNLOAD:
                snprintf(value, sizeof(value), "%s", hs_tr(hs_cur->opt.allow_download ? "ON" : "OFF"));
                value_color = hs_cur->opt.allow_download ? GREEN : HS_RED;
                break;
            case HS_ITEM_UPLOAD:
                snprintf(value, sizeof(value), "%s", hs_tr(hs_cur->opt.allow_upload ? "ON" : "OFF"));
                value_color = hs_cur->opt.allow_upload ? GREEN : HS_RED;
                break;
            default:
                break;
        }
        hs_draw_text(65, (int32_t)y, 2, i == hs_selected ? SELECTED : GRAY, i == hs_selected ? ">" : " ");
        hs_draw_text(110, (int32_t)y, 2, i == hs_selected ? WHITE : GRAY, labels[i]);
        if (value[0])
            xsdk_text_draw(600, y + 8, 1, value_color, value);
    }
    {
        const char *tip = hs_descriptions[hs_selected];
        if (hs_cur == &hs_ftp) {
            if (hs_selected == HS_ITEM_PORT)
                tip = "Control port (1-65535). Data uses the next 64 ports: open them for outside access.";
            else if (hs_selected == HS_ITEM_UPLOAD)
                tip = "Let visitors send files and create folders. With a login they can also rename and delete.";
        }
        hs_draw_text(65, 470, 1, HS_SOFT, tip);
    }

    if (running) {
        snprintf(line, sizeof(line), "%s://%s:%u/", hs_cur->scheme, st.local_ip, (unsigned)st.port);
        xsdk_text_draw(65, 500, 2, GREEN, line);
        hs_format_bytes(st.total_sent, a, sizeof(a));
        hs_format_bytes(st.total_received, b, sizeof(b));
        snprintf(line, sizeof(line), hs_tr("CLIENTS: %u   REQUESTS: %llu   SENT: %s   RECEIVED: %s   SPEED: %.2f MB/s"),
                 (unsigned)st.active, st.total_requests, a, b, st.speed_mbps);
        xsdk_text_draw(65, 540, 1, GRAY, line);
    } else {
        hs_draw_text(65, 505, 1, GRAY, "SERVER: STOPPED");
    }
    snprintf(line, sizeof(line), hs_tr("SHARING: %.100s"), hs_cur->root);
    xsdk_text_draw(65, 566, 1, WHITE, line);

    int warn_y = 590;
    if (hs_cur->opt.allow_upload && !hs_cur->opt.username[0]) {
        hs_draw_text(65, warn_y, 1, HS_RED, "WARNING: UPLOAD IS ON WITHOUT LOGIN - ANYONE ON THE NETWORK CAN SEND FILES");
        warn_y += 22;
    }
    if (!strchr(hs_cur->root, '/') && !strchr(hs_cur->root, '\\'))
        hs_draw_text(65, warn_y, 1, HS_RED, "WARNING: A WHOLE DRIVE IS SHARED - CONSIDER SHARING A SUBFOLDER");
    hs_draw_text(65, 637, 1, YELLOW, hs_status);

    const ButtonHint hints[] = { HINT_A("CHANGE"), HINT_B("BACK") };
    draw_button_legend(65, 670, hints, sizeof(hints) / sizeof(hints[0]));
}

#define HS_KB(en, pt) (hs_lang_pt() ? (pt) : (en))

static void hs_activate_item(uint32_t width, uint32_t height)
{
    char text[HTTP_CRED_MAX];
    switch (hs_selected) {
        case HS_ITEM_SERVER:
            if (hs_cur->running()) {
                hs_cur->stop();
                hs_cur->enabled = 0;
                hs_set_status("SERVER STOPPED");
            } else {
                char error[96] = "";
                if (hs_start_server(error, sizeof(error)) == 0) {
                    hs_cur->enabled = 1;
                    hs_set_status("SERVER STARTED");
                } else {
                    hs_set_status(error);
                }
            }
            (void)hs_cfg_save();
            return;
        case HS_ITEM_MONITOR:
            hs_run_monitor(width, height);
            return;
        case HS_ITEM_FOLDER: {
            char candidate[LOCAL_FS_MAX_PATH];
            if (hs_choose_share_folder(width, height, hs_cur->root, candidate, sizeof(candidate))) {
                snprintf(hs_cur->root, sizeof(hs_cur->root), "%s", candidate);
                hs_set_status("SHARED FOLDER UPDATED");
                hs_restart_if_running();
            }
            break;
        }
        case HS_ITEM_PORT: {
            snprintf(text, sizeof(text), "%s", hs_cur->port);
            if (!hs_text_input(width, height, HS_KB("Port", "Porta"),
                    HS_KB("Enter a port from 1 to 65535", "Digite uma porta de 1 a 65535"),
                    text, sizeof(text), 5, hs_draw_menu)) {
                hs_set_status("KEYBOARD CANCELLED - PORT NOT CHANGED");
                return;
            }
            char *end = NULL;
            unsigned long value = strtoul(text, &end, 10);
            if (end != text && *end == '\0' && value >= 1 && value <= 65535) {
                snprintf(hs_cur->port, sizeof(hs_cur->port), "%lu", value);
                (void)hs_cfg_save();               /* grava antes de reiniciar */
                if (hs_cur->running()) {
                    hs_restart_if_running();
                } else {
                    hs_set_status("PORT UPDATED - APPLIED WHEN THE SERVER STARTS");
                }
            } else {
                hs_set_status("INVALID PORT (1-65535)");
                return;
            }
            break;
        }
        case HS_ITEM_USER:
            snprintf(text, sizeof(text), "%s", hs_cur->opt.username);
            if (!hs_text_input(width, height, HS_KB("Username", "Usuario"),
                    HS_KB("Leave empty to disable login", "Deixe vazio para desativar o login"),
                    text, sizeof(text), HTTP_CRED_MAX - 1, hs_draw_menu))
                return;
            if (strchr(text, ':')) {
                hs_set_status("USERNAME CANNOT CONTAIN ':'");
                return;
            }
            snprintf(hs_cur->opt.username, sizeof(hs_cur->opt.username), "%s", text);
            hs_set_status(text[0] ? "USERNAME UPDATED - LOGIN ENABLED" : "LOGIN DISABLED");
            break;
        case HS_ITEM_PASS:
            text[0] = '\0';                       /* nunca mostra a senha atual */
            if (!hs_text_input(width, height, HS_KB("Password", "Senha"),
                    hs_cur->opt.pass_hash[0]
                        ? HS_KB("Leave empty to remove the password", "Deixe vazio para remover a senha")
                        : HS_KB("Password for the login", "Senha do login"),
                    text, sizeof(text), HTTP_CRED_MAX - 1, hs_draw_menu))
                return;
            hs_set_password(text);
            memset(text, 0, sizeof(text));
            hs_set_status(hs_cur->opt.pass_hash[0] ? "PASSWORD UPDATED" : "PASSWORD REMOVED");
            break;
        case HS_ITEM_DOWNLOAD:
            if (hs_cur->opt.allow_download && !hs_cur->opt.allow_upload) {
                hs_set_status("ONE OF DOWNLOAD / UPLOAD MUST STAY ON");
                return;
            }
            hs_cur->opt.allow_download = !hs_cur->opt.allow_download;
            hs_set_status(hs_cur->opt.allow_download ? "DOWNLOAD ENABLED" : "DOWNLOAD DISABLED (UPLOAD ONLY)");
            break;
        default:
            if (hs_cur->opt.allow_upload && !hs_cur->opt.allow_download) {
                hs_set_status("ONE OF DOWNLOAD / UPLOAD MUST STAY ON");
                return;
            }
            hs_cur->opt.allow_upload = !hs_cur->opt.allow_upload;
            hs_set_status(hs_cur->opt.allow_upload ? "UPLOAD ENABLED" : "UPLOAD DISABLED (DOWNLOAD ONLY)");
            break;
    }
    hs_cfg_apply();
    (void)hs_cfg_save();
}

static void hs_run_menu(uint32_t width, uint32_t height)
{
    hs_selected = 0;
    uint16_t previous = hs_buttons_now();
    hs_set_status("READY");
    for (;;) {
        uint16_t now = hs_buttons_now();
        uint16_t pressed = now & (uint16_t)~previous;
        previous = now;
        if (pressed & (INPUT_GAMEPAD_B | INPUT_GAMEPAD_BACK))
            return;
        if (pressed & INPUT_GAMEPAD_DPAD_UP)
            hs_selected = (hs_selected + HS_ITEM_COUNT - 1) % HS_ITEM_COUNT;
        if (pressed & INPUT_GAMEPAD_DPAD_DOWN)
            hs_selected = (hs_selected + 1) % HS_ITEM_COUNT;
        if (pressed & INPUT_GAMEPAD_A) {
            hs_activate_item(width, height);
            previous = hs_buttons_now();
        }
        hs_cur->poll();
        if (!hs_present_frame(width, height, hs_draw_menu))
            return;
    }
}

/* Idioma da pagina web muda junto com o do app, nos dois servidores. */
static void hs_apply_all(void)
{
    HsBackend *saved = hs_cur;
    hs_cur = &hs_ftp;
    hs_cfg_apply();
    hs_cur = &hs_http;
    hs_cfg_apply();
    hs_cur = saved;
}

static void hs_open_menu(HsBackend *backend, uint32_t width, uint32_t height)
{
    hs_cur = backend;
    hs_cfg_apply();
    hs_run_menu(width, height);
    hs_cur = &hs_http;
}

/* Ao abrir o app: le a configuracao de cada servidor e liga os que estavam ligados. */
static void hs_boot(void)
{
    HsBackend *all[] = { &hs_ftp, &hs_http };
    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
        hs_cur = all[i];
        hs_cfg_load();
        hs_cfg_apply();
        if (hs_cur->enabled) {
            char error[96] = "";
            if (hs_start_server(error, sizeof(error)) == 0)
                xsdk_log_write("%s: server started at launch", hs_cur->scheme);
            else
                xsdk_log_write("%s: server did not start at launch: %s", hs_cur->scheme, error);
        }
    }
    hs_cur = &hs_http;
}

static void hs_stop_all(void)
{
    ftp_server_stop();
    http_server_stop();
}

static void run_settings(uint32_t width, uint32_t height)
{
    enum { SETTING_DOWNLOAD_PATH, SETTING_THEME, SETTING_LANGUAGE, SETTING_QUEUE, SETTING_COUNT };
    static const char *labels[SETTING_COUNT] = { "DOWNLOAD LOCATION", "COLOR THEME", "LANGUAGE",
        "QUEUE MANAGEMENT" };
    int selected = 0;
    uint16_t previous_buttons = 0;
    char status[128] = "CONFIGURATION READY";
    for (;;) {
        INPUT_STATE input = { 0 };
        if (XamInputGetState(0, 0, &input) == ERROR_SUCCESS) {
            uint16_t buttons = input.gamepad.buttons;
            uint16_t pressed = buttons & (uint16_t)~previous_buttons;
            previous_buttons = buttons;
            if (pressed & (INPUT_GAMEPAD_B | INPUT_GAMEPAD_BACK)) { settings_save(); return; }
            if (pressed & INPUT_GAMEPAD_DPAD_UP) selected = (selected + SETTING_COUNT - 1) % SETTING_COUNT;
            if (pressed & INPUT_GAMEPAD_DPAD_DOWN) selected = (selected + 1) % SETTING_COUNT;
            if (pressed & INPUT_GAMEPAD_A) {
                if (selected == SETTING_DOWNLOAD_PATH) {
                    char candidate[LOCAL_FS_MAX_PATH];
                    if (choose_download_directory(width, height, candidate, sizeof(candidate))) {
                        if (ensure_local_directory(candidate)) {
                            snprintf(download_path, sizeof(download_path), "%s", candidate);
                            settings_save(); snprintf(status, sizeof(status), "DOWNLOAD LOCATION UPDATED");
                        } else snprintf(status, sizeof(status), "INVALID DOWNLOAD LOCATION");
                    }
                } else if (selected == SETTING_THEME) {
                    apply_theme((theme_index + 1) % (unsigned int)(sizeof(theme_palettes) / sizeof(theme_palettes[0])));
                    settings_save(); snprintf(status, sizeof(status), "THEME UPDATED");
                } else if (selected == SETTING_LANGUAGE) {
                    language_index = (language_index + 1) % 4;
                    hs_apply_all();
                    settings_save(); snprintf(status, sizeof(status), "LANGUAGE: %s", language_names[language_index]);
                } else {
                    run_queue_settings(width, height); snprintf(status, sizeof(status), "QUEUE MANAGEMENT CLOSED");
                }
            }
        }
        uint32_t address = 0;
        if (!NT_SUCCESS(xsdk_present_begin(&address, BEGIN_TIMEOUT_MS))) return;
        xsdk_gpu_set_target(width, height);
        draw_app_title(65, 35);
        xsdk_text_draw(65, 90, 2, WHITE, "SETTINGS");
        for (int i = 0; i < SETTING_COUNT; i++) {
            uint32_t y = 155 + (uint32_t)i * 58;
            xsdk_text_draw(75, y, 1, i == selected ? SELECTED : GRAY, i == selected ? ">" : " ");
            xsdk_text_draw(110, y, 1, i == selected ? WHITE : GRAY, labels[i]);
            if (i == SETTING_DOWNLOAD_PATH) xsdk_text_draw(380, y, 1, GREEN, download_path);
            else if (i == SETTING_THEME) xsdk_text_draw(380, y, 1, GREEN, theme_names[theme_index]);
            else if (i == SETTING_LANGUAGE) xsdk_text_draw(380, y, 1, GREEN, language_names[language_index]);
            else { char queue_count[48]; snprintf(queue_count, sizeof(queue_count), "%u ITEMS", (unsigned)transfer_queue_count); xsdk_text_draw(380, y, 1, GREEN, queue_count); }
        }
        xsdk_text_draw(65, 460, 1, YELLOW, status);
        const ButtonHint hints[] = { HINT_A("OPEN / CHANGE"), HINT_B("BACK") };
        draw_button_legend(65, 625, hints, sizeof(hints) / sizeof(hints[0]));
        xsdk_gpu_resolve(address, width, height, BACKGROUND); xsdk_present_end();
    }
}

static int storage_unit_available(size_t index)
{
    LocalFsListing listing;
    return index < STORAGE_UNIT_COUNT && local_fs_list(storage_units[index], &listing);
}

static size_t storage_find_available(size_t start, int direction)
{
    for (size_t step = 1; step <= STORAGE_UNIT_COUNT; step++) {
        size_t candidate = direction > 0
            ? (start + step) % STORAGE_UNIT_COUNT
            : (start + STORAGE_UNIT_COUNT - (step % STORAGE_UNIT_COUNT)) % STORAGE_UNIT_COUNT;
        if (storage_unit_available(candidate))
            return candidate;
    }
    return start;
}

static size_t storage_index_for_path(const char *path)
{
    for (size_t i = 0; i < STORAGE_UNIT_COUNT; i++)
        if (strncmp(path, storage_units[i], strlen(storage_units[i])) == 0)
            return i;
    return 0;
}

static void run_commander_panels(uint32_t width, uint32_t height);

static bool draw_saved_servers(uint32_t width, uint32_t height, const char *status)
{
    uint32_t address = 0;
    if (!NT_SUCCESS(xsdk_present_begin(&address, BEGIN_TIMEOUT_MS)))
        return false;
    xsdk_gpu_set_target(width, height);
    draw_app_title(65, 45);
    xsdk_text_draw(65, 105, 2, WHITE, translate_text("SAVED SERVERS"));
    xsdk_text_draw(80, 190, 2, SELECTED, "NARUTO SERVER");
    xsdk_text_draw(80, 555, 1, YELLOW, status);
    const ButtonHint hints[] = { HINT_A("CONNECT"), HINT_B("BACK") };
    draw_button_legend(65, 630, hints, sizeof(hints) / sizeof(hints[0]));
    xsdk_gpu_resolve(address, width, height, BACKGROUND);
    xsdk_present_end();
    return true;
}

static void run_saved_servers(uint32_t width, uint32_t height)
{
    uint16_t previous_buttons = INPUT_GAMEPAD_A;
    char status[128] = "SELECT A SERVER";
    for (;;) {
        INPUT_STATE input = { 0 };
        if (XamInputGetState(0, 0, &input) == ERROR_SUCCESS) {
            uint16_t buttons = input.gamepad.buttons;
            uint16_t pressed = buttons & (uint16_t)~previous_buttons;
            previous_buttons = buttons;
            if (pressed & (INPUT_GAMEPAD_B | INPUT_GAMEPAD_BACK)) return;
            if (pressed & INPUT_GAMEPAD_A) {
                snprintf(host, sizeof(host), "%s", "juniorplay.duckdns.org");
                snprintf(port, sizeof(port), "%s", "3600");
                snprintf(username, sizeof(username), "%s", "jd");
                snprintf(password, sizeof(password), "%s", "jd");
                xsdk_log_write("Abobora Server File: connecting favorite Naruto Server (%s:%s)", host, port);
                FtpConfig config = { 0 };
                FtpResult result = { 0 };
                snprintf(config.host, sizeof(config.host), "%s", host);
                snprintf(config.port, sizeof(config.port), "%s", port);
                snprintf(config.username, sizeof(config.username), "%s", username);
                snprintf(config.password, sizeof(config.password), "%s", password);
                config.passive = 1;
                snprintf(status, sizeof(status), "CONNECTING...");
                (void)draw_saved_servers(width, height, status);
                int connected = ftp_connect(&config, &ftp_session, &result);
                if (connected == 0 && ftp_is_connected(&ftp_session)) {
                    xsdk_log_write("Abobora Server File: favorite connected successfully");
                    /* Conectou: vai direto para o Explorer FTP. */
                    run_commander_panels(width, height);
                    return;
                }
                snprintf(status, sizeof(status), "%s", "Fale com quem te mandou para verifica se está aberto o ftp");
                xsdk_log_write("Abobora Server File: favorite connection failed");
            }
        }
        if (!draw_saved_servers(width, height, status))
            return;
    }
}

/* =========================================================
   EXPLORER FTP - PAINEL DUPLO (LOCAL | REMOTO)
   D-PAD move, Y marca no remoto, RB baixa os marcados para
   a pasta aberta no painel local; barra de progresso embaixo.
   ========================================================= */

#define COMMANDER_ROWS 12
#define COMMANDER_ROW_STEP 27
#define COMMANDER_ROW_Y 172
#define COMMANDER_LEFT_X 40
#define COMMANDER_RIGHT_X 660
#define COMMANDER_NAME_CHARS 46
#define COMMANDER_BAR_CHARS 40

typedef struct {
    char local_path[LOCAL_FS_MAX_PATH];
    LocalFsListing local;
    size_t local_selected;
    size_t local_scroll;
    char remote_path[256];
    FtpListing remote;
    size_t remote_selected;
    size_t remote_scroll;
    unsigned char remote_marked[FTP_MAX_ENTRIES];
    size_t marked_count;
    int focus; /* 0 = local, 1 = remoto */
    char status[128];
} CommanderState;

static CommanderState commander;

static void commander_format_size(unsigned long long bytes, char *out, size_t out_size)
{
    if (bytes >= 1024ULL * 1024ULL * 1024ULL)
        snprintf(out, out_size, "%.2f GB", (double)bytes / (1024.0 * 1024.0 * 1024.0));
    else if (bytes >= 1024ULL * 1024ULL)
        snprintf(out, out_size, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
    else if (bytes >= 1024ULL)
        snprintf(out, out_size, "%.0f KB", (double)bytes / 1024.0);
    else
        snprintf(out, out_size, "%llu B", bytes);
}

/* Corta o fim do texto com ".." para caber em max_chars caracteres. */
static void commander_clip(char *out, size_t out_size, const char *text, size_t max_chars)
{
    size_t length = strlen(text);
    if (out_size == 0)
        return;
    if (max_chars + 1 > out_size)
        max_chars = out_size - 1;
    if (length <= max_chars) {
        memcpy(out, text, length + 1);
        return;
    }
    if (max_chars < 3) {
        out[0] = '\0';
        return;
    }
    memcpy(out, text, max_chars - 2);
    out[max_chars - 2] = '.';
    out[max_chars - 1] = '.';
    out[max_chars] = '\0';
}

/* Mantém o final do caminho (a parte que importa) quando ele não cabe. */
static void commander_clip_path(char *out, size_t out_size, const char *path, size_t max_chars)
{
    size_t length = strlen(path);
    if (out_size == 0)
        return;
    if (max_chars + 1 > out_size)
        max_chars = out_size - 1;
    if (length <= max_chars) {
        memcpy(out, path, length + 1);
        return;
    }
    if (max_chars < 3) {
        out[0] = '\0';
        return;
    }
    out[0] = '.';
    out[1] = '.';
    memcpy(out + 2, path + (length - (max_chars - 2)), max_chars - 2);
    out[max_chars] = '\0';
}

static void commander_clamp(size_t *selected, size_t *scroll, size_t count)
{
    if (count == 0) {
        *selected = 0;
        *scroll = 0;
        return;
    }
    if (*selected >= count)
        *selected = count - 1;
    if (*selected < *scroll)
        *scroll = *selected;
    if (*selected >= *scroll + COMMANDER_ROWS)
        *scroll = *selected - (COMMANDER_ROWS - 1);
}

static void draw_commander_screen(uint32_t width, uint32_t height,
    const CommanderProgress *progress)
{
    static const char *dashes =
        "------------------------------------------------------------------------";
    char text[256];
    char clipped[256];
    char size_text[32];

    xsdk_gpu_set_target(width, height);
    draw_app_title(40, 10);
    xsdk_text_draw(40, 62, 1, WHITE, translate_text("EXPLORER FTP"));

    for (int panel = 0; panel < 2; panel++) {
        const int x0 = panel == 0 ? COMMANDER_LEFT_X : COMMANDER_RIGHT_X;
        const bool focused = commander.focus == panel;
        const char *path = panel == 0 ? commander.local_path : commander.remote_path;

        xsdk_text_draw((uint32_t)x0, 80, 1, focused ? SELECTED : GRAY,
            translate_text(panel == 0 ? "LOCAL" : "REMOTE"));
        commander_clip_path(clipped, sizeof(clipped), path, 70);
        xsdk_text_draw((uint32_t)x0, 105, 1, focused ? WHITE : GRAY, clipped);
        xsdk_text_draw((uint32_t)x0, 125, 1, GRAY, dashes);
        xsdk_text_draw((uint32_t)x0 + 84, 135, 1, YELLOW, translate_text("NAME"));
        xsdk_text_draw((uint32_t)x0 + 480, 135, 1, YELLOW, translate_text("SIZE"));
        xsdk_text_draw((uint32_t)x0, 150, 1, GRAY, dashes);

        const size_t count = panel == 0 ? commander.local.count : commander.remote.count;
        const size_t selected = panel == 0 ? commander.local_selected : commander.remote_selected;
        const size_t scroll = panel == 0 ? commander.local_scroll : commander.remote_scroll;

        for (size_t i = 0; i < COMMANDER_ROWS; i++) {
            size_t index = scroll + i;
            if (index >= count)
                break;
            const uint32_t y = COMMANDER_ROW_Y + (uint32_t)i * COMMANDER_ROW_STEP;
            const bool is_selected = index == selected;
            const char *name;
            bool is_directory;
            unsigned long long size;
            bool marked = false;
            if (panel == 0) {
                const LocalFsEntry *entry = &commander.local.entries[index];
                name = entry->name;
                is_directory = entry->is_directory;
                size = entry->size;
            } else {
                const FtpEntry *entry = &commander.remote.entries[index];
                name = entry->name;
                is_directory = entry->is_directory != 0;
                size = entry->size;
                marked = commander.remote_marked[index] != 0;
            }
            if (is_selected)
                xsdk_text_draw((uint32_t)x0, y, 1, focused ? SELECTED : GRAY, ">");
            if (marked)
                xsdk_text_draw((uint32_t)x0 + 22, y, 1, GREEN, "*");
            xsdk_text_draw((uint32_t)x0 + 44, y, 1, is_directory ? YELLOW : BLUE,
                is_directory ? "[+]" : "[.]");
            commander_clip(clipped, sizeof(clipped), name, COMMANDER_NAME_CHARS);
            xsdk_text_draw((uint32_t)x0 + 84, y, 1,
                marked ? GREEN : (is_selected ? WHITE : GRAY), clipped);
            if (!is_directory && size > 0) {
                commander_format_size(size, size_text, sizeof(size_text));
                xsdk_text_draw((uint32_t)x0 + 480, y, 1, GRAY, size_text);
            }
        }
        if (count == 0)
            xsdk_text_draw((uint32_t)x0 + 44, COMMANDER_ROW_Y, 1, GRAY,
                translate_text("EMPTY DIRECTORY"));

        snprintf(text, sizeof(text), "ITEMS: %u%s", (unsigned)count,
            (panel == 1 && commander.remote.truncated) ? "+ (LIST TRUNCATED)" : "");
        xsdk_text_draw((uint32_t)x0, 498, 1, GRAY, text);
    }
    for (uint32_t y = 80; y < 490; y += COMMANDER_ROW_STEP)
        xsdk_text_draw(632, y, 1, GRAY, "|");

    commander_clip(clipped, sizeof(clipped), commander.status, 150);
    xsdk_text_draw(40, 525, 1, GREEN, clipped);
    snprintf(text, sizeof(text), "%s %u   %s %.150s",
        translate_text("MARKED:"), (unsigned)commander.marked_count,
        translate_text("DESTINATION:"), commander.local_path);
    commander_clip(clipped, sizeof(clipped), text, 150);
    xsdk_text_draw(40, 545, 1, GRAY, clipped);

    if (progress && progress->active) {
        const char *file = progress->file_name && progress->file_name[0]
            ? progress->file_name : (progress->item_name ? progress->item_name : "");
        snprintf(text, sizeof(text), "%s [%u/%u]: %s",
            translate_text("DOWNLOADING"), progress->item_index,
            progress->item_count, file);
        commander_clip(clipped, sizeof(clipped), text, 150);
        xsdk_text_draw(40, 568, 1, WHITE, clipped);

        char bar[COMMANDER_BAR_CHARS + 3];
        size_t filled = (size_t)progress->percent * COMMANDER_BAR_CHARS / 100;
        if (filled > COMMANDER_BAR_CHARS)
            filled = COMMANDER_BAR_CHARS;
        bar[0] = '[';
        for (size_t i = 0; i < COMMANDER_BAR_CHARS; i++)
            bar[1 + i] = i < filled ? '#' : '-';
        bar[COMMANDER_BAR_CHARS + 1] = ']';
        bar[COMMANDER_BAR_CHARS + 2] = '\0';
        commander_format_size(progress->batch_bytes, size_text, sizeof(size_text));
        snprintf(text, sizeof(text), "%s %3u%%   %.2f MB/s   %s   (%u FILES)",
            bar, progress->percent, progress->speed / (1024.0 * 1024.0),
            size_text, progress->files_done);
        xsdk_text_draw(40, 595, 1, GREEN, text);
        xsdk_text_draw(40, 625, 1, GRAY, "B: CANCEL");
    } else {
        xsdk_text_draw(40, 568, 1, GRAY,
            "Y: mark on the REMOTE panel   >   LEFT: go to LOCAL and pick the folder   >   RB: download");
        xsdk_text_draw(40, 625, 1, GRAY,
            translate_text("DPAD: MOVE   LEFT/RIGHT: SWITCH PANEL"));
    }

    const ButtonHint hints[] = { HINT_A("OPEN"), HINT_B("PARENT"), HINT_Y("MARK"),
        HINT_RB("DOWNLOAD MARKED"), HINT_X("BACK TO PREVIOUS FOLDER") };
    draw_button_legend(40, 655, hints, sizeof(hints) / sizeof(hints[0]));
}

static void commander_present_progress(uint32_t width, uint32_t height,
    const CommanderProgress *progress)
{
    uint32_t address = 0;
    if (!NT_SUCCESS(xsdk_present_begin(&address, BEGIN_TIMEOUT_MS)))
        return;
    draw_commander_screen(width, height, progress);
    xsdk_gpu_resolve(address, width, height, BACKGROUND);
    xsdk_present_end();
}

static void commander_reload_local(void)
{
    if (!local_fs_list(commander.local_path, &commander.local)) {
        commander.local.count = 0;
        snprintf(commander.status, sizeof(commander.status), "ERROR READING LOCAL DIRECTORY");
        xsdk_log_write("XFTP: cannot list local path: %s", commander.local_path);
    }
    commander_clamp(&commander.local_selected, &commander.local_scroll,
        commander.local.count);
}

/* Relê a pasta atual do servidor (a sessão FTP é a fonte da verdade). */
static bool commander_reload_remote(void)
{
    memset(commander.remote_marked, 0, sizeof(commander.remote_marked));
    commander.marked_count = 0;
    commander.remote.count = 0;
    commander.remote.truncated = 0;
    if (!ftp_is_connected(&ftp_session)) {
        snprintf(commander.remote_path, sizeof(commander.remote_path), "/");
        return false;
    }
    if (ftp_get_current_directory(&ftp_session, commander.remote_path,
            sizeof(commander.remote_path)) != 0)
        snprintf(commander.remote_path, sizeof(commander.remote_path), "/");
    if (ftp_list_directory(&ftp_session, &commander.remote) != 0) {
        commander.remote.count = 0;
        return false;
    }
    commander_clamp(&commander.remote_selected, &commander.remote_scroll,
        commander.remote.count);
    return true;
}

static void commander_count_marks(void)
{
    size_t count = 0;
    for (size_t i = 0; i < commander.remote.count; i++)
        if (commander.remote_marked[i])
            count++;
    commander.marked_count = count;
}

/* Baixa todos os itens marcados para a pasta aberta no painel local. */
static void commander_run_downloads(uint32_t width, uint32_t height)
{
    TransferProgressContext progress = { 0 };
    unsigned completed = 0, skipped = 0, failed = 0, index = 0;
    int cancelled = 0;

    progress.width = width;
    progress.height = height;
    progress.commander_mode = 1;
    progress.item_count = (unsigned)commander.marked_count;

    if (!ensure_local_directory(commander.local_path)) {
        snprintf(commander.status, sizeof(commander.status),
            "DESTINATION NOT AVAILABLE");
        return;
    }

    for (size_t i = 0; i < commander.remote.count && !cancelled; i++) {
        if (!commander.remote_marked[i])
            continue;
        const FtpEntry *entry = &commander.remote.entries[i];
        TransferItem item;
        memset(&item, 0, sizeof(item));
        item.direction = TRANSFER_DOWNLOAD;
        item.is_directory = entry->is_directory;
        item.size = entry->size;
        snprintf(item.remote_path, sizeof(item.remote_path), "%s", commander.remote_path);
        snprintf(item.name, sizeof(item.name), "%s", entry->name);
        index++;
        if (!local_fs_join_path(commander.local_path, entry->name,
                item.local_path, sizeof(item.local_path))) {
            failed++;
            continue;
        }

        progress.name = entry->name;
        progress.item_index = index;
        snprintf(progress.current_file, sizeof(progress.current_file), "%s", entry->name);
        {
            /* Quadro imediato: a barra aparece antes do primeiro pacote chegar. */
            CommanderProgress first;
            memset(&first, 0, sizeof(first));
            first.active = 1;
            first.item_name = entry->name;
            first.file_name = progress.current_file;
            first.item_index = index;
            first.item_count = progress.item_count;
            first.files_done = progress.files_done;
            first.batch_bytes = progress.base_bytes;
            first.speed = progress.speed;
            commander_present_progress(width, height, &first);
        }

        unsigned long long bytes = 0;
        int result = execute_transfer_item(&item, &progress, &bytes);
        if (result == 0) {
            completed++;
            commander.remote_marked[i] = 0;
            add_transfer_history(entry->name,
                entry->is_directory ? "FOLDER DOWNLOAD COMPLETED" : "COMPLETED");
        } else if (result == -3 || progress.cancelled) {
            cancelled = 1;
            add_transfer_history(entry->name, "CANCELLED");
        } else if (result == -2) {
            skipped++;
            commander.remote_marked[i] = 0;
            add_transfer_history(entry->name, "ALREADY EXISTS");
        } else {
            failed++;
            add_transfer_history(entry->name, "FAILED");
            xsdk_log_write("XFTP: commander download failed: %s", entry->name);
        }
    }

    commander_count_marks();
    snprintf(commander.status, sizeof(commander.status),
        "%s: %u OK, %u SKIPPED, %u FAILED  (%u FILES)",
        cancelled ? "CANCELLED" : "DONE", completed, skipped, failed,
        progress.files_done);
    commander_reload_local();
}

/* Sobe uma pasta no painel local. Retorna false se ja esta na raiz da unidade. */
static bool commander_local_parent(void)
{
    char parent[LOCAL_FS_MAX_PATH];
    if (!local_fs_parent_path(commander.local_path, parent, sizeof(parent)) ||
        strcmp(commander.local_path, parent) == 0)
        return false;
    snprintf(commander.local_path, sizeof(commander.local_path), "%s", parent);
    commander.local_selected = commander.local_scroll = 0;
    commander_reload_local();
    snprintf(commander.status, sizeof(commander.status), "PARENT DIRECTORY LOADED");
    return true;
}

/* Sobe uma pasta no painel remoto. Retorna false se ja esta na raiz do servidor. */
static bool commander_remote_parent(void)
{
    if (strcmp(commander.remote_path, "/") == 0 || commander.remote_path[0] == '\0')
        return false;
    if (ftp_change_directory(&ftp_session, "..") == 0) {
        commander.remote_selected = commander.remote_scroll = 0;
        if (commander_reload_remote())
            snprintf(commander.status, sizeof(commander.status), "PARENT DIRECTORY LOADED");
        else
            snprintf(commander.status, sizeof(commander.status), "FTP LIST FAILED");
    } else {
        snprintf(commander.status, sizeof(commander.status), "PARENT DIRECTORY FAILED");
    }
    return true;
}

static void run_commander_panels(uint32_t width, uint32_t height)
{
    uint16_t previous_buttons = INPUT_GAMEPAD_A;
    char next_path[LOCAL_FS_MAX_PATH];

    memset(&commander, 0, sizeof(commander));
    snprintf(commander.local_path, sizeof(commander.local_path), "%s",
        ensure_local_directory(download_path) ? download_path : "hdd:");
    commander_reload_local();
    snprintf(commander.remote_path, sizeof(commander.remote_path), "/");
    if (ftp_is_connected(&ftp_session)) {
        commander.focus = 1;
        if (commander_reload_remote())
            snprintf(commander.status, sizeof(commander.status), "REMOTE DIRECTORY LOADED");
        else
            snprintf(commander.status, sizeof(commander.status), "FTP LIST FAILED - CHECK SERVER LOG");
    } else {
        commander.focus = 0;
        snprintf(commander.status, sizeof(commander.status), "%s",
            translate_text("CONNECT TO FTP SERVER FIRST"));
    }

    for (;;) {
        INPUT_STATE input = { 0 };
        if (XamInputGetState(0, 0, &input) == ERROR_SUCCESS) {
            uint16_t buttons = input.gamepad.buttons;
            uint16_t pressed = buttons & (uint16_t)~previous_buttons;
            previous_buttons = buttons;

            if (pressed & INPUT_GAMEPAD_BACK)
                return;

            if (commander.focus == 1 && !ftp_is_connected(&ftp_session)) {
                commander.focus = 0;
                commander.remote.count = 0;
                commander.marked_count = 0;
                snprintf(commander.status, sizeof(commander.status), "FTP CONNECTION LOST");
            }

            if (pressed & INPUT_GAMEPAD_DPAD_LEFT)
                commander.focus = 0;
            if (pressed & INPUT_GAMEPAD_DPAD_RIGHT) {
                if (ftp_is_connected(&ftp_session))
                    commander.focus = 1;
                else
                    snprintf(commander.status, sizeof(commander.status), "%s",
                        translate_text("CONNECT TO FTP SERVER FIRST"));
            }

            if (pressed & INPUT_GAMEPAD_DPAD_UP) {
                if (commander.focus == 0) {
                    if (commander.local_selected > 0) commander.local_selected--;
                    commander_clamp(&commander.local_selected, &commander.local_scroll,
                        commander.local.count);
                } else {
                    if (commander.remote_selected > 0) commander.remote_selected--;
                    commander_clamp(&commander.remote_selected, &commander.remote_scroll,
                        commander.remote.count);
                }
            }
            if (pressed & INPUT_GAMEPAD_DPAD_DOWN) {
                if (commander.focus == 0) {
                    if (commander.local_selected + 1 < commander.local.count)
                        commander.local_selected++;
                    commander_clamp(&commander.local_selected, &commander.local_scroll,
                        commander.local.count);
                } else {
                    if (commander.remote_selected + 1 < commander.remote.count)
                        commander.remote_selected++;
                    commander_clamp(&commander.remote_selected, &commander.remote_scroll,
                        commander.remote.count);
                }
            }

            if (pressed & INPUT_GAMEPAD_Y) {
                if (commander.focus == 1 && commander.remote_selected < commander.remote.count) {
                    size_t s = commander.remote_selected;
                    commander.remote_marked[s] = commander.remote_marked[s] ? 0 : 1;
                    commander_count_marks();
                    snprintf(commander.status, sizeof(commander.status), "%s: %.100s",
                        commander.remote_marked[s] ? "MARKED" : "UNMARKED",
                        commander.remote.entries[s].name);
                } else {
                    snprintf(commander.status, sizeof(commander.status),
                        "SWITCH TO THE REMOTE PANEL (RIGHT) TO MARK ITEMS");
                }
            }

            if (pressed & INPUT_GAMEPAD_X) {
                /* X: volta para a pasta anterior do painel em foco (nunca fecha a tela). */
                if (commander.focus == 0) {
                    if (!commander_local_parent()) {
                        /* Ja na raiz da unidade: X passa para a proxima unidade (hdd:/usb:/game:). */
                        size_t drive = storage_index_for_path(commander.local_path);
                        size_t next_drive = storage_find_available(drive, 1);
                        if (next_drive != drive) {
                            snprintf(commander.local_path, sizeof(commander.local_path), "%s",
                                storage_units[next_drive]);
                            commander.local_selected = commander.local_scroll = 0;
                            commander_reload_local();
                            snprintf(commander.status, sizeof(commander.status), "DRIVE: %s",
                                storage_units[next_drive]);
                        } else {
                            snprintf(commander.status, sizeof(commander.status),
                                "ALREADY AT THE ROOT OF THE DRIVE");
                        }
                    }
                } else if (!commander_remote_parent()) {
                    snprintf(commander.status, sizeof(commander.status),
                        "ALREADY AT THE FTP ROOT");
                }
            }

            if (pressed & INPUT_GAMEPAD_A) {
                if (commander.focus == 0) {
                    if (commander.local_selected < commander.local.count &&
                        commander.local.entries[commander.local_selected].is_directory) {
                        if (local_fs_join_path(commander.local_path,
                                commander.local.entries[commander.local_selected].name,
                                next_path, sizeof(next_path))) {
                            snprintf(commander.local_path, sizeof(commander.local_path), "%s", next_path);
                            commander.local_selected = commander.local_scroll = 0;
                            commander_reload_local();
                        } else {
                            snprintf(commander.status, sizeof(commander.status), "PATH TOO LONG");
                        }
                    }
                } else if (commander.remote_selected < commander.remote.count &&
                           commander.remote.entries[commander.remote_selected].is_directory) {
                    if (ftp_change_directory(&ftp_session,
                            commander.remote.entries[commander.remote_selected].name) == 0) {
                        commander.remote_selected = commander.remote_scroll = 0;
                        if (commander_reload_remote())
                            snprintf(commander.status, sizeof(commander.status), "DIRECTORY OPENED");
                        else
                            snprintf(commander.status, sizeof(commander.status), "FTP LIST FAILED");
                    } else {
                        snprintf(commander.status, sizeof(commander.status), "CANNOT OPEN REMOTE FOLDER");
                    }
                }
            }

            if (pressed & INPUT_GAMEPAD_B) {
                /* B: sobe uma pasta; na raiz do painel em foco, fecha o Explorer FTP. */
                if (commander.focus == 0) {
                    if (!commander_local_parent())
                        return;
                } else if (!commander_remote_parent()) {
                    return;
                }
            }

            if (pressed & INPUT_GAMEPAD_RIGHT_SHOULDER) {
                if (!ftp_is_connected(&ftp_session)) {
                    snprintf(commander.status, sizeof(commander.status), "%s",
                        translate_text("CONNECT TO FTP SERVER FIRST"));
                } else if (commander.marked_count == 0) {
                    snprintf(commander.status, sizeof(commander.status),
                        "MARK ITEMS WITH Y ON THE REMOTE PANEL FIRST");
                } else {
                    commander_run_downloads(width, height);
                    /* Evita que botoes segurados durante a transferencia disparem acoes. */
                    previous_buttons = 0xFFFF;
                }
            }
        }

        commander_present_progress(width, height, NULL);
    }
}

/* =========================================================
   MENU PRINCIPAL
   ========================================================= */

/* Cliente FTP: conectar, Explorer FTP, transferencias e servidores favoritos. */
static void run_client_menu(uint32_t width, uint32_t height)
{
    static const char *items[] = { "CONNECT TO SERVER", "EXPLORER FTP", "TRANSFERS", "SAVED SERVERS" };
    static const char *descriptions[] = {
        "Configure an FTP connection and access a server.",
        "Browse local Xbox storage and remote FTP files.",
        "View, start and manage queued file transfers.",
        "Connect quickly to one of your saved FTP servers.",
    };
    const uint32_t count = (uint32_t)(sizeof(items) / sizeof(items[0]));
    uint32_t selected = 0;
    uint16_t previous_buttons = INPUT_GAMEPAD_A;
    char status[128] = "READY - SELECT AN OPTION";

    for (;;) {
        INPUT_STATE input = { 0 };
        if (XamInputGetState(0, 0, &input) == ERROR_SUCCESS) {
            uint16_t buttons = input.gamepad.buttons;
            uint16_t pressed = buttons & (uint16_t)~previous_buttons;
            previous_buttons = buttons;
            if (pressed & (INPUT_GAMEPAD_B | INPUT_GAMEPAD_BACK))
                return;
            if (pressed & INPUT_GAMEPAD_DPAD_UP) {
                if (selected > 0) selected--;
            }
            if (pressed & INPUT_GAMEPAD_DPAD_DOWN) {
                if (selected + 1 < count) selected++;
            }
            if (pressed & INPUT_GAMEPAD_A) {
                if (selected == 0) {
                    run_connection_screen(width, height);
                    if (ftp_is_connected(&ftp_session))
                        snprintf(status, sizeof(status), "FTP ACTIVE: %.96s:%.7s",
                            ftp_session.host, ftp_session.port);
                    else
                        snprintf(status, sizeof(status), "READY - SELECT AN OPTION");
                } else if (selected == 1) {
                    run_commander_panels(width, height);
                    snprintf(status, sizeof(status), "EXPLORER FTP CLOSED");
                } else if (selected == 2) {
                    run_transfer_manager(width, height);
                    snprintf(status, sizeof(status), "TRANSFER MANAGER");
                } else {
                    run_saved_servers(width, height);
                    snprintf(status, sizeof(status), "SAVED SERVERS CLOSED");
                }
                previous_buttons = INPUT_GAMEPAD_A;
            }
        }

        uint32_t address = 0;
        if (!NT_SUCCESS(xsdk_present_begin(&address, BEGIN_TIMEOUT_MS)))
            return;
        xsdk_gpu_set_target(width, height);
        draw_app_title(65, 45);
        xsdk_text_draw(65, 145, 1, WHITE, "FTP CLIENT MENU");
        for (uint32_t i = 0; i < count; i++) {
            uint32_t y = 185 + i * 78;
            if (i == selected) {
                xsdk_text_draw(65, y, 2, SELECTED, ">");
                xsdk_text_draw(105, y, 2, WHITE, items[i]);
                xsdk_text_draw(105, y + 27, 1, GRAY, descriptions[i]);
            } else {
                xsdk_text_draw(105, y, 2, GRAY, items[i]);
            }
        }
        xsdk_text_draw(65, 500, 1, YELLOW, status);
        const ButtonHint hints[] = { HINT_A("SELECT"), HINT_B("BACK") };
        draw_button_legend(65, 650, hints, sizeof(hints) / sizeof(hints[0]));
        xsdk_gpu_resolve(address, width, height, BACKGROUND);
        xsdk_present_end();
    }
}

static void run(
    uint32_t width,
    uint32_t height)
{
    uint32_t selected = 0;
    uint16_t previous_buttons = 0;

    char status[128] = "READY - SELECT AN OPTION";

    for (;;) {
        INPUT_STATE input = { 0 };

        if (XamInputGetState(0, 0, &input) == ERROR_SUCCESS) {
            uint16_t buttons = input.gamepad.buttons;
            uint16_t pressed = buttons & ~previous_buttons;

            previous_buttons = buttons;

            if (pressed & INPUT_GAMEPAD_BACK)
                break;

            if (pressed & INPUT_GAMEPAD_DPAD_UP) {
                if (selected > 0)
                    selected--;
            }

            if (pressed & INPUT_GAMEPAD_DPAD_DOWN) {
                if (selected + 1 < MENU_COUNT)
                    selected++;
            }

            if (pressed & INPUT_GAMEPAD_A) {
                if (selected == 0) {
                    hs_open_menu(&hs_ftp, width, height);
                    snprintf(status, sizeof(status), "FTP SERVER CLOSED");
                }
                else if (selected == 1) {
                    hs_open_menu(&hs_http, width, height);
                    snprintf(status, sizeof(status), "HTTP SERVER CLOSED");
                }
                else if (selected == 2) {
                    run_client_menu(width, height);
                    snprintf(status, sizeof(status), "FTP CLIENT CLOSED");
                }
                else if (selected == 3) {
                    run_settings(width, height);
                    snprintf(status, sizeof(status), "SETTINGS UPDATED");
                }
                previous_buttons = INPUT_GAMEPAD_A;
            }
        }

        uint32_t address = 0;

        NTSTATUS result = xsdk_present_begin(
            &address,
            BEGIN_TIMEOUT_MS
        );

        if (!NT_SUCCESS(result)) {
            xsdk_log_write(
                "XFTP: present failed: 0x%08X",
                (unsigned)result
            );

            break;
        }

        draw_main(
            width,
            height,
            selected,
            status
        );

        xsdk_gpu_resolve(
            address,
            width,
            height,
            BACKGROUND
        );

        xsdk_present_end();
    }
}

static void clear_transfer_queue(void)
{
    memset(transfer_queue, 0, sizeof(transfer_queue));
    transfer_queue_count = 0;
    (void)remove(TRANSFER_QUEUE_FILE);
}

/* =========================================================
   INICIALIZACAO DO ABOBORA SERVER FILE
   ========================================================= */

int main(void)
{
    xsdk_log_write("Abobora Server File starting");

    NTSTATUS status = xsdk_splash_show(SPLASH_MS);

    if (!NT_SUCCESS(status))
        xsdk_log_write("XFTP: splash failed");

    status = xsdk_gpu_open();

    if (!NT_SUCCESS(status)) {
        xsdk_log_write(
            "XFTP: GPU open failed: 0x%08X",
            (unsigned)status
        );

        return 1;
    }

    status = xsdk_text_open();

    if (!NT_SUCCESS(status)) {
        xsdk_log_write(
            "XFTP: text open failed: 0x%08X",
            (unsigned)status
        );

        xsdk_gpu_close();
        return 1;
    }

    uint32_t width = 0;
    uint32_t height = 0;

    status = xsdk_present_open(
        XSDK_DISPLAY_720P,
        BUFFERS,
        SWAP_INTERVAL,
        &width,
        &height
    );

    if (!NT_SUCCESS(status)) {
        xsdk_log_write(
            "XFTP: display failed: 0x%08X",
            (unsigned)status
        );

        xsdk_text_close();
        xsdk_gpu_close();

        return 1;
    }

    xsdk_log_write(
        "XFTP: display %ux%u",
        (unsigned)width,
        (unsigned)height
    );

    settings_load();
    hs_boot();
    load_transfer_queue();
    run(width, height);

    /* A fila e temporaria: nao deve reaparecer apos encerrar o aplicativo. */
    clear_transfer_queue();
    xsdk_log_write("Abobora Server File: transfer queue cleared on exit");

    if (ftp_is_connected(&ftp_session)) {
        ftp_disconnect(&ftp_session);
        xsdk_log_write("XFTP: FTP session closed during application shutdown");
    }

    hs_stop_all();

    xsdk_present_close();
    xsdk_text_close();

    status = xsdk_gpu_close();

    if (!NT_SUCCESS(status))
        xsdk_log_write("XFTP: GPU close failed");

    xsdk_log_write("Abobora Server File closed");

    return 0;
}
