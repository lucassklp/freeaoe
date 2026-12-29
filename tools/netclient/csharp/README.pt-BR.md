# FreeAoe para C# — o jogo como objetos

[English](README.md) | **Português**

Esta é uma biblioteca .NET 10, sem pacotes externos, para programar bots para
o servidor de rede do freeaoe. Cada coisa da partida é um objeto: o jogo, os
jogadores, o mapa, as unidades, os prédios e os recursos. As ações são
métodos do próprio objeto: `villager.BuildAsync(...)`,
`townCenter.TrainVillagersAsync()`, `monk.ConvertAsync(...)`.

O protocolo UDP por baixo está em [doc/net-api.pt-BR.md](../../../doc/net-api.pt-BR.md).
Ele só interessa a quem for escrever um cliente em outra linguagem.

```
csharp/
  FreeAoe.slnx
  FreeAoe/                 a biblioteca
    Game.cs                a partida: entrar, esperar, eventos, o que o time vê
    Player.cs              Player e Me (o seu jogador)
    Map.cs                 visibilidade, terreno, lugares para construir
    Objects/               GameObject, Unit, Villager, Monk, Building, TownCenter, Resource
    UnitGroup.cs           ordens para várias unidades de uma vez
    UnitType.cs            tipos de unidade e tecnologias conhecidos
    CommandResult.cs       a resposta do servidor, as exceções
    Protocol/              o protocolo (interno)
  BasicControls/           exemplo: selecionar um aldeão, construir uma casa, treinar
```

## Exemplo

```csharp
using FreeAoe;

await using Game game = await Game.JoinAsync("127.0.0.1", 27015, name: "Bia", team: 1);
await game.WaitStartAsync();

Me me = game.Me;
TownCenter tc = me.TownCenter!;
Villager villager = me.Villagers.ClosestTo(tc)!;          // "selecionar" é pegar o objeto

await villager.MoveAsync(villager.Position.Offset(2, 0));

foreach (Position spot in game.Map.SpotsAround(tc.Position, minRadius: 5, maxRadius: 8, awayFrom: game.Map.Center)) {
    BuildResult result = await villager.BuildAsync(UnitType.House, spot);
    if (!result.Ok) {
        continue;                                          // lugar ocupado: tenta o próximo
    }
    Building house = result.Foundation!;
    await me.Villagers.Where(v => v != villager).Take(2).ToGroup().HelpBuildAsync(house);
    await house.WaitUntilFinishedAsync(p => Console.WriteLine($"{p:P0}"));
    break;
}

await tc.TrainVillagersAsync(1);
```

Para rodar o exemplo completo, com um servidor aberto
(`./build/freeaoe --server --game-sample=arabia`):

```sh
dotnet run --project tools/netclient/csharp/BasicControls -- --name Bia --team 1
```

## Como os objetos funcionam

- **Os objetos são persistentes.** O mesmo `Villager` vale a partida inteira
  e se atualiza sozinho dez vezes por segundo. Guarde a referência:
  `villager.Position` é sempre a posição mais recente.
- **Um objeto que morreu ou foi destruído tem `IsGone == true`.**
- **O fog é respeitado.** Uma unidade inimiga que entra no fog continua em
  `game.KnownObjects` com o último estado conhecido e `IsVisible == false`.
  Ela some quando o time volta a ver aquele lugar e ela não está mais lá.
  `game.Objects` só traz o que está à vista agora.
- **A conversão troca o dono, não o objeto.** Quando um monk converte uma
  unidade, é o mesmo objeto que muda de dono: `unit.Owner` e `unit.IsMine`
  passam a refletir o novo dono.
- **O servidor decide o que pode.** Toda ação devolve um `CommandResult`
  (`Ok`, `Code`, `Detail`). Recusar é normal: lugar bloqueado, falta de
  madeira, alvo fora da vista. Dar ordem a uma unidade que não é sua volta
  `NotOwner`.
  - Para tratar uma recusa como erro, use
    `await villager.MoveAsync(p).EnsureOk();`, que lança
    `CommandRefusedException`.
- **Espera:**
  - `game.NextUpdateAsync()` espera a próxima atualização;
  - `game.WaitUntilAsync(() => condição, timeout)` espera uma condição;
  - `building.WaitUntilFinishedAsync()` e `unit.WaitUntilIdleAsync()` esperam
    o objeto.
- **Eventos:** `game.Updated`, `game.Converted`, `game.PlayerDefeated`,
  `game.PlayerConnectionChanged`, `game.LobbyChanged` e `game.GameOver`.
  - Eles rodam na thread de rede: não bloqueie dentro deles (nada de
    `.Result` ou `Thread.Sleep`).
- **Thread safe.** Pode ler os objetos de qualquer thread.

## Objetos e ações

### `Game` — a partida

| | |
|---|---|
| `Game.JoinAsync(host, port, name, team)` | Entra como jogador. `team`: 1, 2 ou 0 (tanto faz). Lança `RejectedException` se o servidor recusar. |
| `Game.WatchAsync(playerId, host, port)` | Entra como observador: vê exatamente o que o jogador vê e não dá ordens. O servidor precisa de `--allow-observers`. |
| `WaitStartAsync()` | Espera o lobby encher e a primeira atualização. |
| `Me`, `Players`, `Allies`, `Enemies`, `Gaia`, `PlayerById(id)` | Os jogadores. |
| `Map` | O mapa, como o seu time o conhece. |
| `Objects`, `KnownObjects`, `ObjectsOf<T>()`, `VisibleEnemies`, `Resources(kind)`, `Find(id)` | O que o time vê ou lembra. |
| `Time`, `UpdateNumber`, `PingMs`, `IsStarted`, `IsOver`, `WinningTeam`, `Won` | Estado da partida. |
| `NextUpdateAsync()`, `WaitUntilAsync(condição)` | Espera. |
| `ResignAsync()`, `Leave()` / `Dispose()` | Desistir ou sair. Sair conta como desistência. |

### `Player` e `Me` — os jogadores

`Player` tem `Id`, `Name`, `Team`, `Color`, `CivilizationId`, `IsAlive`,
`IsConnected`, `IsMe`, `IsAlly`, `IsEnemy` e `IsGaia`. `Objects`, `Units` e
`Buildings` trazem só o que o seu time vê dele.

`Me` é o seu jogador, e tem também:

| | |
|---|---|
| `Resources` (`Food`, `Wood`, `Gold`, `Stone`) | Estoque. |
| `Population`, `PopulationCap`, `FreePopulation` | População. |
| `Age`, `Researched`, `HasResearched(tech)` | Era e pesquisas. |
| `Villagers`, `IdleVillagers`, `Monks`, `Military`, `Livestock` | Unidades por tipo. `Livestock` são as ovelhas e perus, que começam seus. |
| `TownCenter`, `TownCenters`, `Houses`, `Buildings`, `Units` | Prédios e unidades. |
| `ResignAsync()` | Desistir. |

### `GameObject` — qualquer coisa no mapa

| Membro | O que dá |
|---|---|
| `Id`, `Type`, `Owner` | Identidade e dono. |
| `Position`, `Elevation`, `Angle` | Onde está. |
| `Hp`, `MaxHp`, `Health` | Vida. |
| `IsMine`, `IsAlly`, `IsEnemy`, `IsGaia` | De quem é. |
| `IsVisible`, `IsGone`, `IsDying` | Estado. |
| `DistanceTo(...)` | Distância até uma posição ou outro objeto. |
| **`DeleteAsync()`** | Mata a unidade ou destrói o prédio (só os seus). |

### `Unit : GameObject` — tudo que anda

Propriedades: `Activity`, `IsIdle`, `Stance`, `Target`, `Carrying`,
`CarryAmount`, `IsGarrisoned` e `GarrisonedIn`.

| Ação | |
|---|---|
| `MoveAsync(position)` | Anda até lá. |
| `StopAsync()` | Para. |
| `AttackAsync(alvo)` | Ataca um inimigo à vista. |
| `InteractAsync(alvo)` | Clique direito: o servidor escolhe a ação pelo alvo (atacar, coletar, construir, guarnecer, converter). |
| `GarrisonAsync(building)` | Entra num prédio do seu time. |
| `SetStanceAsync(stance)` | Muda a postura: `Aggressive`, `Defensive`, `StandGround` ou `NoAttack`. |
| `WaitUntilIdleAsync()` | Espera a unidade ficar parada. |

### `Villager : Unit`

Propriedades: `IsCarrying`, `IsBuilding` e `IsGathering`.

| Ação | |
|---|---|
| `BuildAsync(UnitType, position)` | Põe a fundação, paga e começa a obra. `BuildResult.Foundation` é o novo `Building`. |
| `HelpBuildAsync(building)` | Ajuda numa fundação sua. |
| `RepairAsync(building)` | Conserta um prédio seu. |
| `GatherAsync(fonte)` | Coleta de árvore, mina, arbusto, animal à vista ou do seu rebanho. |

### `Monk : Unit`

Propriedade: `IsConverting`.

| Ação | |
|---|---|
| `ConvertAsync(unit)` | Converte uma unidade inimiga até 9 tiles de distância. Pode converter a partir de 4 s e converte com certeza aos 10 s. Depois o monk descansa 60 s (`CantConvert`). |

### `Building : GameObject`

Propriedades:
- construção: `Progress`, `IsFinished` e `IsUnderConstruction`;
- produção: `QueueLength`, `IsProducing`, `Training`, `Researching` e
  `ProductionProgress`;
- `GarrisonedUnits`.

| Ação | |
|---|---|
| `TrainAsync(UnitType, count)` | Treina de 1 a 20 unidades. |
| `ResearchAsync(Technology)` | Pesquisa. |
| `SetGatherPointAsync(position)` | Define para onde vão as unidades que saem dele. |
| `UngarrisonAsync(units?)` | Solta as unidades dadas, ou todas. |
| `WaitUntilFinishedAsync(onProgress)` | Espera a obra terminar. Devolve `false` se o prédio foi destruído. |

### `TownCenter : Building`

| Ação | |
|---|---|
| `TrainVillagersAsync(count)` | Treina aldeões. |
| `ResearchLoomAsync()` | Pesquisa Tear (Loom). |
| `AdvanceAgeAsync()` | Pesquisa a próxima era. |

### `Resource : GameObject` — coisas de Gaia

`Kind` (`Food`, `Wood`, `Gold`, `Stone`, ou `None` para tipos que a
biblioteca não conhece) e `IsAnimal`.

### `UnitGroup<T>` — várias unidades numa ordem só

```csharp
UnitGroup<Unit> army = me.Military.ToGroup();
await army.SetStanceAsync(Stance.Defensive);
await army.AttackAsync(game.VisibleEnemies.ClosestTo(army.Center)!);

UnitGroup<Villager> idle = me.IdleVillagers.ToGroup();
await idle.GatherAsync(game.Resources(ResourceKind.Wood).ClosestTo(me.TownCenter!)!);
```

| Para | Ações |
|---|---|
| Todo grupo | `MoveAsync`, `StopAsync`, `AttackAsync`, `InteractAsync`, `GarrisonAsync`, `SetStanceAsync`, `DeleteAsync`. |
| Grupo de aldeões | `BuildAsync`, `HelpBuildAsync`, `GatherAsync`. |

Também há extensões úteis para qualquer coleção de objetos:
- `ClosestTo(posição ou objeto)`;
- `Within(centro, raio)`;
- `OfUnitType(UnitType)`.

### `Map`

| | |
|---|---|
| `Columns`, `Rows`, `Center`, `Contains(...)` | Tamanho do mapa. |
| `VisibilityAt(...)`, `IsVisible(pos)`, `IsExplored(pos)`, `ExploredFraction` | O que o time vê ou já viu. |
| `TileAt(x, y)` | Visibilidade e terreno do tile. O terreno é `null` enquanto o tile não foi explorado. |
| `SpotsAround(centro, minRadius, maxRadius, awayFrom)` | Lugares que o time está vendo agora, em anéis ao redor de um ponto: candidatos para `BuildAsync`. |

### Tipos conhecidos

**`UnitType`** (qualquer id funciona, por exemplo `new UnitType(4)`):

| Grupo | Tipos |
|---|---|
| Unidades | `VillagerMale`, `VillagerFemale`, `Monk`, `Militia`, `EagleScout`, `ScoutCavalry` |
| Prédios | `TownCenter`, `House`, `Barracks`, `Mill`, `LumberCamp`, `MiningCamp`, `Farm`, `Dock` |
| Gaia | `GoldMine`, `StoneMine`, `ForageBush`, `Sheep`, `Turkey`, `Deer`, `Boar`, `OakTree`, `ForestTree` |

`UnitType` tem também `IsVillager`, `IsTownCenter`, `IsMonk`, `IsAnimal` e
`ResourceKind`. O aldeão muda de tipo conforme a tarefa (construtor,
lenhador...), e `IsVillager` cobre todos esses tipos.

**`Technology`:** `Loom`, `FeudalAge`, `CastleAge`, `ImperialAge`,
`Wheelbarrow` e `HandCart`.
