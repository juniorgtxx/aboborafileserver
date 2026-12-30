# Abobora FTP Power — Etapa 8: Download de pastas e subpastas

## Como usar

1. Conecte ao servidor FTP.
2. Abra `REMOTE FILE MANAGER`.
3. Navegue até a pasta que contém a pasta desejada.
4. Selecione a pasta e pressione **Y** para adicioná-la à fila.
5. Abra `TRANSFERS` e pressione **A** para iniciar a fila.
6. O conteúdo será salvo em `hdd:/Downloads/NOME_DA_PASTA`.

Arquivos continuam podendo ser adicionados individualmente à fila com **Y**.

## Comportamento

- Percorre diretórios e subdiretórios recursivamente.
- Recria a estrutura de pastas no Xbox.
- Não sobrescreve arquivos existentes: eles são ignorados, permitindo repetir uma pasta parcialmente baixada.
- A pasta local existente é reutilizada.
- O botão **B** cancela o arquivo em andamento; a pasta fica parcialmente baixada e pode ser colocada novamente na fila.
- Profundidade máxima de segurança: 12 níveis.
- A listagem FTP existente suporta até `FTP_MAX_ENTRIES` entradas por diretório (atualmente 32).
- Upload de pastas não foi alterado nesta etapa.

## Observações de validação

O código foi verificado com GCC usando `-std=gnu17 -Wall -Wextra -Werror -fsyntax-only` e cabeçalhos stub do XSDK. Isso valida sintaxe e warnings, mas não substitui compilação com o toolchain XSDK nem teste no Xbox 360.
