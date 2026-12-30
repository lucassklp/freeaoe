How freeaoe is organized
========================

**English** | [Português](ARCHITECTURE.pt-BR.md)

A short tour of the code: what the main classes do, and which classes are
behind each thing you see in the game. It is meant for someone opening the
code for the first time. For the network protocol, see
[net-api.md](net-api.md).

The big picture
---------------

freeaoe does not ship any game content. It reads the files of an installed
Age of Empires II:

- **the `.dat` file**, the game's rules: every unit, building, tech and
  civilization, with its numbers (hit points, speed, cost, range, ...);
- **the `.drs` archives**, the graphics (SLP sprites), palettes and sounds;
- **the language files**, the names and texts.

The `.dat` file is read by the bundled **genieutils** library
(`src/extern/genieutils`). Its types are in the `genie::` namespace, for
example `genie::Unit` (the description of a *kind* of unit) and
`genie::Tech`. freeaoe's own classes hold the *live* game: one `Unit` object
for each unit on the map, pointing to the `genie::Unit` that describes its
kind.

A frame of the game goes like this:

```
main()  ─►  Engine::start()  (the window and the game loop)
              │
              ├─ input ─────► UnitManager (selection, orders) / ActionPanel / Minimap
              │
              ├─ update ────► GameState::update()
              │                 └─ UnitManager::update()
              │                      ├─ each Unit::update()
              │                      │    └─ its current action: ActionMove, ActionAttack, ...
              │                      ├─ each Missile::update()
              │                      └─ corpses, smoke, ...
              │
              └─ draw ──────► MapRenderer (terrain, fog), UnitsRenderer (units),
                              ActionPanel, UnitInfoPanel, Minimap (the UI)
```

Where things are
----------------

| Folder | What is in it |
|---|---|
| `src/main.cpp`, `src/Engine.*` | Start-up, the window and the game loop |
| `src/mechanics/` | The game itself: map, units, buildings, players, rules |
| `src/mechanics/pathfinding/` | How units find their way |
| `src/actions/` | What a unit is doing: walking, attacking, building, ... |
| `src/render/` | Drawing: camera, terrain, units |
| `src/resource/` | Reading the game files: data, graphics, texts |
| `src/ui/` | Menus, the action panel, the minimap, the unit info |
| `src/audio/` | Sounds and music |
| `src/net/` | Network matches: server, client, protocol, match log |
| `src/ai/` | A parser for the game's AI scripts (only used by `ai-test` for now) |
| `src/global/` | Settings and the game-wide event system |
| `src/core/` | Small helpers: positions, logging, signals, constants |
| `src/debug/` | The sample games (`--game-sample=arena`, `arabia`, `duel`, ...) |
| `src/editor/` | The beginnings of a map editor |
| `src/test/` | `net-test`, `path-test`, `ai-test` |
| `src/tools/` | `mapgen` (map generator) and `resgen` (embeds resources in the binary) |

The main classes
----------------

### Starting and running

| Class | What it does |
|---|---|
| `Engine` | Opens the window, runs the loop (input, update, draw) and owns the UI pieces. Also handles the keys that are not orders: arrows move the camera, G shows the grid, Tab switches the player you control in a local game. |
| `StateManager` | Keeps the active `GameState`. |
| `GameState` | One match: the `Map`, the `UnitManager`, the players and an optional `ScenarioController`. It sets the match up (from a scenario, a sample game or a generated map) and decides when a team has won. |
| `ISampleGame`, `SampleGameFactory` | The built-in test games chosen with `--game-sample`. `GeneratedMapGame` generates `arabia` and `arena` maps. |
| `Config` | The command line options and settings. |
| `EventManager`, `EventListener` | Game-wide events (a unit was created, a research finished, a tile became visible, ...). Classes that care inherit `EventListener`. |

### The world

| Class | What it does |
|---|---|
| `Map` | The terrain grid (`MapTile`: terrain type, elevation, slopes), the list of entities on each tile, and the `PassabilityGrid` used to find paths. |
| `Entity` | Anything with a position that can be drawn. Has a `GraphicRender` that draws it. |
| `StaticEntity`, `DecayingEntity` | Things that don't act: corpses, rubble, smoke trails. |
| `DopplegangerEntity` | A building you saw earlier and that now sits under the fog: you see this "ghost", not the real building. |
| `Unit` | One unit or building on the map: owner, hit points, carried resources, line of sight, and what it is doing (`actions`). `data()` returns its `genie::Unit`, its kind. |
| `Unit::Annex` | Extra parts of a unit that are units themselves: the door and posts of a gate, the parts of a town center. |
| `Building` | A `Unit` that can train units and research techs (a queue of `Product`s), hold garrisoned units, and open or close if it is a gate. |
| `Farm` | A `Building` that is gathered from. It is drawn as farm terrain, which changes while it is built and when its food runs out. |
| `Missile` | Something flying: an arrow, a mangonel stone. It follows an arc and damages what it hits. |
| `UnitManager` | Owns every unit, missile and decaying entity, and updates them. It also turns the human player's clicks into orders: selection, right-click, placing buildings, training and research. |
| `UnitFactory` | Creates a `Unit` (or `Building`, `Farm`) for a unit id, with its annexes and starting actions. |
| `Formation` | One group order of soldiers moving together: where each one stands (Line, Box, Staggered or Flank, melee in front, ranged behind, monks and siege at the back), forming up where they are, and marching at the speed of the slowest of them. The `UnitManager` makes one when two or more soldiers are moved together, and updates it before the units. |
| `IUnitCommandSink` | When set on the `UnitManager` (in a network client), the orders go to the server instead of changing the game here. |
| `ScenarioController` | Runs a scenario's triggers (conditions and effects). |

### Players

| Class | What it does |
|---|---|
| `Player` | A player: resources, population, age, the techs researched, diplomacy, and its `VisibilityMap`. |
| `Civilization` | The unit and tech data of the player's civilization: a copy of the `genie::Unit`s that upgrades change. For example, Fortified Wall replaces the gate's data with that of the fortified gate. |
| `VisibilityMap` | For each tile: unexplored, explored (fog), or visible. Units add and remove themselves as viewers as they move. |
| `AiPlayer`, `AiScript`, `ScriptLoader` | Parse the `.per` AI scripts of the original game. Not connected to the game yet. |

### Actions (what a unit is doing)

A unit's orders come from its kind's **tasks**: the list in the `.dat`
file of what units of that kind can do ("attack units of the enemy",
"gather from trees", "build", ...). A `Task` wraps one of them. When
you right-click, `UnitActionHandler::findTaskWithTarget` picks the task
that fits the target, and `IAction::assignTask` creates the action for it.

| Class | What it does |
|---|---|
| `UnitActionHandler` | Lives in every unit (`unit->actions`): the tasks it can do, the current action and the queue of next ones, and the tasks it starts by itself (attacking enemies that come close). |
| `IAction` | Base of all actions. `update(time)` advances it and says whether it is still going, finished or failed. |
| `ActionMove` | Walks to a spot or a unit along a path, goes around units in the way, and stops in range when that is enough (for attacks). |
| `ActionAttack` | Gets in range (with an `ActionMove`), turns, and attacks after each reload: fires `Missile`s, or deals the damage directly in melee. |
| `ActionGather`, `ActionBuild`, `ActionGarrison`, `ActionConvert`, `ActionFly` | Gathering and carrying resources home, building, entering a building or a ship, a monk's conversion, and birds flying around. |

### Finding the way (`src/mechanics/pathfinding/`)

| Class | What it does |
|---|---|
| `PassabilityGrid` | Where the solid things are (buildings, trees, mines, cliffs), in cells of a third of a tile, with the distance from each cell to the closest obstacle. Gates are kept apart: only their owner walks through. |
| `GridAStar` | The A* search on that grid, with a node limit so a search always gives the same result. |
| `HierarchicalGraph` | HPA*: the map in clusters of 16×16 tiles, for long paths. There is one graph per kind of ground and unit size, built when the game loads. |
| `FlowField` | One field of directions shared by a group of 8 or more units sent to the same spot. |
| `PathfindingService` | Runs the searches on 2 background threads. A path asked for in one update is delivered exactly 2 updates later, so it is the same on any computer. |

### Drawing, data and screen

| Class | What it does |
|---|---|
| `Camera` | Which part of the map is on screen. |
| `MapRenderer` | Draws the terrain, the blending between terrains and the fog. |
| `UnitsRenderer` | Draws the units in the right order (the ones further back first) and the selection outlines. |
| `GraphicRender` | Draws one entity: its sprite, the angle it faces, the animation frame and the parts of the graphic ("deltas", e.g. the flags on a gate). |
| `IRenderTarget`, `SfmlRenderTarget` | The drawing surface, implemented with SFML. |
| `DataManager` | The `.dat` file: units, techs, graphics data, terrains, civilizations. |
| `AssetManager`, `Sprite`, `TerrainSprite` | Graphics from the `.drs` files, decoded into images. |
| `LanguageManager` | Names and texts. |
| `ActionPanel` | The bottom-left buttons: what the selected units can build, train, research or do. |
| `UnitInfoPanel` | The information about the selected unit. |
| `Minimap`, `HomeScreen`, `HistoryScreen`, `Dialog` | The minimap, the main menu, the history screen and the in-game menu. |
| `AudioPlayer` | Plays the sounds and music. |

### Network matches (`src/net/`)

| Class | What it does |
|---|---|
| `NetServer` | Runs the match: simulates the game, takes commands from the players and sends each player only what its team can see. The window shows a spectator view. |
| `NetClient` | The game as a player of a network match: it shows what the server sends and sends the UI's orders to the server. |
| `CommandExecutor` | Checks each command (is the unit yours? can it do that?) and carries it out. |
| `SnapshotBuilder`, `TeamVision` | Build what one team sees. |
| `ReliableChannel`, `NetProtocol` | The messages and how they are sent over UDP. |
| `ActionLog` | The match log (`logs/match-*.jsonl`). |

How the game's things map to the code
-------------------------------------

| In the game | In the code |
|---|---|
| **Villager, soldier, ship, monk** | A `Unit` whose `data()` is a `genie::Unit` of that kind. What it can do is in its tasks, and what it is doing is in `unit->actions`. |
| **House, barracks, town center** | A `Building` (a `Unit`). The town center's extra parts are annexes. Under construction, the building is not yet complete (`creationProgress() < 1`) and villagers work on it with `ActionBuild`. |
| **Wall** | A `Building` that blocks movement: a footprint in the `PassabilityGrid`. |
| **Gate** | A `Building` with annexes: two solid posts and a door. The door is passable only for the owner, and `Building::updateGate` opens it when the owner's units come close and closes it afterwards. |
| **Farm** | A `Farm`, gathered from like a resource. |
| **Tree, gold, stone, berries** | Gaia `Unit`s (player 0) that hold resources. Villagers gather from them with `ActionGather` and take the resources to a drop site. |
| **Sheep, and other gaia units that can change sides** | Gaia `Unit`s with "get converted": they join whoever comes close. |
| **Arrow, mangonel stone** | A `Missile`, created by `ActionAttack` and managed by the `UnitManager`. |
| **Corpse, rubble** | A `DecayingEntity`, which disappears after a while. |
| **A building seen earlier, now under the fog** | A `DopplegangerEntity`. |
| **Player, civilization, age** | `Player` and its `Civilization`. Reaching an age or researching a tech (`Player::applyResearch`) changes resources and unit data. |
| **Fog of war** | Each player's `VisibilityMap`. In network matches, `TeamVision` combines the teammates' maps. |
| **The units' paths** | `ActionMove` asks the `PathfindingService`, which uses the `PassabilityGrid`, `GridAStar`, `HierarchicalGraph` and `FlowField`. |
| **Formations** (the Line, Box, Staggered and Flank buttons) | A `Formation`. Each unit remembers its own (`Unit::formation`, Line by default); the buttons in `ActionPanel` call `UnitManager::setFormation`. |
| **Scenario triggers** | `ScenarioController`. |

Four examples, step by step
---------------------------

**Right-clicking an enemy with archers selected**

1. `Engine` gets the click and passes it to `UnitManager::onRightClick`.
2. For each archer, `UnitActionHandler::findTaskWithTarget` finds the
   "attack" task, and `IAction::assignTask` creates an `ActionAttack`.
3. Out of range, `ActionAttack` puts an `ActionMove` in front of itself.
   The move asks `PathfindingService` for a path and stops once in range.
4. In range, `ActionAttack` turns the archer and, after each reload,
   creates a `Missile`.
5. The `Missile` flies and calls `Unit::receiveAttack` on the target. When
   the hit points run out, `Unit::kill` frees the target's space on the map
   and starts the dying animation. Then the `UnitManager` replaces the dead
   unit with a corpse (`UnitFactory::createCorpseFor`).

**Moving an army**

1. A right-click on the ground with soldiers selected calls
   `UnitManager::moveUnitsTo`. The soldiers (two or more of them) go in a
   `Formation`, in the formation of the first of them; villagers and ships
   spread out around the target as before.
2. `Formation::create` puts them in ranks with `Formation::layout`, turned
   towards the target, and sends each one to its place around the middle of
   the group: they form up.
3. When everyone is in place (or after a few seconds), each one gets an
   `ActionMove` to its place at the target, no faster than the slowest of
   them (`ActionMove::setSpeedLimit`). On the way, `Formation::update` slows
   the ones ahead down and lets the ones behind catch up, so the group keeps
   its shape.
4. A unit given another order, or that starts a fight on its own, leaves the
   formation; the others go on.

**Training a villager**

1. The button in `ActionPanel` calls `UnitManager::enqueueProduceUnit`,
   which passes the order to `Building::enqueueProduceUnit`. The building
   takes the cost from the `Player` and adds the villager to its queue. (In
   a network client, the order goes to the server instead.)
2. `Building::update` counts the training time. When it is done,
   `UnitFactory` creates the `Unit` and `UnitManager::add` places it next
   to the building (or walking to the gather point).

**Building a house**

1. The button calls `UnitManager::startPlaceBuilding`. The house follows
   the mouse until you click a free spot.
2. A `Building` is created unfinished. Each selected villager gets an
   `ActionMove` to walk there, then an `ActionBuild` that raises the
   building bit by bit.
3. The population space comes from the house's data (its
   `ResourceStorages`), which `Player::addUnit` adds to the player.
