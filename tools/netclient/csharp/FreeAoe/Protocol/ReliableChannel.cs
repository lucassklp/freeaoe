namespace FreeAoe.Protocol;

/// <summary>
/// Reliable messages over UDP, the same rules as src/net/NetChannel.cpp:
/// resent every 200 ms until acked, delivered once and in order.
/// Every datagram's header acks what we got: ack = last in-order seq, bit i of
/// ackBits = seq ack + 2 + i also arrived.
/// </summary>
internal sealed class ReliableChannel
{
    private const double ResendInterval = 0.2;
    private const uint ReceiveWindow = 1024;
    private const int MaxPerFlush = 64;

    private uint m_nextSeq;
    private readonly SortedDictionary<uint, (MsgType Type, byte[] Payload, double LastSent)> m_outgoing = [];
    private uint m_nextExpected;
    private readonly Dictionary<uint, (MsgType, byte[])> m_outOfOrder = [];
    private readonly List<(MsgType, byte[])> m_delivered = [];

    public bool NeedsAck { get; private set; }

    public ReliableChannel() => Reset();

    public void Reset()
    {
        m_nextSeq = 1;
        m_outgoing.Clear();
        m_nextExpected = 1;
        m_outOfOrder.Clear();
        m_delivered.Clear();
        NeedsAck = false;
    }

    private uint Ack => m_nextExpected - 1;

    private uint AckBits
    {
        get {
            uint bits = 0;
            foreach (uint seq in m_outOfOrder.Keys) {
                long offset = (long)seq - Ack - 2;
                if (offset is >= 0 and < 32) {
                    bits |= 1u << (int)offset;
                }
            }
            return bits;
        }
    }

    private byte[] Build(MsgType type, uint token, uint seq, byte[]? payload)
    {
        var w = new ByteWriter();
        new Header(type, token, seq, Ack, AckBits).Write(w);
        if (payload != null) {
            w.Bytes(payload);
        }
        return w.ToArray();
    }

    public void Queue(MsgType type, byte[] payload) => m_outgoing[m_nextSeq++] = (type, payload, double.NegativeInfinity);

    /// <summary>New reliable messages, and the ones not acked in time.</summary>
    public List<byte[]> CollectOutgoing(uint token, double now)
    {
        var datagrams = new List<byte[]>();
        foreach (uint seq in m_outgoing.Keys.ToList()) {
            (MsgType type, byte[] payload, double lastSent) = m_outgoing[seq];
            if (now - lastSent < ResendInterval) {
                continue;
            }
            m_outgoing[seq] = (type, payload, now);
            datagrams.Add(Build(type, token, seq, payload));
            if (datagrams.Count >= MaxPerFlush) {
                break;
            }
        }
        if (datagrams.Count > 0) {
            NeedsAck = false;
        }
        return datagrams;
    }

    public byte[] BuildUnreliable(MsgType type, uint token, byte[]? payload = null)
    {
        NeedsAck = false;
        return Build(type, token, 0, payload);
    }

    public void OnHeader(uint ack, uint ackBits)
    {
        foreach (uint seq in m_outgoing.Keys.Where(s => s <= ack).ToList()) {
            m_outgoing.Remove(seq);
        }
        for (int i = 0; i < 32; i++) {
            if ((ackBits & (1u << i)) != 0) {
                m_outgoing.Remove(ack + 2 + (uint)i);
            }
        }
    }

    public void OnReliable(uint seq, MsgType type, byte[] payload)
    {
        NeedsAck = true;
        if (seq < m_nextExpected || seq >= m_nextExpected + ReceiveWindow) {
            return; // a duplicate, or too far ahead
        }
        m_outOfOrder[seq] = (type, payload);
        while (m_outOfOrder.Remove(m_nextExpected, out (MsgType, byte[]) message)) {
            m_delivered.Add(message);
            m_nextExpected++;
        }
    }

    public List<(MsgType Type, byte[] Payload)> TakeDelivered()
    {
        List<(MsgType, byte[])> delivered = [.. m_delivered];
        m_delivered.Clear();
        return delivered;
    }
}
