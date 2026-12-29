#pragma once

#include "ActionLog.h"
#include "NetChannel.h"
#include "NetMode.h"
#include "NetProtocol.h"

#include <SFML/Network/IpAddress.hpp>
#include <SFML/Network/UdpSocket.hpp>

#include <array>
#include <memory>
#include <random>
#include <string>
#include <vector>

class GameState;
struct Unit;
struct VisibilityMap;

namespace net {

class CommandExecutor;
class SnapshotBuilder;
class TeamVision;

/// The authoritative game server: runs the match, takes commands from the
/// players (GUI or API, it doesn't matter) and sends every player only what
/// its team can see. The window shows a spectator view.
///
/// Two teams of N players (1 <= N <= 4). The match starts when all 2N slots
/// are taken. Everything a player does is written to the match log.
class NetServer : public INetMode
{
public:
    struct Options {
        uint16_t port = DefaultPort;
        int teamSize = 1;
        int lossPercent = 0;
        std::string logDir = "logs";
        uint32_t seed = 0;
        bool allowObservers = false;
    };

    explicit NetServer(const Options &options);
    ~NetServer() override;

    /// From the command line (--port, --team-size, --net-loss, --log-dir, --map-seed)
    static Options optionsFromConfig();

    bool open();

    // INetMode
    void prepare(GameState &state) override;
    void attach(const std::shared_ptr<GameState> &state, Engine *engine) override;
    bool update(const Time now) override;
    bool runSimulation() const override { return m_started; }
    bool allowsOrders() const override { return false; }
    bool handleKey(const int sfKeyCode) override;
    std::shared_ptr<VisibilityMap> displayVisibility() const override { return m_displayVisibility; }
    std::string resultText() const override;
    std::string statusText() const override;
    std::string windowTitle() const override { return "freeaoe server - spectator (port " + std::to_string(m_options.port) + ")"; }

    static constexpr uint64_t SnapshotIntervalMs = 100;
    static constexpr uint64_t TimeoutMs = 10000;
    static constexpr uint64_t ResignAfterMs = 120000;
    static constexpr int MaxObservers = 8;

private:
    struct Session {
        bool used = false;
        int playerId = 0;
        int team = 0;
        std::string name;
        ClientKind kind = ClientKind::Api;
        uint32_t token = 0;
        sf::IpAddress address;
        unsigned short port = 0;
        bool connected = false;
        bool left = false; // sent Bye
        uint64_t lastHeard = 0;
        uint64_t disconnectedAt = 0;
        ReliableChannel channel;
        std::vector<uint8_t> terrainSent; // per tile, 1 once its terrain went out
        uint32_t snapshotNumber = 0;
        bool alive = true;
        bool observer = false; // sees what player `playerId` sees, has no slot and gives no orders
        // The channel was started over for a Hello with the token. Until the client
        // sends something else (so it got the Welcome and started over too), more
        // such Hellos only get the Welcome again: resetting again would leave the
        // two sides counting differently if an earlier Welcome still arrives
        bool rejoinPending = false;

        std::string addressString() const;
    };

    void receive(const uint64_t now);
    void handleDatagram(const uint8_t *data, const size_t size, const sf::IpAddress &address, const unsigned short port, const uint64_t now);
    void handleHello(const Header &header, ByteReader &reader, const sf::IpAddress &address, const unsigned short port, const uint64_t now);
    void handleObserverHello(const HelloMsg &hello, const uint32_t token, const sf::IpAddress &address, const unsigned short port, const uint64_t now);
    void sendReject(const RejectReason reason, const std::string &text, const std::string &name, const sf::IpAddress &address, const unsigned short port);
    void handleCommand(Session &session, const std::vector<uint8_t> &payload, const uint64_t now);
    void disconnect(Session &session, const uint64_t now, const std::string &why);

    void startMatch(const uint64_t now);
    void checkPlayers(const uint64_t now);
    void sendSnapshots(const uint64_t now);
    void sendTerrain(Session &session, const std::vector<uint8_t> &teamTiles);
    void sendSnapshot(Session &session, SnapshotMsg snapshot);
    void flush(const uint64_t now);

    void sendUnreliable(Session &session, const MsgType type, const std::vector<uint8_t> &payload);
    void sendRaw(const std::vector<uint8_t> &datagram, const sf::IpAddress &address, const unsigned short port);
    template<typename Message>
    void sendReliable(Session &session, const MsgType type, const Message &message);
    template<typename Message>
    void broadcast(const MsgType type, const Message &message);
    void sendWelcome(Session &session);
    void sendStart(Session &session);
    void broadcastLobby();
    LobbyMsg lobbyMessage() const;

    void onConverted(const std::shared_ptr<Unit> &monk, const std::shared_ptr<Unit> &target, const int previousOwner, const int newOwner);

    void refreshDisplay();

    void log(JsonObject line);
    /// A log line starting with the event name and who it is about
    JsonObject sessionLine(const std::string &event, const Session &session) const;

    Session *sessionForToken(const uint32_t token);
    int playersConnected() const;
    int slotCount() const { return m_options.teamSize * 2; }

    Options m_options;
    sf::UdpSocket m_socket;
    ActionLog m_log;
    std::mt19937 m_random;

    std::shared_ptr<GameState> m_state;
    Engine *m_engine = nullptr;
    std::unique_ptr<TeamVision> m_vision;
    std::unique_ptr<SnapshotBuilder> m_snapshots;
    std::unique_ptr<CommandExecutor> m_executor;

    std::array<Session, MaxPlayers> m_sessions;
    std::array<Session, MaxObservers> m_observers;

    bool m_started = false;
    bool m_gameOver = false;
    int m_winningTeam = -1;
    uint64_t m_startTime = 0;
    uint64_t m_lastSnapshot = 0;
    uint64_t m_lastPlayerCheck = 0;
    uint32_t m_tick = 0;
    uint64_t m_now = 0;

    // Spectator view
    enum class View {
        Player,
        Team,
        Everything,
    } m_view = View::Everything;
    int m_viewIndex = 1;
    std::shared_ptr<VisibilityMap> m_displayVisibility;
    std::shared_ptr<VisibilityMap> m_revealedVisibility;
};

} // namespace net
