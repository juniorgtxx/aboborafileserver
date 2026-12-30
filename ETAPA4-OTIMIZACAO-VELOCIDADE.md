# Etapa 4 — Otimização da velocidade de download

Esta revisão mantém o fluxo FTP e o destino `hdd:/Downloads`, mas otimiza o canal de dados:

- buffer de leitura aumentado de 4 KiB para 16 KiB;
- buffer de escrita de arquivo configurado para 64 KiB;
- solicitação de buffer de recepção TCP de 256 KiB no socket de dados;
- `SO_RCVBUF` é uma solicitação ao sistema; se não for suportado ou for ajustado pelo sistema, a transferência continua normalmente.

## Teste

Compile com o XSDK e compare a velocidade de um mesmo arquivo, na mesma rede, antes e depois. A velocidade final depende também do servidor FTP, do switch/roteador, do cabo, do disco do Xbox e da implementação TCP do console. Não há garantia de atingir 11 MB/s.
