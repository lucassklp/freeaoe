#pragma once

#include "NetChannel.h"
#include "NetMode.h"
#include "NetProtocol.h"

#include "mechanics/UnitCommandSink.h"

#include <SFML/Network/IpAddress.hpp>
#include <SFML/Network/UdpSocket.hpp>

#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

class Engine;
class GameState;
struct Player;
struct Unit;
struct VisibilityMap;

namespace net {

/// freeaoe as a network client: the server runs the game, this only shows
/// what the server sends (units the team can see, the explored terrain, the
/// team's fog) and sends the orders given in the UI to the server.
///
/// Units are created, moved and removed from the snapshots. Buildings and
/// resources seen earlier stay on explored tiles (in the shadows) until the
/// tile is visible again without them.
class NetClient : public INetMode, public IUnitCommandSink
{
public:
    struct Options {
        std::string host = "127.0.0.1";
        uint16_t port = DefaultPort;
        std::string name = "Player";
        uint8_t team = 0;
        ClientKind kind = ClientKind::Gui;
        uint8_t watch = 0; // observer of this player id (--watch), 0 to play
    };

    /// From --connect host:port, --player-name, --team and --watch
    static bool optionsFromConfig(Options &options);

    explicit NetClient(const Options &options);
    ~NetClient() override;

    /// Joins and waits in the lobby until the match starts; prints the lobby on the console
    bool connect();

    // INetMode
    void prepare(GameState &state) override;
    void attach(const std::shared_ptr<GameState> &state, Engine *engine) override;
    bool update(const Time now) override;
    bool runSimulation() const override { return true; } // only animations, the units have no actions
    bool allowsOrders() const override { return !m_gameOver && !observing(); }
    std::shared_ptr<VisibilityMap> displayVisibility() const override { return m_visibility; }
    std::string resultText() const override;
    std::string statusText() const override;
    std::string windowTitle() const override;

    bool observing() const { return m_options.kind == ClientKind::Observer; }

    // IUnitCommandSink
    void move(const Units &units, const MapPos &position) override;
    void actOn(const Units &units, const std::shared_ptr<Unit> &target) override;
    void build(const Units &builders, const int unitType, const MapPos &position, const int orientation) override;
    void train(const std::shared_ptr<Unit> &building, const int unitType) override;
    void research(const std::shared_ptr<Unit> &building, const int techId) override;
    void stop(const Units &units) override;
    void setStance(const Units &units, const int stance) override;
    void setFormation(const Units &units, const int formation) override;
    void garrison(const Units &units, const std::shared_ptr<Unit> &target) override;
    void ungarrison(const std::shared_ptr<Unit> &building, const std::shared_ptr<Unit> &unit) override;
    void deleteUnits(const Units &units) override;

private:
    struct Known {
        std::shared_ptr<Unit> unit;
        MapPos target; // where the server has it, we glide there
        bool seen = false;
    };

    void setupWorld(GameState &state);

    void sendHello();
    void sendPing(const uint64_t now);
    void receive(const uint64_t now);
    void handleDatagram(const uint8_t *data, const size_t size, const uint64_t now);
    void handleReliable(const MsgType type, const std::vector<uint8_t> &payload);
    void flush(const uint64_t now);

    void applySnapshot(const SnapshotMsg &snapshot);
    void applyTerrain(const TerrainMsg &terrain);
    void glideUnits(const uint64_t now);

    void sendCommand(CommandMsg command);
    std::vector<uint32_t> serverIds(const Units &units) const;
    uint32_t serverId(const std::shared_ptr<Unit> &unit) const;

    std::shared_ptr<Player> playerFor(const int playerId) const;
    void message(const std::string &text);

    Options m_options;
    sf::UdpSocket m_socket;
    sf::IpAddress m_serverAddress;
    ReliableChannel m_channel;
    FragmentAssembler m_fragments;

    uint32_t m_token = 0;
    // Knocking with our token after losing the server. Until its Welcome comes the
    // server has a new channel and we the old one, so nothing else is sent or used
    bool m_reconnecting = false;
    WelcomeMsg m_welcome;
    std::optional<StartMsg> m_start;
    bool m_rejected = false;

    std::shared_ptr<GameState> m_state;
    Engine *m_engine = nullptr;
    std::vector<std::shared_ptr<Player>> m_players;
    std::shared_ptr<VisibilityMap> m_visibility;

    std::unordered_map<uint32_t, Known> m_units; // by server id
    std::unordered_map<const Unit *, uint32_t> m_serverIds;

    std::optional<SnapshotMsg> m_pendingSnapshot;
    // Terrain that came with Start, before the world exists (applied in attach())
    std::vector<TerrainMsg> m_pendingTerrain;
    uint32_t m_lastSnapshot = 0;
    bool m_cameraPlaced = false;
    bool m_terrainDirty = false;
    uint64_t m_lastTerrainUpdate = 0;

    uint64_t m_lastHeard = 0;
    uint64_t m_lastPing = 0;
    uint64_t m_lastHello = 0;
    uint64_t m_lastGlide = 0;
    uint32_t m_rtt = 0;
    uint32_t m_nextCommandId = 1;

    bool m_gameOver = false;
    int m_winningTeam = -1;
};

} // namespace net
