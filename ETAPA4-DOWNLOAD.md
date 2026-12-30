# XFTP Manager — Etapa 4 / Download PC → Xbox

## O que foi implementado

- Download de arquivos do diretório FTP remoto atual usando `PASV` + `RETR`.
- Gravação no armazenamento local do Xbox em `hdd:/Downloads`.
- Criação automática de `hdd:/Downloads` na primeira utilização.
- Proteção contra sobrescrita: se o arquivo já existir no destino, o download é recusado.
- Verificação da resposta final FTP (`226` ou `250`).
- Remoção do arquivo parcial quando ocorre erro de transferência/gravação.
- Registro de início, conclusão e falha no log do XFTP.

## Como usar no Xbox

1. Conecte ao servidor FTP do PC.
2. Abra `REMOTE FILE MANAGER`.
3. Navegue até o diretório que contém o arquivo.
4. Selecione um arquivo e pressione `A`.
5. O arquivo será salvo em `hdd:/Downloads`.
6. Abra `LOCAL FILE MANAGER` e entre em `hdd:/Downloads` para conferir.

Pastas continuam sendo abertas com `A`. O botão `B` mantém o comportamento já validado: sobe um nível ou retorna ao menu quando estiver na raiz.

## Observações

- Esta etapa implementa download individual. Upload, fila de transferências, progresso visual contínuo, cancelamento e escolha interativa do destino ainda não estão implementados.
- Arquivos com o mesmo nome no destino não são sobrescritos.
- A transferência é síncrona: enquanto baixa, a interface aguarda a conclusão.
- O módulo FTP foi compilado com GCC usando `-Wall -Wextra -Werror` e testado contra um servidor FTP passivo simulado, incluindo comparação byte a byte de um arquivo de 10.259 bytes.
- A compilação completa com o XSDK e o teste no Xbox devem ser feitos no ambiente do usuário.

## Etapa seguinte

O upload Xbox → PC foi adicionado na documentação `ETAPA4-UPLOAD.md`. Consulte-a para configurar a pasta remota de destino e iniciar o envio pelo `LOCAL FILE MANAGER`.
