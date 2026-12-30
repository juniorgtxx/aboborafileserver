# Abobora FTP Power — Etapa 6 (base de evolução)

Esta versão parte da Etapa 5 validada pelo usuário.

## Já confirmado no código-base

- O cliente FTP usa `getaddrinfo()` para resolver o campo `host` antes de abrir o socket TCP. Portanto, além de IPv4, o campo já aceita nomes DNS/DDNS, por exemplo `fulano.ddns.org`, desde que o DNS resolva e a rede/firewall encaminhe a porta FTP e as portas passivas.
- O campo foi renomeado visualmente para `SERVER / DDNS HOST`.
- A identidade visual exibida foi alterada para `ABOBORA FTP POWER`.
- O nome interno do target CMake permanece `xftp_manager` para preservar os comandos e scripts de build existentes.

## Próximos módulos da Etapa 6

1. Painel duplo LOCAL/REMOTE, mantendo navegação e seleção independentes.
2. Virtual Pad em grade, controlado pelo gamepad, reutilizável em criar pasta, renomear e editar host/caminhos.
3. Comandos FTP remotos de criar pasta, renomear e excluir, com validação de respostas.
4. Transferência recursiva de pastas, preservando estrutura e evitando sobrescrita.
5. Retomada: checkpoint local, tamanho remoto/local e comando FTP REST quando o servidor suportar; caso contrário, reinício seguro com resumo da falha.

Esses módulos ainda não estão implementados nesta base. Devem ser adicionados em incrementos e testados no Xbox para preservar as funções confirmadas.

## Ajustes solicitados — host e teclado virtual

- Campo de host da interface agora usa buffer de 32 bytes, permitindo até 30 caracteres úteis para DNS/DDNS (mais o terminador NUL).
- A estrutura FTP interna continua com 128 bytes, portanto o host é copiado sem truncamento para a configuração.
- Removido o subtítulo antigo `XBOX 360 FTP CLIENT` da tela principal.
- O editor de nome foi substituído por um teclado virtual em grade, operado pelo controle: DPAD move, A digita/seleciona, B apaga, Y insere espaço e BACK cancela. A tecla DONE confirma.
- O teclado é utilizado pelos fluxos existentes de criação e renomeação de arquivos/pastas.
