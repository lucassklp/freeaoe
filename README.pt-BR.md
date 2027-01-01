freeaoe — partidas em rede para bots e IAs
==========================================

[English](README.md) | **Português**

[![screenshot](/doc/screenshot-small.png)](/doc/screenshot.png)

Este repositório é um fork do [freeaoe](https://github.com/sandsmark/freeaoe),
um motor livre que roda Age of Empires II a partir dos arquivos de dados
originais. O fork acrescenta um **servidor de partidas em rede (UDP)** feito
para que programas — bots, agentes de IA, scripts de teste — joguem partidas
completas uns contra os outros, ou contra pessoas, sem tocar na interface
gráfica.

Propósito
---------

Ter uma arena reproduzível para escrever e comparar IAs de estratégia em tempo
real:

- **Servidor autoritativo.** Só o servidor simula o jogo. Cada cliente manda
  comandos ("mova estas unidades", "construa uma casa aqui", "treine um
  aldeão") e recebe snapshots com o que o seu jogador pode ver.
- **Sem trapaça de visão.** O servidor nunca envia o que está sob o fog of
  war; a visão é compartilhada só dentro do time.
- **Partidas NxN**, de 1x1 a 4x4, em mapas gerados (`arabia`, `arena`) com
  semente fixa, ou num mapa pequeno de duelo (`duel`).
- **Qualquer linguagem.** O protocolo é documentado byte a byte em
  [doc/net-api.pt-BR.md](doc/net-api.pt-BR.md); basta mandar datagramas UDP. Há
  bibliotecas prontas em Python e C#.
- **Observadores e logs.** Uma janela pode assistir à partida pelos olhos de
  um jogador, e o servidor grava um log de cada partida para análise depois.

A janela normal do freeaoe também é só mais um cliente do mesmo protocolo,
então pessoas e bots podem jogar na mesma partida.

### O que mudou em relação ao freeaoe original

- `src/net/`: servidor e cliente UDP, protocolo, canal confiável, montagem de
  snapshots por visão de time, execução e validação de comandos, log da
  partida. Substitui o antigo código de cliente/servidor local, que não era
  usado.
- `src/debug/GeneratedMapGame.*` e `DuelGameSample.*`: mapas gerados para as
  partidas em rede.
- `src/actions/ActionConvert.*`: conversão de unidades por monges.
- `src/tools/mapgen/`: gera um mapa e salva uma imagem de prévia, sem abrir o
  jogo.
- `src/mechanics/pathfinding/`: busca de caminhos. Um grid de células de
  16 px com a distância até o obstáculo mais próximo, A* sobre ele, um grafo
  hierárquico (HPA*) para quando o A* desiste, flow fields para grupos de 8
  ou mais unidades, e as threads que fazem as buscas. O caminho é entregue um
  número fixo de updates depois do pedido, então a partida se desenrola igual
  em qualquer computador.
- `src/test/net-test.cpp`: testes do protocolo, da visão por time, da
  validação de comandos, da conversão e da condição de vitória.
- `src/test/path-test.cpp`: testes e medições de tempo da busca de caminhos.
- `tools/netclient/`: bibliotecas cliente em Python e C#, bots de exemplo e um
  script de demonstração.

Dados do jogo (não incluídos)
-----------------------------

**Este repositório não contém nenhum arquivo do jogo original** — gráficos,
sons, textos ou dados. Você precisa ter os seus. Servem os arquivos de uma
instalação de Age of Empires II: The Conquerors, ou os da versão de
demonstração (trial), que está disponível no
[Archive.org](https://archive.org/details/AgeOfEmpiresIiTheConquerorsDemo).

Guarde os dados fora do repositório, ou numa pasta `gamedata/` ou `data/` na
raiz, que o `.gitignore` já ignora.

Dependências
------------

- Compilador C++ moderno (GCC ou Clang)
- CMake
- [SFML](https://www.sfml-dev.org/) 2.x, com os módulos `system`, `window`,
  `graphics` e `network` (testado com a 2.6)
- Para os bots de exemplo: Python 3 (só a biblioteca padrão) e/ou o
  [.NET 10 SDK](https://dotnet.microsoft.com/)

No Fedora: `sudo dnf install gcc-c++ cmake SFML-devel`.
No Debian/Ubuntu: `sudo apt install g++ cmake libsfml-dev`.

Compilando
----------

```sh
git clone --recurse-submodules https://github.com/lucassklp/freeaoe.git
cd freeaoe
mkdir build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTS=ON
make -j$(nproc)
```

Isso gera, em `build/`:

| Executável | O que é |
|---|---|
| `freeaoe` | O jogo: modo normal, servidor (`--server`) ou cliente (`--connect`). |
| `mapgen` | Gera um mapa e salva uma imagem dele. |
| `net-test` | Testes da parte de rede (só com `-DBUILD_TESTS=ON`). |
| `path-test` | Testes da busca de caminhos, precisa dos dados do jogo (só com `-DBUILD_TESTS=ON`). |

Rodando
-------

Na primeira execução, diga onde estão os dados do jogo. O caminho fica salvo
na configuração e não precisa ser repetido:

```sh
./build/freeaoe --game-path=/caminho/para/aoc
```

Sem `--game-path`, o freeaoe procura a instalação no registro do Windows (ou
do Wine, no Linux, respeitando `WINEPREFIX`) e, se não achar, abre uma janela
para você escolher a pasta.

### Jogar sozinho

```sh
./build/freeaoe --single-player                 # mapa simples de teste
./build/freeaoe --game-sample=arabia            # mapa gerado
./build/freeaoe --scenario-file=arquivo.scx     # um cenário
```

Numa partida local, Tab troca o jogador que você controla (a fog, os recursos
e o painel de ações acompanham), então dá para dar ordens aos dois lados.

Um duplo clique numa unidade seleciona todas as unidades do mesmo tipo e do
mesmo dono que estão na tela. Nos aldeões, são todos os aldeões, seja qual for
o trabalho de cada um.

### Partida em rede

1. Suba o servidor. A janela dele é a de espectador (F1 a F8: a visão de cada
   jogador; F9/F10: a de cada time; F11: tudo, sem fog):

   ```sh
   ./build/freeaoe --server --team-size=1 --game-sample=arabia --port=27015
   ```

   A partida começa quando os 2N lugares (`--team-size=N`) estão ocupados.

2. Conecte os jogadores — pessoas, pela janela do freeaoe:

   ```sh
   ./build/freeaoe --connect=127.0.0.1:27015 --player-name=Ana --team=1
   ```

   ou bots, pelas bibliotecas de `tools/netclient/`:

   ```sh
   python3 tools/netclient/python/basic_controls.py --port 27015 --name Bot --team 2
   dotnet run --project tools/netclient/csharp/BasicControls -- --port 27015 --name Bot --team 2
   ```

3. Para assistir pelos olhos de um jogador, suba o servidor com
   `--allow-observers` e conecte uma janela com `--watch=<id do jogador>`.

Opções úteis do servidor:

| Opção | O que faz |
|---|---|
| `--team-size=N` | Jogadores por time, de 1 a 4 (padrão 1). |
| `--game-sample=arabia\|arena\|duel` | Mapa da partida. |
| `--map-seed=N` | Semente do mapa gerado, para repetir a mesma partida. |
| `--map-size=N` | Tamanho do mapa em tiles (padrão 168). |
| `--allow-observers` | Aceita clientes `--watch`. |
| `--log-dir=DIR` | Onde gravar o log da partida (padrão `logs/`). |
| `--fast-test` | Só para testes: muitos recursos, construção instantânea, eras de 5 s. |
| `--test-army` | Só para testes: começa na Era Imperial com uma unidade de cada tipo terrestre. |
| `--all-techs` | Só para testes: todos os jogadores começam com todas as tecnologias da sua civilização pesquisadas. |
| `--path-threads=N` | Threads que buscam caminhos; 0 busca na thread principal (padrão 2). |

`./build/freeaoe --help` lista todas as opções.

### Demonstração: bot C# contra bot Python

```sh
tools/netclient/run_demo.sh --game-sample=arabia
```

Sobe um servidor 1x1, os dois bots de exemplo e uma janela de observador para
cada jogador, e mostra o log da partida no terminal. Precisa do Python 3 e do
.NET 10 SDK. `Ctrl+C` para tudo.

### Testes

```sh
./build/net-test                    # protocolo, sem dados do jogo
./build/net-test /caminho/para/aoc  # tudo, incluindo os testes com o jogo
./build/path-test /caminho/para/aoc # busca de caminhos
```

Escrevendo um bot
-----------------

- **Python:** [tools/netclient/python/aoe_client.py](tools/netclient/python/aoe_client.py),
  com o exemplo [basic_controls.py](tools/netclient/python/basic_controls.py).
- **C#:** a biblioteca em [tools/netclient/csharp/](tools/netclient/csharp/README.pt-BR.md),
  que representa a partida como objetos (`villager.BuildAsync(...)`,
  `townCenter.TrainVillagersAsync()`, `monk.ConvertAsync(...)`).
- **Outra linguagem:** o protocolo completo, com um cliente mínimo só com
  socket UDP, está em [doc/net-api.pt-BR.md](doc/net-api.pt-BR.md).

Como o código está organizado
-----------------------------

[doc/ARCHITECTURE.pt-BR.md](doc/ARCHITECTURE.pt-BR.md) explica as principais
classes, o que cada uma faz e quais classes estão por trás de cada coisa do
jogo (aldeões, prédios, portões, flechas, a névoa, ...).

Aviso legal
-----------

Este projeto não tem nenhuma relação com a Microsoft nem com os donos das
marcas que aparecem aqui; os nomes são citados só para indicar o propósito do
projeto. Nenhuma obra protegida por direitos autorais, nem derivada delas, é
distribuída aqui, exceto obras com licença livre que permite a distribuição.
Veja a nota legal completa do autor original no
[README do freeaoe](https://github.com/sandsmark/freeaoe#legal).

O código é distribuído sob a GPL, versão 3 — veja [COPYING](COPYING).

Créditos
--------

O motor é o [freeaoe](https://github.com/sandsmark/freeaoe), de Martin
Sandsmark e colaboradores. Ele usa a [genieutils](https://github.com/sandsmark/genieutils)
para ler os arquivos de dados do jogo diretamente, sem conversão.
