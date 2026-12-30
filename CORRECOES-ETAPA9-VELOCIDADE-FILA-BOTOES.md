# Abobora FTP Power — Correções da Etapa 9

## Correções

- A fila de transferências é explicitamente zerada no encerramento do aplicativo.
- A velocidade exibida usa medição de tempo com microssegundos (`gettimeofday`) e começa na chegada do primeiro bloco de dados, evitando incluir o tempo de preparação do comando FTP.
- O cálculo de velocidade deixa de depender de `time()` com resolução de apenas um segundo.

## Interface

- Legendas de botões passaram a exibir as cores convencionais do controle Xbox 360:
  - A: verde
  - B: vermelho
  - X: azul
  - Y: amarelo
- As legendas coloridas foram aplicadas ao menu, conexão, gerenciadores local/remoto e telas de transferência.

## Observações

- A fila permanece disponível ao sair apenas da tela TRANSFERS usando B; ela é limpa quando o aplicativo é encerrado.
- Os arquivos já baixados em `hdd:/Downloads` não são apagados.
- A medição mais precisa deve ser comparada no console com o log do servidor FTP. A velocidade instantânea pode variar conforme o intervalo de atualização.
