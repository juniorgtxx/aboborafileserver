# XFTP Manager — Etapa 4 / Upload Xbox → PC

## Implementado

- Envio de um arquivo local do Xbox para o diretório FTP remoto atual usando `PASV` + `STOR`.
- Buffer de leitura de arquivo de 64 KiB e envio em blocos binários de 16 KiB.
- Solicitação de buffer TCP de envio de 256 KiB no socket de dados.
- Verificação prévia com `SIZE`: se o servidor responder `213`, o arquivo já existe e o envio é recusado.
- Para evitar sobrescrita, o upload só prossegue quando `SIZE` responde `550` (arquivo remoto não encontrado). Se o servidor não oferecer `SIZE`, o upload falha de forma segura.
- Verificação da resposta final FTP (`226` ou `250`).
- Em caso de falha após iniciar `STOR`, tenta remover o arquivo remoto parcial com `DELE`.
- Logs de início, conclusão e falha.

## Como usar

1. Conecte ao servidor FTP do PC.
2. Abra `REMOTE FILE MANAGER` e navegue até a pasta do PC que receberá o arquivo. Entre na pasta com `A`.
3. Pressione `B` até voltar ao menu principal. A sessão FTP mantém o diretório remoto selecionado.
4. Abra `FILE MANAGER` e navegue até o arquivo no Xbox.
5. Use `LEFT/RIGHT` para selecionar a ação `UPLOAD TO FTP`.
6. Com o arquivo selecionado, pressione `A`.
7. O arquivo será enviado para o diretório remoto atualmente selecionado no servidor FTP.

## Limitações desta etapa

- Upload de arquivo individual; envio de pastas não está implementado.
- A operação é síncrona; a interface aguarda o término. Barra de progresso, velocidade em tempo real, fila e cancelamento ficam para a próxima etapa.
- O servidor FTP precisa aceitar `PASV`, `SIZE`, `STOR` e, para limpeza de arquivos parciais, `DELE`.
- O XFTP não sobrescreve deliberadamente arquivos existentes. Se o servidor não permitir verificar a existência via `SIZE`, a operação é recusada.

## Validação feita nesta preparação

- `src/ftp/ftp_client.c` compilado com GCC nativo usando `-Wall -Wextra -Werror`.
- Upload binário simulado de 2.500.123 bytes por FTP passivo; arquivo de destino comparado byte a byte com o original.
- A compilação completa com XSDK e o teste real no Xbox precisam ser feitos no ambiente do usuário.
