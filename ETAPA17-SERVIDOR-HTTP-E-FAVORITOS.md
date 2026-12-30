# Etapa 17 - Servidor HTTP embutido, favoritos e rede mais rapida

## Servidor HTTP (Abobora File Server Power embutido)
- Biblioteca copiada sem alteracoes: `src/http/http_server.c` e `include/http/http_server.h` (thread propria).
- **Configuracoes > Ligar servidor HTTP** (ON/OFF, salvo na 4a linha de `hdd:/AboboraFTP/settings.cfg`):
  - ON: inicia o servidor, mostra a URL (`http://ip:porta/`) e aparece o item **Configuracoes do Servidor HTTP**.
  - OFF: para o servidor e esconde o item.
  - Com a opcao ligada, o servidor sobe sozinho ao abrir o app.
- **Configuracoes do Servidor HTTP**: iniciar/parar, monitor (transferencias ao vivo e historico), pasta compartilhada,
  porta, usuario, senha (so hash), permitir download, permitir upload. Trocar pasta ou porta com o servidor ligado reinicia sozinho.
- Os ajustes ficam em `hdd:/AboboraFileServer/http.cfg` (o mesmo arquivo do app HTTP avulso).
- O idioma da pagina web e das telas HTTP segue o idioma do app (portugues; os demais em ingles).

## Servidores favoritos
- Naruto Server: `juniorplay.duckdns.org:3600`, usuario `jd`.
- Conectou com A: vai direto para o Explorer FTP. Falhou: "Fale com quem te mandou para verifica se esta aberto o ftp".

## Rede
- `xsdk_network_limits` com buffers de 63 KB (o padrao do XAM e 16 KB e limitava cada transferencia).
- A legenda dos botoes usa `XSDK_TEXT_CELL_WIDTH` e a largura total da tela.
