Como o freeaoe está organizado
==============================

[English](ARCHITECTURE.md) | **Português**

Um passeio curto pelo código: o que as principais classes fazem e quais
classes estão por trás de cada coisa que você vê no jogo. É para quem está
abrindo o código pela primeira vez. Para o protocolo de rede, veja
[net-api.pt-BR.md](net-api.pt-BR.md).

Visão geral
-----------

O freeaoe não traz nenhum conteúdo do jogo. Ele lê os arquivos de um Age of
Empires II instalado:

- **o arquivo `.dat`**, as regras do jogo: cada unidade, prédio, tecnologia
  e civilização, com seus números (pontos de vida, velocidade, custo,
  alcance, ...);
- **os arquivos `.drs`**, os gráficos (sprites SLP), as paletas e os sons;
- **os arquivos de idioma**, os nomes e textos.

O arquivo `.dat` é lido pela biblioteca **genieutils**, que vem junto
(`src/extern/genieutils`). Os tipos dela ficam no namespace `genie::`, por
exemplo `genie::Unit` (a descrição de um *tipo* de unidade) e `genie::Tech`.
As classes do próprio freeaoe guardam o jogo *em andamento*: um objeto
`Unit` para cada unidade no mapa, apontando para o `genie::Unit` que
descreve o tipo dela.

Um quadro do jogo funciona assim:

```
main()  ─►  Engine::start()  (a janela e o laço do jogo)
              │
              ├─ entrada ───► UnitManager (seleção, ordens) / ActionPanel / Minimap
              │
              ├─ update ────► GameState::update()
              │                 └─ UnitManager::update()
              │                      ├─ cada Unit::update()
              │                      │    └─ sua ação atual: ActionMove, ActionAttack, ...
              │                      ├─ cada Missile::update()
              │                      └─ cadáveres, fumaça, ...
              │
              └─ desenho ───► MapRenderer (terreno, névoa), UnitsRenderer (unidades),
                              ActionPanel, UnitInfoPanel, Minimap (a interface)
```

Onde fica cada coisa
--------------------

| Pasta | O que tem nela |
|---|---|
| `src/main.cpp`, `src/Engine.*` | A inicialização, a janela e o laço do jogo |
| `src/mechanics/` | O jogo em si: mapa, unidades, prédios, jogadores, regras |
| `src/mechanics/pathfinding/` | Como as unidades acham o caminho |
| `src/actions/` | O que uma unidade está fazendo: andando, atacando, construindo, ... |
| `src/render/` | Desenho: câmera, terreno, unidades |
| `src/resource/` | Leitura dos arquivos do jogo: dados, gráficos, textos |
| `src/ui/` | Menus, o painel de ações, o minimapa, as informações da unidade |
| `src/audio/` | Sons e música |
| `src/net/` | Partidas em rede: servidor, cliente, protocolo, log da partida |
| `src/ai/` | Um leitor dos scripts de IA do jogo (por enquanto só usado pelo `ai-test`) |
| `src/global/` | Configurações e o sistema de eventos do jogo |
| `src/core/` | Pequenos utilitários: posições, log, sinais, constantes |
| `src/debug/` | Os jogos de exemplo (`--game-sample=arena`, `arabia`, `duel`, ...) |
| `src/editor/` | O começo de um editor de mapas |
| `src/test/` | `net-test`, `path-test`, `ai-test` |
| `src/tools/` | `mapgen` (gerador de mapas) e `resgen` (embute recursos no binário) |

As principais classes
---------------------

### Inicialização e execução

| Classe | O que faz |
|---|---|
| `Engine` | Abre a janela, roda o laço (entrada, update, desenho) e é dona das peças da interface. Também trata as teclas que não são ordens: as setas movem a câmera, G mostra a grade, Tab troca o jogador que você controla num jogo local. |
| `StateManager` | Guarda o `GameState` ativo. |
| `GameState` | Uma partida: o `Map`, o `UnitManager`, os jogadores e um `ScenarioController` opcional. Monta a partida (a partir de um cenário, de um jogo de exemplo ou de um mapa gerado) e decide quando um time venceu. |
| `ISampleGame`, `SampleGameFactory` | Os jogos de teste embutidos, escolhidos com `--game-sample`. O `GeneratedMapGame` gera os mapas `arabia` e `arena`. |
| `Config` | As opções de linha de comando e as configurações. |
| `EventManager`, `EventListener` | Eventos do jogo todo (uma unidade foi criada, uma pesquisa terminou, um tile ficou visível, ...). As classes interessadas herdam de `EventListener`. |

### O mundo

| Classe | O que faz |
|---|---|
| `Map` | A grade de terreno (`MapTile`: tipo de terreno, elevação, rampas), a lista de entidades em cada tile e o `PassabilityGrid` usado para achar caminhos. |
| `Entity` | Qualquer coisa com posição que pode ser desenhada. Tem um `GraphicRender` que a desenha. |
| `StaticEntity`, `DecayingEntity` | Coisas que não agem: cadáveres, escombros, rastros de fumaça. |
| `DopplegangerEntity` | Um prédio que você viu antes e que agora está sob a névoa: você vê esse "fantasma", não o prédio de verdade. |
| `Unit` | Uma unidade ou prédio no mapa: dono, pontos de vida, recursos carregados, linha de visão e o que está fazendo (`actions`). `data()` devolve o seu `genie::Unit`, o seu tipo. |
| `Unit::Annex` | Partes extras de uma unidade que também são unidades: a porta e as pilastras de um portão, as partes de um centro da cidade. |
| `Building` | Uma `Unit` que pode treinar unidades e pesquisar tecnologias (uma fila de `Product`s), guardar unidades guarnecidas e abrir ou fechar, se for um portão. |
| `Farm` | Um `Building` de onde se coleta. É desenhada como terreno de fazenda, que muda enquanto ela é construída e quando a comida acaba. |
| `Missile` | Algo que voa: uma flecha, uma pedra de mangonela. Segue um arco e causa dano ao que atinge. |
| `UnitManager` | É dono de todas as unidades, projéteis e entidades que se desfazem, e as atualiza. Também transforma os cliques do jogador humano em ordens: seleção, clique direito, posicionar prédios, treinar e pesquisar. |
| `UnitFactory` | Cria uma `Unit` (ou `Building`, `Farm`) a partir do id de uma unidade, com seus anexos e ações iniciais. |
| `Formation` | Uma ordem de soldados que andam juntos: onde cada um fica (Linha, Caixa, Escalonada ou Flanco, com os de corpo a corpo na frente, os de longo alcance atrás e os monges e as armas de cerco no fundo), a formação montada onde eles estão e a marcha na velocidade do mais lento. O `UnitManager` cria uma quando dois ou mais soldados são movidos juntos, e a atualiza antes das unidades. |
| `IUnitCommandSink` | Quando definido no `UnitManager` (num cliente de rede), as ordens vão para o servidor em vez de mudar o jogo aqui. |
| `ScenarioController` | Roda os gatilhos de um cenário (condições e efeitos). |

### Jogadores

| Classe | O que faz |
|---|---|
| `Player` | Um jogador: recursos, população, era, tecnologias pesquisadas, diplomacia e o seu `VisibilityMap`. |
| `Civilization` | Os dados de unidades e tecnologias da civilização do jogador: uma cópia dos `genie::Unit` que as melhorias alteram. Por exemplo, a Muralha Fortificada troca os dados do portão pelos do portão fortificado. |
| `VisibilityMap` | Para cada tile: inexplorado, explorado (névoa) ou visível. As unidades se adicionam e se removem como observadoras conforme andam. |
| `AiPlayer`, `AiScript`, `ScriptLoader` | Leem os scripts de IA `.per` do jogo original. Ainda não estão ligados ao jogo. |

### Ações (o que uma unidade está fazendo)

As ordens de uma unidade vêm das **tarefas** do seu tipo: a lista, no
arquivo `.dat`, do que as unidades desse tipo podem fazer ("atacar unidades
inimigas", "coletar de árvores", "construir", ...). Uma `Task` envolve uma
delas. Quando você clica com o botão direito,
`UnitActionHandler::findTaskWithTarget` escolhe a tarefa que combina com o
alvo, e `IAction::assignTask` cria a ação para ela.

| Classe | O que faz |
|---|---|
| `UnitActionHandler` | Vive em toda unidade (`unit->actions`): as tarefas que ela pode fazer, a ação atual e a fila das próximas, e as tarefas que ela começa sozinha (atacar inimigos que chegam perto). |
| `IAction` | Base de todas as ações. `update(time)` avança a ação e diz se ela continua, terminou ou falhou. |
| `ActionMove` | Anda até um ponto ou uma unidade seguindo um caminho, contorna as unidades no caminho e para dentro do alcance quando isso basta (para ataques). |
| `ActionAttack` | Entra no alcance (com um `ActionMove`), vira para o alvo e ataca a cada recarga: dispara `Missile`s, ou causa o dano direto no corpo a corpo. |
| `ActionGather`, `ActionBuild`, `ActionGarrison`, `ActionConvert`, `ActionFly` | Coletar e levar recursos para casa, construir, entrar num prédio ou num navio, a conversão de um monge e os pássaros voando. |

### Achar o caminho (`src/mechanics/pathfinding/`)

| Classe | O que faz |
|---|---|
| `PassabilityGrid` | Onde estão as coisas sólidas (prédios, árvores, minas, penhascos), em células de um terço de tile, com a distância de cada célula até o obstáculo mais próximo. Os portões ficam à parte: só o dono passa por eles. |
| `GridAStar` | A busca A* nessa grade, com um limite de nós para que uma busca sempre dê o mesmo resultado. |
| `HierarchicalGraph` | HPA*: o mapa em blocos de 16×16 tiles, para caminhos longos. Há um grafo por tipo de terreno e tamanho de unidade, montado quando o jogo carrega. |
| `FlowField` | Um campo de direções compartilhado por um grupo de 8 ou mais unidades mandadas para o mesmo ponto. |
| `PathfindingService` | Roda as buscas em 2 threads de fundo. Um caminho pedido num update é entregue exatamente 2 updates depois, então ele é o mesmo em qualquer computador. |

### Desenho, dados e tela

| Classe | O que faz |
|---|---|
| `Camera` | Qual parte do mapa está na tela. |
| `MapRenderer` | Desenha o terreno, a mistura entre terrenos e a névoa. |
| `UnitsRenderer` | Desenha as unidades na ordem certa (as mais ao fundo primeiro) e os contornos de seleção. |
| `GraphicRender` | Desenha uma entidade: o sprite, o ângulo para onde ela olha, o quadro da animação e as partes do gráfico ("deltas", por exemplo as bandeiras de um portão). |
| `IRenderTarget`, `SfmlRenderTarget` | A superfície de desenho, implementada com SFML. |
| `DataManager` | O arquivo `.dat`: unidades, tecnologias, dados de gráficos, terrenos, civilizações. |
| `AssetManager`, `Sprite`, `TerrainSprite` | Os gráficos dos arquivos `.drs`, decodificados em imagens. |
| `LanguageManager` | Nomes e textos. |
| `ActionPanel` | Os botões no canto inferior esquerdo: o que as unidades selecionadas podem construir, treinar, pesquisar ou fazer. |
| `UnitInfoPanel` | As informações da unidade selecionada. |
| `Minimap`, `HomeScreen`, `HistoryScreen`, `Dialog` | O minimapa, o menu principal, a tela de história e o menu dentro do jogo. |
| `AudioPlayer` | Toca os sons e a música. |

### Partidas em rede (`src/net/`)

| Classe | O que faz |
|---|---|
| `NetServer` | Roda a partida: simula o jogo, recebe os comandos dos jogadores e manda a cada jogador só o que o time dele vê. A janela mostra uma visão de espectador. |
| `NetClient` | O jogo como jogador de uma partida em rede: mostra o que o servidor manda e envia ao servidor as ordens da interface. |
| `CommandExecutor` | Confere cada comando (a unidade é sua? ela pode fazer isso?) e o executa. |
| `SnapshotBuilder`, `TeamVision` | Montam o que um time vê. |
| `ReliableChannel`, `NetProtocol` | As mensagens e como elas são enviadas por UDP. |
| `ActionLog` | O log da partida (`logs/match-*.jsonl`). |

Como as coisas do jogo aparecem no código
-----------------------------------------

| No jogo | No código |
|---|---|
| **Aldeão, soldado, navio, monge** | Uma `Unit` cujo `data()` é um `genie::Unit` daquele tipo. O que ela pode fazer está nas suas tarefas, e o que ela está fazendo está em `unit->actions`. |
| **Casa, quartel, centro da cidade** | Um `Building` (uma `Unit`). As partes extras do centro da cidade são anexos. Em construção, o prédio ainda não está completo (`creationProgress() < 1`) e os aldeões trabalham nele com `ActionBuild`. |
| **Muralha** | Um `Building` que bloqueia a passagem: uma área ocupada no `PassabilityGrid`. |
| **Portão** | Um `Building` com anexos: duas pilastras sólidas e uma porta. A porta só deixa o dono passar, e `Building::updateGate` a abre quando as unidades do dono chegam perto e a fecha depois. |
| **Fazenda** | Uma `Farm`, de onde se coleta como de um recurso. |
| **Árvore, ouro, pedra, arbustos de frutas** | `Unit`s de Gaia (jogador 0) que guardam recursos. Os aldeões coletam delas com `ActionGather` e levam os recursos a um ponto de entrega. |
| **Ovelhas e outras unidades de Gaia que podem mudar de lado** | `Unit`s de Gaia com "ser convertida": passam para quem chega perto. |
| **Flecha, pedra de mangonela** | Um `Missile`, criado pelo `ActionAttack` e gerenciado pelo `UnitManager`. |
| **Cadáver, escombros** | Uma `DecayingEntity`, que some depois de um tempo. |
| **Um prédio visto antes, agora sob a névoa** | Uma `DopplegangerEntity`. |
| **Jogador, civilização, era** | O `Player` e a sua `Civilization`. Avançar de era ou pesquisar uma tecnologia (`Player::applyResearch`) muda os recursos e os dados das unidades. |
| **Névoa de guerra** | O `VisibilityMap` de cada jogador. Nas partidas em rede, o `TeamVision` junta os mapas dos companheiros de time. |
| **Os caminhos das unidades** | O `ActionMove` pede ao `PathfindingService`, que usa o `PassabilityGrid`, o `GridAStar`, o `HierarchicalGraph` e o `FlowField`. |
| **Formações** (os botões Linha, Caixa, Escalonada e Flanco) | Uma `Formation`. Cada unidade guarda a sua (`Unit::formation`, Linha por padrão); os botões do `ActionPanel` chamam `UnitManager::setFormation`. |
| **Gatilhos de cenário** | `ScenarioController`. |

Quatro exemplos, passo a passo
------------------------------

**Clicar com o botão direito num inimigo com arqueiros selecionados**

1. O `Engine` recebe o clique e o passa para `UnitManager::onRightClick`.
2. Para cada arqueiro, `UnitActionHandler::findTaskWithTarget` acha a
   tarefa de "atacar", e `IAction::assignTask` cria um `ActionAttack`.
3. Fora do alcance, o `ActionAttack` coloca um `ActionMove` na frente dele.
   O movimento pede um caminho ao `PathfindingService` e para quando chega
   no alcance.
4. No alcance, o `ActionAttack` vira o arqueiro para o alvo e, a cada
   recarga, cria um `Missile`.
5. O `Missile` voa e chama `Unit::receiveAttack` no alvo. Quando os pontos
   de vida acabam, `Unit::kill` libera o espaço do alvo no mapa e começa a
   animação de morte. Depois o `UnitManager` troca a unidade morta por um
   cadáver (`UnitFactory::createCorpseFor`).

**Mover um exército**

1. Um clique direito no chão com soldados selecionados chama
   `UnitManager::moveUnitsTo`. Os soldados (dois ou mais) vão numa
   `Formation`, na formação do primeiro deles; aldeões e navios se espalham
   em volta do destino como antes.
2. `Formation::create` os põe em fileiras com `Formation::layout`, virados
   para o destino, e manda cada um para o seu lugar em volta do meio do
   grupo: eles entram em formação.
3. Quando todos estão no lugar (ou depois de alguns segundos), cada um
   recebe um `ActionMove` até o seu lugar no destino, não mais rápido que o
   mais lento deles (`ActionMove::setSpeedLimit`). No caminho,
   `Formation::update` segura os que estão na frente e deixa os de trás
   alcançarem, para o grupo manter a forma.
4. Uma unidade que recebe outra ordem, ou que começa uma luta sozinha, sai
   da formação; as outras continuam.

**Treinar um aldeão**

1. O botão no `ActionPanel` chama `UnitManager::enqueueProduceUnit`, que
   passa a ordem para `Building::enqueueProduceUnit`. O prédio tira o custo
   do `Player` e coloca o aldeão na sua fila. (Num cliente de rede, a ordem
   vai para o servidor.)
2. O `Building::update` conta o tempo de treino. Quando termina, o
   `UnitFactory` cria a `Unit` e o `UnitManager::add` a coloca ao lado do
   prédio (ou andando até o ponto de encontro).

**Construir uma casa**

1. O botão chama `UnitManager::startPlaceBuilding`. A casa segue o mouse
   até você clicar num lugar livre.
2. Um `Building` é criado inacabado. Cada aldeão selecionado recebe um
   `ActionMove` para andar até lá e depois um `ActionBuild`, que levanta o
   prédio aos poucos.
3. O espaço de população vem dos dados da casa (os seus
   `ResourceStorages`), que o `Player::addUnit` soma ao jogador.
