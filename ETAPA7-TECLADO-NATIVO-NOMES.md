# Abobora FTP Power — Etapa 7: teclado nativo para nomes

## Alteração

O teclado nativo do Xbox 360, pela API `xsdk_xam_keyboard()`, agora também é usado nas operações do File Manager que editam nomes:

- Criar pasta (NEW FOLDER).
- Renomear pasta ou arquivo (RENAME).

A implementação anterior de teclado em grade foi removida desse fluxo. O teclado em grade não é mais apresentado para essas operações.

## Comportamento

- O nome atual é enviado como texto inicial ao teclado nativo; no fluxo de renomeação, o usuário pode editar o nome existente.
- Se o usuário confirmar, o texto retornado é validado antes da operação no sistema de arquivos.
- Nomes vazios, `.` e `..`, e nomes contendo `/`, `\\` ou `:` são rejeitados.
- Se o usuário cancelar o teclado, a criação/renomeação é cancelada e o valor anterior não é aplicado.
- O tamanho máximo recebido é limitado ao buffer do nome local (255 caracteres mais terminador), sujeito ao limite do teclado XAM.

## Compatibilidade

Os campos de conexão continuam usando o mesmo teclado nativo. As operações de criação e renomeação no File Manager agora reutilizam o mesmo mecanismo XAM. A navegação, transferências, operações de arquivos e demais telas não foram intencionalmente alteradas.

## Validação

A validação final deve ser feita no console Xbox 360 com XSDK. Testar criação de pasta, renomeação de pasta, renomeação de arquivo e cancelamento do teclado.
