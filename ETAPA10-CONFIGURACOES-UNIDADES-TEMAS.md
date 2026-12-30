# Abobora FTP Power — Etapa 10

## Configuracoes

- `SETTINGS` abre a tela de configuracoes.
- `DOWNLOAD LOCATION` altera o destino local usando o teclado nativo do Xbox.
- O caminho e validado/criado antes de ser salvo.
- `COLOR THEME` alterna entre Xbox Blue, Aurora Purple, Dark Green e Amber.
- As configuracoes ficam em `hdd:/AboboraFTP/settings.cfg` e sao carregadas na inicializacao.

## Gerenciamento da fila

Dentro de `SETTINGS > QUEUE MANAGEMENT`:

- Direcional para cima/baixo: seleciona um item.
- A: remove o item selecionado.
- X: limpa somente os downloads pendentes.
- Y: limpa somente os uploads pendentes.
- B: volta.

## Unidades locais

No nivel raiz do `FILE MANAGER`, o programa verifica as unidades `hdd:`, `usb:` e `game:` e mostra somente as que conseguem ser abertas. Pressione X para alternar para a proxima unidade disponivel. O direcional esquerda/direita continua selecionando as operacoes do gerenciador.

A exibicao de capacidade livre/total nao foi adicionada nesta etapa porque a API de consulta de volume do XSDK instalado nao estava disponivel para validacao; nao exibimos valores estimados.

## Legendas dos controles

As legendas agora usam um aro circular colorido com a letra branca centralizada para A/B/X/Y. O layout da legenda quebra em linhas quando necessario para evitar sobreposicao, inclusive no Remote File Manager.

## Compilacao

```bash
cd ~/XFTP-Manager
cmake --build build
```

A verificacao sintatica local foi executada com GCC, `-Wall -Wextra -Werror` e stubs das APIs XSDK. A compilacao completa com o toolchain XSDK e o teste no Xbox 360 ainda precisam ser realizados.
