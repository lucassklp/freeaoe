// The UDP session with the server: join, keepalive, reconnect, reliable channel,
// snapshot fragments. A background thread does the networking and raises the
// events below for every message; Game turns them into objects.

using System.Diagnostics;
using System.Net;
using System.Net.Sockets;

namespace FreeAoe.Protocol;

internal sealed class Connection : IDisposable
{
    private const double PingInterval = 1.0;
    private const double HelloInterval = 0.5;
    private const double LostAfter = 3.0;
    private const double ReconnectInterval = 1.0;

    private readonly IPEndPoint m_server;
    private readonly Socket m_socket;
    private readonly object m_lock = new();
    private readonly ReliableChannel m_channel = new();
    private readonly Stopwatch m_clock = Stopwatch.StartNew();
    private readonly Dictionary<uint, TaskCompletionSource<CommandResultMsg>> m_pending = [];
    private readonly TaskCompletionSource m_welcome = new(TaskCreationOptions.RunContinuationsAsynchronously);

    private readonly string m_name;
    private readonly byte m_team;
    private readonly ClientKind m_kind;
    private readonly byte m_watch;

    private Thread? m_thread;
    private volatile bool m_running;
    private bool m_closed;
    private bool m_reconnecting; // sent a Hello with our token: the next Welcome starts the channel over
    private uint m_nextCommandId = 1;
    private double m_lastHeard, m_lastPing, m_lastHello = double.NegativeInfinity;

    private readonly Dictionary<ushort, byte[]> m_fragments = [];
    private uint m_fragmentId, m_completedId;
    private ushort m_fragmentCount;

    public uint Token { get; private set; }
    public double? RttMs { get; private set; }

    // Raised on the network thread, in the order the messages arrive
    public event Action<WelcomeMsg>? Welcomed;
    public event Action<LobbyMsg>? LobbyReceived;
    public event Action<StartMsg>? StartReceived;
    public event Action<SnapshotData>? SnapshotReceived;
    public event Action<List<TerrainTile>>? TerrainReceived;
    public event Action<EventMsg>? EventReceived;
    public event Action<int>? GameOverReceived;

    public Connection(string host, int port, string name, int team, ClientKind kind, int watch)
    {
        IPAddress address = IPAddress.TryParse(host, out IPAddress? parsed) ? parsed
            : Dns.GetHostAddresses(host).First(a => a.AddressFamily == AddressFamily.InterNetwork);
        m_server = new IPEndPoint(address, port);
        m_name = name;
        m_team = (byte)team;
        m_kind = kind;
        m_watch = (byte)watch;

        m_socket = new Socket(AddressFamily.InterNetwork, SocketType.Dgram, ProtocolType.Udp);
        m_socket.Bind(new IPEndPoint(IPAddress.Any, 0));
        m_socket.ReceiveTimeout = 20;
    }

    private double Now => m_clock.Elapsed.TotalSeconds;
    private uint NowMs => (uint)(m_clock.ElapsedMilliseconds & 0xFFFFFFFF);

    /// <summary>Returns once the server gave us a slot; throws RejectedException or TimeoutException.</summary>
    public async Task ConnectAsync(TimeSpan timeout)
    {
        m_running = true;
        m_thread = new Thread(Loop) { IsBackground = true, Name = "freeaoe-net" };
        m_thread.Start();
        try {
            await m_welcome.Task.WaitAsync(timeout);
        } catch (TimeoutException) {
            m_running = false;
            throw new TimeoutException($"the server at {m_server} did not answer");
        }
    }

    public Task<CommandResultMsg> SendCommand(CommandMsg command)
    {
        var done = new TaskCompletionSource<CommandResultMsg>(TaskCreationOptions.RunContinuationsAsynchronously);
        lock (m_lock) {
            if (!m_running || Token == 0) {
                done.SetException(new InvalidOperationException("not connected to the server"));
                return done.Task;
            }
            uint commandId = m_nextCommandId++;
            m_pending[commandId] = done;
            m_channel.Queue(MsgType.Command, command.Write(commandId));
        }
        return done.Task;
    }

    /// <summary>Leaves the match: the server counts it as resigning once the match runs.</summary>
    public void Close()
    {
        lock (m_lock) {
            if (m_closed) {
                return;
            }
            m_closed = true;
        }
        if (m_running && Token != 0) {
            byte[] bye;
            lock (m_lock) {
                bye = m_channel.BuildUnreliable(MsgType.Bye, Token);
            }
            for (int i = 0; i < 3; i++) {
                Send(bye);
            }
        }
        m_running = false;
        m_thread?.Join(1000);
        m_socket.Dispose();
        FailPending(new OperationCanceledException("left the match"));
    }

    public void Dispose() => Close();

    private void FailPending(Exception error)
    {
        List<TaskCompletionSource<CommandResultMsg>> pending;
        lock (m_lock) {
            pending = [.. m_pending.Values];
            m_pending.Clear();
        }
        foreach (TaskCompletionSource<CommandResultMsg> done in pending) {
            done.TrySetException(error);
        }
    }

    // -- network thread --------------------------------------------------------

    private void Send(byte[] datagram)
    {
        try {
            m_socket.SendTo(datagram, m_server);
        } catch (SocketException) {
        } catch (ObjectDisposedException) {
        }
    }

    private void SendHello()
    {
        var w = new ByteWriter().Str(m_name).U8((byte)m_kind).U8(m_team);
        if (m_kind == ClientKind.Observer) {
            w.U8(m_watch);
        }
        m_reconnecting = Token != 0;
        Send(m_channel.BuildUnreliable(MsgType.Hello, Token, w.ToArray()));
    }

    private void Loop()
    {
        var buffer = new byte[2048];
        EndPoint sender = new IPEndPoint(IPAddress.Any, 0);
        while (m_running) {
            double now = Now;
            lock (m_lock) {
                bool welcomed = m_welcome.Task.IsCompleted;
                if (!welcomed && now - m_lastHello >= HelloInterval) {
                    m_lastHello = now;
                    SendHello();
                } else if (welcomed && (m_reconnecting || now - m_lastHeard > LostAfter) && now - m_lastHello >= ReconnectInterval) {
                    // Lost the server: knock with our token until its Welcome comes back
                    // (snapshots may come back before it, they don't count)
                    m_lastHello = now;
                    SendHello();
                }
                // While reconnecting the server has a new channel and we the old one:
                // send nothing else until the Welcome, or it would start over again
                if (Token != 0 && !m_reconnecting) {
                    if (now - m_lastPing >= PingInterval) {
                        m_lastPing = now;
                        Send(m_channel.BuildUnreliable(MsgType.Ping, Token, new ByteWriter().U32(NowMs).ToArray()));
                    }
                    foreach (byte[] datagram in m_channel.CollectOutgoing(Token, now)) {
                        Send(datagram);
                    }
                    if (m_channel.NeedsAck) {
                        Send(m_channel.BuildUnreliable(MsgType.Ack, Token));
                    }
                }
            }

            int received;
            try {
                received = m_socket.ReceiveFrom(buffer, ref sender);
            } catch (SocketException) {
                continue; // timeout, or the port is not open (yet)
            } catch (ObjectDisposedException) {
                return;
            }
            if (!sender.Equals(m_server)) {
                continue;
            }
            try {
                Handle(buffer.AsSpan(0, received).ToArray());
            } catch (FormatException) {
                // malformed, ignore
            }
        }
    }

    private void Handle(byte[] data)
    {
        var r = new ByteReader(data);
        if (Header.Read(r) is not { } header) {
            return;
        }

        WelcomeMsg? welcome = null;
        SnapshotData? snapshot = null;
        bool reconnected = false;
        List<(MsgType Type, byte[] Payload)> delivered;
        lock (m_lock) {
            switch (header.Type) {
            case MsgType.Reject: {
                RejectMsg reject = RejectMsg.Read(r);
                m_running = false; // stop knocking
                m_welcome.TrySetException(new RejectedException(reject.Reason, $"{reject.Message} ({reject.Reason})"));
                return;
            }
            case MsgType.Welcome:
                welcome = WelcomeMsg.Read(r);
                // The server starts its channel over only for a Hello that carries our token;
                // a Welcome repeated for a plain Hello (we knock twice while waiting) changes nothing
                if (m_reconnecting) {
                    m_channel.Reset();
                    m_reconnecting = false;
                    reconnected = true;
                }
                Token = welcome.Token;
                m_lastHeard = Now;
                break;
            default:
                if (header.Token != Token || Token == 0 || m_reconnecting) {
                    return; // (reconnecting: belongs to a channel one side has dropped)
                }
                m_lastHeard = Now;
                m_channel.OnHeader(header.Ack, header.AckBits);
                if (header.Type == MsgType.SnapshotFragment) {
                    snapshot = OnFragment(r);
                } else if (header.Type == MsgType.Pong) {
                    RttMs = (NowMs - r.U32()) & 0xFFFFFFFF;
                } else if (header.Seq != 0 && Wire.IsReliable(header.Type)) {
                    m_channel.OnReliable(header.Seq, header.Type, r.Rest());
                }
                break;
            }
            delivered = m_channel.TakeDelivered();
        }

        if (welcome != null) {
            if (reconnected) {
                // Commands still in flight may or may not have run on the server
                FailPending(new ConnectionLostException("the connection was reset; the command may or may not have run"));
            }
            Raise(Welcomed, welcome);
            m_welcome.TrySetResult();
            return;
        }
        if (snapshot != null) {
            Raise(SnapshotReceived, snapshot);
        }
        foreach ((MsgType type, byte[] payload) in delivered) {
            try {
                Dispatch(type, new ByteReader(payload));
            } catch (FormatException) {
                // malformed, ignore
            }
        }
    }

    private SnapshotData? OnFragment(ByteReader r)
    {
        uint fragmentId = r.U32();
        ushort index = r.U16(), count = r.U16();
        byte[] data = r.Rest();

        // Only the newest snapshot matters, a late fragment of an older one is dropped
        if (fragmentId <= m_completedId || fragmentId < m_fragmentId || count == 0 || index >= count) {
            return null;
        }
        if (fragmentId != m_fragmentId) {
            m_fragmentId = fragmentId;
            m_fragmentCount = count;
            m_fragments.Clear();
        }
        m_fragments[index] = data;
        if (m_fragments.Count < m_fragmentCount) {
            return null;
        }

        byte[] whole = Enumerable.Range(0, m_fragmentCount).SelectMany(i => m_fragments[(ushort)i]).ToArray();
        m_fragments.Clear();
        m_completedId = fragmentId;
        return SnapshotData.Read(whole);
    }

    private void Dispatch(MsgType type, ByteReader r)
    {
        switch (type) {
        case MsgType.Lobby:
            Raise(LobbyReceived, LobbyMsg.Read(r));
            break;
        case MsgType.Start:
            Raise(StartReceived, StartMsg.Read(r));
            break;
        case MsgType.Terrain:
            Raise(TerrainReceived, TerrainMsg.Read(r));
            break;
        case MsgType.CommandResult: {
            CommandResultMsg result = CommandResultMsg.Read(r);
            TaskCompletionSource<CommandResultMsg>? done;
            lock (m_lock) {
                m_pending.Remove(result.CommandId, out done);
            }
            done?.TrySetResult(result);
            break;
        }
        case MsgType.Event:
            Raise(EventReceived, EventMsg.Read(r));
            break;
        case MsgType.GameOver:
            Raise(GameOverReceived, (int)r.U8());
            break;
        }
    }

    // A broken handler must not kill the network thread
    internal static void Raise(Action? handler) => Guard(handler, h => h());
    internal static void Raise<T>(Action<T>? handler, T value) => Guard(handler, h => h(value));
    internal static void Raise<T1, T2>(Action<T1, T2>? handler, T1 a, T2 b) => Guard(handler, h => h(a, b));

    private static void Guard<THandler>(THandler? handler, Action<THandler> call) where THandler : Delegate
    {
        if (handler == null) {
            return;
        }
        try {
            call(handler);
        } catch (Exception error) {
            Console.Error.WriteLine($"freeaoe: event handler failed: {error}");
        }
    }
}
