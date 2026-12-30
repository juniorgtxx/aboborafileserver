# Etapa 5 — Gerenciador de transferências

## Recursos

- Tela TRANSFERS no menu principal.
- Fila com até 16 itens.
- Histórico das últimas 8 operações.
- Progresso percentual quando o servidor FTP informa o tamanho via SIZE.
- Velocidade média em MB/s e ETA aproximado.
- Atualização visual limitada a uma vez por segundo para não reduzir a taxa de transferência.
- Cancelamento da transferência atual pressionando B durante a tela de progresso.
- Download enfileirado pelo Remote File Manager e upload enfileirado pelo Local File Manager.
- As operações diretas existentes com A também exibem progresso e podem ser canceladas com B.

## Controles

### Local File Manager
- Selecione um arquivo e pressione Y para adicionar um upload à fila.
- O destino remoto é o diretório FTP atual no momento em que o item é enfileirado.
- A operação de upload direta existente continua disponível pelo seletor ACTION.

### Remote File Manager
- Selecione um arquivo e pressione Y para adicionar um download à fila.
- O destino local é `hdd:/Downloads`.
- A operação direta de download continua disponível pressionando A.

### TRANSFERS
- A inicia o processamento sequencial da fila.
- B retorna ao menu principal.
- B durante a tela de progresso cancela somente o item atual; os itens restantes permanecem na fila.
- O item cancelado é removido da fila e registrado no histórico.

## Notas técnicas

- O callback de progresso consulta os controles a cada bloco de transferência, mas só redesenha a tela no máximo uma vez por segundo para evitar penalizar o throughput.
- O tamanho do download é consultado com FTP SIZE. Se o servidor não oferecer SIZE, a transferência ainda funciona, mas a porcentagem/ETA podem ficar indisponíveis ou aproximados.
- A transferência continua usando blocos de 16 KB e buffers de arquivo/rede já otimizados.
- A fila é mantida em memória e é perdida ao fechar o XFTP Manager.
- Não há transferências simultâneas: os itens são processados um por vez, preservando a sessão FTP de controle.
