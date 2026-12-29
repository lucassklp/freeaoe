# FreeAoe for C# — the game as objects

**English** | [Português](README.pt-BR.md)

This is a .NET 10 library, with no external packages, for programming bots
for the freeaoe network server. Everything in the match is an object: the
game, the players, the map, the units, the buildings and the resources.
Actions are methods on the object itself: `villager.BuildAsync(...)`,
`townCenter.TrainVillagersAsync()`, `monk.ConvertAsync(...)`.

The UDP protocol underneath is in [doc/net-api.md](../../../doc/net-api.md).
It only matters if you are writing a client in another language.

```
csharp/
  FreeAoe.slnx
  FreeAoe/                 the library
    Game.cs                the match: joining, waiting, events, what the team sees
    Player.cs              Player and Me (your player)
    Map.cs                 visibility, terrain, places to build
    Objects/               GameObject, Unit, Villager, Monk, Building, TownCenter, Resource
    UnitGroup.cs           orders for several units at once
    UnitType.cs            known unit types and technologies
    CommandResult.cs       the server's answer, the exceptions
    Protocol/              the protocol (internal)
  BasicControls/           example: select a villager, build a house, train
```

## Example

```csharp
using FreeAoe;

await using Game game = await Game.JoinAsync("127.0.0.1", 27015, name: "Bia", team: 1);
await game.WaitStartAsync();

Me me = game.Me;
TownCenter tc = me.TownCenter!;
Villager villager = me.Villagers.ClosestTo(tc)!;          // "selecting" is taking the object

await villager.MoveAsync(villager.Position.Offset(2, 0));

foreach (Position spot in game.Map.SpotsAround(tc.Position, minRadius: 5, maxRadius: 8, awayFrom: game.Map.Center)) {
    BuildResult result = await villager.BuildAsync(UnitType.House, spot);
    if (!result.Ok) {
        continue;                                          // spot taken: try the next one
    }
    Building house = result.Foundation!;
    await me.Villagers.Where(v => v != villager).Take(2).ToGroup().HelpBuildAsync(house);
    await house.WaitUntilFinishedAsync(p => Console.WriteLine($"{p:P0}"));
    break;
}

await tc.TrainVillagersAsync(1);
```

To run the full example, with a server running
(`./build/freeaoe --server --game-sample=arabia`):

```sh
dotnet run --project tools/netclient/csharp/BasicControls -- --name Bia --team 1
```

## How the objects work

- **Objects are persistent.** The same `Villager` is valid for the whole
  match and updates itself ten times a second. Keep the reference:
  `villager.Position` is always the latest position.
- **An object that died or was destroyed has `IsGone == true`.**
- **The fog is respected.** An enemy unit that goes into the fog stays in
  `game.KnownObjects` with its last known state and `IsVisible == false`.
  It disappears when the team sees that place again and it is no longer
  there. `game.Objects` only has what is in sight right now.
- **Conversion changes the owner, not the object.** When a monk converts a
  unit, it is the same object that changes owner: `unit.Owner` and
  `unit.IsMine` start reflecting the new owner.
- **The server decides what is allowed.** Every action returns a
  `CommandResult` (`Ok`, `Code`, `Detail`). Being refused is normal: blocked
  spot, not enough wood, target out of sight. Ordering a unit that isn't
  yours returns `NotOwner`.
  - To treat a refusal as an error, use
    `await villager.MoveAsync(p).EnsureOk();`, which throws
    `CommandRefusedException`.
- **Waiting:**
  - `game.NextUpdateAsync()` waits for the next update;
  - `game.WaitUntilAsync(() => condition, timeout)` waits for a condition;
  - `building.WaitUntilFinishedAsync()` and `unit.WaitUntilIdleAsync()` wait
    for the object.
- **Events:** `game.Updated`, `game.Converted`, `game.PlayerDefeated`,
  `game.PlayerConnectionChanged`, `game.LobbyChanged` and `game.GameOver`.
  - They run on the network thread: don't block inside them (no `.Result`
    or `Thread.Sleep`).
- **Thread safe.** You can read the objects from any thread.

## Objects and actions

### `Game` — the match

| | |
|---|---|
| `Game.JoinAsync(host, port, name, team)` | Joins as a player. `team`: 1, 2 or 0 (don't care). Throws `RejectedException` if the server refuses. |
| `Game.WatchAsync(playerId, host, port)` | Joins as an observer: sees exactly what the player sees and can't give orders. The server needs `--allow-observers`. |
| `WaitStartAsync()` | Waits for the lobby to fill and for the first update. |
| `Me`, `Players`, `Allies`, `Enemies`, `Gaia`, `PlayerById(id)` | The players. |
| `Map` | The map, as your team knows it. |
| `Objects`, `KnownObjects`, `ObjectsOf<T>()`, `VisibleEnemies`, `Resources(kind)`, `Find(id)` | What the team sees or remembers. |
| `Time`, `UpdateNumber`, `PingMs`, `IsStarted`, `IsOver`, `WinningTeam`, `Won` | Match state. |
| `NextUpdateAsync()`, `WaitUntilAsync(condition)` | Waiting. |
| `ResignAsync()`, `Leave()` / `Dispose()` | Resign or leave. Leaving counts as resigning. |

### `Player` and `Me` — the players

`Player` has `Id`, `Name`, `Team`, `Color`, `CivilizationId`, `IsAlive`,
`IsConnected`, `IsMe`, `IsAlly`, `IsEnemy` and `IsGaia`. `Objects`, `Units`
and `Buildings` only have what your team can see of them.

`Me` is your player, and also has:

| | |
|---|---|
| `Resources` (`Food`, `Wood`, `Gold`, `Stone`) | Stockpile. |
| `Population`, `PopulationCap`, `FreePopulation` | Population. |
| `Age`, `Researched`, `HasResearched(tech)` | Age and research. |
| `Villagers`, `IdleVillagers`, `Monks`, `Military`, `Livestock` | Units by kind. `Livestock` is the sheep and turkeys, which start out as yours. |
| `TownCenter`, `TownCenters`, `Houses`, `Buildings`, `Units` | Buildings and units. |
| `ResignAsync()` | Resign. |

### `GameObject` — anything on the map

| Member | What it gives |
|---|---|
| `Id`, `Type`, `Owner` | Identity and owner. |
| `Position`, `Elevation`, `Angle` | Where it is. |
| `Hp`, `MaxHp`, `Health` | Health. |
| `IsMine`, `IsAlly`, `IsEnemy`, `IsGaia` | Whose it is. |
| `IsVisible`, `IsGone`, `IsDying` | State. |
| `DistanceTo(...)` | Distance to a position or another object. |
| **`DeleteAsync()`** | Kills the unit or destroys the building (your own only). |

### `Unit : GameObject` — anything that moves

Properties: `Activity`, `IsIdle`, `Stance`, `Target`, `Carrying`,
`CarryAmount`, `IsGarrisoned` and `GarrisonedIn`.

| Action | |
|---|---|
| `MoveAsync(position)` | Walks there. |
| `StopAsync()` | Stops. |
| `AttackAsync(target)` | Attacks an enemy in sight. |
| `InteractAsync(target)` | Right click: the server picks the action from the target (attack, gather, build, garrison, convert). |
| `GarrisonAsync(building)` | Goes into one of your team's buildings. |
| `SetStanceAsync(stance)` | Changes the stance: `Aggressive`, `Defensive`, `StandGround` or `NoAttack`. |
| `WaitUntilIdleAsync()` | Waits until the unit is idle. |

### `Villager : Unit`

Properties: `IsCarrying`, `IsBuilding` and `IsGathering`.

| Action | |
|---|---|
| `BuildAsync(UnitType, position)` | Places the foundation, pays for it and starts building. `BuildResult.Foundation` is the new `Building`. |
| `HelpBuildAsync(building)` | Helps on one of your foundations. |
| `RepairAsync(building)` | Repairs one of your buildings. |
| `GatherAsync(source)` | Gathers from a tree, mine, bush, an animal in sight or your own livestock. |

### `Monk : Unit`

Property: `IsConverting`.

| Action | |
|---|---|
| `ConvertAsync(unit)` | Converts an enemy unit up to 9 tiles away. It can convert from 4 s on and is certain to convert at 10 s. Afterwards the monk rests for 60 s (`CantConvert`). |

### `Building : GameObject`

Properties:
- construction: `Progress`, `IsFinished` and `IsUnderConstruction`;
- production: `QueueLength`, `IsProducing`, `Training`, `Researching` and
  `ProductionProgress`;
- `GarrisonedUnits`.

| Action | |
|---|---|
| `TrainAsync(UnitType, count)` | Trains 1 to 20 units. |
| `ResearchAsync(Technology)` | Researches. |
| `SetGatherPointAsync(position)` | Sets where the units that come out of it go. |
| `UngarrisonAsync(units?)` | Releases the given units, or all of them. |
| `WaitUntilFinishedAsync(onProgress)` | Waits for construction to finish. Returns `false` if the building was destroyed. |

### `TownCenter : Building`

| Action | |
|---|---|
| `TrainVillagersAsync(count)` | Trains villagers. |
| `ResearchLoomAsync()` | Researches Loom. |
| `AdvanceAgeAsync()` | Researches the next age. |

### `Resource : GameObject` — Gaia's things

`Kind` (`Food`, `Wood`, `Gold`, `Stone`, or `None` for types the library
doesn't know) and `IsAnimal`.

### `UnitGroup<T>` — several units in one order

```csharp
UnitGroup<Unit> army = me.Military.ToGroup();
await army.SetStanceAsync(Stance.Defensive);
await army.AttackAsync(game.VisibleEnemies.ClosestTo(army.Center)!);

UnitGroup<Villager> idle = me.IdleVillagers.ToGroup();
await idle.GatherAsync(game.Resources(ResourceKind.Wood).ClosestTo(me.TownCenter!)!);
```

| For | Actions |
|---|---|
| Any group | `MoveAsync`, `StopAsync`, `AttackAsync`, `InteractAsync`, `GarrisonAsync`, `SetStanceAsync`, `DeleteAsync`. |
| Group of villagers | `BuildAsync`, `HelpBuildAsync`, `GatherAsync`. |

There are also handy extensions for any collection of objects:
- `ClosestTo(position or object)`;
- `Within(center, radius)`;
- `OfUnitType(UnitType)`.

### `Map`

| | |
|---|---|
| `Columns`, `Rows`, `Center`, `Contains(...)` | Map size. |
| `VisibilityAt(...)`, `IsVisible(pos)`, `IsExplored(pos)`, `ExploredFraction` | What the team sees or has seen. |
| `TileAt(x, y)` | Visibility and terrain of the tile. The terrain is `null` until the tile has been explored. |
| `SpotsAround(center, minRadius, maxRadius, awayFrom)` | Spots the team sees right now, in rings around a point: candidates for `BuildAsync`. |

### Known types

**`UnitType`** (any id works, e.g. `new UnitType(4)`):

| Group | Types |
|---|---|
| Units | `VillagerMale`, `VillagerFemale`, `Monk`, `Militia`, `EagleScout`, `ScoutCavalry` |
| Buildings | `TownCenter`, `House`, `Barracks`, `Mill`, `LumberCamp`, `MiningCamp`, `Farm`, `Dock` |
| Gaia | `GoldMine`, `StoneMine`, `ForageBush`, `Sheep`, `Turkey`, `Deer`, `Boar`, `OakTree`, `ForestTree` |

`UnitType` also has `IsVillager`, `IsTownCenter`, `IsMonk`, `IsAnimal` and
`ResourceKind`. The villager changes type depending on its task (builder,
lumberjack...), and `IsVillager` covers all those types.

**`Technology`:** `Loom`, `FeudalAge`, `CastleAge`, `ImperialAge`,
`Wheelbarrow` and `HandCart`.
