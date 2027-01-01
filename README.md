freeaoe — network matches for bots and AIs
==========================================

**English** | [Português](README.pt-BR.md)

[![screenshot](/doc/screenshot-small.png)](/doc/screenshot.png)

This repository is a fork of [freeaoe](https://github.com/sandsmark/freeaoe),
a free engine that runs Age of Empires II from the original data files. The
fork adds a **network match server (UDP)** built so that programs — bots, AI
agents, test scripts — can play full matches against each other, or against
people, without touching the graphical interface.

Purpose
-------

A reproducible arena for writing and comparing real-time strategy AIs:

- **Authoritative server.** Only the server simulates the game. Each client
  sends commands ("move these units", "build a house here", "train a
  villager") and receives snapshots of what its player can see.
- **No vision cheating.** The server never sends what is under the fog of
  war; vision is shared only within a team.
- **NxN matches**, from 1v1 to 4v4, on generated maps (`arabia`, `arena`)
  with a fixed seed, or on a small duel map (`duel`).
- **Any language.** The protocol is documented byte by byte in
  [doc/net-api.md](doc/net-api.md); all you need is to send UDP
  datagrams. Ready-made libraries exist for Python and C#.
- **Observers and logs.** A window can watch the match through a player's
  eyes, and the server writes a log of every match for later analysis.

The regular freeaoe window is just another client of the same protocol, so
people and bots can play in the same match.

### What changed compared to the original freeaoe

- `src/net/`: UDP server and client, protocol, reliable channel, snapshots
  built from each team's vision, command validation and execution, match log.
  Replaces the old local client/server code, which was not used.
- `src/debug/GeneratedMapGame.*` and `DuelGameSample.*`: generated maps for
  network matches.
- `src/actions/ActionConvert.*`: unit conversion by monks.
- `src/tools/mapgen/`: generates a map and saves a preview image, without
  starting the game.
- `src/mechanics/pathfinding/`: pathfinding. A grid of 16 px cells with
  the distance to the nearest obstacle, A* over it, a hierarchical graph
  (HPA*) for when A* gives up, flow fields for groups of 8 or more units, and
  the threads that search. A path is taken a fixed number of updates after
  it is asked for, so a match plays out the same on any computer.
- `src/test/net-test.cpp`: tests for the protocol, team vision, command
  validation, conversion and the victory condition.
- `src/test/path-test.cpp`: tests and timings for the pathfinding.
- `tools/netclient/`: client libraries in Python and C#, example bots and a
  demo script.

Game data (not included)
------------------------

**This repository contains no files from the original game** — no graphics,
sounds, text or data. You need your own. The files from an installation of
Age of Empires II: The Conquerors work, as do those from the trial (demo)
version, which is available on
[Archive.org](https://archive.org/details/AgeOfEmpiresIiTheConquerorsDemo).

Keep the data outside the repository, or in a `gamedata/` or `data/` folder at
the root, which `.gitignore` already ignores.

Dependencies
------------

- A modern C++ compiler (GCC or Clang)
- CMake
- [SFML](https://www.sfml-dev.org/) 2.x, with the `system`, `window`,
  `graphics` and `network` modules (tested with 2.6)
- For the example bots: Python 3 (standard library only) and/or the
  [.NET 10 SDK](https://dotnet.microsoft.com/)

On Fedora: `sudo dnf install gcc-c++ cmake SFML-devel`.
On Debian/Ubuntu: `sudo apt install g++ cmake libsfml-dev`.

Building
--------

```sh
git clone --recurse-submodules https://github.com/lucassklp/freeaoe.git
cd freeaoe
mkdir build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTS=ON
make -j$(nproc)
```

This produces, in `build/`:

| Executable | What it is |
|---|---|
| `freeaoe` | The game: normal mode, server (`--server`) or client (`--connect`). |
| `mapgen` | Generates a map and saves an image of it. |
| `net-test` | Tests for the network code (only with `-DBUILD_TESTS=ON`). |
| `path-test` | Tests for the pathfinding, needs the game data (only with `-DBUILD_TESTS=ON`). |

Running
-------

On the first run, tell it where the game data is. The path is saved in the
configuration, so you don't need to repeat it:

```sh
./build/freeaoe --game-path=/path/to/aoc
```

Without `--game-path`, freeaoe looks up the installation in the Windows
registry (or Wine's, on Linux, respecting `WINEPREFIX`) and, if it can't find
it, opens a dialog for you to pick the folder.

### Single player

```sh
./build/freeaoe --single-player                 # simple test map
./build/freeaoe --game-sample=arabia            # generated map
./build/freeaoe --scenario-file=file.scx        # a scenario
```

In a local game, Tab switches which player you control (the fog, the
resources and the action panel follow), so you can give orders to both sides.

Double-click a unit to select every unit of the same type and owner on
screen. For villagers, that means all villagers, whatever they are working on.

### Network match

1. Start the server. Its window is the spectator view (F1 to F8: each
   player's view; F9/F10: each team's view; F11: everything, no fog):

   ```sh
   ./build/freeaoe --server --team-size=1 --game-sample=arabia --port=27015
   ```

   The match starts when all 2N slots (`--team-size=N`) are taken.

2. Connect the players — people, through the freeaoe window:

   ```sh
   ./build/freeaoe --connect=127.0.0.1:27015 --player-name=Ana --team=1
   ```

   or bots, through the libraries in `tools/netclient/`:

   ```sh
   python3 tools/netclient/python/basic_controls.py --port 27015 --name Bot --team 2
   dotnet run --project tools/netclient/csharp/BasicControls -- --port 27015 --name Bot --team 2
   ```

3. To watch through a player's eyes, start the server with
   `--allow-observers` and connect a window with `--watch=<player id>`.

Useful server options:

| Option | What it does |
|---|---|
| `--team-size=N` | Players per team, 1 to 4 (default 1). |
| `--game-sample=arabia\|arena\|duel` | The match's map. |
| `--map-seed=N` | Seed of the generated map, to replay the same match. |
| `--map-size=N` | Map size in tiles (default 168). |
| `--allow-observers` | Accept `--watch` clients. |
| `--log-dir=DIR` | Where to write the match log (default `logs/`). |
| `--fast-test` | Testing only: lots of resources, instant buildings, 5 second ages. |
| `--test-army` | Testing only: start in the Imperial Age with one of every land unit. |
| `--all-techs` | Testing only: every player starts with every technology of its civilization researched. |
| `--path-threads=N` | Threads that search for paths, 0 searches on the main thread (default 2). |

`./build/freeaoe --help` lists every option.

### Demo: C# bot vs. Python bot

```sh
tools/netclient/run_demo.sh --game-sample=arabia
```

Starts a 1v1 server, the two example bots and an observer window for each
player, and shows the match log in the terminal. Needs Python 3 and the
.NET 10 SDK. `Ctrl+C` stops everything.

### Tests

```sh
./build/net-test                  # protocol only, no game data
./build/net-test /path/to/aoc     # everything, including the tests that use the game
./build/path-test /path/to/aoc    # pathfinding
```

Writing a bot
-------------

- **Python:** [tools/netclient/python/aoe_client.py](tools/netclient/python/aoe_client.py),
  with the example [basic_controls.py](tools/netclient/python/basic_controls.py).
- **C#:** the library in [tools/netclient/csharp/](tools/netclient/csharp/README.md),
  which models the match as objects (`villager.BuildAsync(...)`,
  `townCenter.TrainVillagersAsync()`, `monk.ConvertAsync(...)`).
- **Another language:** the full protocol, with a minimal client that uses
  only a UDP socket, is in [doc/net-api.md](doc/net-api.md).

How the code is organized
-------------------------

[doc/ARCHITECTURE.md](doc/ARCHITECTURE.md) explains the main classes, what
each one does, and which classes are behind each thing in the game
(villagers, buildings, gates, arrows, the fog, ...).

Legal
-----

This project is in no way affiliated with Microsoft or with the owners of any
trademarks that appear here; the names are mentioned only to indicate the
project's purpose. No copyrighted works, nor works derived from them, are
distributed here, except works with a free license that permits
distribution. See the original author's full legal note in the
[freeaoe README](https://github.com/sandsmark/freeaoe#legal).

The code is distributed under the GPL, version 3 — see [COPYING](COPYING).

Credits
-------

The engine is [freeaoe](https://github.com/sandsmark/freeaoe), by Martin
Sandsmark and contributors. It uses [genieutils](https://github.com/sandsmark/genieutils)
to read the game's data files directly, without conversion.
