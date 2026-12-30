# Etapa 18 - Abobora Server File (servidor FTP + servidor HTTP + cliente FTP)

## Nome
O programa passa a se chamar **Abobora Server File** (alvo CMake `abobora_server_file`, gera `abobora_server_file.xex`).

## Menu principal
1. **Servidor FTP** - configuracoes do servidor FTP (pasta compartilhada, porta, usuario/senha, download, upload, monitor).
2. **Servidor HTTP** - o servidor do Abobora File Server Power, com as mesmas opcoes.
3. **Cliente FTP** - Conectar ao servidor, Explorer FTP, Transferencias e Servidores favoritos.
4. **Configuracoes** - pasta de download, tema, idioma e gerenciar fila.

## Servidor FTP (`src/ftp/ftp_server.c`)
- Thread propria (nucleo 3), um unico loop com `poll()`, ate 8 clientes (6 por IP).
- Passivo (PASV/EPSV). Portas de dados: porta de controle + 1 ... + 64 (liberar no roteador para acesso externo).
- Comandos: USER PASS QUIT SYST FEAT OPTS NOOP PWD CWD CDUP TYPE MODE STRU PASV EPSV LIST NLST MLSD RETR STOR APPE REST SIZE MDTM MKD RMD DELE RNFR RNTO ABOR.
- Login opcional (senha so com hash, bloqueio por IP apos 5 falhas), download/upload ligaveis.
- Apagar/renomear exigem upload ligado E login configurado. O cliente nunca sai da pasta compartilhada; as pastas de
  configuracao do app (`hdd:/Abobora*`) ficam ocultas.
- Config em `hdd:/AboboraFileServer/ftp.cfg` (HTTP em `http.cfg`); cada servidor liga sozinho ao abrir o app se estava ligado.

## Monitor
Nao redesenha a cada quadro: so quando algo muda e, com transferencia ativa, a cada 1 s.

## Idioma
Padrao pt-BR; todo texto desenhado passa por `translate_text()` (tabela + frases com curinga `*` para status dinamicos).

## Ajustes seguintes
- Tela principal: mostra sempre o estado de **Servidor FTP**, **Servidor HTTP** e **Cliente FTP** (ligado em verde, desligado em cinza).
- Removido o texto de limite pela rede ("aguardando dados do aparelho") do monitor do console e da pagina web de upload.
- Pagina web do servidor HTTP: quando um envio falha aparece o botao **Tentar novamente** na linha do arquivo, que reenvia o mesmo arquivo.
- Creditos "POWER BY JUNIORHDK" abaixo do titulo em todas as telas.
- Monitor do servidor FTP: upload cujo tamanho o cliente nao informa mostra faixa animada + bytes recebidos (sem "100%" falso);
  o comando ALLO, quando enviado, define o total e a barra mostra a porcentagem real. Os totais enviado/recebido
  incluem o que esta em andamento.
- Troca de porta (FTP e HTTP): grava a configuracao antes de reiniciar, confirma com o endereco real (`ftp://ip:porta/`),
  avisa se o teclado for cancelado e o menu mostra "(ESCUTANDO NA PORTA N)" se a porta ativa diferir da configurada.
- Portas: qualquer valor de 1 a 65535 e aceito (antes o minimo era 1024), inclusive 2 digitos como 22 e 81.
- Servidor FTP, upload em tempo real: o arquivo e descarregado no disco (fflush + fsync) a cada 2 MB e antes do "226", entao o
  progresso do cliente e do monitor acompanha o que foi gravado de fato, sem "100%" adiantado seguido de espera.
- Monitor: com transferencia ativa redesenha a cada 0,5 s (antes 1 s).
- Servidor FTP com varias transferencias ao mesmo tempo (FileZilla abre 2): uploads agora gravam por uma thread propria
  (nucleo 5) com buffer de 8 MB por upload (ate 3 com buffer; os demais gravam direto). A rede nunca espera o disco e
  uma pausa do fsync de um arquivo nao trava os outros. Downloads leem em blocos de 256 KB (menos "seeks" com 2 arquivos).
  O monitor mostra, por upload, gravado x recebido, uso do buffer, "limitado pelo disco" e "gravando no disco...".
- Correcao (uploads em "para e anda"): removido o fsync periodico do upload FTP (no FATX ele travava a gravacao por muito tempo e
  a rede esperava). Voltou a gravar em fluxo continuo; o fclose entrega ao sistema no fim. Buffer por upload reduzido para 2 MB.
- Upload sem tamanho conhecido: o protocolo FTP nao informa o tamanho de um STOR (FileZilla nao envia ALLO). O monitor mostra
  "X RECEBIDOS" com faixa animada, velocidade e tempo; com ALLO (cliente do proprio app, que agora o envia) mostra a porcentagem real.
