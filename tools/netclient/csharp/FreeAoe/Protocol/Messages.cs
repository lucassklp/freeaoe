// The messages, as they come off the wire. The object model (Game, Player,
// GameObject...) is built from these; user code doesn't see them.

namespace FreeAoe.Protocol;

internal sealed record WelcomeMsg(int PlayerId, int Team, int Color, int TeamSize, uint Token, int MapCols, int MapRows, bool Running)
{
    // Arguments are evaluated left to right, in wire order
    public static WelcomeMsg Read(ByteReader r) => new(r.U8(), r.U8(), r.U8(), r.U8(), r.U32(), r.U16(), r.U16(), r.U8() != 0);
}

internal sealed record RejectMsg(RejectReason Reason, string Message)
{
    public static RejectMsg Read(ByteReader r) => new((RejectReason)r.U8(), r.Str());
}

internal sealed record LobbyMsg(int TeamSize, IReadOnlyList<LobbyPlayer> Players)
{
    public static LobbyMsg Read(ByteReader r)
    {
        int teamSize = r.U8();
        var players = new List<LobbyPlayer>();
        for (int i = r.U8(); i > 0; i--) {
            players.Add(new LobbyPlayer(r.U8(), r.U8(), r.U8() != 0, (ClientKind)r.U8(), r.Str()));
        }
        return new LobbyMsg(teamSize, players);
    }
}

internal sealed record StartPlayer(int PlayerId, int Team, int Color, int CivId, string Name);

internal sealed record StartMsg(int MapCols, int MapRows, IReadOnlyList<StartPlayer> Players)
{
    public static StartMsg Read(ByteReader r)
    {
        int cols = r.U16(), rows = r.U16();
        var players = new List<StartPlayer>();
        for (int i = r.U8(); i > 0; i--) {
            players.Add(new StartPlayer(r.U8(), r.U8(), r.U8(), r.U16(), r.Str()));
        }
        return new StartMsg(cols, rows, players);
    }
}

internal readonly record struct TerrainTile(int X, int Y, byte Terrain, sbyte Elevation);

internal static class TerrainMsg
{
    public static List<TerrainTile> Read(ByteReader r)
    {
        var tiles = new List<TerrainTile>();
        for (int i = r.U16(); i > 0; i--) {
            tiles.Add(new TerrainTile(r.U16(), r.U16(), r.U8(), r.I8()));
        }
        return tiles;
    }
}

internal sealed record CommandResultMsg(uint CommandId, ResultCode Code, uint CreatedId, string Detail)
{
    public static CommandResultMsg Read(ByteReader r) => new(r.U32(), (ResultCode)r.U8(), r.U32(), r.Str());
}

internal sealed record EventMsg(EventType Type, uint A, uint B, uint C, uint D, string Text)
{
    public static EventMsg Read(ByteReader r) => new((EventType)r.U8(), r.U32(), r.U32(), r.U32(), r.U32(), r.Str());
}

/// <summary>One command, every command has the same layout (unused fields are 0).</summary>
internal sealed class CommandMsg
{
    public CommandType Type { get; init; }
    public byte Param { get; init; }
    public ushort TypeId { get; init; }
    public ushort Count { get; init; }
    public uint Target { get; init; }
    public float X { get; init; }
    public float Y { get; init; }
    public uint[] Units { get; init; } = [];

    public byte[] Write(uint commandId)
    {
        var w = new ByteWriter()
            .U32(commandId).U8((byte)Type).U8(Param).U16(TypeId).U16(Count).U32(Target)
            .F32(X).F32(Y).U16((ushort)Units.Length);
        foreach (uint id in Units) {
            w.U32(id);
        }
        return w.ToArray();
    }
}

internal sealed record PlayerStatus(int PlayerId, int Team, bool Alive, bool Connected);

/// <summary>One unit of a snapshot. Immutable: a GameObject swaps in a new one every update.</summary>
internal sealed class UnitData
{
    public uint Id { get; init; }
    public ushort TypeId { get; init; }
    public byte Owner { get; init; }
    public UnitFlags Flags { get; init; }
    public float X { get; init; }
    public float Y { get; init; }
    public float Z { get; init; }
    public float Angle { get; init; }
    public float Hp { get; init; }
    public float MaxHp { get; init; }
    public float Progress { get; init; }
    public byte ActionType { get; init; }
    public byte UnitState { get; init; }
    public ushort TaskType { get; init; }
    public byte CarryType { get; init; }
    public float CarryAmount { get; init; }
    public uint GarrisonedIn { get; init; }

    // Only sent for own units
    public Stance Stance { get; init; }
    public Formation Formation { get; init; }
    public byte QueueLength { get; init; }
    public ushort Producing { get; init; } = Wire.NoType;
    public bool ProducingResearch { get; init; }
    public float ProductionProgress { get; init; }
    public uint TargetId { get; init; }

    public bool Has(UnitFlags flag) => (Flags & flag) != 0;
}

internal sealed class SnapshotData
{
    public uint Number { get; init; }
    public uint GameTimeMs { get; init; }
    public int PlayerId { get; init; }
    public float Food { get; init; }
    public float Wood { get; init; }
    public float Gold { get; init; }
    public float Stone { get; init; }
    public float PopUsed { get; init; }
    public float PopCap { get; init; }
    public byte Age { get; init; }
    public IReadOnlyList<ushort> Techs { get; init; } = [];
    public IReadOnlyList<PlayerStatus> Players { get; init; } = [];
    public int VisCols { get; init; }
    public int VisRows { get; init; }
    /// <summary>TileVisibility per tile, index y * VisCols + x.</summary>
    public byte[] Visibility { get; init; } = [];
    public IReadOnlyList<UnitData> Units { get; init; } = [];

    public static SnapshotData Read(byte[] data)
    {
        var r = new ByteReader(data);
        uint number = r.U32();
        uint gameTime = r.U32();
        byte playerId = r.U8();
        float food = r.F32(), wood = r.F32(), gold = r.F32(), stone = r.F32(), popUsed = r.F32(), popCap = r.F32();
        byte age = r.U8();

        var techs = new ushort[r.U16()];
        for (int i = 0; i < techs.Length; i++) {
            techs[i] = r.U16();
        }

        var players = new PlayerStatus[r.U8()];
        for (int i = 0; i < players.Length; i++) {
            players[i] = new PlayerStatus(r.U8(), r.U8(), r.U8() != 0, r.U8() != 0);
        }

        int cols = r.U16(), rows = r.U16();
        uint runs = r.U32();
        var visibility = new byte[cols * rows];
        int at = 0;
        for (uint i = 0; i < runs; i++) {
            byte value = r.U8();
            int length = r.U16();
            if (at + length > visibility.Length) {
                throw new FormatException("visibility runs too long");
            }
            visibility.AsSpan(at, length).Fill(value);
            at += length;
        }

        var units = new UnitData[r.U16()];
        for (int i = 0; i < units.Length; i++) {
            uint id = r.U32();
            ushort typeId = r.U16();
            byte owner = r.U8();
            var flags = (UnitFlags)r.U8();
            float x = r.F32(), y = r.F32(), z = r.F32(), angle = r.F32();
            float hp = r.F32(), maxHp = r.F32(), progress = r.F32();
            byte actionType = r.U8(), unitState = r.U8();
            ushort taskType = r.U16();
            byte carryType = r.U8();
            float carryAmount = r.F32();
            uint garrisonedIn = r.U32();

            var stance = Stance.Aggressive;
            var formation = Formation.Line;
            byte queueLength = 0, producingResearch = 0;
            ushort producing = Wire.NoType;
            float productionProgress = 0;
            uint targetId = 0;
            if ((flags & UnitFlags.Own) != 0) {
                stance = (Stance)r.U8();
                formation = (Formation)r.U8();
                queueLength = r.U8();
                producing = r.U16();
                producingResearch = r.U8();
                productionProgress = r.F32();
                targetId = r.U32();
            }

            units[i] = new UnitData {
                Id = id, TypeId = typeId, Owner = owner, Flags = flags,
                X = x, Y = y, Z = z, Angle = angle, Hp = hp, MaxHp = maxHp, Progress = progress,
                ActionType = actionType, UnitState = unitState, TaskType = taskType,
                CarryType = carryType, CarryAmount = carryAmount, GarrisonedIn = garrisonedIn,
                Stance = stance, Formation = formation, QueueLength = queueLength, Producing = producing,
                ProducingResearch = producingResearch != 0, ProductionProgress = productionProgress, TargetId = targetId,
            };
        }

        return new SnapshotData {
            Number = number, GameTimeMs = gameTime, PlayerId = playerId,
            Food = food, Wood = wood, Gold = gold, Stone = stone, PopUsed = popUsed, PopCap = popCap, Age = age,
            Techs = techs, Players = players, VisCols = cols, VisRows = rows, Visibility = visibility, Units = units,
        };
    }
}
