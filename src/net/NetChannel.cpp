#include "NetChannel.h"

namespace net {

uint32_t ReliableChannel::queue(const MsgType type, std::vector<uint8_t> payload)
{
    const uint32_t seq = m_nextSeq++;
    Pending &pending = m_pending[seq];
    pending.type = type;
    pending.payload = std::move(payload);
    return seq;
}

std::vector<std::vector<uint8_t>> ReliableChannel::collectOutgoing(const uint32_t token, const uint64_t nowMs, const size_t maxCount)
{
    std::vector<std::vector<uint8_t>> datagrams;
    for (std::pair<const uint32_t, Pending> &entry : m_pending) {
        if (datagrams.size() >= maxCount) {
            break;
        }
        Pending &pending = entry.second;
        if (pending.sent && nowMs - pending.lastSent < ResendIntervalMs) {
            continue;
        }
        pending.sent = true;
        pending.lastSent = nowMs;
        datagrams.push_back(build(pending.type, token, entry.first, pending.payload));
    }
    if (!datagrams.empty()) {
        m_needsAck = false; // they all carry our ack fields
    }
    return datagrams;
}

std::vector<uint8_t> ReliableChannel::buildUnreliable(const MsgType type, const uint32_t token, const std::vector<uint8_t> &payload)
{
    m_needsAck = false;
    return build(type, token, 0, payload);
}

std::vector<uint8_t> ReliableChannel::build(const MsgType type, const uint32_t token, const uint32_t seq, const std::vector<uint8_t> &payload)
{
    Header header;
    header.type = type;
    header.token = token;
    header.seq = seq;
    header.ack = ack();
    header.ackBits = ackBits();

    ByteWriter writer;
    header.write(writer);
    writer.bytes(payload);
    return writer.take();
}

void ReliableChannel::onReceivedHeader(const Header &header)
{
    // Everything up to the cumulative ack is done
    while (!m_pending.empty() && m_pending.begin()->first <= header.ack) {
        m_pending.erase(m_pending.begin());
    }
    for (uint32_t i = 0; i < 32; i++) {
        if (header.ackBits & (1u << i)) {
            m_pending.erase(header.ack + 2 + i);
        }
    }
}

void ReliableChannel::onReliable(const uint32_t seq, const MsgType type, std::vector<uint8_t> payload)
{
    m_needsAck = true;

    if (seq < m_nextExpected || seq >= m_nextExpected + ReceiveWindow) {
        return; // duplicate, or too far ahead (it will be resent)
    }

    m_outOfOrder.emplace(seq, Message{ type, std::move(payload) });

    while (!m_outOfOrder.empty() && m_outOfOrder.begin()->first == m_nextExpected) {
        m_delivered.push_back(std::move(m_outOfOrder.begin()->second));
        m_outOfOrder.erase(m_outOfOrder.begin());
        m_nextExpected++;
    }
}

bool ReliableChannel::popDelivered(Message &message)
{
    if (m_delivered.empty()) {
        return false;
    }
    message = std::move(m_delivered.front());
    m_delivered.pop_front();
    return true;
}

uint32_t ReliableChannel::ackBits() const
{
    uint32_t bits = 0;
    for (const std::pair<const uint32_t, Message> &entry : m_outOfOrder) {
        const int64_t offset = int64_t(entry.first) - int64_t(ack()) - 2;
        if (offset < 0) {
            continue;
        }
        if (offset >= 32) {
            break;
        }
        bits |= 1u << offset;
    }
    return bits;
}

void ReliableChannel::reset()
{
    *this = ReliableChannel();
}

} // namespace net
