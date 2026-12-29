#pragma once

#include "NetProtocol.h"

#include <cstdint>
#include <deque>
#include <map>
#include <vector>

namespace net {

/// One side of a connection: builds datagrams with the ack fields filled in,
/// keeps reliable messages until they are acked and resends them, and
/// delivers received reliable messages exactly once and in order.
///
/// Acks are cumulative (every seq <= ack was received) plus a bitmask for the
/// 32 messages after ack + 1, so out of order arrivals don't need a resend.
class ReliableChannel
{
public:
    static constexpr uint64_t ResendIntervalMs = 200;
    static constexpr uint32_t ReceiveWindow = 1024;

    struct Message {
        MsgType type;
        std::vector<uint8_t> payload;
    };

    /// Queues a reliable message, it goes out on the next collectOutgoing()
    uint32_t queue(const MsgType type, std::vector<uint8_t> payload);

    /// Datagrams to send now: new reliable messages, and the ones not acked in time
    std::vector<std::vector<uint8_t>> collectOutgoing(const uint32_t token, const uint64_t nowMs, const size_t maxCount = 64);

    /// An unreliable datagram (or a bare ack), with the current ack fields
    std::vector<uint8_t> buildUnreliable(const MsgType type, const uint32_t token, const std::vector<uint8_t> &payload = {});

    /// Call for every received datagram, before handling its payload
    void onReceivedHeader(const Header &header);

    /// Call for a received reliable message; it is delivered by popDelivered() once all before it arrived
    void onReliable(const uint32_t seq, const MsgType type, std::vector<uint8_t> payload);
    bool popDelivered(Message &message);

    bool needsAck() const { return m_needsAck; }

    uint32_t ack() const { return m_nextExpected - 1; }
    uint32_t ackBits() const;
    size_t pendingCount() const { return m_pending.size(); }

    void reset();

private:
    std::vector<uint8_t> build(const MsgType type, const uint32_t token, const uint32_t seq, const std::vector<uint8_t> &payload);

    struct Pending {
        MsgType type;
        std::vector<uint8_t> payload;
        uint64_t lastSent = 0;
        bool sent = false;
    };

    uint32_t m_nextSeq = 1;
    std::map<uint32_t, Pending> m_pending;

    uint32_t m_nextExpected = 1;
    std::map<uint32_t, Message> m_outOfOrder;
    std::deque<Message> m_delivered;
    bool m_needsAck = false;
};

} // namespace net
