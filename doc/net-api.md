# freeaoe network API — UDP protocol

**English** | [Português](net-api.pt-BR.md)

This document describes the protocol the freeaoe server speaks on the
network. It is enough to write a client (bot, AI, tool) in **any language
that can send UDP datagrams**. It covers:
- how to build each packet, byte by byte;
- the value of each field;
- the order of the messages;
- the resend rules.

The source of truth is [src/net/NetProtocol.h](../src/net/NetProtocol.h).
Python and C# have ready-made libraries, listed in the [appendix](#appendix-ready-made-libraries).

Contents:
1. [Model](#1-model)
2. [Starting the server](#2-starting-the-server)
3. [Transport and data types](#3-transport-and-data-types)
4. [Header](#4-header)
5. [Message types](#5-message-types)
6. [Reliable channel](#6-reliable-channel)
7. [Connection lifecycle](#7-connection-lifecycle)
8. [Client messages](#8-messages-from-the-client-to-the-server)
9. [Server messages](#9-messages-from-the-server-to-the-client)
10. [Snapshot](#10-snapshot)
11. [Commands](#11-commands)
12. [Value tables](#12-value-tables)
13. [Observers](#13-observers)
14. [Match log](#14-match-log)
15. [Minimal client](#15-minimal-client-udp-socket-only)

---

## 1. Model

- **Authoritative server.** Only the server simulates the game. The client
  sends **commands** ("move units 10 and 14 to (60, 30)") and receives
  **snapshots**, that is, periodic pictures of what the player can see.
- **NxN matches, with N from 1 to 4.** There are two teams of N players, and
  player ids are fixed per team:

  | Id | Who |
  |---|---|
  | `0` | Gaia: nature, animals and resources. |
  | `1 .. N` | Team 1. |
  | `N+1 .. 2N` | Team 2. |

- **Map.** By default it is split in half: team 1 starts in one half and
  team 2 in the other.
- **Each player commands only their own units.** That includes allies'
  units: you can't command those either.
- **Ownership is checked when the command is executed.** A unit converted by
  a monk passes to the monk's owner, and the previous owner gets `not_owner`
  on the next command for it.
- **Vision is shared by the team.** The server never sends what is under the
  fog:
  - enemy and Gaia units are only sent on tiles the team can see;
  - terrain is only sent for explored tiles;
  - resources, production queue and target are only sent for your own units.
- **There is no "select" in the protocol.** Selecting a unit means picking
  its id from the snapshot. Every command carries the list of ids that should
  execute it.
- **The game window and the API use the same protocol.** The freeaoe window
  (`--connect`) is just another client.

---

## 2. Starting the server

The path to the game data is stored in the configuration. If it isn't yet,
pass `--game-path=/path/aoc` once.

```sh
./build/freeaoe --server --team-size=1 --game-sample=arabia --port=27015
```

| Option | Default | What it does |
|---|---|---|
| `--server` | | Hosts the match. The window becomes a spectator. |
| `--port=N` | `27015` | UDP port. |
| `--team-size=N` | `1` | Players per team, 1 to 4. The match starts when all 2N slots are taken. |
| `--game-sample=arabia\|arena\|duel` | | Generated map. `duel` is a small map with monks. |
| `--map-seed=N` | random | Map seed. |
| `--allow-observers` | off | Accept observers (section 13). |
| `--log-dir=DIR` | `logs` | Log folder (section 14). |
| `--net-loss=P` | `0` | Testing only: drops P% of the received packets. |

In the spectator window:
- **F1 to F8:** each player's view;
- **F9 and F10:** team 1's and team 2's view;
- **F11:** everything, no fog.

A client with a window joins with
`./build/freeaoe --connect=127.0.0.1:27015 --player-name=Ana --team=1`.

---

## 3. Transport and data types

- **UDP.** Each message goes in one datagram. A datagram is a **24-byte
  header + payload**, at most **1200 bytes** in total.
- **Little endian** for every number.
- **No alignment or padding.** Fields are packed back to back, in table
  order.
- **Positions in tiles**, as `f32`. Tile `(x, y)` goes from `x` to `x+1`, and
  its center is `(x + 0.5, y + 0.5)`.
- **Angles in radians.**

| Type | Bytes | Description |
|---|---|---|
| `u8` | 1 | Unsigned integer. |
| `i8` | 1 | Signed integer. |
| `u16` | 2 | Unsigned integer, little endian. |
| `u32` | 4 | Unsigned integer, little endian. |
| `f32` | 4 | IEEE 754 single precision float, little endian. |
| `str` | 2 + n | `u16` with the number of **bytes**, then the UTF-8 bytes, no `\0`. |
| `list<T>` | 1, 2 or 4 + n×T | Counter (each table gives the counter's type) and the n elements. |

Examples:
- `f32` 59.0 = `00 00 6c 42`;
- `u32` 10 = `0a 00 00 00`;
- `str` "Ana" = `03 00 41 6e 61`.

---

## 4. Header

Every datagram, in both directions, starts with these 24 bytes:

| Offset | Type | Field | Value |
|---|---|---|---|
| 0 | u32 | `magic` | `0x454F4146`. As bytes: `46 41 4f 45` ("FAOE"). |
| 4 | u8 | `version` | `2` |
| 5 | u8 | `type` | Message type (section 5). |
| 6 | u16 | `reserved` | `0` |
| 8 | u32 | `token` | Session token, received in WELCOME. `0` before that. |
| 12 | u32 | `seq` | Sequence number, only on reliable messages. `0` on unreliable ones. |
| 16 | u32 | `ack` | Highest `seq` such that **all** reliable messages up to it have arrived. `0` if none. |
| 20 | u32 | `ackBits` | Bit `i` set: message `ack + 2 + i` has also arrived (out of order). May always be `0`. |

The payload, if any, starts at byte 24.

The server **silently drops**:
- datagrams with a wrong `magic` or `version`;
- datagrams with an unknown `token`;
- datagrams whose `token` came from another address or port. The exception
  is HELLO, which is used to reconnect.

---

## 5. Message types

| `type` | Name | Direction | Channel | Payload |
|---|---|---|---|---|
| 1 | HELLO | C → S | unreliable | [8.1](#81-hello-type--1) |
| 2 | COMMAND | C → S | **reliable** | [8.2](#82-command-type--2-reliable) |
| 3 | PING | C → S | unreliable | [8.3](#83-ping-type--3) |
| 4 | BYE | C → S | unreliable | empty |
| 5 | ACK | C ↔ S | unreliable | empty (header only) |
| 10 | WELCOME | S → C | unreliable | [9.1](#91-welcome-type--10) |
| 11 | REJECT | S → C | unreliable | [9.2](#92-reject-type--11) |
| 12 | LOBBY | S → C | **reliable** | [9.3](#93-lobby-type--12-reliable) |
| 13 | START | S → C | **reliable** | [9.4](#94-start-type--13-reliable) |
| 14 | SNAPSHOT_FRAGMENT | S → C | unreliable | [10](#10-snapshot) |
| 15 | TERRAIN | S → C | **reliable** | [9.5](#95-terrain-type--15-reliable) |
| 16 | CMD_RESULT | S → C | **reliable** | [9.6](#96-cmd_result-type--16-reliable) |
| 17 | EVENT | S → C | **reliable** | [9.7](#97-event-type--17-reliable) |
| 18 | GAME_OVER | S → C | **reliable** | [9.8](#98-game_over-type--18-reliable) |
| 19 | PONG | S → C | unreliable | [9.9](#99-pong-type--19) |

---

## 6. Reliable channel

Messages marked **reliable** arrive exactly once and in order. The protocol
guarantees this with sequence numbers and acknowledgements. Each direction
has its **own** numbering: the client's `seq` has nothing to do with the
server's.

### When sending a reliable message

1. Give it the next `seq`. The first reliable message of the session is `1`,
   then `2`, `3` and so on.
2. Build the datagram with that `seq` in the header and send it.
3. Keep the datagram in a pending list.
4. While it is pending, **resend the same datagram every 200 ms**, with the
   same `seq`. The `ack` and `ackBits` fields may be updated.
5. The message is acknowledged when **any** datagram arrives from the other
   side with `ack >= seq`, or with bit `seq - ack - 2` set in `ackBits`. It
   then leaves the pending list.

### When receiving a datagram

1. Read `ack` and `ackBits` and remove your acknowledged messages from the
   pending list. Do this on **every** datagram, unreliable ones included.
2. If `seq = 0`, the message is unreliable: process it and you're done.
3. If `seq ≠ 0`, it is reliable. Let `received` be the highest seq you have
   received in order:

   | Case | What to do |
   |---|---|
   | `seq <= received` | Duplicate: drop it, but acknowledge again. |
   | `seq == received + 1` | Process it. `received = seq`. Also process the ones stored that follow in sequence. |
   | `seq > received + 1` | Arrived out of order. Store it for later, or drop it: the server resends in 200 ms. |

4. Acknowledge. Every datagram you send carries `ack = received`. If you have
   nothing to send, send an **ACK** (type 5, header only) right after
   receiving reliable messages.

`ackBits` is optional for a simple client. Always sending `0` works; it only
causes a few extra resends when there is loss.

Example: the client has received messages 1 to 7 from the server, has not
received 8, and has received 9 and 11. The ACK is `ack = 7` and
`ackBits = 0b101`, because bit 0 stands for message 9 and bit 2 for 11:

```
46 41 4f 45  01  05  00 00  4d 3c 2b 1a  00 00 00 00  07 00 00 00  05 00 00 00
magic        ver ACK res.   token        seq=0        ack=7        ackBits=5
```

---

## 7. Connection lifecycle

```
client                                          server
  HELLO {name, kind, team}               ──▶
                                          ◀──   WELCOME {playerId, team, token, map}  or REJECT
                                          ◀──   LOBBY   (again on every join/leave)
                                          ◀──   START   (when all 2N slots are taken)
                                          ◀──   TERRAIN (tiles the team just explored)
                                          ◀──   SNAPSHOT_FRAGMENT ... (every 100 ms)
  COMMAND {commandId, ...}               ──▶
                                          ◀──   CMD_RESULT {commandId, code, detail}
                                          ◀──   EVENT (conversion, defeat, connection)
  PING {t}                               ──▶
                                          ◀──   PONG {t}
                                          ◀──   GAME_OVER {winning team}
  BYE                                    ──▶
```

| Rule | Value |
|---|---|
| Repeat HELLO until WELCOME or REJECT arrives | every 0.5 s |
| After WELCOME, every datagram carries the `token` in the header | |
| Send some datagram (PING will do) at least every | 1 s |
| The server considers the player disconnected after | 10 s without receiving anything |
| A disconnected player's units stay in the game; if they don't come back, they are counted as resigned after | 120 s |
| Snapshot interval | 100 ms |
| COMMAND before START | returns `not_running` |
| Order across channels | Snapshots don't go through the reliable queue, so the first one may arrive **before** START. Only the order within the reliable channel is guaranteed. |
| HELLO without a token after START | `REJECT game_started` |
| BYE | Leaves the match, which counts as resigning. |

### Reconnecting

Send a HELLO with the **old token** in the header's `token` field. It may come
from another address or port. The server then:
1. gives back the same slot;
2. **resets the reliable channel on both sides**: both start counting `seq`
   from 1 again;
3. resends WELCOME (with `running = 1`), START if the match has already
   started, and all the explored terrain.

More HELLOs with the token before the client has sent anything else only get
the WELCOME again: the server doesn't start over twice for the same
reconnection, so a late WELCOME can't leave the two sides counting differently.

On the client side, if the server goes silent for 3 s:
1. send a HELLO with the token every 1 s until a WELCOME arrives. Snapshots
   may come back before it: they don't count;
2. meanwhile **send nothing else** (no PING, ACK or COMMAND) and ignore every
   other message: they belong to a channel one of the two sides has dropped;
3. when the WELCOME arrives, reset the channel and carry on. A WELCOME that
   answers a HELLO **without** a token (sent twice while joining) doesn't
   reset anything.

---

## 8. Messages from the client to the server

Offsets are counted from the start of the **payload**, that is, from byte 24
of the datagram.

### 8.1 HELLO (type = 1)

| Offset | Type | Field | Values |
|---|---|---|---|
| 0 | str | `name` | Player name. |
| 2+n | u8 | `kind` | `0` window, `1` API (bot), `2` observer. |
| 3+n | u8 | `team` | `0` don't care (the server picks the team with fewer players), `1` or `2`. |
| 4+n | u8 | `watch` | **Only when `kind = 2`:** id of the player to observe. Otherwise, don't send this byte. |

Example: "Ana", bot, team 2 (31 bytes):

```
46 41 4f 45 01 01 00 00  00 00 00 00  00 00 00 00  00 00 00 00  00 00 00 00   header: type=1, token=0, seq=0
03 00 41 6e 61                                                                name = "Ana"
01                                                                            kind = 1 (API)
02                                                                            team = 2
```

### 8.2 COMMAND (type = 2, reliable)

All commands use the same layout. Fields a command doesn't use are sent as
`0`. The fields of each command are in [section 11](#11-commands).

| Offset | Type | Field | Description |
|---|---|---|---|
| 0 | u32 | `commandId` | Chosen by the client and returned in CMD_RESULT. Use a counter. |
| 4 | u8 | `type` | Command type (section 11). |
| 5 | u8 | `param` | STANCE: the stance. FORMATION: the formation. BUILD: the orientation (usually 0). |
| 6 | u16 | `typeId` | BUILD/TRAIN: unit type id. RESEARCH: research id. |
| 8 | u16 | `count` | TRAIN: how many units (1 to 20). |
| 10 | u32 | `target` | ACT_ON/GARRISON: target unit. TRAIN/RESEARCH/UNGARRISON: the building. |
| 14 | f32 | `x` | MOVE/BUILD: position in tiles. |
| 18 | f32 | `y` | |
| 22 | u16 | `unitCount` | How many units follow (up to 200). |
| 24 | u32 × n | `units` | Ids of the units that execute the command. |

Size: 24 + 4×n bytes of payload.

Example: BUILD a house (type 70) at (59, 29), with villager 10. It is the
first command (`commandId = 1`, `seq = 1`) and the client has already
received 3 messages from the server (`ack = 3`). Token `0x1A2B3C4D`, 52 bytes
in total:

```
46 41 4f 45 01 02 00 00  4d 3c 2b 1a  01 00 00 00  03 00 00 00  00 00 00 00   header: type=2, token, seq=1, ack=3
01 00 00 00                commandId = 1
03                         type = 3 (BUILD)
00                         param = 0 (orientation)
46 00                      typeId = 70 (house)
00 00                      count = 0
00 00 00 00                target = 0
00 00 6c 42                x = 59.0
00 00 e8 41                y = 29.0
01 00                      unitCount = 1
0a 00 00 00                units[0] = 10
```

### 8.3 PING (type = 3)

| Offset | Type | Field |
|---|---|---|
| 0 | u32 | `time`: any value, usually the client's clock in ms. It comes back unchanged in PONG, which gives the RTT. |

### 8.4 BYE (type = 4) and ACK (type = 5)

Both have an empty payload.

---

## 9. Messages from the server to the client

### 9.1 WELCOME (type = 10)

The answer to an accepted HELLO. Since one arrives for every HELLO, a repeated
WELCOME is normal.

| Offset | Type | Field | Description |
|---|---|---|---|
| 0 | u8 | `playerId` | Your player id. For an observer, the id of the observed player. |
| 1 | u8 | `team` | `1` or `2`. |
| 2 | u8 | `color` | Color index. |
| 3 | u8 | `teamSize` | N. |
| 4 | u32 | `token` | Put this value in the header of everything you send from now on. |
| 8 | u16 | `mapCols` | Map width in tiles. |
| 10 | u16 | `mapRows` | Map height in tiles. |
| 12 | u8 | `running` | `1` if the match is already in progress (reconnection). |

Example payload: player 2, team 2, color 2, 1v1, token `0x1A2B3C4D`, map
168×168:

```
02 02 02 01  4d 3c 2b 1a  a8 00  a8 00  00
```

### 9.2 REJECT (type = 11)

| Offset | Type | Field |
|---|---|---|
| 0 | u8 | `reason`: see [table 12.1](#121-reject-reasons). |
| 1 | str | `message`: human-readable text. |

### 9.3 LOBBY (type = 12, reliable)

| Type | Field |
|---|---|
| u8 | `teamSize` |
| u8 | `n`: players in the lobby. |
| n × | `u8 playerId`, `u8 team`, `u8 connected` (0/1), `u8 kind`, `str name` |

### 9.4 START (type = 13, reliable)

The match has started. Snapshots follow.

| Type | Field |
|---|---|
| u16 | `mapCols` |
| u16 | `mapRows` |
| u8 | `n` |
| n × | `u8 playerId`, `u8 team`, `u8 color`, `u16 civId`, `str name` |

### 9.5 TERRAIN (type = 15, reliable)

Carries the terrain of the tiles **your team just explored**. Each message
has up to 195 tiles; a tile that never arrived is unknown.

| Type | Field |
|---|---|
| u16 | `n` |
| n × | `u16 x`, `u16 y`, `u8 terrain` (terrain id in the `.dat`), `i8 elevation` |

### 9.6 CMD_RESULT (type = 16, reliable)

There is one CMD_RESULT for each COMMAND received.

| Offset | Type | Field | Description |
|---|---|---|---|
| 0 | u32 | `commandId` | The COMMAND's. |
| 4 | u8 | `code` | `0` = accepted. The other values are in [table 12.2](#122-result-codes-cmd_result). |
| 5 | u32 | `createdId` | Accepted BUILD: id of the foundation created. Otherwise `0`. |
| 9 | str | `detail` | Human-readable reason for the refusal, or empty. |

Example payloads:

```
01 00 00 00  00  0b 0a 00 00  00 00
commandId=1  ok  createdId=2571  detail=""

01 00 00 00  05  00 00 00 00  14 00 63 61 6e 27 74 20 70 6c 61 63 65 20 69 74 20 74 68 65 72 65
commandId=1  invalid_position    detail="can't place it there"
```

### 9.7 EVENT (type = 17, reliable)

| Offset | Type | Field |
|---|---|---|
| 0 | u8 | `type`: see [table 12.3](#123-events-event). |
| 1 | u32 | `a` |
| 5 | u32 | `b` |
| 9 | u32 | `c` |
| 13 | u32 | `d` |
| 17 | str | `text`: human-readable description. |

### 9.8 GAME_OVER (type = 18, reliable)

| Offset | Type | Field |
|---|---|---|
| 0 | u8 | `winningTeam`: `1` or `2`; `0` when nobody wins. |

### 9.9 PONG (type = 19)

| Offset | Type | Field |
|---|---|---|
| 0 | u32 | `time`: the same value as the PING. |

---

## 10. Snapshot

Every 100 ms the server builds a snapshot for each player, with only what
their team can see. A snapshot is larger than a datagram, so it is sent in
**fragments**.

### 10.1 SNAPSHOT_FRAGMENT (type = 14)

| Offset | Type | Field | Description |
|---|---|---|---|
| 0 | u32 | `id` | Snapshot number, always increasing. |
| 4 | u16 | `index` | Position of this piece, from `0` to `count-1`. |
| 6 | u16 | `count` | Total number of pieces. |
| 8 | bytes | `data` | The piece: the rest of the datagram, up to 1168 bytes. |

To assemble it:
1. Store the pieces by `index`.
2. When you have all `count` pieces of the same `id`, concatenate them in
   `index` order. The result is the snapshot (10.2).
3. If a **higher** `id` arrives before the current one is complete, drop the
   current one and start the new one.
4. Ignore pieces with an `id` lower than or equal to the last complete
   snapshot.

Snapshots are not resent. If one is lost, the next one arrives in 100 ms.

### 10.2 Snapshot contents

| Type | Field | Description |
|---|---|---|
| u32 | `number` | Same as the fragments' `id`. |
| u32 | `gameTime` | Milliseconds since the start of the match. |
| u8 | `playerId` | |
| f32 | `food` | Your resources. Allies' resources are not sent. |
| f32 | `wood` | |
| f32 | `gold` | |
| f32 | `stone` | |
| f32 | `popUsed` | Current population. |
| f32 | `popCap` | Population limit (houses). |
| u8 | `age` | Age: `0` Dark Age, `1` Feudal, `2` Castle, `3` Imperial. |
| u16 + n×u16 | `techs` | Ids of the completed research. |
| u8 + n×4 | `players` | For each player in the match: `u8 playerId`, `u8 team`, `u8 alive`, `u8 connected`. |
| u16 | `visCols` | Same as `mapCols`. |
| u16 | `visRows` | Same as `mapRows`. |
| u32 + n×3 | `visibility` | The team's visibility, RLE encoded (10.3). |
| u16 + n×unit | `units` | The units (10.4). |

### 10.3 Visibility (RLE)

Starts with `u32 runCount`. Then come `runCount` runs, each with a
`u8 value` and a `u16 length`.

To decode, expand the runs in order: the result has `visCols × visRows`
values, row by row, and tile `(x, y)` is at index `y * visCols + x`.

| Value | Meaning |
|---|---|
| `0` | Unexplored: the team has never seen it. |
| `1` | Explored: seen before, but now under the fog. |
| `2` | Visible now. |

Example: `02 00 00 00  00 05 00  02 03 00` is two runs, five `0` and three
`2`, which expand to `0 0 0 0 0 2 2 2`.

### 10.4 Unit

The first 49 bytes are always present. The next 14 are only present for
**your own** units, that is, when bit 0 of `flags` is set.

| Offset | Type | Field | Description |
|---|---|---|---|
| 0 | u32 | `id` | Unique unit id, never `0`. This is what goes in commands. |
| 4 | u16 | `typeId` | Unit type (table 12.10). |
| 6 | u8 | `owner` | Id of the owning player; `0` = Gaia. |
| 7 | u8 | `flags` | Bits from table 12.6. |
| 8 | f32 | `x` | Position in tiles. |
| 12 | f32 | `y` | |
| 16 | f32 | `z` | Height. |
| 20 | f32 | `angle` | In radians. |
| 24 | f32 | `hp` | |
| 28 | f32 | `maxHp` | |
| 32 | f32 | `progress` | 0 to 1: construction of a building or creation of the unit. A building is finished when it reaches 1. |
| 36 | u8 | `actionType` | Table 12.7. |
| 37 | u8 | `unitState` | Table 12.8. |
| 38 | u16 | `taskType` | Task type in the `.dat` (genie ActionType); `0` no task. |
| 40 | u8 | `carryType` | Resource being carried (table 12.9). |
| 41 | f32 | `carryAmount` | How much it is carrying. |
| 45 | u32 | `garrisonedIn` | Id of the building it is garrisoned in, or `0`. |
| | | | **Only for your own units (`flags & 1`):** |
| 49 | u8 | `stance` | Table 12.5. |
| 50 | u8 | `formation` | Table 12.11. `0` (Line) until a FORMATION changes it; only military units use it. |
| 51 | u8 | `queueLength` | Items in the production queue (buildings). |
| 52 | u16 | `producing` | Unit type or research being produced; `0xFFFF` = nothing. |
| 54 | u8 | `producingResearch` | `1` if `producing` is a research. |
| 55 | f32 | `productionProgress` | 0 to 1. |
| 59 | u32 | `targetId` | Current target, or `0`. |

Each unit takes 49 bytes, or 63 if it is your own.

### 10.5 Which units are sent

| Unit | When it is sent | Fields |
|---|---|---|
| Your own | Always. | All (63 bytes). |
| Ally's | Always. | The 49 visual bytes. |
| Enemy's or Gaia's | Only if it is on a tile the team can see. | The 49 visual bytes. |

Buildings and resources you have seen that are now under the fog are **not
sent** in the snapshot. Keep them on your side if you want to remember where
they are. When the tile becomes visible again (value 2) and the unit isn't
sent, it no longer exists.

---

## 11. Commands

Each command is a COMMAND (8.2) with these fields. Fields not listed in the
column are sent as `0`.

| `type` | Command | Fields used | What it does |
|---|---|---|---|
| 1 | MOVE | `units`, `x`, `y` | Moves the units to (x, y). On a building, sets the gather point. |
| 2 | ACT_ON | `units`, `target` | "Right click" on the target: the server picks the task (see below). |
| 3 | BUILD | `units`, `typeId`, `x`, `y`, `param` | Places the foundation at (x, y), pays for it and sends the builders. `createdId` = the foundation. |
| 4 | TRAIN | `target` = building, `typeId`, `count` | Queues `count` units in the building. |
| 5 | RESEARCH | `target` = building, `typeId` = research | Starts the research. |
| 6 | STOP | `units` | Cancels what the units are doing. |
| 7 | STANCE | `units`, `param` = stance | Changes the stance (table 12.5). |
| 8 | GARRISON | `units`, `target` = building | Garrisons in one of your team's buildings. |
| 9 | UNGARRISON | `target` = building, `units` (empty = all) | Takes units out of the building. |
| 10 | DELETE | `units` | Kills your own units. |
| 11 | RESIGN | (none) | Resigns from the match. |
| 12 | FORMATION | `units`, `param` = formation | Gives them the formation (table 12.11). Two or more military units re-form in it: where they stand, or, if they are marching together, on the way to the same spot. |

**ACT_ON picks the task from the target:**

| Target | Who executes it | Task |
|---|---|---|
| Enemy | Military | Attack. |
| Enemy or Gaia | Monk | Convert. See the rules below. |
| Resource (tree, mine, bush, animal) | Villager | Gather. |
| Foundation or damaged building of your own | Villager | Build or repair. |
| Team building that accepts garrisons | Units | Garrison. |

**Conversion:**
- needs a range of 9 tiles;
- there is a chance from 4 s on, and at 10 s the conversion is guaranteed;
- the unit passes to **the monk's owner**;
- after converting, the monk rests for 60 s;
- buildings and monks can't be converted.

**Validation.** Everything is checked at execution time:
- every unit in the command must be yours and alive;
- the target must be in the team's sight;
- BUILD only accepts ground the team sees right now (on fogged ground the
  answer would reveal what was built there);
- resources are only charged if the command is accepted.

---

## 12. Value tables

### 12.1 REJECT reasons

| Value | Name | When |
|---|---|---|
| 1 | `full` | All slots are taken. |
| 2 | `team_full` | The requested team is full. |
| 3 | `bad_version` | Different protocol version. |
| 4 | `game_started` | The match has already started and the HELLO carries no token. |
| 5 | `invalid_team` | `team` is not 0, 1 or 2. |
| 6 | `observers_disabled` | Observer on a server without `--allow-observers`. |
| 7 | `invalid_player` | The observer asked for a player that doesn't exist. |

### 12.2 Result codes (CMD_RESULT)

| Value | Name | When |
|---|---|---|
| 0 | `ok` | Accepted. |
| 1 | `not_owner` | Some unit or building in the command is not yours (an ally's isn't either), or is dead. Observers always get this code. |
| 2 | `target_not_visible` | The target is not in the team's sight. This prevents probing the fog with commands. |
| 3 | `friendly_target` | Attacking or converting an ally. |
| 4 | `cant_afford` | Not enough resources. |
| 5 | `invalid_position` | Outside the map, ground not in the team's sight, or blocked spot. |
| 6 | `invalid_type` | A type these units don't build or this building doesn't train; not a building; unknown research. |
| 7 | `no_task` | The units have nothing to do with this target. |
| 8 | `not_running` | The match hasn't started or the player has already been defeated. |
| 9 | `invalid_command` | No units, unknown command type, more than 200 units, garrisoned unit, invalid stance or formation. |
| 10 | `not_available` | Building not finished; research unavailable. |
| 11 | `cant_convert` | The target is a building or a monk, or the monk is resting. |

### 12.3 Events (EVENT)

| `type` | Event | `a` | `b` | `c` | `d` | Who receives it |
|---|---|---|---|---|---|---|
| 1 | Converted | unit id | type | previous owner | new owner | Both owners and whoever has the unit in sight. |
| 2 | PlayerDefeated | player | | | | Everyone. |
| 3 | PlayerConnection | player | `1` came back / `0` dropped | | | Everyone. |

### 12.4 `kind` (HELLO)

| Value | Kind |
|---|---|
| 0 | Window (freeaoe `--connect`). |
| 1 | API (bot). |
| 2 | Observer (`watch` required). |

### 12.5 Stance (STANCE `param` and `stance` in the snapshot)

| Value | Stance |
|---|---|
| 0 | Aggressive. |
| 1 | Defensive. |
| 2 | Stand ground (doesn't leave its spot). |
| 3 | No attack. |

### 12.6 Unit `flags`

| Bit | Mask | Meaning |
|---|---|---|
| 0 | `0x01` | Your own. The 14 extra bytes are present. |
| 1 | `0x02` | An ally's. |
| 2 | `0x04` | An enemy's. |
| 3 | `0x08` | Gaia's. |
| 4 | `0x10` | Is a building. |
| 5 | `0x20` | Is garrisoned. |
| 6 | `0x40` | Is dying. |

### 12.7 `actionType`

| Value | Action |
|---|---|
| 0 | None (idle). |
| 1 | Moving. |
| 2 | Being placed on the map. |
| 3 | Building. |
| 4 | Gathering. |
| 5 | Dropping off a resource. |
| 6 | Attacking. |
| 7 | Flying (missile). |
| 8 | Garrisoning. |
| 9 | Converting. |

### 12.8 `unitState`

| Value | State |
|---|---|
| 0 | Idle. |
| 1 | Walking. |
| 2 | Working. |
| 3 | Carrying a resource. |
| 4 | Going to the target. |
| 5 | Attacking. |

### 12.9 `carryType`

| Value | Resource |
|---|---|
| 0 | Food. |
| 1 | Wood. |
| 2 | Stone. |
| 3 | Gold. |
| `0xFF` | None. |

### 12.10 Useful type ids (AoC)

| Id | Unit |
|---|---|
| 83 | Villager (male). |
| 293 | Villager (female). |
| 70 | House. |
| 109 | Town center. |
| 125 | Monk. |
| 74 | Militia. |
| 12 | Barracks. |
| 562 | Lumber camp. |
| 68 | Mill. |
| 584 | Mining camp. |

The villager **changes `typeId` depending on its task**. To recognise a
villager, compare against all of these ids:

`83, 293, 56, 57, 118, 120, 122, 123, 124, 156, 212, 214, 216, 218, 220, 222, 259, 354, 579, 581, 590, 592`

The other ids are in the game's `.dat`, and Advanced Genie Editor shows them
all.

### 12.11 Formation (FORMATION `param` and `formation` in the snapshot)

| Value | Formation |
|---|---|
| 0 | Line (the default). Melee in front, ranged behind, monks and siege at the back. |
| 1 | Box: melee on the outside, ranged inside them, support in the middle. |
| 2 | Staggered: Line with the units spread out (against area damage). |
| 3 | Flank: the Line split into two groups side by side. |

Every military unit starts in Line. When two or more military units get a
MOVE, they form up where they stand in the formation of the unit with the
lowest id, then march at the speed of the slowest one. A unit that gets
another order, or attacks, leaves the formation. Villagers, ships and a
single unit walk as before.

---

## 13. Observers

An observer receives **exactly** what a player receives: snapshots, terrain
and events. It doesn't take a slot in the match and can't give orders: every
COMMAND from it returns `not_owner`.

To join as an observer:
1. The server must have been started with `--allow-observers`.
2. The HELLO goes with `kind = 2` and the `watch` byte with the player id:

   ```
   ...header...  03 00 41 6e 61  02  00  01       name="Ana", kind=2, team=0, watch=1
   ```

3. From the window: `./build/freeaoe --connect=127.0.0.1:27015 --watch=1`.

---

## 14. Match log

The server writes `logs/match-YYYYMMDD-HHMMSS.jsonl`, one JSON line per
event, flushed after every line. Every line has `ts` (time with
milliseconds) and `tick` (simulation frame).

```json
{"ts":"2026-12-28T22:59:23.337+00:00","tick":16,"event":"command","player":2,"name":"Python","team":2,"client":"api","addr":"127.0.0.1:53103","seq":2,"cmd":"BUILD","args":{"units":[10],"type":70,"x":59,"y":29,"orientation":0},"result":"ok","reason":null,"created":2571}
```

| `event` | When |
|---|---|
| `server_open`, `map_ready` | The server opened and the map was generated. |
| `joined`, `rejected` | A player joined or was refused. |
| `observer_joined`, `observer_left` | Observers joining and leaving. |
| `match_started` | The match started. |
| `command` | Every command, with `cmd`, `args`, `result` and `reason` (the refusal's `detail`). |
| `disconnected`, `reconnected`, `abandoned` | Drop (10 s), return, and resignation by absence (120 s). |
| `converted` | Conversion, with `monk`, `unit`, `type`, `from` and `to`. |
| `player_defeated`, `game_over` | A player's defeat and the end of the match. |

To see the log formatted while the match runs:

```sh
python3 tools/netclient/show_log.py logs --follow
```

---

## 15. Minimal client (UDP socket only)

This example shows the protocol without any library, using only a UDP
socket and byte packing. It is in Python because it is short, but every line
has a direct equivalent in any language. The example:
1. joins the match;
2. acknowledges reliable messages;
3. assembles snapshots;
4. selects a villager;
5. sends a MOVE and prints the CMD_RESULT.

To keep it simple, reliable messages that arrive out of order are dropped (the
server resends them) and `ackBits` is always 0.

```python
import socket, struct, time

SERVER = ("127.0.0.1", 27015)
HEADER = struct.Struct("<IBBHIIII")     # magic, version, type, reserved, token, seq, ack, ackBits
VILLAGERS = {83, 293, 56, 57, 118, 120, 122, 123, 124, 156, 212, 214, 216, 218, 220, 222, 259, 354, 579, 581, 590, 592}

sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
sock.settimeout(0.05)
token = 0          # comes in WELCOME
next_seq = 1       # our next reliable seq
received = 0       # highest server seq received in order (goes in the ack field)
pending = {}       # seq -> [datagram, last time sent]

def send(msg_type, payload=b"", reliable=False):
    global next_seq
    seq = 0
    if reliable:
        seq, next_seq = next_seq, next_seq + 1
    datagram = HEADER.pack(0x454F4146, 2, msg_type, 0, token, seq, received, 0) + payload
    if reliable:
        pending[seq] = [datagram, time.monotonic()]
    sock.sendto(datagram, SERVER)

def string(text):
    data = text.encode()
    return struct.pack("<H", len(data)) + data

def receive():
    """Reads one datagram; returns (type, payload) to process, or None."""
    global received
    try:
        data, _ = sock.recvfrom(2048)
    except socket.timeout:
        data = None
    now = time.monotonic()
    for seq, entry in pending.items():                 # resend every 200 ms
        if now - entry[1] >= 0.2:
            sock.sendto(entry[0], SERVER)
            entry[1] = now
    if not data or len(data) < 24:
        return None
    magic, version, msg_type, _, _, seq, ack, _ = HEADER.unpack_from(data)
    if magic != 0x454F4146 or version != 2:
        return None
    for s in [s for s in pending if s <= ack]:         # acknowledged by the server
        del pending[s]
    if seq:                                            # reliable message
        in_order = seq == received + 1
        if in_order:
            received = seq
        send(5)                                        # ACK
        if not in_order:
            return None                                # duplicate or out of order
    return msg_type, data[24:]

def parse_units(snapshot):
    """Skips the snapshot fields up to the unit list (section 10.2)."""
    o = 34                                             # number..age
    (n,) = struct.unpack_from("<H", snapshot, o); o += 2 + 2 * n          # techs
    n = snapshot[o]; o += 1 + 4 * n                                        # players
    o += 4                                                                 # visCols, visRows
    (n,) = struct.unpack_from("<I", snapshot, o); o += 4 + 3 * n          # RLE visibility
    (n,) = struct.unpack_from("<H", snapshot, o); o += 2
    units = []
    for _ in range(n):
        uid, type_id, owner, flags, x, y = struct.unpack_from("<IHBBff", snapshot, o)
        units.append((uid, type_id, flags, x, y))
        o += 63 if flags & 1 else 49
    return units

# 1. HELLO until WELCOME arrives
last_hello = 0
while not token:
    if time.monotonic() - last_hello > 0.5:
        send(1, string("RawBot") + bytes([1, 0]))     # kind=1 (API), team=0
        last_hello = time.monotonic()
    msg = receive()
    if msg and msg[0] == 10:
        token = struct.unpack_from("<I", msg[1], 4)[0]
        print("WELCOME: player", msg[1][0], "team", msg[1][1])
    elif msg and msg[0] == 11:
        raise SystemExit("REJECT %d: %s" % (msg[1][0], msg[1][3:].decode()))

# 2. Wait for START and the first complete snapshot
fragments, fragment_id, units = {}, 0, None
started, last_ping = False, 0
while units is None:
    if time.monotonic() - last_ping > 1:
        send(3, struct.pack("<I", 0))                 # PING: keeps the session alive
        last_ping = time.monotonic()
    msg = receive()
    if not msg:
        continue
    if msg[0] == 13:
        print("START")
        started = True
    elif msg[0] == 14 and started:                     # SNAPSHOT_FRAGMENT
        fid, index, count = struct.unpack_from("<IHH", msg[1])
        if fid != fragment_id:
            fragments, fragment_id = {}, fid
        fragments[index] = msg[1][8:]
        if len(fragments) == count:
            units = parse_units(b"".join(fragments[i] for i in range(count)))

# 3. "Select" a villager: pick its id
uid, _, _, x, y = next(u for u in units if u[2] & 1 and u[1] in VILLAGERS)
print("villager", uid, "at", round(x, 1), round(y, 1))

# 4. MOVE (type 1) two tiles to the right
command = struct.pack("<IBBHHIffH", 1, 1, 0, 0, 0, 0, x + 2, y, 1) + struct.pack("<I", uid)
send(2, command, reliable=True)
while True:
    msg = receive()
    if msg and msg[0] == 16:                           # CMD_RESULT
        command_id, code = struct.unpack_from("<IB", msg[1])
        (length,) = struct.unpack_from("<H", msg[1], 9)
        print("result of command", command_id, ": code", code, msg[1][11:11 + length].decode())
        break

send(4)                                                # BYE
```

---

## Appendix: ready-made libraries

The libraries below implement everything in this document:
- reliable channel with `ackBits`;
- fragments;
- reconnection;
- full snapshot parsing.

Each one has a commented example that selects a villager, moves it, builds a
house, sends another villager to help, and trains a villager.

| | Library | Example | Run |
|---|---|---|---|
| Python 3 (stdlib only) | [aoe_client.py](../tools/netclient/python/aoe_client.py) | [basic_controls.py](../tools/netclient/python/basic_controls.py) | `python3 tools/netclient/python/basic_controls.py --name Ana --team 2` |
| C# (.NET 10), object oriented ([guide](../tools/netclient/csharp/README.md)) | [FreeAoe](../tools/netclient/csharp/FreeAoe) | [BasicControls](../tools/netclient/csharp/BasicControls/Program.cs) | `dotnet run --project tools/netclient/csharp/BasicControls -- --name Bia --team 1` |

To see it all together, use
`tools/netclient/run_demo.sh [--port=27015] [--game-sample=arabia]`. The
script opens:
- the server (spectator);
- the C# bot as player 1 and the Python bot as player 2;
- a window that sees what each player sees.

The match log is shown formatted in the terminal.
