// The wire format: constants, the 24 byte header and little endian (de)serialization.
// Same values as src/net/NetProtocol.h; doc/net-api.md documents every field.

using System.Buffers.Binary;
using System.Text;

namespace FreeAoe.Protocol;

internal static class Wire
{
    public const uint Magic = 0x454F4146; // "FAOE" as bytes
    public const byte Version = 2;
    public const int HeaderSize = 24;
    public const ushort NoType = 0xFFFF;
    public const byte NoResource = 0xFF;
    public const int MaxUnitsPerCommand = 200;
    public const int MaxTrainCount = 20;

    public static bool IsReliable(MsgType type) => type is MsgType.Command or MsgType.Lobby or MsgType.Start
        or MsgType.Terrain or MsgType.CommandResult or MsgType.Event or MsgType.GameOver;

    /// <summary>Team 1 is players 1..teamSize, team 2 is teamSize+1..2*teamSize, 0 is gaia.</summary>
    public static int TeamOfPlayer(int playerId, int teamSize) =>
        playerId <= 0 || playerId > teamSize * 2 ? 0 : playerId <= teamSize ? 1 : 2;
}

internal enum MsgType : byte
{
    // Client -> server
    Hello = 1,
    Command = 2,
    Ping = 3,
    Bye = 4,
    Ack = 5,

    // Server -> client
    Welcome = 10,
    Reject = 11,
    Lobby = 12,
    Start = 13,
    SnapshotFragment = 14,
    Terrain = 15,
    CommandResult = 16,
    Event = 17,
    GameOver = 18,
    Pong = 19,
}

internal enum CommandType : byte
{
    Move = 1,
    ActOn = 2,
    Build = 3,
    Train = 4,
    Research = 5,
    Stop = 6,
    Stance = 7,
    Garrison = 8,
    Ungarrison = 9,
    Delete = 10,
    Resign = 11,
    Formation = 12,
}

internal enum EventType : byte
{
    Converted = 1,        // A = unit id, B = unit type, C = previous owner, D = new owner
    PlayerDefeated = 2,   // A = player id
    PlayerConnection = 3, // A = player id, B = 1 connected / 0 disconnected
}

[Flags]
internal enum UnitFlags : byte
{
    None = 0,
    Own = 1 << 0,
    Ally = 1 << 1,
    Enemy = 1 << 2,
    Gaia = 1 << 3,
    Building = 1 << 4,
    Garrisoned = 1 << 5,
    Dying = 1 << 6,
}

internal sealed class ByteWriter
{
    private readonly List<byte> m_data = [];

    public ByteWriter U8(byte v) { m_data.Add(v); return this; }
    public ByteWriter U16(ushort v) { Span<byte> b = stackalloc byte[2]; BinaryPrimitives.WriteUInt16LittleEndian(b, v); m_data.AddRange(b); return this; }
    public ByteWriter U32(uint v) { Span<byte> b = stackalloc byte[4]; BinaryPrimitives.WriteUInt32LittleEndian(b, v); m_data.AddRange(b); return this; }
    public ByteWriter F32(float v) { Span<byte> b = stackalloc byte[4]; BinaryPrimitives.WriteSingleLittleEndian(b, v); m_data.AddRange(b); return this; }
    public ByteWriter Bytes(ReadOnlySpan<byte> v) { m_data.AddRange(v); return this; }

    public ByteWriter Str(string s)
    {
        byte[] raw = Encoding.UTF8.GetBytes(s);
        int length = Math.Min(raw.Length, ushort.MaxValue);
        U16((ushort)length);
        m_data.AddRange(raw.AsSpan(0, length));
        return this;
    }

    public byte[] ToArray() => [.. m_data];
}

/// <summary>Throws FormatException when the data runs out.</summary>
internal sealed class ByteReader(byte[] data, int offset = 0)
{
    private int m_pos = offset;

    public int Remaining => data.Length - m_pos;

    private ReadOnlySpan<byte> Take(int count)
    {
        if (m_pos + count > data.Length) {
            throw new FormatException("message too short");
        }
        ReadOnlySpan<byte> span = data.AsSpan(m_pos, count);
        m_pos += count;
        return span;
    }

    public byte U8() => Take(1)[0];
    public sbyte I8() => (sbyte)Take(1)[0];
    public ushort U16() => BinaryPrimitives.ReadUInt16LittleEndian(Take(2));
    public uint U32() => BinaryPrimitives.ReadUInt32LittleEndian(Take(4));
    public float F32() => BinaryPrimitives.ReadSingleLittleEndian(Take(4));
    public string Str() => Encoding.UTF8.GetString(Take(U16()));
    public byte[] Rest() => Take(Remaining).ToArray();
}

internal readonly record struct Header(MsgType Type, uint Token, uint Seq, uint Ack, uint AckBits)
{
    public static Header? Read(ByteReader r)
    {
        if (r.Remaining < Wire.HeaderSize) {
            return null;
        }
        uint magic = r.U32();
        byte version = r.U8();
        var type = (MsgType)r.U8();
        r.U16(); // reserved
        var header = new Header(type, r.U32(), r.U32(), r.U32(), r.U32());
        return magic == Wire.Magic && version == Wire.Version ? header : null;
    }

    public void Write(ByteWriter w) =>
        w.U32(Wire.Magic).U8(Wire.Version).U8((byte)Type).U16(0).U32(Token).U32(Seq).U32(Ack).U32(AckBits);
}
