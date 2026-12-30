# Abobora FTP Power — Teclado nativo na conexão

## Alteração

A tela CONNECT TO SERVER agora abre o teclado nativo do Xbox 360 nos campos:

- SERVER / DDNS HOST (até 30 caracteres)
- PORT
- USERNAME
- PASSWORD

O teclado é chamado pela API pública do XSDK `xsdk_xam_keyboard()` e usa `xsdk_xam_prepare()`, `xsdk_xam_returned()` e `xsdk_xam_wait()`.

A chamada é assíncrona e é consultada uma vez por frame enquanto o programa continua apresentando a tela, conforme `docs/GUIDE.md` do XSDK. Se o usuário cancelar, o valor anterior é preservado.

## Teclado de nomes

O teclado virtual próprio continua inalterado para criação e renomeação de arquivos/pastas no File Manager.

## Limitações

Os campos de conexão são armazenados como ASCII no cliente FTP. O resultado UTF-16 do teclado nativo é convertido para ASCII; caracteres fora do ASCII são substituídos por `?`. Isso é adequado para endereços DNS/DDNS, portas, usuários e senhas FTP comuns.

## Validação

- `main.c` passou por verificação sintática GCC com `-std=gnu17 -Wall -Wextra -Werror` usando stubs locais das APIs XSDK.
- A assinatura e o fluxo assíncrono foram conferidos no `include/xsdk/xam.h` e `docs/GUIDE.md` do repositório oficial XSDK.
- Não foi possível executar a compilação final com o toolchain XSDK nem testar no console nesta sessão.
