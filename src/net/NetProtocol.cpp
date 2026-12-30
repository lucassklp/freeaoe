#include "NetProtocol.h"

#include <algorithm>

namespace net {

const char *msgTypeName(const MsgType type)
{
    switch (type) {
    case MsgType::Hello: return "HELLO";
    case MsgType::Command: return "COMMAND";
    case MsgType::Ping: return "PING";
    case MsgType::Bye: return "BYE";
    case MsgType::Ack: return "ACK";
    case MsgType::Welcome: return "WELCOME";
    case MsgType::Reject: return "REJECT";
    case MsgType::Lobby: return "LOBBY";
    case MsgType::Start: return "START";
    case MsgType::SnapshotFragment: return "SNAPSHOT";
    case MsgType::Terrain: return "TERRAIN";
    case MsgType::CommandResult: return "CMD_RESULT";
    case MsgType::Event: return "EVENT";
    case MsgType::GameOver: return "GAME_OVER";
    case MsgType::Pong: return "PONG";
    }
    return "UNKNOWN";
}

const char *commandTypeName(const CommandType type)
{
    switch (type) {
    case CommandType::Move: return "MOVE";
    case CommandType::ActOn: return "ACT_ON";
    case CommandType::Build: return "BUILD";
    case CommandType::Train: return "TRAIN";
    case CommandType::Research: return "RESEARCH";
    case CommandType::Stop: return "STOP";
    case CommandType::Stance: return "STANCE";
    case CommandType::Garrison: return "GARRISON";
    case CommandType::Ungarrison: return "UNGARRISON";
    case CommandType::Delete: return "DELETE";
    case CommandType::Resign: return "RESIGN";
    case CommandType::Formation: return "FORMATION";
    }
    return "UNKNOWN";
}

const char *resultCodeName(const ResultCode code)
{
    switch (code) {
    case ResultCode::Ok: return "ok";
    case ResultCode::NotOwner: return "not_owner";
    case ResultCode::TargetNotVisible: return "target_not_visible";
    case ResultCode::FriendlyTarget: return "friendly_target";
    case ResultCode::CantAfford: return "cant_afford";
    case ResultCode::InvalidPosition: return "invalid_position";
    case ResultCode::InvalidType: return "invalid_type";
    case ResultCode::NoTask: return "no_task";
    case ResultCode::NotRunning: return "not_running";
    case ResultCode::InvalidCommand: return "invalid_command";
    case ResultCode::NotAvailable: return "not_available";
    case ResultCode::CantConvert: return "cant_convert";
    }
    return "unknown";
}

////////////////////////////////////////////////////////////////////////////////

void ByteWriter::str(const std::string &s)
{
    const size_t length = std::min<size_t>(s.size(), 0xFFFF);
    u16(uint16_t(length));
    bytes(reinterpret_cast<const uint8_t *>(s.data()), length);
}

void ByteReader::get(void *v, const size_t n)
{
    if (!m_ok || m_size - m_pos < n) {
        m_ok = false;
        std::memset(v, 0, n);
        return;
    }
    std::memcpy(v, m_data + m_pos, n);
    m_pos += n;
}

std::string ByteReader::str()
{
    const uint16_t length = u16();
    if (!m_ok || m_size - m_pos < length) {
        m_ok = false;
        return {};
    }
    std::string s(reinterpret_cast<const char *>(m_data + m_pos), length);
    m_pos += length;
    return s;
}

std::vector<uint8_t> ByteReader::rest()
{
    std::vector<uint8_t> data(m_data + m_pos, m_data + m_size);
    m_pos = m_size;
    return data;
}

////////////////////////////////////////////////////////////////////////////////

void Header::write(ByteWriter &w) const
{
    w.u32(Magic);
    w.u8(ProtocolVersion);
    w.u8(uint8_t(type));
    w.u16(0);
    w.u32(token);
    w.u32(seq);
    w.u32(ack);
    w.u32(ackBits);
}

std::optional<Header> Header::read(ByteReader &r)
{
    if (r.u32() != Magic) {
        return std::nullopt;
    }
    if (r.u8() != ProtocolVersion) {
        return std::nullopt;
    }
    Header h;
    h.type = MsgType(r.u8());
    r.u16();
    h.token = r.u32();
    h.seq = r.u32();
    h.ack = r.u32();
    h.ackBits = r.u32();
    if (!r.ok()) {
        return std::nullopt;
    }
    return h;
}

////////////////////////////////////////////////////////////////////////////////

void HelloMsg::write(ByteWriter &w) const
{
    w.str(name);
    w.u8(uint8_t(kind));
    w.u8(team);
    if (kind == ClientKind::Observer) {
        w.u8(watch);
    }
}

bool HelloMsg::read(ByteReader &r)
{
    name = r.str();
    kind = ClientKind(r.u8());
    team = r.u8();
    watch = 0;
    if (r.ok() && r.remaining() > 0) {
        watch = r.u8();
    }
    return r.ok();
}

void WelcomeMsg::write(ByteWriter &w) const
{
    w.u8(playerId);
    w.u8(team);
    w.u8(color);
    w.u8(teamSize);
    w.u32(token);
    w.u16(mapCols);
    w.u16(mapRows);
    w.u8(running);
}

bool WelcomeMsg::read(ByteReader &r)
{
    playerId = r.u8();
    team = r.u8();
    color = r.u8();
    teamSize = r.u8();
    token = r.u32();
    mapCols = r.u16();
    mapRows = r.u16();
    running = r.u8();
    return r.ok();
}

void RejectMsg::write(ByteWriter &w) const
{
    w.u8(uint8_t(reason));
    w.str(message);
}

bool RejectMsg::read(ByteReader &r)
{
    reason = RejectReason(r.u8());
    message = r.str();
    return r.ok();
}

void LobbyMsg::write(ByteWriter &w) const
{
    w.u8(teamSize);
    w.u8(uint8_t(players.size()));
    for (const Entry &e : players) {
        w.u8(e.playerId);
        w.u8(e.team);
        w.u8(e.connected);
        w.u8(uint8_t(e.kind));
        w.str(e.name);
    }
}

bool LobbyMsg::read(ByteReader &r)
{
    teamSize = r.u8();
    const uint8_t count = r.u8();
    players.clear();
    for (int i = 0; i < count && r.ok(); i++) {
        Entry e;
        e.playerId = r.u8();
        e.team = r.u8();
        e.connected = r.u8();
        e.kind = ClientKind(r.u8());
        e.name = r.str();
        players.push_back(e);
    }
    return r.ok();
}

void StartMsg::write(ByteWriter &w) const
{
    w.u16(mapCols);
    w.u16(mapRows);
    w.u8(uint8_t(players.size()));
    for (const Entry &e : players) {
        w.u8(e.playerId);
        w.u8(e.team);
        w.u8(e.color);
        w.u16(e.civId);
        w.str(e.name);
    }
}

bool StartMsg::read(ByteReader &r)
{
    mapCols = r.u16();
    mapRows = r.u16();
    const uint8_t count = r.u8();
    players.clear();
    for (int i = 0; i < count && r.ok(); i++) {
        Entry e;
        e.playerId = r.u8();
        e.team = r.u8();
        e.color = r.u8();
        e.civId = r.u16();
        e.name = r.str();
        players.push_back(e);
    }
    return r.ok();
}

void CommandMsg::write(ByteWriter &w) const
{
    w.u32(commandId);
    w.u8(uint8_t(type));
    w.u8(param);
    w.u16(typeId);
    w.u16(count);
    w.u32(target);
    w.f32(x);
    w.f32(y);
    w.u16(uint16_t(std::min<size_t>(units.size(), 0xFFFF)));
    for (size_t i = 0; i < units.size() && i < 0xFFFF; i++) {
        w.u32(units[i]);
    }
}

bool CommandMsg::read(ByteReader &r)
{
    commandId = r.u32();
    type = CommandType(r.u8());
    param = r.u8();
    typeId = r.u16();
    count = r.u16();
    target = r.u32();
    x = r.f32();
    y = r.f32();
    const uint16_t unitCount = r.u16();
    if (!r.ok() || r.remaining() < unitCount * 4u) {
        return false;
    }
    units.resize(unitCount);
    for (uint32_t &unit : units) {
        unit = r.u32();
    }
    return r.ok();
}

void CommandResultMsg::write(ByteWriter &w) const
{
    w.u32(commandId);
    w.u8(uint8_t(code));
    w.u32(createdId);
    w.str(detail);
}

bool CommandResultMsg::read(ByteReader &r)
{
    commandId = r.u32();
    code = ResultCode(r.u8());
    createdId = r.u32();
    detail = r.str();
    return r.ok();
}

void EventMsg::write(ByteWriter &w) const
{
    w.u8(uint8_t(type));
    w.u32(a);
    w.u32(b);
    w.u32(c);
    w.u32(d);
    w.str(text);
}

bool EventMsg::read(ByteReader &r)
{
    type = EventType(r.u8());
    a = r.u32();
    b = r.u32();
    c = r.u32();
    d = r.u32();
    text = r.str();
    return r.ok();
}

void GameOverMsg::write(ByteWriter &w) const
{
    w.u8(winningTeam);
}

bool GameOverMsg::read(ByteReader &r)
{
    winningTeam = r.u8();
    return r.ok();
}

void TerrainMsg::write(ByteWriter &w) const
{
    w.u16(uint16_t(tiles.size()));
    for (const Tile &t : tiles) {
        w.u16(t.x);
        w.u16(t.y);
        w.u8(t.terrain);
        w.i8(t.elevation);
    }
}

bool TerrainMsg::read(ByteReader &r)
{
    const uint16_t count = r.u16();
    if (!r.ok() || r.remaining() < count * 6u) {
        return false;
    }
    tiles.resize(count);
    for (Tile &t : tiles) {
        t.x = r.u16();
        t.y = r.u16();
        t.terrain = r.u8();
        t.elevation = r.i8();
    }
    return r.ok();
}

////////////////////////////////////////////////////////////////////////////////

void writeVisibilityRle(ByteWriter &w, const std::vector<uint8_t> &tiles)
{
    struct Run { uint8_t value; uint16_t length; };
    std::vector<Run> runs;
    for (const uint8_t value : tiles) {
        if (!runs.empty() && runs.back().value == value && runs.back().length < 0xFFFF) {
            runs.back().length++;
        } else {
            runs.push_back({ value, 1 });
        }
    }
    w.u32(uint32_t(runs.size()));
    for (const Run &run : runs) {
        w.u8(run.value);
        w.u16(run.length);
    }
}

bool readVisibilityRle(ByteReader &r, const size_t tileCount, std::vector<uint8_t> &tiles)
{
    tiles.clear();
    tiles.reserve(tileCount);
    const uint32_t runCount = r.u32();
    if (!r.ok() || r.remaining() < runCount * 3ull) {
        return false;
    }
    for (uint32_t i = 0; i < runCount; i++) {
        const uint8_t value = r.u8();
        const uint16_t length = r.u16();
        if (tiles.size() + length > tileCount) {
            return false;
        }
        tiles.insert(tiles.end(), length, value);
    }
    return r.ok() && tiles.size() == tileCount;
}

void SnapshotMsg::write(ByteWriter &w) const
{
    w.u32(number);
    w.u32(gameTime);
    w.u8(playerId);

    w.f32(food);
    w.f32(wood);
    w.f32(gold);
    w.f32(stone);
    w.f32(popUsed);
    w.f32(popCap);
    w.u8(age);

    w.u16(uint16_t(techs.size()));
    for (const uint16_t tech : techs) {
        w.u16(tech);
    }

    w.u8(uint8_t(players.size()));
    for (const PlayerInfo &p : players) {
        w.u8(p.playerId);
        w.u8(p.team);
        w.u8(p.alive);
        w.u8(p.connected);
    }

    w.u16(visCols);
    w.u16(visRows);
    writeVisibilityRle(w, visibility);

    w.u16(uint16_t(std::min<size_t>(units.size(), 0xFFFF)));
    for (size_t i = 0; i < units.size() && i < 0xFFFF; i++) {
        const SnapshotUnit &u = units[i];
        w.u32(u.id);
        w.u16(u.typeId);
        w.u8(u.owner);
        w.u8(u.flags);
        w.f32(u.x);
        w.f32(u.y);
        w.f32(u.z);
        w.f32(u.angle);
        w.f32(u.hp);
        w.f32(u.maxHp);
        w.f32(u.progress);
        w.u8(u.actionType);
        w.u8(u.unitState);
        w.u16(u.taskType);
        w.u8(u.carryType);
        w.f32(u.carryAmount);
        w.u32(u.garrisonedIn);
        if (u.flags & UnitFlags::Own) {
            w.u8(u.stance);
            w.u8(u.formation);
            w.u8(u.queueLength);
            w.u16(u.producing);
            w.u8(u.producingResearch);
            w.f32(u.productionProgress);
            w.u32(u.targetId);
        }
    }
}

bool SnapshotMsg::read(ByteReader &r)
{
    number = r.u32();
    gameTime = r.u32();
    playerId = r.u8();

    food = r.f32();
    wood = r.f32();
    gold = r.f32();
    stone = r.f32();
    popUsed = r.f32();
    popCap = r.f32();
    age = r.u8();

    const uint16_t techCount = r.u16();
    techs.clear();
    for (int i = 0; i < techCount && r.ok(); i++) {
        techs.push_back(r.u16());
    }

    const uint8_t playerCount = r.u8();
    players.clear();
    for (int i = 0; i < playerCount && r.ok(); i++) {
        PlayerInfo p;
        p.playerId = r.u8();
        p.team = r.u8();
        p.alive = r.u8();
        p.connected = r.u8();
        players.push_back(p);
    }

    visCols = r.u16();
    visRows = r.u16();
    if (!r.ok() || !readVisibilityRle(r, size_t(visCols) * visRows, visibility)) {
        return false;
    }

    const uint16_t unitCount = r.u16();
    units.clear();
    units.reserve(unitCount);
    for (int i = 0; i < unitCount && r.ok(); i++) {
        SnapshotUnit u;
        u.id = r.u32();
        u.typeId = r.u16();
        u.owner = r.u8();
        u.flags = r.u8();
        u.x = r.f32();
        u.y = r.f32();
        u.z = r.f32();
        u.angle = r.f32();
        u.hp = r.f32();
        u.maxHp = r.f32();
        u.progress = r.f32();
        u.actionType = r.u8();
        u.unitState = r.u8();
        u.taskType = r.u16();
        u.carryType = r.u8();
        u.carryAmount = r.f32();
        u.garrisonedIn = r.u32();
        if (u.flags & UnitFlags::Own) {
            u.stance = r.u8();
            u.formation = r.u8();
            u.queueLength = r.u8();
            u.producing = r.u16();
            u.producingResearch = r.u8();
            u.productionProgress = r.f32();
            u.targetId = r.u32();
        }
        units.push_back(u);
    }
    return r.ok();
}

////////////////////////////////////////////////////////////////////////////////

void Fragment::write(ByteWriter &w) const
{
    w.u32(id);
    w.u16(index);
    w.u16(count);
    w.bytes(data);
}

bool Fragment::read(ByteReader &r)
{
    id = r.u32();
    index = r.u16();
    count = r.u16();
    data = r.rest();
    return r.ok() && count > 0 && index < count;
}

std::vector<Fragment> splitIntoFragments(const uint32_t id, const std::vector<uint8_t> &payload)
{
    std::vector<Fragment> fragments;
    const size_t count = std::max<size_t>(1, (payload.size() + MaxFragmentData - 1) / MaxFragmentData);
    for (size_t i = 0; i < count; i++) {
        Fragment f;
        f.id = id;
        f.index = uint16_t(i);
        f.count = uint16_t(count);
        const size_t start = i * MaxFragmentData;
        const size_t end = std::min(payload.size(), start + MaxFragmentData);
        f.data.assign(payload.begin() + start, payload.begin() + end);
        fragments.push_back(std::move(f));
    }
    return fragments;
}

std::optional<std::vector<uint8_t>> FragmentAssembler::add(const Fragment &fragment)
{
    if (fragment.id <= m_lastCompleted || fragment.id < m_currentId) {
        return std::nullopt; // stale
    }

    if (fragment.id != m_currentId || fragment.count != m_parts.size()) {
        m_currentId = fragment.id;
        m_parts.assign(fragment.count, {});
        m_have.assign(fragment.count, false);
        m_received = 0;
    }

    if (m_have[fragment.index]) {
        return std::nullopt;
    }
    m_have[fragment.index] = true;
    m_parts[fragment.index] = fragment.data;
    m_received++;

    if (m_received < m_parts.size()) {
        return std::nullopt;
    }

    std::vector<uint8_t> payload;
    for (const std::vector<uint8_t> &part : m_parts) {
        payload.insert(payload.end(), part.begin(), part.end());
    }
    m_lastCompleted = m_currentId;
    m_parts.clear();
    m_have.clear();
    m_received = 0;
    return payload;
}

} // namespace net
