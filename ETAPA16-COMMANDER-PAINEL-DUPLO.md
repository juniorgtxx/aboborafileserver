# Etapa 16 - Explorer FTP (antigo Commander) com painel duplo e correcoes de download

## Correcoes
- **Loop / "baixa tudo e baixa de novo"**: o item da fila guarda a pasta que CONTEM a pasta marcada,
  mas a rotina recursiva listava essa pasta-pai em vez de entrar na marcada. Agora
  `execute_transfer_item()` entra na pasta (`CWD nome`) antes de baixar. Itens duplicados na fila sao ignorados.
- **Listagem truncada em 32 itens**: `FTP_MAX_ENTRIES` passou para 512 (a recursao usa o heap) e a listagem
  informa `truncated` quando passa do limite.
- **Modo binario**: `TYPE I` e enviado uma vez ao conectar (em ASCII alguns servidores alteram `\n`).
- **Velocidade**: mostrada pela janela recente (antes era a media desde o inicio da pasta, errada a cada arquivo);
  redesenho a cada 0,25 s (antes forcava um quadro por arquivo pequeno); tamanho vem do `LIST` (sem `SIZE` por arquivo);
  buffers de 128 KB (recv) e 256 KB (gravacao).

## Explorer FTP (painel duplo)
- O item do menu principal agora se chama **EXPLORER FTP** e abre direto no painel duplo (sem menu intermediario).
- Esquerda = LOCAL, direita = REMOTO. D-PAD cima/baixo move; esquerda/direita troca de painel.
- A abre pasta; B e X sobem uma pasta (B fecha a tela na raiz; X nunca fecha; na raiz do painel local o X troca de unidade).
- Y marca/desmarca no painel REMOTO (arquivos e pastas).
- RB baixa os marcados para a pasta aberta no painel LOCAL; barra inferior com arquivo atual, % e MB/s; B cancela.
- As opcoes PAINEL LOCAL / PAINEL REMOTO foram removidas do menu; `run_local_manager` e `run_remote_manager` ficam no codigo (marcados como unused) para reaproveitar renomear/excluir/nova pasta/upload.
- A legenda dos botoes agora usa 9 px por caractere (antes 7), o que evita o texto sobrepor o botao seguinte.

## Observacao
`INPUT_GAMEPAD_RIGHT_SHOULDER` tem fallback 0x0200 (padrao XInput) caso o `xam.h` do xsdk use outro nome.
