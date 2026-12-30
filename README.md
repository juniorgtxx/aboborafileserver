# Abobora Server File

Aplicativo de gerenciamento e compartilhamento de arquivos para **Xbox 360 com RGH/JTAG**, compilado como executável `.xex` usando o [xsdk](https://github.com/).

O projeto reúne três funções de rede:

- **Servidor FTP**: compartilha arquivos do console pela rede, com suporte a listagem, download e upload.
- **Servidor HTTP**: disponibiliza os arquivos por navegador, incluindo navegação e envio de arquivos.
- **Cliente FTP**: conecta a servidores FTP e permite navegar e transferir arquivos entre o console e a rede.

> O projeto é destinado a consoles Xbox 360 com RGH/JTAG. Não é um aplicativo para Windows, Linux ou Xbox One/Series.

## Funcionalidades

### Servidor FTP
- Servidor em thread própria e suporte a múltiplos clientes.
- Modos passivo `PASV` e `EPSV`.
- Autenticação opcional.
- Permissões configuráveis para downloads e uploads.
- Monitor de transferências e estatísticas de tráfego.
- Operações de arquivos e pastas.

### Servidor HTTP
- Servidor HTTP integrado.
- Navegação e transferência de arquivos pelo navegador.
- Interface web com suporte a envio de arquivos.
- Configuração de porta, pasta compartilhada, autenticação e permissões.

### Cliente FTP
- Conexão com servidores FTP.
- Navegador com painel local e remoto.
- Fila de transferências e servidores favoritos.

### Interface
- Interface em português brasileiro.
- Configurações de tema, idioma e pasta de download.

## Estrutura do código

```text
.
├── CMakeLists.txt
├── main.c
├── include/
│   ├── filesystem/
│   ├── ftp/
│   └── http/
├── src/
│   ├── filesystem/
│   ├── ftp/
│   └── http/
└── ETAPA*.md
```

As notas `ETAPA*.md` registram decisões e etapas do desenvolvimento.

## Compilação

### Requisitos

Ambiente Linux (incluindo Linux Mint) ou WSL com:

- CMake 3.25 ou superior
- Ninja
- xsdk configurado e compilado
- Toolchain do xsdk

No Debian, Ubuntu ou Linux Mint:

```bash
sudo apt update
sudo apt install cmake ninja-build build-essential git
```

O xsdk e sua toolchain devem ser instalados separadamente, conforme a documentação do próprio xsdk.

### Compilar com CMake

Na raiz do projeto, execute:

```bash
cmake -S . -B build -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$HOME/xsdk/cmake/xsdk.cmake" \
  -DXSDK_TOOLCHAIN="$HOME/xsdk-gcc" \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo

cmake --build build
```

O alvo CMake é `abobora_server_file`. O executável esperado é:

```text
build/abobora_server_file.xex
```

O código usa C17 e as opções de compilação `-Wall -Wextra -Werror`.

## Instalação no Xbox 360

1. Compile o projeto.
2. Transfira `build/abobora_server_file.xex` para o console, por exemplo, via FTP.
3. Execute o arquivo pelo dashboard do Xbox 360.
4. Para diagnóstico, consulte o arquivo de log gerado pelo aplicativo, quando disponível.

## Rede e segurança

- O console e o dispositivo cliente precisam ter conectividade de rede entre si.
- Confira o endereço IP do console e a porta configurada no servidor.
- Para uso restrito à rede local, não exponha as portas à internet.
- O FTP tradicional não criptografa credenciais nem dados. Evite redes não confiáveis.
- Não publique senhas, configurações reais ou logs que contenham dados pessoais.

## Relatar problemas

Ao abrir uma issue, informe, quando relevante:

- Modelo/revisão do Xbox 360 e tipo de desbloqueio (RGH/JTAG).
- Versão do aplicativo.
- Passos para reproduzir o problema.
- Resultado esperado e resultado obtido.
- Trecho relevante do log, removendo dados sensíveis.

## Licença

Nenhuma licença foi especificada até o momento. Até que uma licença seja adicionada, não presuma que o código pode ser redistribuído, modificado ou incorporado em outros projetos.
