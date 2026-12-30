#pragma once

// Wire format of the freeaoe network protocol (UDP).
//
// Everything is little endian. Strings are a u16 byte count followed by UTF-8.
// Positions are in tiles (floats), not in the engine's internal map pixels.
//
// This header has no dependencies on the game, so it is shared by the server,
// the GUI client and the tests. The Python and C# clients in tools/netclient
// mirror the constants here, and doc/net-api.md documents every field.

#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

namespace net {

constexpr uint32_t Magic = 0x454F4146; // "FAOE" as bytes
constexpr uint8_t ProtocolVersion = 2;
constexpr uint16_t DefaultPort = 27015;
constexpr size_t HeaderSize = 24;
constexpr size_t MaxDatagramSize = 1200;
constexpr size_t MaxPayloadSize = MaxDatagramSize - HeaderSize;
constexpr size_t FragmentHeaderSize = 8;
constexpr size_t MaxFragmentData = MaxPayloadSize - FragmentHeaderSize;
constexpr int MaxTeamSize = 4;
constexpr int MaxPlayers = MaxTeamSize * 2;

/// Player ids go by team: team 1 is 1..teamSize, team 2 is teamSize+1..2*teamSize, 0 is gaia
inline int teamOfPlayer(const int playerId, const int teamSize)
{
    if (playerId <= 0 || playerId > teamSize * 2) {
        return 0;
    }
    return playerId <= teamSize ? 1 : 2;
}

enum class MsgType : uint8_t {
    // Client -> server
    Hello = 1,
    Command = 2,
    Ping = 3,
    Bye = 4,
    Ack = 5, // both directions, header only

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
};

/// Which messages go over the reliable channel (resent until acked, delivered once and in order)
inline bool isReliable(const MsgType type)
{
    switch (type) {
    case MsgType::Command:
    case MsgType::Lobby:
    case MsgType::Start:
    case MsgType::Terrain:
    case MsgType::CommandResult:
    case MsgType::Event:
    case MsgType::GameOver:
        return true;
    default:
        return false;
    }
}

const char *msgTypeName(const MsgType type);

enum class ClientKind : uint8_t {
    Gui = 0,
    Api = 1,
    Observer = 2, // watches one player (HelloMsg::watch), takes no slot and gives no orders
};

enum class RejectReason : uint8_t {
    Full = 1,
    TeamFull = 2,
    BadVersion = 3,
    GameStarted = 4,
    InvalidTeam = 5,
    ObserversDisabled = 6, // the server was not started with --allow-observers
    InvalidPlayer = 7,     // observer asked for a player id that is not in the match
};

enum class CommandType : uint8_t {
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
};
const char *commandTypeName(const CommandType type);

enum class ResultCode : uint8_t {
    Ok = 0,
    NotOwner = 1,
    TargetNotVisible = 2,
    FriendlyTarget = 3,
    CantAfford = 4,
    InvalidPosition = 5,
    InvalidType = 6,
    NoTask = 7,
    NotRunning = 8,
    InvalidCommand = 9,
    NotAvailable = 10,
    CantConvert = 11,
};
const char *resultCodeName(const ResultCode code);

enum class EventType : uint8_t {
    Converted = 1,       // a = unit id, b = unit type, c = previous owner, d = new owner
    PlayerDefeated = 2,  // a = player id
    PlayerConnection = 3,// a = player id, b = 1 connected / 0 disconnected
};

enum class Stance : uint8_t {
    Aggressive = 0,
    Defensive = 1,
    StandGround = 2,
    NoAttack = 3,
};

enum class TileVisibility : uint8_t {
    Unexplored = 0,
    Explored = 1,
    Visible = 2,
};

namespace UnitFlags {
enum : uint8_t {
    Own = 1 << 0,
    Ally = 1 << 1,
    Enemy = 1 << 2,
    Gaia = 1 << 3,
    Building = 1 << 4,
    Garrisoned = 1 << 5,
    Dying = 1 << 6,
};
}

constexpr uint8_t NoResource = 0xFF;
constexpr uint16_t NoType = 0xFFFF;

////////////////////////////////////////////////////////////////////////////////
/// Serialization helpers

class ByteWriter
{
public:
    void u8(const uint8_t v) { m_data.push_back(v); }
    void i8(const int8_t v) { u8(uint8_t(v)); }
    void u16(const uint16_t v) { put(&v, 2); }
    void u32(const uint32_t v) { put(&v, 4); }
    void f32(const float v) { put(&v, 4); }
    void str(const std::string &s);
    void bytes(const uint8_t *data, const size_t size) { m_data.insert(m_data.end(), data, data + size); }
    void bytes(const std::vector<uint8_t> &data) { bytes(data.data(), data.size()); }

    const std::vector<uint8_t> &data() const { return m_data; }
    std::vector<uint8_t> take() { return std::move(m_data); }
    size_t size() const { return m_data.size(); }

private:
    // Only little endian hosts are supported (x86, ARM)
    void put(const void *v, const size_t n) { const uint8_t *p = static_cast<const uint8_t *>(v); m_data.insert(m_data.end(), p, p + n); }
    std::vector<uint8_t> m_data;
};

/// Reads until the data runs out; after that every read returns 0 and ok() is false
class ByteReader
{
public:
    ByteReader(const uint8_t *data, const size_t size) : m_data(data), m_size(size) {}
    explicit ByteReader(const std::vector<uint8_t> &data) : ByteReader(data.data(), data.size()) {}
    ByteReader(std::vector<uint8_t> &&) = delete; // would point into a temporary

    uint8_t u8() { uint8_t v = 0; get(&v, 1); return v; }
    int8_t i8() { return int8_t(u8()); }
    uint16_t u16() { uint16_t v = 0; get(&v, 2); return v; }
    uint32_t u32() { uint32_t v = 0; get(&v, 4); return v; }
    float f32() { float v = 0; get(&v, 4); return v; }
    std::string str();
    std::vector<uint8_t> rest();

    bool ok() const { return m_ok; }
    size_t remaining() const { return m_size - m_pos; }

private:
    void get(void *v, const size_t n);

    const uint8_t *m_data;
    size_t m_size;
    size_t m_pos = 0;
    bool m_ok = true;
};

////////////////////////////////////////////////////////////////////////////////
/// Packet header, in front of every datagram

struct Header {
    MsgType type = MsgType::Ack;
    uint32_t token = 0;   // session token from Welcome, 0 before that
    uint32_t seq = 0;     // reliable sequence number, 0 for unreliable messages
    uint32_t ack = 0;     // every reliable message with seq <= ack was received
    uint32_t ackBits = 0; // bit i set: reliable message ack + 2 + i was received too

    void write(ByteWriter &w) const;
    static std::optional<Header> read(ByteReader &r);
};

////////////////////////////////////////////////////////////////////////////////
/// Messages

struct HelloMsg {
    std::string name;
    ClientKind kind = ClientKind::Api;
    uint8_t team = 0; // 0 = any, 1 or 2
    uint8_t watch = 0; // observers only: the player id to watch (optional on the wire)
    void write(ByteWriter &w) const;
    bool read(ByteReader &r);
};

struct WelcomeMsg {
    uint8_t playerId = 0;
    uint8_t team = 0;
    uint8_t color = 0;
    uint8_t teamSize = 1;
    uint32_t token = 0;
    uint16_t mapCols = 0;
    uint16_t mapRows = 0;
    uint8_t running = 0; // 1 when reconnecting to a game that already started
    void write(ByteWriter &w) const;
    bool read(ByteReader &r);
};

struct RejectMsg {
    RejectReason reason = RejectReason::Full;
    std::string message;
    void write(ByteWriter &w) const;
    bool read(ByteReader &r);
};

struct LobbyMsg {
    struct Entry {
        uint8_t playerId = 0;
        uint8_t team = 0;
        uint8_t connected = 0;
        ClientKind kind = ClientKind::Api;
        std::string name;
    };
    uint8_t teamSize = 1;
    std::vector<Entry> players;
    void write(ByteWriter &w) const;
    bool read(ByteReader &r);
};

struct StartMsg {
    struct Entry {
        uint8_t playerId = 0;
        uint8_t team = 0;
        uint8_t color = 0;
        uint16_t civId = 0;
        std::string name;
    };
    uint16_t mapCols = 0;
    uint16_t mapRows = 0;
    std::vector<Entry> players;
    void write(ByteWriter &w) const;
    bool read(ByteReader &r);
};

/// One layout for every command, fields a command doesn't use are zero
struct CommandMsg {
    uint32_t commandId = 0; // chosen by the client, echoed in the result
    CommandType type = CommandType::Stop;
    uint8_t param = 0;      // Stance: the stance; Formation: the formation; Build: the orientation
    uint16_t typeId = 0;    // Build/Train: unit type; Research: tech id
    uint16_t count = 0;     // Train: how many
    uint32_t target = 0;    // ActOn/Garrison: target unit; Train/Research/Ungarrison: building
    float x = 0;            // Move/Build: position in tiles
    float y = 0;
    std::vector<uint32_t> units;
    void write(ByteWriter &w) const;
    bool read(ByteReader &r);
};

struct CommandResultMsg {
    uint32_t commandId = 0;
    ResultCode code = ResultCode::Ok;
    uint32_t createdId = 0; // Build: id of the new foundation
    std::string detail;
    void write(ByteWriter &w) const;
    bool read(ByteReader &r);
};

struct EventMsg {
    EventType type = EventType::Converted;
    uint32_t a = 0, b = 0, c = 0, d = 0;
    std::string text;
    void write(ByteWriter &w) const;
    bool read(ByteReader &r);
};

struct GameOverMsg {
    uint8_t winningTeam = 0;
    void write(ByteWriter &w) const;
    bool read(ByteReader &r);
};

struct TerrainMsg {
    struct Tile {
        uint16_t x = 0;
        uint16_t y = 0;
        uint8_t terrain = 0;
        int8_t elevation = 0;
    };
    std::vector<Tile> tiles;
    static constexpr size_t MaxTiles = (MaxPayloadSize - 2) / 6;
    void write(ByteWriter &w) const;
    bool read(ByteReader &r);
};

struct PingMsg {
    uint32_t time = 0;
    void write(ByteWriter &w) const { w.u32(time); }
    bool read(ByteReader &r) { time = r.u32(); return r.ok(); }
};

struct SnapshotUnit {
    uint32_t id = 0;
    uint16_t typeId = 0;
    uint8_t owner = 0;
    uint8_t flags = 0;
    float x = 0, y = 0, z = 0; // tiles
    float angle = 0;
    float hp = 0;
    float maxHp = 0;
    float progress = 1;        // construction/creation progress, 0..1
    uint8_t actionType = 0;    // IAction::Type
    uint8_t unitState = 0;     // IAction::UnitState
    uint16_t taskType = 0;     // genie::ActionType
    uint8_t carryType = NoResource;
    float carryAmount = 0;
    uint32_t garrisonedIn = 0;

    // Only for own units
    uint8_t stance = 0;
    uint8_t formation = 0;     // FormationType
    uint8_t queueLength = 0;
    uint16_t producing = NoType;
    uint8_t producingResearch = 0;
    float productionProgress = 0;
    uint32_t targetId = 0;
};

struct SnapshotMsg {
    uint32_t number = 0;
    uint32_t gameTime = 0; // ms since the game started
    uint8_t playerId = 0;

    float food = 0, wood = 0, gold = 0, stone = 0;
    float popUsed = 0, popCap = 0;
    uint8_t age = 0;
    std::vector<uint16_t> techs;

    struct PlayerInfo {
        uint8_t playerId = 0;
        uint8_t team = 0;
        uint8_t alive = 0;
        uint8_t connected = 0;
    };
    std::vector<PlayerInfo> players;

    uint16_t visCols = 0;
    uint16_t visRows = 0;
    std::vector<uint8_t> visibility; // TileVisibility per tile, row major (y * cols + x)

    std::vector<SnapshotUnit> units;

    void write(ByteWriter &w) const;
    bool read(ByteReader &r);
};

/// Run length encoding of the visibility, runs of (u8 value, u16 length)
void writeVisibilityRle(ByteWriter &w, const std::vector<uint8_t> &tiles);
bool readVisibilityRle(ByteReader &r, const size_t tileCount, std::vector<uint8_t> &tiles);

////////////////////////////////////////////////////////////////////////////////
/// Fragmentation of large unreliable payloads (snapshots)

struct Fragment {
    uint32_t id = 0;
    uint16_t index = 0;
    uint16_t count = 0;
    std::vector<uint8_t> data;
    void write(ByteWriter &w) const;
    bool read(ByteReader &r);
};

std::vector<Fragment> splitIntoFragments(const uint32_t id, const std::vector<uint8_t> &payload);

/// Keeps the newest payload id being assembled, anything older is dropped
class FragmentAssembler
{
public:
    /// Returns the complete payload when the last missing fragment arrives
    std::optional<std::vector<uint8_t>> add(const Fragment &fragment);
    uint32_t lastCompleted() const { return m_lastCompleted; }

private:
    uint32_t m_currentId = 0;
    uint32_t m_lastCompleted = 0;
    std::vector<std::vector<uint8_t>> m_parts;
    std::vector<bool> m_have;
    size_t m_received = 0;
};

} // namespace net
