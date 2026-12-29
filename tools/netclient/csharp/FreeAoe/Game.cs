// A freeaoe network match, as objects. Typical use:
//
//     await using Game game = await Game.JoinAsync("127.0.0.1", 27015, "bot");
//     await game.WaitStartAsync();
//     TownCenter tc = game.Me.TownCenter!;
//     Villager villager = game.Me.Villagers.ClosestTo(tc)!;
//     BuildResult house = await villager.BuildAsync(UnitType.House, tc.Position.Offset(5, 0));
//     await tc.TrainVillagersAsync(3);
//
// The server runs the match. Ten times a second it sends what your team sees,
// and the objects (players, units, buildings, resources, the map) update
// themselves. Actions are methods of the objects and return the server's
// answer. doc/net-api.md documents the protocol underneath.

using FreeAoe.Protocol;

namespace FreeAoe;

/// <summary>A unit changed owner: one of yours was converted, or your monk converted one.</summary>
public sealed record Conversion(uint UnitId, UnitType Type, Player From, Player To, string Text)
{
    /// <summary>The unit, if your team sees it.</summary>
    public GameObject? Unit { get; init; }
}

/// <summary>One match, from your player's point of view. Thread safe.</summary>
public sealed class Game : IDisposable, IAsyncDisposable
{
    public const int DefaultPort = 27015;

    private readonly Connection m_connection;
    private readonly object m_lock = new();
    private readonly Dictionary<int, Player> m_players = [];
    private readonly TaskCompletionSource m_started = new(TaskCreationOptions.RunContinuationsAsynchronously);
    private TaskCompletionSource m_updateSignal = new(TaskCreationOptions.RunContinuationsAsynchronously);
    private volatile Dictionary<uint, GameObject> m_objects = [];
    private volatile bool m_startReceived;
    private volatile uint m_updateNumber;
    private volatile uint m_timeMs;
    private readonly string m_name;

    private Game(Connection connection, bool observer, string name)
    {
        m_connection = connection;
        m_name = name;
        IsObserver = observer;
        Gaia = new Player(this, 0, 0, "Gaia");
        m_players[0] = Gaia;

        connection.Welcomed += OnWelcome;
        connection.LobbyReceived += OnLobby;
        connection.StartReceived += OnStart;
        connection.SnapshotReceived += OnSnapshot;
        connection.TerrainReceived += tiles => Map.AddTerrain(tiles);
        connection.EventReceived += OnEvent;
        connection.GameOverReceived += OnGameOver;
    }

    // -- joining ----------------------------------------------------------------

    /// <summary>
    /// Takes a player slot in the match at host:port. <paramref name="team"/> is 1 or 2, 0 for whichever has room.
    /// Throws <see cref="RejectedException"/> if the server refuses (full, team full, already started...).
    /// </summary>
    public static Task<Game> JoinAsync(string host = "127.0.0.1", int port = DefaultPort, string name = "bot", int team = 0,
                                       TimeSpan? timeout = null)
    {
        if (team is < 0 or > 2) {
            throw new ArgumentOutOfRangeException(nameof(team), "0 (any), 1 or 2");
        }
        return OpenAsync(new Connection(host, port, name, team, ClientKind.Api, 0), observer: false, name, timeout);
    }

    /// <summary>
    /// Watches <paramref name="playerId"/>: you get exactly what that player gets, and can't give orders
    /// (they answer NotOwner). The server must run with --allow-observers.
    /// </summary>
    public static Task<Game> WatchAsync(int playerId, string host = "127.0.0.1", int port = DefaultPort, string name = "Observer",
                                        TimeSpan? timeout = null)
    {
        if (playerId is < 1 or > 8) {
            throw new ArgumentOutOfRangeException(nameof(playerId), "1 to 8");
        }
        return OpenAsync(new Connection(host, port, name, 0, ClientKind.Observer, playerId), observer: true, name, timeout);
    }

    private static async Task<Game> OpenAsync(Connection connection, bool observer, string name, TimeSpan? timeout)
    {
        var game = new Game(connection, observer, name);
        try {
            await connection.ConnectAsync(timeout ?? TimeSpan.FromSeconds(30));
        } catch {
            connection.Dispose();
            throw;
        }
        return game;
    }

    /// <summary>Waits in the lobby until every slot is taken and the first update of the match arrived.</summary>
    public Task WaitStartAsync(TimeSpan? timeout = null) => timeout is { } t ? m_started.Task.WaitAsync(t) : m_started.Task;

    /// <summary>Leaves the match: once it runs, that counts as resigning.</summary>
    public void Leave() => m_connection.Close();

    public void Dispose() => Leave();

    public ValueTask DisposeAsync()
    {
        Leave();
        return ValueTask.CompletedTask;
    }

    // -- the match --------------------------------------------------------------

    public bool IsObserver { get; }
    /// <summary>Your player (for an observer, the player you watch). Set once JoinAsync returns.</summary>
    public Me Me { get; private set; } = null!;
    public Player Gaia { get; }
    public Map Map { get; private set; } = null!;
    public int TeamSize { get; private set; }
    public IReadOnlyList<LobbyPlayer> Lobby { get; private set; } = [];

    public IReadOnlyList<Player> Players
    {
        get { lock (m_lock) { return [.. m_players.Values.Where(p => !p.IsGaia).OrderBy(p => p.Id)]; } }
    }
    public IEnumerable<Player> Allies => Players.Where(p => p.IsAlly);
    public IEnumerable<Player> Enemies => Players.Where(p => p.IsEnemy);

    public Player PlayerById(int id)
    {
        lock (m_lock) {
            return PlayerLocked(id);
        }
    }

    public bool IsStarted => m_started.Task.IsCompleted;
    /// <summary>The winning team once the match is over (0: nobody), null while it runs.</summary>
    public int? WinningTeam { get; private set; }
    public bool IsOver => WinningTeam != null;
    /// <summary>Whether your team won, null while the match runs.</summary>
    public bool? Won => WinningTeam is { } team ? team == Me.Team : null;

    /// <summary>Game time of the latest update.</summary>
    public TimeSpan Time => TimeSpan.FromMilliseconds(m_timeMs);
    /// <summary>Goes up with every update (ten a second).</summary>
    public uint UpdateNumber => m_updateNumber;
    public double? PingMs => m_connection.RttMs;

    // -- what your team sees ----------------------------------------------------

    /// <summary>Every object in sight right now: yours, your allies', and enemies and gaia in sight.</summary>
    public IEnumerable<GameObject> Objects => m_objects.Values.Where(o => o.IsVisible);
    /// <summary>Objects in sight plus enemy and gaia ones seen before and now under the fog.</summary>
    public IEnumerable<GameObject> KnownObjects => m_objects.Values;

    public IEnumerable<T> ObjectsOf<T>() where T : GameObject => Objects.OfType<T>();
    public IEnumerable<GameObject> VisibleEnemies => Objects.Where(o => o.IsEnemy);
    /// <summary>Resources in sight or remembered, optionally of one kind.</summary>
    public IEnumerable<Resource> Resources(ResourceKind? kind = null) =>
        KnownObjects.OfType<Resource>().Where(r => kind == null || r.Kind == kind);

    public GameObject? Find(uint id) => m_objects.GetValueOrDefault(id);
    public T? Find<T>(uint id) where T : GameObject => Find(id) as T;

    // -- waiting ----------------------------------------------------------------

    /// <summary>Waits for the next update from the server.</summary>
    public async Task NextUpdateAsync(TimeSpan? timeout = null)
    {
        Task signal;
        lock (m_lock) {
            signal = m_updateSignal.Task;
        }
        try {
            await signal.WaitAsync(timeout ?? TimeSpan.FromSeconds(10));
        } catch (TimeoutException) {
            throw new TimeoutException("no update from the server");
        }
    }

    /// <summary>Checks <paramref name="condition"/> after every update; false if the time ran out or the match ended first.</summary>
    public async Task<bool> WaitUntilAsync(Func<bool> condition, TimeSpan? timeout = null)
    {
        DateTime deadline = DateTime.UtcNow + (timeout ?? TimeSpan.FromSeconds(30));
        while (true) {
            if (condition()) {
                return true;
            }
            TimeSpan left = deadline - DateTime.UtcNow;
            if (left <= TimeSpan.Zero || IsOver) {
                return false;
            }
            try {
                await NextUpdateAsync(left < TimeSpan.FromSeconds(10) ? left : TimeSpan.FromSeconds(10));
            } catch (TimeoutException) {
                // checked again on the next round
            }
        }
    }

    public Task<CommandResult> ResignAsync() => Command(CommandType.Resign);

    // -- events (raised on the network thread: don't block in them) -------------

    /// <summary>After every update, when all objects have their new state.</summary>
    public event Action? Updated;
    public event Action<Conversion>? Converted;
    public event Action<Player>? PlayerDefeated;
    /// <summary>The player, and whether it is connected now.</summary>
    public event Action<Player, bool>? PlayerConnectionChanged;
    public event Action<IReadOnlyList<LobbyPlayer>>? LobbyChanged;
    /// <summary>The winning team (0: nobody).</summary>
    public event Action<int>? GameOver;

    // -- commands ---------------------------------------------------------------

    internal async Task<CommandResult> Command(CommandType type, IEnumerable<GameObject>? units = null, GameObject? target = null,
                                               Position? position = null, ushort typeId = 0, ushort count = 0, byte param = 0)
    {
        uint[] ids = units?.Select(u => u.Id).ToArray() ?? [];
        if (ids.Length > Wire.MaxUnitsPerCommand) {
            return CommandResult.Refused(ResultCode.InvalidCommand, $"at most {Wire.MaxUnitsPerCommand} units per order");
        }
        var command = new CommandMsg {
            Type = type, Param = param, TypeId = typeId, Count = count, Target = target?.Id ?? 0,
            X = position?.X ?? 0, Y = position?.Y ?? 0, Units = ids,
        };
        CommandResultMsg result = await m_connection.SendCommand(command);
        return new CommandResult(result.Code, result.Detail) { CreatedId = result.CreatedId };
    }

    internal async Task<BuildResult> Build(IEnumerable<Villager> builders, UnitType type, Position at, byte orientation)
    {
        CommandResult result = await Command(CommandType.Build, builders, position: at, typeId: type.Id, param: orientation);
        Building? foundation = null;
        if (result.Ok && result.CreatedId != 0) {
            // The foundation shows up in the next update
            await WaitUntilAsync(() => Find<Building>(result.CreatedId) != null, TimeSpan.FromSeconds(3));
            foundation = Find<Building>(result.CreatedId);
        }
        return new BuildResult(result.Code, result.Detail, foundation);
    }

    // -- network thread ---------------------------------------------------------

    private Player PlayerLocked(int id)
    {
        if (!m_players.TryGetValue(id, out Player? player)) {
            player = new Player(this, id, Wire.TeamOfPlayer(id, TeamSize), $"player {id}");
            m_players[id] = player;
        }
        return player;
    }

    private void OnWelcome(WelcomeMsg welcome)
    {
        lock (m_lock) {
            TeamSize = welcome.TeamSize;
            if (Me == null) {
                Me = new Me(this, welcome.PlayerId, welcome.Team, IsObserver ? $"player {welcome.PlayerId}" : m_name) {
                    Color = welcome.Color,
                };
                m_players[welcome.PlayerId] = Me;
                Map = new Map(welcome.MapCols, welcome.MapRows);
            }
        }
    }

    private void OnLobby(LobbyMsg lobby)
    {
        lock (m_lock) {
            TeamSize = lobby.TeamSize;
            Lobby = lobby.Players;
            foreach (LobbyPlayer entry in lobby.Players) {
                Player player = PlayerLocked(entry.PlayerId);
                player.Name = entry.Name;
                player.Team = entry.Team;
                player.IsConnected = entry.Connected;
            }
        }
        Connection.Raise(LobbyChanged, lobby.Players);
    }

    private void OnStart(StartMsg start)
    {
        lock (m_lock) {
            foreach (StartPlayer entry in start.Players) {
                Player player = PlayerLocked(entry.PlayerId);
                player.Name = entry.Name;
                player.Team = entry.Team;
                player.Color = entry.Color;
                player.CivilizationId = entry.CivId;
            }
        }
        m_startReceived = true;
    }

    private void OnSnapshot(SnapshotData snapshot)
    {
        // A snapshot can overtake START (it doesn't go through the reliable queue)
        if (!m_startReceived) {
            return;
        }

        TaskCompletionSource signal;
        lock (m_lock) {
            Map.SetVisibility(snapshot.Visibility);
            Me.Apply(snapshot);
            foreach (PlayerStatus status in snapshot.Players) {
                Player player = PlayerLocked(status.PlayerId);
                player.Team = status.Team;
                player.IsAlive = status.Alive;
                player.IsConnected = status.Connected;
            }

            Dictionary<uint, GameObject> previous = m_objects;
            var next = new Dictionary<uint, GameObject>(previous.Count + 16);
            foreach (UnitData data in snapshot.Units) {
                if (previous.TryGetValue(data.Id, out GameObject? existing) && existing.GetType() == GameObject.ClassFor(data)) {
                    existing.Update(data);
                    next[data.Id] = existing;
                } else {
                    existing?.MarkGone(); // turned into something else (a sheep you took, say)
                    next[data.Id] = GameObject.Create(this, data);
                }
            }
            foreach ((uint id, GameObject known) in previous) {
                if (next.ContainsKey(id)) {
                    continue;
                }
                // Yours and your allies' always come: missing means dead. Others only while in sight:
                // missing on a visible tile means gone, missing under the fog means out of sight.
                if (known.IsMine || known.IsAlly || Map.IsVisible(known.Position)) {
                    known.MarkGone();
                } else {
                    known.MarkHidden();
                    next[id] = known;
                }
            }
            m_objects = next;
            m_timeMs = snapshot.GameTimeMs;
            m_updateNumber = snapshot.Number;

            signal = m_updateSignal;
            m_updateSignal = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        }

        m_started.TrySetResult();
        signal.TrySetResult();
        Connection.Raise(Updated);
    }

    private void OnEvent(EventMsg e)
    {
        switch (e.Type) {
        case EventType.Converted:
            Connection.Raise(Converted, new Conversion(e.A, new UnitType((ushort)e.B), PlayerById((int)e.C), PlayerById((int)e.D), e.Text) {
                Unit = Find(e.A),
            });
            break;
        case EventType.PlayerDefeated: {
            Player player = PlayerById((int)e.A);
            player.IsAlive = false;
            Connection.Raise(PlayerDefeated, player);
            break;
        }
        case EventType.PlayerConnection: {
            Player player = PlayerById((int)e.A);
            player.IsConnected = e.B != 0;
            Connection.Raise(PlayerConnectionChanged, player, player.IsConnected);
            break;
        }
        }
    }

    private void OnGameOver(int winningTeam)
    {
        WinningTeam = winningTeam;
        Connection.Raise(GameOver, winningTeam);
        lock (m_lock) {
            m_updateSignal.TrySetResult(); // wake up whoever waits
        }
    }
}
