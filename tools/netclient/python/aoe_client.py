"""Client for the freeaoe network server (UDP), standard library only.

The server runs the match; this client sends commands and receives, ten times
a second, a snapshot with what your team can see. See doc/net-api.md for the
protocol. Typical use:

    from aoe_client import AoeClient, VILLAGER_TYPES

    client = AoeClient("127.0.0.1", 27015, name="bot")
    client.connect()
    client.wait_start()
    snapshot = client.wait_snapshot()
    villager = client.my_units(type_ids=VILLAGER_TYPES)[0]
    result = client.move([villager.id], villager.x + 5, villager.y).result()
    print(result.ok, result.code_name)

Commands return a CommandFuture right away; result() waits for the server's
answer (CommandResult), which says whether it was accepted and, if not, why.
"""

from __future__ import annotations

import random
import socket
import struct
import threading
import time
from dataclasses import dataclass, field
from typing import Callable, Dict, Iterable, List, Optional, Tuple

# ---------------------------------------------------------------------------
# Protocol constants (same values as src/net/NetProtocol.h)

MAGIC = 0x454F4146  # "FAOE"
PROTOCOL_VERSION = 2
DEFAULT_PORT = 27015
HEADER = struct.Struct("<IBBHIIII")  # magic, version, type, reserved, token, seq, ack, ackBits
HEADER_SIZE = HEADER.size  # 24
MAX_DATAGRAM = 1200


class MsgType:
    HELLO = 1
    COMMAND = 2
    PING = 3
    BYE = 4
    ACK = 5
    WELCOME = 10
    REJECT = 11
    LOBBY = 12
    START = 13
    SNAPSHOT_FRAGMENT = 14
    TERRAIN = 15
    COMMAND_RESULT = 16
    EVENT = 17
    GAME_OVER = 18
    PONG = 19


RELIABLE_TYPES = {
    MsgType.COMMAND, MsgType.LOBBY, MsgType.START, MsgType.TERRAIN,
    MsgType.COMMAND_RESULT, MsgType.EVENT, MsgType.GAME_OVER,
}


class ClientKind:
    GUI = 0
    API = 1
    OBSERVER = 2  # watches one player, takes no slot, can't give orders


class RejectReason:
    FULL = 1
    TEAM_FULL = 2
    BAD_VERSION = 3
    GAME_STARTED = 4
    INVALID_TEAM = 5
    OBSERVERS_DISABLED = 6
    INVALID_PLAYER = 7


class CommandType:
    MOVE = 1
    ACT_ON = 2
    BUILD = 3
    TRAIN = 4
    RESEARCH = 5
    STOP = 6
    STANCE = 7
    GARRISON = 8
    UNGARRISON = 9
    DELETE = 10
    RESIGN = 11
    FORMATION = 12


class ResultCode:
    OK = 0
    NOT_OWNER = 1
    TARGET_NOT_VISIBLE = 2
    FRIENDLY_TARGET = 3
    CANT_AFFORD = 4
    INVALID_POSITION = 5
    INVALID_TYPE = 6
    NO_TASK = 7
    NOT_RUNNING = 8
    INVALID_COMMAND = 9
    NOT_AVAILABLE = 10
    CANT_CONVERT = 11


RESULT_NAMES = {
    0: "ok", 1: "not_owner", 2: "target_not_visible", 3: "friendly_target",
    4: "cant_afford", 5: "invalid_position", 6: "invalid_type", 7: "no_task",
    8: "not_running", 9: "invalid_command", 10: "not_available", 11: "cant_convert",
}


class EventType:
    CONVERTED = 1          # a = unit id, b = unit type, c = previous owner, d = new owner
    PLAYER_DEFEATED = 2    # a = player id
    PLAYER_CONNECTION = 3  # a = player id, b = 1 connected / 0 disconnected


class Stance:
    AGGRESSIVE = 0
    DEFENSIVE = 1
    STAND_GROUND = 2
    NO_ATTACK = 3


class Formation:
    LINE = 0
    BOX = 1
    STAGGERED = 2
    FLANK = 3


class TileVisibility:
    UNEXPLORED = 0
    EXPLORED = 1
    VISIBLE = 2


class UnitFlags:
    OWN = 1 << 0
    ALLY = 1 << 1
    ENEMY = 1 << 2
    GAIA = 1 << 3
    BUILDING = 1 << 4
    GARRISONED = 1 << 5
    DYING = 1 << 6


NO_RESOURCE = 0xFF
NO_TYPE = 0xFFFF

# Some unit types from the game data (Age of Empires II: The Conquerors)
VILLAGER_MALE = 83
VILLAGER_FEMALE = 293
# A villager changes type with the job it does (lumberjack, farmer, ...)
VILLAGER_TYPES = (83, 293, 56, 57, 118, 120, 122, 123, 124, 156, 212, 214, 216, 218, 220, 222, 259, 354, 579, 581, 590, 592)
HOUSE = 70
TOWN_CENTER = 109
MONK = 125
MILITIA = 74
BARRACKS = 12
LUMBER_CAMP = 562
MILL = 68
MINING_CAMP = 584

# Resource types of SnapshotUnit.carry_type
RESOURCE_NAMES = {0: "food", 1: "wood", 2: "stone", 3: "gold"}


# ---------------------------------------------------------------------------
# Serialization


class Reader:
    def __init__(self, data: bytes, offset: int = 0):
        self.data = data
        self.pos = offset

    def take(self, fmt: str):
        s = struct.Struct("<" + fmt)
        if self.pos + s.size > len(self.data):
            raise ValueError("message too short")
        values = s.unpack_from(self.data, self.pos)
        self.pos += s.size
        return values

    def u8(self) -> int:
        return self.take("B")[0]

    def i8(self) -> int:
        return self.take("b")[0]

    def u16(self) -> int:
        return self.take("H")[0]

    def u32(self) -> int:
        return self.take("I")[0]

    def f32(self) -> float:
        return self.take("f")[0]

    def string(self) -> str:
        n = self.u16()
        if self.pos + n > len(self.data):
            raise ValueError("string too long")
        s = self.data[self.pos:self.pos + n].decode("utf-8", errors="replace")
        self.pos += n
        return s

    def rest(self) -> bytes:
        r = self.data[self.pos:]
        self.pos = len(self.data)
        return r


def pack_string(s: str) -> bytes:
    raw = s.encode("utf-8")[:0xFFFF]
    return struct.pack("<H", len(raw)) + raw


# ---------------------------------------------------------------------------
# Data


@dataclass
class Unit:
    id: int
    type_id: int
    owner: int
    flags: int
    x: float          # tiles
    y: float
    z: float
    angle: float      # radians
    hp: float
    max_hp: float
    progress: float   # 0..1, construction (buildings) or creation
    action_type: int  # 0 none, 1 move, 3 build, 4 gather, 6 attack, 8 garrison, 9 convert ...
    unit_state: int   # 0 idle, 1 moving, 2 working, 3 carrying, 4 proceeding, 5 attacking
    task_type: int    # genie action type of the current task
    carry_type: int
    carry_amount: float
    garrisoned_in: int
    # Only filled for own units
    stance: int = 0
    formation: int = 0  # Formation; only military units use it
    queue_length: int = 0
    producing: int = NO_TYPE
    producing_research: bool = False
    production_progress: float = 0.0
    target_id: int = 0

    @property
    def is_own(self) -> bool:
        return bool(self.flags & UnitFlags.OWN)

    @property
    def is_ally(self) -> bool:
        return bool(self.flags & UnitFlags.ALLY)

    @property
    def is_enemy(self) -> bool:
        return bool(self.flags & UnitFlags.ENEMY)

    @property
    def is_gaia(self) -> bool:
        return bool(self.flags & UnitFlags.GAIA)

    @property
    def is_building(self) -> bool:
        return bool(self.flags & UnitFlags.BUILDING)

    @property
    def is_garrisoned(self) -> bool:
        return bool(self.flags & UnitFlags.GARRISONED)

    @property
    def is_idle(self) -> bool:
        return self.action_type == 0

    def distance_to(self, x: float, y: float) -> float:
        return ((self.x - x) ** 2 + (self.y - y) ** 2) ** 0.5


@dataclass
class PlayerInfo:
    player_id: int
    team: int
    alive: bool
    connected: bool


@dataclass
class Snapshot:
    number: int
    game_time_ms: int
    player_id: int
    food: float
    wood: float
    gold: float
    stone: float
    pop_used: float
    pop_cap: float
    age: int
    techs: List[int]
    players: List[PlayerInfo]
    vis_cols: int
    vis_rows: int
    visibility: bytes  # TileVisibility per tile, index y * vis_cols + x
    units: List[Unit]

    def tile_visibility(self, x: int, y: int) -> int:
        if 0 <= x < self.vis_cols and 0 <= y < self.vis_rows:
            return self.visibility[y * self.vis_cols + x]
        return TileVisibility.UNEXPLORED

    def unit(self, unit_id: int) -> Optional[Unit]:
        for u in self.units:
            if u.id == unit_id:
                return u
        return None


@dataclass
class CommandResult:
    command_id: int
    code: int
    created_id: int
    detail: str

    @property
    def ok(self) -> bool:
        return self.code == ResultCode.OK

    @property
    def code_name(self) -> str:
        return RESULT_NAMES.get(self.code, "unknown")


@dataclass
class Event:
    type: int
    a: int
    b: int
    c: int
    d: int
    text: str


@dataclass
class LobbyEntry:
    player_id: int
    team: int
    connected: bool
    kind: int
    name: str


@dataclass
class StartInfo:
    map_cols: int
    map_rows: int
    players: List[Tuple[int, int, int, int, str]]  # (player id, team, color, civ id, name)


def parse_snapshot(data: bytes) -> Snapshot:
    r = Reader(data)
    number, game_time, player_id = r.take("IIB")
    food, wood, gold, stone, pop_used, pop_cap = r.take("ffffff")
    age = r.u8()
    techs = [r.u16() for _ in range(r.u16())]
    players = []
    for _ in range(r.u8()):
        pid, team, alive, connected = r.take("BBBB")
        players.append(PlayerInfo(pid, team, bool(alive), bool(connected)))
    cols, rows = r.take("HH")
    runs = r.u32()
    vis = bytearray()
    for _ in range(runs):
        value, length = r.take("BH")
        vis.extend(bytes([value]) * length)
    units = []
    for _ in range(r.u16()):
        (uid, type_id, owner, flags, x, y, z, angle, hp, max_hp, progress,
         action_type, unit_state, task_type, carry_type, carry_amount, garrisoned_in) = r.take("IHBBfffffffBBHBfI")
        unit = Unit(uid, type_id, owner, flags, x, y, z, angle, hp, max_hp, progress,
                    action_type, unit_state, task_type, carry_type, carry_amount, garrisoned_in)
        if flags & UnitFlags.OWN:
            (unit.stance, unit.formation, unit.queue_length, unit.producing, producing_research,
             unit.production_progress, unit.target_id) = r.take("BBBHBfI")
            unit.producing_research = bool(producing_research)
        units.append(unit)
    return Snapshot(number, game_time, player_id, food, wood, gold, stone, pop_used, pop_cap, age,
                    techs, players, cols, rows, bytes(vis), units)


# ---------------------------------------------------------------------------
# Reliable channel (the same rules as src/net/NetChannel.cpp)


class ReliableChannel:
    RESEND_INTERVAL = 0.2
    RECEIVE_WINDOW = 1024

    def __init__(self):
        self.reset()

    def reset(self):
        self.next_seq = 1
        self.pending: Dict[int, list] = {}  # seq -> [type, payload, last_sent]
        self.next_expected = 1
        self.out_of_order: Dict[int, Tuple[int, bytes]] = {}
        self.delivered: List[Tuple[int, bytes]] = []
        self.needs_ack = False

    def ack(self) -> int:
        return self.next_expected - 1

    def ack_bits(self) -> int:
        bits = 0
        for seq in self.out_of_order:
            offset = seq - self.ack() - 2
            if 0 <= offset < 32:
                bits |= 1 << offset
        return bits

    def build(self, msg_type: int, token: int, seq: int, payload: bytes = b"") -> bytes:
        return HEADER.pack(MAGIC, PROTOCOL_VERSION, msg_type, 0, token, seq, self.ack(), self.ack_bits()) + payload

    def queue(self, msg_type: int, payload: bytes) -> int:
        seq = self.next_seq
        self.next_seq += 1
        self.pending[seq] = [msg_type, payload, None]
        return seq

    def collect_outgoing(self, token: int, now: float) -> List[bytes]:
        out = []
        for seq in sorted(self.pending):
            entry = self.pending[seq]
            if entry[2] is not None and now - entry[2] < self.RESEND_INTERVAL:
                continue
            entry[2] = now
            out.append(self.build(entry[0], token, seq, entry[1]))
            if len(out) >= 64:
                break
        if out:
            self.needs_ack = False
        return out

    def build_unreliable(self, msg_type: int, token: int, payload: bytes = b"") -> bytes:
        self.needs_ack = False
        return self.build(msg_type, token, 0, payload)

    def on_header(self, ack: int, ack_bits: int):
        for seq in [s for s in self.pending if s <= ack]:
            del self.pending[seq]
        for i in range(32):
            if ack_bits & (1 << i):
                self.pending.pop(ack + 2 + i, None)

    def on_reliable(self, seq: int, msg_type: int, payload: bytes):
        self.needs_ack = True
        if seq < self.next_expected or seq >= self.next_expected + self.RECEIVE_WINDOW:
            return
        self.out_of_order[seq] = (msg_type, payload)
        while self.next_expected in self.out_of_order:
            self.delivered.append(self.out_of_order.pop(self.next_expected))
            self.next_expected += 1


class CommandFuture:
    """The server's answer to a command; result() waits for it."""

    def __init__(self, command_id: int, description: str):
        self.command_id = command_id
        self.description = description
        self._event = threading.Event()
        self._result: Optional[CommandResult] = None

    def _set(self, result: CommandResult):
        self._result = result
        self._event.set()

    def done(self) -> bool:
        return self._event.is_set()

    def result(self, timeout: Optional[float] = 10.0) -> CommandResult:
        if not self._event.wait(timeout):
            raise TimeoutError(f"no answer from the server for {self.description}")
        assert self._result is not None
        return self._result


class Rejected(Exception):
    pass


# ---------------------------------------------------------------------------
# Client


class AoeClient:
    """One player in a match. Thread safe: a background thread does the networking."""

    PING_INTERVAL = 1.0
    HELLO_INTERVAL = 0.5

    def __init__(self, host: str = "127.0.0.1", port: int = DEFAULT_PORT, name: str = "bot",
                 team: int = 0, kind: int = ClientKind.API, loss: float = 0.0, watch: int = 0):
        """watch: observe this player id instead of playing (the server needs --allow-observers);
        you get exactly that player's snapshots and events, and can't give orders"""
        self.server = (socket.gethostbyname(host), port)
        self.name = name
        self.requested_team = team
        self.kind = ClientKind.OBSERVER if watch else kind
        self.watch = watch
        self.loss = loss  # testing only: drop this fraction of incoming datagrams

        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(("0.0.0.0", 0))
        self.sock.settimeout(0.02)

        self.lock = threading.RLock()
        self.channel = ReliableChannel()
        self.token = 0
        self.player_id = 0
        self.team = 0
        self.color = 0
        self.team_size = 0
        self.map_cols = 0
        self.map_rows = 0

        self.lobby: List[LobbyEntry] = []
        self.start_info: Optional[StartInfo] = None
        self.game_over: Optional[int] = None  # winning team once the match is over
        self.terrain: Dict[Tuple[int, int], Tuple[int, int]] = {}  # (x, y) -> (terrain id, elevation)
        self.events: List[Event] = []
        self.rtt_ms: Optional[float] = None

        self._snapshot: Optional[Snapshot] = None
        self._fragments: Dict[int, bytes] = {}
        self._fragment_id = 0
        self._fragment_count = 0
        self._completed_id = 0
        self._snapshot_cond = threading.Condition(self.lock)
        self._welcome = threading.Event()
        self._started = threading.Event()
        self._rejected: Optional[str] = None
        self._futures: Dict[int, CommandFuture] = {}
        self._next_command_id = 1
        self._event_callbacks: List[Callable[[Event], None]] = []
        self._last_heard = 0.0
        self._last_ping = 0.0
        self._last_hello = 0.0
        self._reconnecting = False  # sent a Hello with our token: the next Welcome starts the channel over
        self._running = False
        self._thread: Optional[threading.Thread] = None

    # -- connection --------------------------------------------------------

    def connect(self, timeout: float = 30.0) -> "AoeClient":
        """Joins the match; returns once the server gave us a player slot."""
        self._running = True
        self._thread = threading.Thread(target=self._loop, name="aoe-client", daemon=True)
        self._thread.start()
        deadline = time.monotonic() + timeout
        while not self._welcome.is_set():
            if self._rejected or time.monotonic() > deadline:
                self._running = False
                self._thread.join(timeout=1.0)
                if self._rejected:
                    raise Rejected(self._rejected)
                raise TimeoutError("the server did not answer")
            time.sleep(0.02)
        return self

    def wait_start(self, timeout: Optional[float] = None) -> StartInfo:
        """Waits in the lobby until every slot is taken and the match starts."""
        if not self._started.wait(timeout):
            raise TimeoutError("the match did not start")
        assert self.start_info is not None
        return self.start_info

    def close(self):
        """Leaves the match (the server counts it as resigning once the match runs)."""
        if self._running and self.token:
            for _ in range(3):
                self._send(self.channel.build_unreliable(MsgType.BYE, self.token))
        self._running = False
        if self._thread:
            self._thread.join(timeout=1.0)
        self.sock.close()

    def __enter__(self):
        return self

    def __exit__(self, *args):
        self.close()

    # -- state -------------------------------------------------------------

    def state(self) -> Optional[Snapshot]:
        """The newest snapshot (what your team sees right now), or None before the first one."""
        with self.lock:
            return self._snapshot

    def wait_snapshot(self, newer_than: int = 0, timeout: float = 10.0) -> Snapshot:
        """Waits for a snapshot with a number above newer_than."""
        with self._snapshot_cond:
            ok = self._snapshot_cond.wait_for(
                lambda: self._snapshot is not None and self._snapshot.number > newer_than, timeout)
            if not ok:
                raise TimeoutError("no snapshot from the server")
            return self._snapshot

    def my_units(self, type_ids: Optional[Iterable[int]] = None, buildings: Optional[bool] = None) -> List[Unit]:
        """Your own units, optionally only some types, or only buildings / only non buildings."""
        snapshot = self.state()
        if not snapshot:
            return []
        types = set(type_ids) if type_ids is not None else None
        return [u for u in snapshot.units if u.is_own
                and (types is None or u.type_id in types)
                and (buildings is None or u.is_building == buildings)]

    def visible_units(self, enemies: bool = False, gaia: bool = False, allies: bool = False) -> List[Unit]:
        snapshot = self.state()
        if not snapshot:
            return []
        return [u for u in snapshot.units
                if (enemies and u.is_enemy) or (gaia and u.is_gaia) or (allies and u.is_ally)]

    def on_event(self, callback: Callable[[Event], None]):
        """callback(event) runs on the network thread for every event"""
        self._event_callbacks.append(callback)

    # -- commands ----------------------------------------------------------

    def move(self, units: Iterable[int], x: float, y: float) -> CommandFuture:
        return self._command(CommandType.MOVE, units=units, x=x, y=y)

    def act_on(self, units: Iterable[int], target: int) -> CommandFuture:
        """Whatever fits the target: attack, gather, build/repair, convert (monks)."""
        return self._command(CommandType.ACT_ON, units=units, target=target)

    def build(self, builders: Iterable[int], type_id: int, x: float, y: float, orientation: int = 0) -> CommandFuture:
        """Places a foundation; result().created_id is its unit id. The builders start on it."""
        return self._command(CommandType.BUILD, units=builders, type_id=type_id, x=x, y=y, param=orientation)

    def train(self, building: int, type_id: int, count: int = 1) -> CommandFuture:
        return self._command(CommandType.TRAIN, target=building, type_id=type_id, count=count)

    def research(self, building: int, tech_id: int) -> CommandFuture:
        return self._command(CommandType.RESEARCH, target=building, type_id=tech_id)

    def stop(self, units: Iterable[int]) -> CommandFuture:
        return self._command(CommandType.STOP, units=units)

    def stance(self, units: Iterable[int], stance: int) -> CommandFuture:
        return self._command(CommandType.STANCE, units=units, param=stance)

    def formation(self, units: Iterable[int], formation: int) -> CommandFuture:
        """Two or more military units re-form in it, in place or on the way."""
        return self._command(CommandType.FORMATION, units=units, param=formation)

    def garrison(self, units: Iterable[int], building: int) -> CommandFuture:
        return self._command(CommandType.GARRISON, units=units, target=building)

    def ungarrison(self, building: int, units: Iterable[int] = ()) -> CommandFuture:
        """No units: everyone inside comes out."""
        return self._command(CommandType.UNGARRISON, units=units, target=building)

    def delete(self, units: Iterable[int]) -> CommandFuture:
        return self._command(CommandType.DELETE, units=units)

    def resign(self) -> CommandFuture:
        return self._command(CommandType.RESIGN)

    def _command(self, command_type: int, units: Iterable[int] = (), target: int = 0, x: float = 0.0,
                 y: float = 0.0, type_id: int = 0, count: int = 0, param: int = 0) -> CommandFuture:
        units = list(units)
        with self.lock:
            command_id = self._next_command_id
            self._next_command_id += 1
            payload = struct.pack("<IBBHHIffH", command_id, command_type, param, type_id, count, target,
                                  float(x), float(y), len(units))
            payload += b"".join(struct.pack("<I", u) for u in units)
            future = CommandFuture(command_id, f"command {command_id} (type {command_type})")
            self._futures[command_id] = future
            self.channel.queue(MsgType.COMMAND, payload)
        return future

    # -- networking --------------------------------------------------------

    def _send(self, datagram: bytes):
        try:
            self.sock.sendto(datagram, self.server)
        except OSError:
            pass

    def _hello(self):
        payload = pack_string(self.name) + struct.pack("<BB", self.kind, self.requested_team)
        if self.kind == ClientKind.OBSERVER:
            payload += struct.pack("<B", self.watch)
        self._send(self.channel.build_unreliable(MsgType.HELLO, self.token, payload))

    def _loop(self):
        while self._running:
            now = time.monotonic()
            with self.lock:
                if not self._welcome.is_set() and now - self._last_hello >= self.HELLO_INTERVAL:
                    self._last_hello = now
                    self._hello()
                elif self._welcome.is_set() and (self._reconnecting or (self._last_heard and now - self._last_heard > 3.0)) \
                        and now - self._last_hello >= 1.0:
                    # Lost the server, knock with our token until its Welcome comes back
                    # (snapshots may come back before it, they don't count)
                    self._last_hello = now
                    self._reconnecting = True
                    self._hello()
                # While reconnecting the server has a new channel and we the old one:
                # send nothing else until the Welcome, or it would start over again
                if self.token and not self._reconnecting and now - self._last_ping >= self.PING_INTERVAL:
                    self._last_ping = now
                    ping = struct.pack("<I", int(now * 1000) & 0xFFFFFFFF)
                    self._send(self.channel.build_unreliable(MsgType.PING, self.token, ping))
                if self.token and not self._reconnecting:
                    for datagram in self.channel.collect_outgoing(self.token, now):
                        self._send(datagram)
                    if self.channel.needs_ack:
                        self._send(self.channel.build_unreliable(MsgType.ACK, self.token))
            try:
                data, sender = self.sock.recvfrom(2048)
            except socket.timeout:
                continue
            except OSError:
                if not self._running:
                    return
                continue
            if sender != self.server or (self.loss and random.random() < self.loss):
                continue
            try:
                self._handle(data)
            except (ValueError, struct.error):
                pass  # malformed, ignore

    def _handle(self, data: bytes):
        if len(data) < HEADER_SIZE:
            return
        magic, version, msg_type, _, token, seq, ack, ack_bits = HEADER.unpack_from(data)
        if magic != MAGIC or version != PROTOCOL_VERSION:
            return
        payload = data[HEADER_SIZE:]
        with self.lock:
            if msg_type == MsgType.REJECT:
                r = Reader(payload)
                reason = r.u8()
                self._rejected = f"{r.string()} (reason {reason})"
                return
            if msg_type == MsgType.WELCOME:
                r = Reader(payload)
                pid, team, color, team_size, new_token, cols, rows, running = r.take("BBBBIHHB")
                if self._reconnecting:
                    # The server starts the channel over when a Hello carries our token. A repeated
                    # Welcome to a plain Hello (sent twice while waiting) must not reset ours.
                    self.channel.reset()
                    self._reconnecting = False
                self.player_id, self.team, self.color, self.team_size = pid, team, color, team_size
                self.token, self.map_cols, self.map_rows = new_token, cols, rows
                self._last_heard = time.monotonic()
                self._welcome.set()
                return
            if token != self.token or not self.token or self._reconnecting:
                return  # (reconnecting: belongs to a channel one side has dropped)
            self._last_heard = time.monotonic()
            self.channel.on_header(ack, ack_bits)

            if msg_type == MsgType.SNAPSHOT_FRAGMENT:
                self._on_fragment(payload)
            elif msg_type == MsgType.PONG:
                sent = struct.unpack_from("<I", payload)[0]
                self.rtt_ms = ((int(time.monotonic() * 1000) & 0xFFFFFFFF) - sent) & 0xFFFFFFFF
            elif seq and msg_type in RELIABLE_TYPES:
                self.channel.on_reliable(seq, msg_type, payload)

            delivered, self.channel.delivered = self.channel.delivered, []
        for msg_type, message in delivered:
            self._on_reliable(msg_type, message)

    def _on_fragment(self, payload: bytes):
        fragment_id, index, count = struct.unpack_from("<IHH", payload)
        data = payload[8:]
        # Only the newest snapshot matters, a late fragment of an older one is dropped
        if fragment_id <= self._completed_id or fragment_id < self._fragment_id or count == 0 or index >= count:
            return
        if fragment_id != self._fragment_id:
            self._fragment_id = fragment_id
            self._fragment_count = count
            self._fragments = {}
        self._fragments[index] = data
        if len(self._fragments) == self._fragment_count:
            whole = b"".join(self._fragments[i] for i in range(self._fragment_count))
            self._fragments = {}
            self._completed_id = fragment_id
            snapshot = parse_snapshot(whole)
            if self._snapshot is None or snapshot.number > self._snapshot.number:
                self._snapshot = snapshot
                self._snapshot_cond.notify_all()

    def _on_reliable(self, msg_type: int, payload: bytes):
        r = Reader(payload)
        if msg_type == MsgType.LOBBY:
            team_size = r.u8()
            entries = []
            for _ in range(r.u8()):
                pid, team, connected, kind = r.take("BBBB")
                entries.append(LobbyEntry(pid, team, bool(connected), kind, r.string()))
            with self.lock:
                self.team_size = team_size
                self.lobby = entries
        elif msg_type == MsgType.START:
            cols, rows = r.take("HH")
            players = []
            for _ in range(r.u8()):
                pid, team, color, civ = r.take("BBBH")
                players.append((pid, team, color, civ, r.string()))
            with self.lock:
                if self.start_info is None:
                    self.start_info = StartInfo(cols, rows, players)
            self._started.set()
        elif msg_type == MsgType.TERRAIN:
            with self.lock:
                for _ in range(r.u16()):
                    x, y, terrain, elevation = r.take("HHBb")
                    self.terrain[(x, y)] = (terrain, elevation)
        elif msg_type == MsgType.COMMAND_RESULT:
            command_id, code, created = r.take("IBI")
            result = CommandResult(command_id, code, created, r.string())
            with self.lock:
                future = self._futures.pop(command_id, None)
            if future:
                future._set(result)
        elif msg_type == MsgType.EVENT:
            event_type, a, b, c, d = r.take("BIIII")
            event = Event(event_type, a, b, c, d, r.string())
            with self.lock:
                self.events.append(event)
            for callback in list(self._event_callbacks):
                try:
                    callback(event)
                except Exception as error:  # a broken callback must not kill the network thread
                    print("event callback failed:", error)
        elif msg_type == MsgType.GAME_OVER:
            with self.lock:
                self.game_over = r.u8()
