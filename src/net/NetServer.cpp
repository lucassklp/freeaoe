#include "NetServer.h"

#include "CommandExecutor.h"
#include "SnapshotBuilder.h"

#include "Engine.h"
#include "actions/ActionConvert.h"
#include "core/Constants.h"
#include "core/Logger.h"
#include "global/Config.h"
#include "mechanics/GameState.h"
#include "mechanics/Map.h"
#include "mechanics/Player.h"
#include "mechanics/Unit.h"
#include "mechanics/UnitManager.h"

#include <SFML/Window/Keyboard.hpp>

#include <algorithm>
#include <iostream>

namespace net {

std::string NetServer::Session::addressString() const
{
    return address.toString() + ":" + std::to_string(port);
}

NetServer::NetServer(const Options &options) :
    m_options(options),
    m_random(std::random_device()())
{
    m_options.teamSize = std::clamp(m_options.teamSize, 1, MaxTeamSize);
    m_options.lossPercent = std::clamp(m_options.lossPercent, 0, 90);

    m_revealedVisibility = std::make_shared<VisibilityMap>(-1);
    m_revealedVisibility->revealAll();
    m_displayVisibility = m_revealedVisibility;
}

NetServer::~NetServer()
{
    ActionConvert::onConverted = nullptr;
}

NetServer::Options NetServer::optionsFromConfig()
{
    Config &config = Config::Inst();
    Options options;

    auto number = [&](const Config::OptionType option, const int fallback) {
        if (!config.isOptionSet(option)) {
            return fallback;
        }
        try {
            return std::stoi(config.getValue(option));
        } catch (const std::exception &) {
            WARN << "Invalid value for option" << config.getValue(option);
            return fallback;
        }
    };

    options.port = uint16_t(number(Config::Port, DefaultPort));
    options.teamSize = number(Config::TeamSize, 1);
    options.lossPercent = number(Config::NetLoss, 0);
    options.seed = uint32_t(number(Config::MapSeed, 0));
    options.allowObservers = config.isOptionSet(Config::AllowObservers);
    if (config.isOptionSet(Config::LogDir)) {
        options.logDir = config.getValue(Config::LogDir);
    }
    return options;
}

bool NetServer::open()
{
    if (m_socket.bind(m_options.port) != sf::Socket::Done) {
        std::cerr << "Failed to listen on UDP port " << m_options.port << std::endl;
        return false;
    }
    m_socket.setBlocking(false);

    if (!m_log.open(m_options.logDir)) {
        std::cerr << "Failed to open the match log in " << m_options.logDir << std::endl;
        return false;
    }

    std::cout << "Server listening on UDP port " << m_options.port << ", "
              << m_options.teamSize << "x" << m_options.teamSize
              << (m_options.allowObservers ? ", observers allowed" : "")
              << ", log: " << m_log.path() << std::endl;

    JsonObject line;
    line.add("event", "server_open")
        .add("port", int(m_options.port))
        .add("teamSize", m_options.teamSize)
        .add("netLoss", m_options.lossPercent)
        .add("observers", m_options.allowObservers);
    log(line);
    return true;
}

void NetServer::prepare(GameState &state)
{
    state.setWinRule(GameState::WinRule::Teams, m_options.teamSize);
}

void NetServer::attach(const std::shared_ptr<GameState> &state, Engine *engine)
{
    m_state = state;
    m_engine = engine;

    if (int(state->players().size()) < slotCount() + 1) {
        WARN << "The map has" << (state->players().size() - 1) << "players, the server needs" << slotCount();
    }

    m_vision = std::make_unique<TeamVision>(*state, m_options.teamSize);
    m_snapshots = std::make_unique<SnapshotBuilder>(*state, *m_vision);
    m_executor = std::make_unique<CommandExecutor>(*state, *m_vision);

    ActionConvert::setSeed(m_options.seed);
    ActionConvert::onConverted = [this](const Unit::Ptr &monk, const Unit::Ptr &target, int previousOwner, int newOwner) {
        onConverted(monk, target, previousOwner, newOwner);
    };

    JsonObject line;
    line.add("event", "map_ready")
        .add("cols", state->map()->columnCount())
        .add("rows", state->map()->rowCount())
        .add("players", int(state->players().size()) - 1);
    log(line);
}

bool NetServer::update(const Time now)
{
    m_now = uint64_t(now);
    if (!m_state) {
        return false;
    }

    receive(m_now);
    checkPlayers(m_now);

    bool updated = false;
    if (m_started && m_now - m_lastSnapshot >= SnapshotIntervalMs) {
        m_lastSnapshot = m_now;
        m_tick++;
        sendSnapshots(m_now);
        refreshDisplay();
        updated = true;
    }

    flush(m_now);
    return updated;
}

////////////////////////////////////////////////////////////////////////////////
/// Receiving

void NetServer::receive(const uint64_t now)
{
    std::array<uint8_t, 2048> buffer;
    for (int i = 0; i < 1000; i++) {
        std::size_t received = 0;
        sf::IpAddress address;
        unsigned short port = 0;
        if (m_socket.receive(buffer.data(), buffer.size(), received, address, port) != sf::Socket::Done) {
            break;
        }
        if (m_options.lossPercent > 0 && int(m_random() % 100) < m_options.lossPercent) {
            continue;
        }
        handleDatagram(buffer.data(), received, address, port, now);
    }
}

void NetServer::handleDatagram(const uint8_t *data, const size_t size, const sf::IpAddress &address, const unsigned short port, const uint64_t now)
{
    ByteReader reader(data, size);
    const std::optional<Header> header = Header::read(reader);
    if (!header) {
        return;
    }

    if (header->type == MsgType::Hello) {
        handleHello(*header, reader, address, port, now);
        return;
    }

    Session *session = sessionForToken(header->token);
    if (!session || session->address != address || session->port != port) {
        return; // unknown, or someone else using a token
    }

    if (session->left) {
        return; // said bye, only a new Hello brings it back
    }

    session->lastHeard = now;
    session->rejoinPending = false; // talking on the new channel
    if (!session->connected && !session->observer) {
        session->connected = true;
        JsonObject line = sessionLine("reconnected", *session);
        log(line);
    }

    session->channel.onReceivedHeader(*header);

    std::vector<uint8_t> payload = reader.rest();

    switch (header->type) {
    case MsgType::Ping: {
        PingMsg ping;
        ByteReader pingReader(payload);
        if (ping.read(pingReader)) {
            ByteWriter writer;
            ping.write(writer);
            sendUnreliable(*session, MsgType::Pong, writer.data());
        }
        break;
    }
    case MsgType::Bye:
        disconnect(*session, now, "bye");
        return;
    default:
        if (header->seq != 0 && isReliable(header->type)) {
            session->channel.onReliable(header->seq, header->type, std::move(payload));
        }
        break;
    }

    ReliableChannel::Message message;
    while (session->used && session->channel.popDelivered(message)) {
        if (message.type == MsgType::Command) {
            handleCommand(*session, message.payload, now);
        }
    }
}

void NetServer::handleHello(const Header &header, ByteReader &reader, const sf::IpAddress &address, const unsigned short port, const uint64_t now)
{
    HelloMsg hello;
    if (!hello.read(reader)) {
        return;
    }

    auto reject = [&](const RejectReason reason, const std::string &text) {
        sendReject(reason, text, hello.name, address, port);
    };

    if (hello.kind == ClientKind::Observer) {
        handleObserverHello(hello, header.token, address, port, now);
        return;
    }

    // Reconnecting with the token from an earlier Welcome
    if (header.token != 0) {
        if (Session *session = sessionForToken(header.token)) {
            session->address = address;
            session->port = port;
            session->lastHeard = now;

            // Already started over for this reconnection, the Welcome got lost
            if (session->rejoinPending) {
                sendWelcome(*session);
                return;
            }

            // Whether the connection really dropped or only went quiet for a while, the
            // client starts its reliable channel over when it gets the Welcome, so we do too
            session->connected = true;
            session->left = false;
            session->rejoinPending = true;
            session->channel.reset();
            std::fill(session->terrainSent.begin(), session->terrainSent.end(), 0);

            sendWelcome(*session);
            if (m_started) {
                sendStart(*session);
            }

            JsonObject line = sessionLine("reconnected", *session);
            log(line);

            EventMsg event;
            event.type = EventType::PlayerConnection;
            event.a = uint32_t(session->playerId);
            event.b = 1;
            event.text = session->name + " is back";
            broadcast(MsgType::Event, event);
            broadcastLobby();
            return;
        }
    }

    // A repeated Hello from someone who already has a slot
    for (Session &session : m_sessions) {
        if (session.used && session.address == address && session.port == port) {
            session.lastHeard = now;
            sendWelcome(session);
            return;
        }
    }

    if (m_started) {
        reject(RejectReason::GameStarted, "the match already started");
        return;
    }
    if (hello.team > 2) {
        reject(RejectReason::InvalidTeam, "team must be 1 or 2");
        return;
    }

    int count[3] = { 0, 0, 0 };
    for (int i = 0; i < slotCount(); i++) {
        if (m_sessions[i].used) {
            count[m_sessions[i].team]++;
        }
    }
    if (count[1] + count[2] >= slotCount()) {
        reject(RejectReason::Full, "the match is full");
        return;
    }

    int team = hello.team;
    if (team == 0) {
        team = count[1] <= count[2] ? 1 : 2;
    } else if (count[team] >= m_options.teamSize) {
        reject(RejectReason::TeamFull, "team " + std::to_string(team) + " is full");
        return;
    }

    const int first = team == 1 ? 0 : m_options.teamSize;
    Session *slot = nullptr;
    for (int i = first; i < first + m_options.teamSize; i++) {
        if (!m_sessions[i].used) {
            slot = &m_sessions[i];
            slot->playerId = i + 1;
            break;
        }
    }
    if (!slot) {
        reject(RejectReason::TeamFull, "team " + std::to_string(team) + " is full");
        return;
    }

    const int playerId = slot->playerId;
    *slot = Session();
    slot->used = true;
    slot->playerId = playerId;
    slot->team = team;
    slot->name = hello.name.substr(0, 32);
    if (slot->name.empty()) {
        slot->name = "Player " + std::to_string(playerId);
    }
    slot->kind = hello.kind;
    do {
        slot->token = uint32_t(m_random());
    } while (slot->token == 0 || sessionForToken(slot->token) != slot);
    slot->address = address;
    slot->port = port;
    slot->connected = true;
    slot->lastHeard = now;

    sendWelcome(*slot);

    JsonObject line = sessionLine("joined", *slot);
    log(line);
    std::cout << slot->name << " joined as player " << playerId << " (team " << team << "), "
              << (playersConnected()) << "/" << slotCount() << std::endl;

    broadcastLobby();

    if (playersConnected() == slotCount()) {
        startMatch(now);
    }
}

void NetServer::sendReject(const RejectReason reason, const std::string &text, const std::string &name, const sf::IpAddress &address, const unsigned short port)
{
    RejectMsg msg;
    msg.reason = reason;
    msg.message = text;
    ByteWriter writer;
    msg.write(writer);
    ReliableChannel scratch;
    sendRaw(scratch.buildUnreliable(MsgType::Reject, 0, writer.data()), address, port);

    JsonObject line;
    line.add("event", "rejected").add("name", name).add("addr", address.toString() + ":" + std::to_string(port)).add("reason", text);
    log(line);
}

void NetServer::handleObserverHello(const HelloMsg &hello, const uint32_t token, const sf::IpAddress &address, const unsigned short port, const uint64_t now)
{
    if (!m_options.allowObservers) {
        sendReject(RejectReason::ObserversDisabled, "observers are not allowed (start the server with --allow-observers)", hello.name, address, port);
        return;
    }
    if (hello.watch < 1 || hello.watch > slotCount()) {
        sendReject(RejectReason::InvalidPlayer, "no player " + std::to_string(hello.watch) + " in a " +
                   std::to_string(m_options.teamSize) + "x" + std::to_string(m_options.teamSize) + " match", hello.name, address, port);
        return;
    }

    // A repeated Hello. Without a token our Welcome got lost (or it knocked twice
    // while waiting): the channel goes on. With the token it lost the connection
    // for a while and starts over, so it gets everything again.
    for (Session &session : m_observers) {
        if (session.used && ((session.address == address && session.port == port) || (token != 0 && session.token == token))) {
            session.address = address;
            session.port = port;
            session.lastHeard = now;
            if (token == 0 || session.rejoinPending) {
                sendWelcome(session);
                return;
            }
            session.rejoinPending = true;
            session.channel.reset();
            std::fill(session.terrainSent.begin(), session.terrainSent.end(), 0);
            sendWelcome(session);
            LobbyMsg lobby = lobbyMessage();
            sendReliable(session, MsgType::Lobby, lobby);
            if (m_started) {
                sendStart(session);
            }
            return;
        }
    }

    Session *slot = nullptr;
    for (Session &session : m_observers) {
        if (!session.used) {
            slot = &session;
            break;
        }
    }
    if (!slot) {
        sendReject(RejectReason::Full, "too many observers", hello.name, address, port);
        return;
    }

    *slot = Session();
    slot->used = true;
    slot->observer = true;
    slot->playerId = hello.watch;
    slot->team = teamOfPlayer(hello.watch, m_options.teamSize);
    slot->name = hello.name.substr(0, 32);
    if (slot->name.empty()) {
        slot->name = "Observer";
    }
    slot->kind = ClientKind::Observer;
    do {
        slot->token = uint32_t(m_random());
    } while (slot->token == 0 || sessionForToken(slot->token) != slot);
    slot->address = address;
    slot->port = port;
    slot->connected = true;
    slot->lastHeard = now;

    sendWelcome(*slot);
    LobbyMsg lobby = lobbyMessage();
    sendReliable(*slot, MsgType::Lobby, lobby);
    if (m_started) {
        slot->terrainSent.assign(size_t(m_state->map()->columnCount()) * size_t(m_state->map()->rowCount()), 0);
        sendStart(*slot);
    }

    JsonObject line = sessionLine("observer_joined", *slot);
    log(line);
    std::cout << slot->name << " is watching player " << slot->playerId << std::endl;
}

void NetServer::handleCommand(Session &session, const std::vector<uint8_t> &payload, const uint64_t now)
{
    CommandMsg command;
    ByteReader reader(payload);
    const bool valid = command.read(reader);

    CommandExecutor::Result result;
    if (!valid) {
        result.code = ResultCode::InvalidCommand;
        result.detail = "malformed command";
    } else if (session.observer) {
        result.code = ResultCode::NotOwner;
        result.detail = "observers can't give orders";
    } else if (!m_started || m_gameOver) {
        result.code = ResultCode::NotRunning;
        result.detail = m_gameOver ? "the match is over" : "the match has not started";
    } else {
        result = m_executor->execute(session.playerId, command, Time(now));
    }

    CommandResultMsg reply;
    reply.commandId = command.commandId;
    reply.code = result.code;
    reply.createdId = result.createdId;
    reply.detail = result.detail;
    sendReliable(session, MsgType::CommandResult, reply);

    JsonObject args;
    switch (command.type) {
    case CommandType::Move:
        args.add("units", command.units).add("x", double(command.x)).add("y", double(command.y));
        break;
    case CommandType::ActOn:
    case CommandType::Garrison:
        args.add("units", command.units).add("target", command.target);
        break;
    case CommandType::Build:
        args.add("units", command.units).add("type", int(command.typeId)).add("x", double(command.x)).add("y", double(command.y)).add("orientation", int(command.param));
        break;
    case CommandType::Train:
        args.add("building", command.target).add("type", int(command.typeId)).add("count", int(command.count));
        break;
    case CommandType::Research:
        args.add("building", command.target).add("tech", int(command.typeId));
        break;
    case CommandType::Stance:
        args.add("units", command.units).add("stance", int(command.param));
        break;
    case CommandType::Formation:
        args.add("units", command.units).add("formation", int(command.param));
        break;
    case CommandType::Ungarrison:
        args.add("building", command.target).add("units", command.units);
        break;
    case CommandType::Stop:
    case CommandType::Delete:
        args.add("units", command.units);
        break;
    case CommandType::Resign:
        break;
    }

    JsonObject line = sessionLine("command", session);
    line
        .add("seq", command.commandId)
        .add("cmd", valid ? commandTypeName(command.type) : "INVALID")
        .add("args", args)
        .add("result", result.code == ResultCode::Ok ? "ok" : "rejected");
    if (result.code == ResultCode::Ok) {
        line.addNull("reason");
    } else {
        line.add("reason", resultCodeName(result.code));
    }
    if (!result.detail.empty()) {
        line.add("detail", result.detail);
    }
    if (result.createdId) {
        line.add("created", result.createdId);
    }
    log(line);
}

void NetServer::disconnect(Session &session, const uint64_t now, const std::string &why)
{
    if (session.observer) {
        JsonObject line = sessionLine("observer_left", session);
        line.add("reason", why);
        log(line);
        session = Session();
        return;
    }

    JsonObject line = sessionLine("disconnected", session);
    line.add("reason", why);
    log(line);
    std::cout << session.name << " (player " << session.playerId << ") left: " << why << std::endl;

    if (!m_started) {
        // Free the slot in the lobby
        session = Session();
        broadcastLobby();
        return;
    }

    session.connected = false;
    session.disconnectedAt = now;

    if (why == "bye") {
        session.left = true;
        // Leaving on purpose is resigning
        const Player::Ptr player = m_state->player(session.playerId);
        if (player && player->alive) {
            player->resign();
        }
    }

    EventMsg event;
    event.type = EventType::PlayerConnection;
    event.a = uint32_t(session.playerId);
    event.b = 0;
    event.text = session.name + " disconnected";
    broadcast(MsgType::Event, event);
}

////////////////////////////////////////////////////////////////////////////////
/// Match

void NetServer::startMatch(const uint64_t now)
{
    m_started = true;
    m_startTime = now;
    m_lastSnapshot = 0;

    const std::vector<Player::Ptr> &players = m_state->players();

    // Allies within the team, enemies across
    for (const Player::Ptr &player : players) {
        if (!player || player->playerId == UnitManager::GaiaID) {
            continue;
        }
        for (const Player::Ptr &other : players) {
            if (!other || other == player || other->playerId == UnitManager::GaiaID) {
                continue;
            }
            const bool sameTeam = teamOfPlayer(player->playerId, m_options.teamSize) == teamOfPlayer(other->playerId, m_options.teamSize);
            player->setDiplomaticStance(uint8_t(other->playerId), sameTeam ? Player::Allied : Player::Enemy);
        }
    }

    JsonObject line;
    line.add("event", "match_started").add("teamSize", m_options.teamSize).add("seed", m_options.seed);
    std::string roster;
    for (Session &session : m_sessions) {
        if (!session.used) {
            continue;
        }
        if (const Player::Ptr player = m_state->player(session.playerId)) {
            player->name = session.name;
        }
        session.terrainSent.assign(size_t(m_state->map()->columnCount()) * size_t(m_state->map()->rowCount()), 0);
        sendStart(session);

        if (!roster.empty()) {
            roster += ", ";
        }
        roster += std::to_string(session.playerId) + ":" + session.name + " (team " + std::to_string(session.team) + ")";
    }
    line.add("players", roster);
    log(line);

    for (Session &observer : m_observers) {
        if (observer.used) {
            observer.terrainSent.assign(size_t(m_state->map()->columnCount()) * size_t(m_state->map()->rowCount()), 0);
            sendStart(observer);
        }
    }

    std::cout << "Match started: " << roster << std::endl;
    if (m_engine) {
        m_engine->addMessage("Match started");
    }
}

void NetServer::checkPlayers(const uint64_t now)
{
    // Timeouts
    for (Session &session : m_sessions) {
        if (session.used && session.connected && now - session.lastHeard > TimeoutMs) {
            disconnect(session, now, "timeout");
        }
    }
    for (Session &observer : m_observers) {
        if (observer.used && now - observer.lastHeard > TimeoutMs) {
            disconnect(observer, now, "timeout");
        }
    }

    if (!m_started) {
        return;
    }

    // Once a second: conquest (no units left means defeated), and players gone too long
    if (now - m_lastPlayerCheck >= 1000 && !m_gameOver) {
        m_lastPlayerCheck = now;

        std::array<int, MaxPlayers + 1> unitCount{};
        for (const Unit::Ptr &unit : m_state->unitManager()->units()) {
            if (unit && unit->isAlive() && unit->playerId() > 0 && unit->playerId() <= MaxPlayers) {
                unitCount[unit->playerId()]++;
            }
        }

        for (Session &session : m_sessions) {
            if (!session.used) {
                continue;
            }
            const Player::Ptr player = m_state->player(session.playerId);
            if (!player || !player->alive) {
                continue;
            }
            if (unitCount[session.playerId] == 0) {
                player->resign();
            } else if (!session.connected && now - session.disconnectedAt > ResignAfterMs) {
                JsonObject line = sessionLine("abandoned", session);
                log(line);
                player->resign();
            }
        }
    }

    // Announce who is out
    for (Session &session : m_sessions) {
        if (!session.used || !session.alive) {
            continue;
        }
        const Player::Ptr player = m_state->player(session.playerId);
        if (player && !player->alive) {
            session.alive = false;

            JsonObject line = sessionLine("player_defeated", session);
            log(line);

            EventMsg event;
            event.type = EventType::PlayerDefeated;
            event.a = uint32_t(session.playerId);
            event.text = session.name + " was defeated";
            broadcast(MsgType::Event, event);
            if (m_engine) {
                m_engine->addMessage(event.text);
            }
        }
    }

    if (!m_gameOver && m_state->winningTeam() >= 0) {
        m_gameOver = true;
        m_winningTeam = m_state->winningTeam();

        GameOverMsg over;
        over.winningTeam = uint8_t(m_winningTeam);
        broadcast(MsgType::GameOver, over);

        JsonObject line;
        line.add("event", "game_over").add("winningTeam", m_winningTeam).add("gameTimeMs", int64_t(now - m_startTime));
        log(line);

        std::cout << resultText() << std::endl;
    }
}

void NetServer::onConverted(const Unit::Ptr &monk, const Unit::Ptr &target, const int previousOwner, const int newOwner)
{
    JsonObject line;
    line.add("event", "converted")
        .add("monk", uint32_t(monk ? monk->id : 0))
        .add("unit", uint32_t(target->id))
        .add("type", int(target->data()->ID))
        .add("from", previousOwner)
        .add("to", newOwner);
    log(line);

    EventMsg event;
    event.type = EventType::Converted;
    event.a = uint32_t(target->id);
    event.b = uint32_t(target->data()->ID);
    event.c = uint32_t(std::max(previousOwner, 0));
    event.d = uint32_t(std::max(newOwner, 0));

    const Player::Ptr newPlayer = m_state->player(newOwner);
    event.text = "A unit was converted by " + (newPlayer ? newPlayer->name : std::string("someone"));

    // The two players involved, and whoever has it in sight
    for (Session &session : m_sessions) {
        if (!session.used) {
            continue;
        }
        const bool involved = session.playerId == previousOwner || session.playerId == newOwner;
        if (involved || m_vision->seesUnit(session.team, target)) {
            sendReliable(session, MsgType::Event, event);
        }
    }
    if (m_engine) {
        m_engine->addMessage(event.text);
    }
}

////////////////////////////////////////////////////////////////////////////////
/// Sending

void NetServer::sendSnapshots(const uint64_t now)
{
    std::vector<uint8_t> teamTiles[3];
    for (int team = 1; team <= 2; team++) {
        teamTiles[team] = m_vision->tiles(team);
    }

    std::vector<SnapshotMsg::PlayerInfo> players;
    for (const Session &session : m_sessions) {
        if (!session.used) {
            continue;
        }
        SnapshotMsg::PlayerInfo info;
        info.playerId = uint8_t(session.playerId);
        info.team = uint8_t(session.team);
        const Player::Ptr player = m_state->player(session.playerId);
        info.alive = player && player->alive ? 1 : 0;
        info.connected = session.connected ? 1 : 0;
        players.push_back(info);
    }

    for (Session &session : m_sessions) {
        if (!session.used) {
            continue;
        }
        std::vector<Session *> receivers;
        if (session.connected) {
            receivers.push_back(&session);
        }
        // Observers get exactly the snapshot of the player they watch
        for (Session &observer : m_observers) {
            if (observer.used && observer.playerId == session.playerId) {
                receivers.push_back(&observer);
            }
        }
        if (receivers.empty()) {
            continue;
        }

        SnapshotMsg snapshot = m_snapshots->build(session.playerId, teamTiles[session.team]);
        snapshot.gameTime = uint32_t(now - m_startTime);
        snapshot.players = players;

        for (Session *receiver : receivers) {
            sendTerrain(*receiver, teamTiles[session.team]);
            sendSnapshot(*receiver, snapshot);
        }
    }
}

void NetServer::sendSnapshot(Session &session, SnapshotMsg snapshot)
{
    snapshot.number = ++session.snapshotNumber;

    ByteWriter writer;
    snapshot.write(writer);
    for (const Fragment &fragment : splitIntoFragments(snapshot.number, writer.data())) {
        ByteWriter fragmentWriter;
        fragment.write(fragmentWriter);
        sendUnreliable(session, MsgType::SnapshotFragment, fragmentWriter.data());
    }
}

void NetServer::sendTerrain(Session &session, const std::vector<uint8_t> &teamTiles)
{
    const MapPtr &map = m_state->map();
    const int cols = map->columnCount();
    const int rows = map->rowCount();
    if (session.terrainSent.size() != size_t(cols) * size_t(rows)) {
        session.terrainSent.assign(size_t(cols) * size_t(rows), 0);
    }

    TerrainMsg msg;
    for (int y = 0; y < rows; y++) {
        for (int x = 0; x < cols; x++) {
            const size_t index = size_t(y) * cols + x;
            if (session.terrainSent[index] || teamTiles[index] == uint8_t(TileVisibility::Unexplored)) {
                continue;
            }
            session.terrainSent[index] = 1;

            const MapTile &tile = map->getTileAt(x, y);
            TerrainMsg::Tile out;
            out.x = uint16_t(x);
            out.y = uint16_t(y);
            out.terrain = uint8_t(tile.terrainId);
            out.elevation = int8_t(tile.elevation);
            msg.tiles.push_back(out);

            if (msg.tiles.size() >= TerrainMsg::MaxTiles) {
                sendReliable(session, MsgType::Terrain, msg);
                msg.tiles.clear();
            }
        }
    }
    if (!msg.tiles.empty()) {
        sendReliable(session, MsgType::Terrain, msg);
    }
}

void NetServer::flush(const uint64_t now)
{
    auto flushSession = [&](Session &session) {
        if (!session.used || !session.connected) {
            return;
        }
        for (const std::vector<uint8_t> &datagram : session.channel.collectOutgoing(session.token, now)) {
            sendRaw(datagram, session.address, session.port);
        }
        if (session.channel.needsAck()) {
            sendRaw(session.channel.buildUnreliable(MsgType::Ack, session.token), session.address, session.port);
        }
    };
    for (Session &session : m_sessions) {
        flushSession(session);
    }
    for (Session &observer : m_observers) {
        flushSession(observer);
    }
}

void NetServer::sendUnreliable(Session &session, const MsgType type, const std::vector<uint8_t> &payload)
{
    sendRaw(session.channel.buildUnreliable(type, session.token, payload), session.address, session.port);
}

void NetServer::sendRaw(const std::vector<uint8_t> &datagram, const sf::IpAddress &address, const unsigned short port)
{
    if (m_options.lossPercent > 0 && int(m_random() % 100) < m_options.lossPercent) {
        return;
    }
    sf::IpAddress target = address;
    m_socket.send(datagram.data(), datagram.size(), target, port);
}

template<typename Message>
void NetServer::sendReliable(Session &session, const MsgType type, const Message &message)
{
    ByteWriter writer;
    message.write(writer);
    std::vector<uint8_t> payload = writer.take();

    // Observers of this player get the same events it gets
    if (type == MsgType::Event && !session.observer) {
        for (Session &observer : m_observers) {
            if (observer.used && observer.playerId == session.playerId) {
                observer.channel.queue(type, payload);
            }
        }
    }
    session.channel.queue(type, std::move(payload));
}

template<typename Message>
void NetServer::broadcast(const MsgType type, const Message &message)
{
    for (Session &session : m_sessions) {
        if (session.used) {
            sendReliable(session, type, message);
        }
    }
    if (type != MsgType::Event) { // events already reach observers through the player they watch
        for (Session &observer : m_observers) {
            if (observer.used) {
                sendReliable(observer, type, message);
            }
        }
    }
}

void NetServer::sendWelcome(Session &session)
{
    WelcomeMsg welcome;
    welcome.playerId = uint8_t(session.playerId);
    welcome.team = uint8_t(session.team);
    welcome.color = uint8_t(session.playerId - 1);
    welcome.teamSize = uint8_t(m_options.teamSize);
    welcome.token = session.token;
    welcome.mapCols = uint16_t(m_state->map()->columnCount());
    welcome.mapRows = uint16_t(m_state->map()->rowCount());
    welcome.running = m_started ? 1 : 0;

    ByteWriter writer;
    welcome.write(writer);
    sendUnreliable(session, MsgType::Welcome, writer.data());
}

void NetServer::sendStart(Session &session)
{
    StartMsg start;
    start.mapCols = uint16_t(m_state->map()->columnCount());
    start.mapRows = uint16_t(m_state->map()->rowCount());
    for (const Session &other : m_sessions) {
        if (!other.used) {
            continue;
        }
        StartMsg::Entry entry;
        entry.playerId = uint8_t(other.playerId);
        entry.team = uint8_t(other.team);
        entry.color = uint8_t(other.playerId - 1);
        const Player::Ptr player = m_state->player(other.playerId);
        entry.civId = uint16_t(player ? player->civilization.id() : 1);
        entry.name = other.name;
        start.players.push_back(entry);
    }
    sendReliable(session, MsgType::Start, start);
}

void NetServer::broadcastLobby()
{
    LobbyMsg lobby = lobbyMessage();
    broadcast(MsgType::Lobby, lobby);
}

LobbyMsg NetServer::lobbyMessage() const
{
    LobbyMsg lobby;
    lobby.teamSize = uint8_t(m_options.teamSize);
    for (const Session &session : m_sessions) {
        if (!session.used) {
            continue;
        }
        LobbyMsg::Entry entry;
        entry.playerId = uint8_t(session.playerId);
        entry.team = uint8_t(session.team);
        entry.connected = session.connected ? 1 : 0;
        entry.kind = session.kind;
        entry.name = session.name;
        lobby.players.push_back(entry);
    }
    return lobby;
}

////////////////////////////////////////////////////////////////////////////////
/// Spectator

bool NetServer::handleKey(const int sfKeyCode)
{
    const sf::Keyboard::Key key = sf::Keyboard::Key(sfKeyCode);
    if (key >= sf::Keyboard::F1 && key <= sf::Keyboard::F8) {
        const int playerId = int(key - sf::Keyboard::F1) + 1;
        if (playerId > slotCount()) {
            return true;
        }
        m_view = View::Player;
        m_viewIndex = playerId;
    } else if (key == sf::Keyboard::F9 || key == sf::Keyboard::F10) {
        m_view = View::Team;
        m_viewIndex = key == sf::Keyboard::F9 ? 1 : 2;
    } else if (key == sf::Keyboard::F11) {
        m_view = View::Everything;
    } else {
        return false;
    }

    refreshDisplay();
    return true;
}

void NetServer::refreshDisplay()
{
    if (!m_state || !m_vision) {
        return;
    }

    if (m_view == View::Everything) {
        m_displayVisibility = m_revealedVisibility;
        return;
    }

    int team = m_viewIndex;
    int playerId = (m_viewIndex - 1) * m_options.teamSize + 1;
    if (m_view == View::Player) {
        playerId = m_viewIndex;
        team = teamOfPlayer(playerId, m_options.teamSize);
    }

    if (m_displayVisibility == m_revealedVisibility || !m_displayVisibility) {
        m_displayVisibility = std::make_shared<VisibilityMap>(-1);
    }
    TeamVision::apply(m_vision->tiles(team), m_state->map()->columnCount(), m_state->map()->rowCount(), *m_displayVisibility);

    // Resources and the panel of the player being watched
    if (const Player::Ptr player = m_state->player(playerId)) {
        if (player != m_state->humanPlayer()) {
            m_state->setHumanPlayer(player);
        }
    }
}

std::string NetServer::resultText() const
{
    if (!m_gameOver) {
        return {};
    }
    if (m_winningTeam <= 0) {
        return "Nobody wins";
    }
    return "Team " + std::to_string(m_winningTeam) + " wins!";
}

std::string NetServer::statusText() const
{
    if (!m_started) {
        return "Waiting for players " + std::to_string(playersConnected()) + "/" + std::to_string(slotCount()) +
                " on UDP port " + std::to_string(m_options.port);
    }

    std::string view;
    switch (m_view) {
    case View::Everything:
        view = "everything (F11)";
        break;
    case View::Team:
        view = "team " + std::to_string(m_viewIndex);
        break;
    case View::Player: {
        const Session &session = m_sessions[size_t(m_viewIndex - 1)];
        view = "player " + std::to_string(m_viewIndex) + (session.used ? " " + session.name : std::string()) +
                ", team " + std::to_string(teamOfPlayer(m_viewIndex, m_options.teamSize));
        if (session.used && !session.connected) {
            view += " (disconnected)";
        }
        break;
    }
    }
    return "Spectator: " + view + "   F1-F" + std::to_string(slotCount()) + " players, F9/F10 teams, F11 everything";
}

////////////////////////////////////////////////////////////////////////////////
/// Helpers

void NetServer::log(JsonObject line)
{
    m_log.write(std::move(line), m_tick);
}

JsonObject NetServer::sessionLine(const std::string &event, const Session &session) const
{
    JsonObject fields;
    fields.add("event", event)
          .add("player", session.playerId)
          .add("name", session.name)
          .add("team", session.team)
          .add("client", session.kind == ClientKind::Gui ? "gui" : session.kind == ClientKind::Observer ? "observer" : "api")
          .add("addr", session.addressString());
    return fields;
}

NetServer::Session *NetServer::sessionForToken(const uint32_t token)
{
    if (token == 0) {
        return nullptr;
    }
    for (Session &session : m_sessions) {
        if (session.used && session.token == token) {
            return &session;
        }
    }
    for (Session &observer : m_observers) {
        if (observer.used && observer.token == token) {
            return &observer;
        }
    }
    return nullptr;
}

int NetServer::playersConnected() const
{
    int count = 0;
    for (const Session &session : m_sessions) {
        if (session.used) {
            count++;
        }
    }
    return count;
}

} // namespace net
