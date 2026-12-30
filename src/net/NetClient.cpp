#include "NetClient.h"

#include "SnapshotBuilder.h"

#include "Engine.h"
#include "core/Constants.h"
#include "core/Logger.h"
#include "global/Config.h"
#include "global/EventManager.h"
#include "mechanics/Building.h"
#include "mechanics/GameState.h"
#include "mechanics/Map.h"
#include "mechanics/MapTile.h"
#include "mechanics/Player.h"
#include "mechanics/Unit.h"
#include "mechanics/UnitFactory.h"
#include "mechanics/UnitManager.h"

#include <genie/dat/ResourceType.h>

#include <SFML/System/Clock.hpp>
#include <SFML/System/Sleep.hpp>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <unordered_set>

namespace net {

namespace {
constexpr uint64_t HelloIntervalMs = 500;
constexpr uint64_t PingIntervalMs = 1000;
constexpr uint64_t LostAfterMs = 3000;
constexpr uint64_t TerrainUpdateIntervalMs = 300;

const char *rejectText(const RejectReason reason)
{
    switch (reason) {
    case RejectReason::Full: return "the match is full";
    case RejectReason::TeamFull: return "that team is full";
    case RejectReason::BadVersion: return "different protocol version";
    case RejectReason::GameStarted: return "the match already started";
    case RejectReason::InvalidTeam: return "invalid team";
    case RejectReason::ObserversDisabled: return "the server does not allow observers (--allow-observers)";
    case RejectReason::InvalidPlayer: return "no such player in this match";
    }
    return "rejected";
}
}

bool NetClient::optionsFromConfig(Options &options)
{
    Config &config = Config::Inst();
    if (!config.isOptionSet(Config::Connect)) {
        return false;
    }

    std::string address = config.getValue(Config::Connect);
    const size_t colon = address.rfind(':');
    if (colon != std::string::npos) {
        try {
            options.port = uint16_t(std::stoi(address.substr(colon + 1)));
        } catch (const std::exception &) {
            std::cerr << "Invalid port in " << address << std::endl;
            return false;
        }
        address = address.substr(0, colon);
    }
    options.host = address.empty() ? "127.0.0.1" : address;

    if (config.isOptionSet(Config::PlayerName)) {
        options.name = config.getValue(Config::PlayerName);
    }
    if (config.isOptionSet(Config::Team)) {
        try {
            options.team = uint8_t(std::clamp(std::stoi(config.getValue(Config::Team)), 0, 2));
        } catch (const std::exception &) {
            std::cerr << "Invalid team " << config.getValue(Config::Team) << std::endl;
            return false;
        }
    }
    if (config.isOptionSet(Config::Watch)) {
        try {
            const int watch = std::stoi(config.getValue(Config::Watch));
            if (watch < 1 || watch > MaxPlayers) {
                throw std::out_of_range("player");
            }
            options.watch = uint8_t(watch);
            options.kind = ClientKind::Observer;
            if (!config.isOptionSet(Config::PlayerName)) {
                options.name = "Observer";
            }
        } catch (const std::exception &) {
            std::cerr << "Invalid player to watch " << config.getValue(Config::Watch) << " (1 to " << MaxPlayers << ")" << std::endl;
            return false;
        }
    }
    return true;
}

NetClient::NetClient(const Options &options) :
    m_options(options)
{
}

NetClient::~NetClient()
{
    if (m_token != 0) {
        // Let the server know right away instead of waiting for the timeout
        const std::vector<uint8_t> bye = m_channel.buildUnreliable(MsgType::Bye, m_token);
        for (int i = 0; i < 3; i++) {
            m_socket.send(bye.data(), bye.size(), m_serverAddress, m_options.port);
        }
    }
}

////////////////////////////////////////////////////////////////////////////////
/// Lobby

bool NetClient::connect()
{
    m_serverAddress = sf::IpAddress(m_options.host);
    if (m_serverAddress == sf::IpAddress::None) {
        std::cerr << "Unknown host " << m_options.host << std::endl;
        return false;
    }
    if (m_socket.bind(sf::Socket::AnyPort) != sf::Socket::Done) {
        std::cerr << "Failed to open a UDP socket" << std::endl;
        return false;
    }
    m_socket.setBlocking(false);

    std::cout << "Connecting to " << m_options.host << ":" << m_options.port << " as " << m_options.name << "..." << std::endl;

    sf::Clock clock;
    while (!m_start && !m_rejected) {
        const uint64_t now = uint64_t(clock.getElapsedTime().asMilliseconds()) + 1;

        if (m_token == 0 && now - m_lastHello >= HelloIntervalMs) {
            m_lastHello = now;
            sendHello();
        }
        if (m_token != 0) {
            sendPing(now);
            if (m_lastHeard && now - m_lastHeard > 10000) {
                std::cerr << "The server stopped answering" << std::endl;
                return false;
            }
        }

        receive(now);
        flush(now);
        sf::sleep(sf::milliseconds(10));
    }

    if (m_rejected) {
        return false;
    }

    std::cout << "Match starting, " << m_start->players.size() << " players" << std::endl;
    // Restart the timers on the game clock
    m_lastHeard = 0;
    m_lastPing = 0;
    return true;
}

void NetClient::sendHello()
{
    HelloMsg hello;
    hello.name = m_options.name;
    hello.kind = m_options.kind;
    hello.team = m_options.team;
    hello.watch = m_options.watch;
    ByteWriter writer;
    hello.write(writer);
    const std::vector<uint8_t> datagram = m_channel.buildUnreliable(MsgType::Hello, m_token, writer.data());
    m_socket.send(datagram.data(), datagram.size(), m_serverAddress, m_options.port);
}

void NetClient::sendPing(const uint64_t now)
{
    if (now - m_lastPing < PingIntervalMs) {
        return;
    }
    m_lastPing = now;
    PingMsg ping;
    ping.time = uint32_t(now);
    ByteWriter writer;
    ping.write(writer);
    const std::vector<uint8_t> datagram = m_channel.buildUnreliable(MsgType::Ping, m_token, writer.data());
    m_socket.send(datagram.data(), datagram.size(), m_serverAddress, m_options.port);
}

////////////////////////////////////////////////////////////////////////////////
/// Network

void NetClient::receive(const uint64_t now)
{
    std::array<uint8_t, 2048> buffer;
    for (int i = 0; i < 2000; i++) {
        std::size_t received = 0;
        sf::IpAddress sender;
        unsigned short port = 0;
        if (m_socket.receive(buffer.data(), buffer.size(), received, sender, port) != sf::Socket::Done) {
            break;
        }
        if (sender != m_serverAddress || port != m_options.port) {
            continue;
        }
        handleDatagram(buffer.data(), received, now);
    }
}

void NetClient::handleDatagram(const uint8_t *data, const size_t size, const uint64_t now)
{
    ByteReader reader(data, size);
    const std::optional<Header> header = Header::read(reader);
    if (!header) {
        return;
    }

    if (header->type == MsgType::Reject) {
        RejectMsg reject;
        const std::vector<uint8_t> data = reader.rest();
        ByteReader payload(data);
        reject.read(payload);
        std::cerr << "The server refused us: " << rejectText(reject.reason) << " (" << reject.message << ")" << std::endl;
        m_rejected = true;
        return;
    }

    if (header->type == MsgType::Welcome) {
        WelcomeMsg welcome;
        const std::vector<uint8_t> data = reader.rest();
        ByteReader payload(data);
        if (!welcome.read(payload)) {
            return;
        }
        if (m_token != 0 && !m_reconnecting) {
            // Repeated for a plain Hello (we knock twice while waiting): the
            // server keeps its channel, so do we
            m_lastHeard = now;
            return;
        }
        if (m_reconnecting) {
            // The server starts the reliable channel over for a Hello with our token
            m_channel.reset();
            m_reconnecting = false;
            message("Reconnected");
        } else {
            std::cout << (observing() ? "Watching player " : "Joined as player ") << int(welcome.playerId) << " in team " << int(welcome.team)
                      << " (" << int(welcome.teamSize) << "x" << int(welcome.teamSize) << ")" << std::endl;
        }
        m_token = welcome.token;
        m_welcome = welcome;
        m_lastHeard = now;
        return;
    }

    if (header->token != m_token || m_token == 0) {
        return;
    }
    if (m_reconnecting) {
        return; // belongs to a channel one of us has dropped, wait for the Welcome
    }
    m_lastHeard = now;

    m_channel.onReceivedHeader(*header);
    std::vector<uint8_t> payload = reader.rest();

    switch (header->type) {
    case MsgType::SnapshotFragment: {
        Fragment fragment;
        ByteReader fragmentReader(payload);
        if (!fragment.read(fragmentReader)) {
            break;
        }
        std::optional<std::vector<uint8_t>> complete = m_fragments.add(fragment);
        if (!complete) {
            break;
        }
        SnapshotMsg snapshot;
        ByteReader snapshotReader(*complete);
        if (snapshot.read(snapshotReader) && snapshot.number > m_lastSnapshot) {
            m_lastSnapshot = snapshot.number;
            m_pendingSnapshot = std::move(snapshot);
        }
        break;
    }
    case MsgType::Pong: {
        PingMsg pong;
        ByteReader pongReader(payload);
        if (pong.read(pongReader)) {
            m_rtt = uint32_t(now) - pong.time;
        }
        break;
    }
    default:
        if (header->seq != 0 && isReliable(header->type)) {
            m_channel.onReliable(header->seq, header->type, std::move(payload));
        }
        break;
    }

    ReliableChannel::Message delivered;
    while (m_channel.popDelivered(delivered)) {
        handleReliable(delivered.type, delivered.payload);
    }
}

void NetClient::handleReliable(const MsgType type, const std::vector<uint8_t> &payload)
{
    ByteReader reader(payload);
    switch (type) {
    case MsgType::Lobby: {
        LobbyMsg lobby;
        if (!lobby.read(reader)) {
            break;
        }
        std::cout << "Lobby (" << int(lobby.teamSize) << "x" << int(lobby.teamSize) << "):" << std::endl;
        for (const LobbyMsg::Entry &entry : lobby.players) {
            std::cout << "  player " << int(entry.playerId) << ", team " << int(entry.team) << ": " << entry.name
                      << (entry.kind == ClientKind::Gui ? " (screen)" : " (api)")
                      << (entry.connected ? "" : " [disconnected]") << std::endl;
        }
        break;
    }
    case MsgType::Start: {
        StartMsg start;
        if (start.read(reader) && !m_start) {
            m_start = start;
        }
        break;
    }
    case MsgType::Terrain: {
        TerrainMsg terrain;
        if (terrain.read(reader)) {
            applyTerrain(terrain);
        }
        break;
    }
    case MsgType::CommandResult: {
        CommandResultMsg result;
        if (result.read(reader) && result.code != ResultCode::Ok) {
            message(std::string("Order refused: ") + resultCodeName(result.code) + (result.detail.empty() ? "" : " (" + result.detail + ")"));
        }
        break;
    }
    case MsgType::Event: {
        EventMsg event;
        if (event.read(reader) && !event.text.empty()) {
            message(event.text);
        }
        break;
    }
    case MsgType::GameOver: {
        GameOverMsg over;
        if (over.read(reader)) {
            m_gameOver = true;
            m_winningTeam = over.winningTeam;
        }
        break;
    }
    default:
        break;
    }
}

void NetClient::flush(const uint64_t now)
{
    if (m_token == 0) {
        return;
    }
    for (const std::vector<uint8_t> &datagram : m_channel.collectOutgoing(m_token, now)) {
        m_socket.send(datagram.data(), datagram.size(), m_serverAddress, m_options.port);
    }
    if (m_channel.needsAck()) {
        const std::vector<uint8_t> ack = m_channel.buildUnreliable(MsgType::Ack, m_token);
        m_socket.send(ack.data(), ack.size(), m_serverAddress, m_options.port);
    }
}

////////////////////////////////////////////////////////////////////////////////
/// Game

void NetClient::prepare(GameState &state)
{
    state.setWinRule(GameState::WinRule::None);
    state.setSetupOverride([this](GameState &s) { setupWorld(s); });
}

void NetClient::setupWorld(GameState &state)
{
    REQUIRE(m_start, return);

    const MapPtr &map = state.map();
    map->setupEmpty(m_start->mapCols, m_start->mapRows, 0);

    int maxId = 0;
    for (const StartMsg::Entry &entry : m_start->players) {
        maxId = std::max(maxId, int(entry.playerId));
    }

    m_players.assign(size_t(maxId) + 1, nullptr);
    m_players[0] = std::make_shared<Player>(UnitManager::GaiaID, 0, map);
    m_players[0]->playerColor = -1;
    m_players[0]->name = "Gaia";
    for (const StartMsg::Entry &entry : m_start->players) {
        Player::Ptr player = std::make_shared<Player>(entry.playerId, entry.civId, map);
        player->playerColor = entry.color;
        player->name = entry.name;
        m_players[entry.playerId] = player;
    }
    for (size_t i = 1; i < m_players.size(); i++) {
        if (!m_players[i]) {
            m_players[i] = std::make_shared<Player>(int(i), 1, map);
            m_players[i]->playerColor = int(i) - 1;
        }
    }

    const int teamSize = std::max(int(m_welcome.teamSize), 1);
    for (const Player::Ptr &player : m_players) {
        for (const Player::Ptr &other : m_players) {
            if (player == other || player->playerId == 0 || other->playerId == 0) {
                continue;
            }
            const bool sameTeam = teamOfPlayer(player->playerId, teamSize) == teamOfPlayer(other->playerId, teamSize);
            player->setDiplomaticStance(uint8_t(other->playerId), sameTeam ? Player::Allied : Player::Enemy);
        }
    }

    Player::Ptr human = playerFor(m_welcome.playerId);
    state.setPlayers(m_players, human);

    m_visibility = std::make_shared<VisibilityMap>(m_welcome.playerId);
}

void NetClient::attach(const std::shared_ptr<GameState> &state, Engine *engine)
{
    m_state = state;
    m_engine = engine;
    state->unitManager()->setSimulationEnabled(false);
    state->unitManager()->setCommandSink(this);

    for (const TerrainMsg &terrain : m_pendingTerrain) {
        applyTerrain(terrain);
    }
    m_pendingTerrain.clear();
    if (m_terrainDirty) {
        m_terrainDirty = false;
        state->map()->updateMapData();
    }
    if (observing()) {
        message("Watching player " + std::to_string(m_welcome.playerId) + " in team " + std::to_string(m_welcome.team) + ", you can't give orders");
    } else {
        message("You are player " + std::to_string(m_welcome.playerId) + " in team " + std::to_string(m_welcome.team));
    }
}

bool NetClient::update(const Time time)
{
    const uint64_t now = uint64_t(time) + 1;
    if (!m_lastHeard) {
        m_lastHeard = now;
    }

    receive(now);

    // Lost the server: knock with our token until its Welcome comes (snapshots
    // may come back before it, they don't count)
    if (!m_reconnecting && now - m_lastHeard > LostAfterMs) {
        m_reconnecting = true;
        m_lastHello = 0;
    }
    if (m_reconnecting) {
        if (now - m_lastHello >= 1000) {
            m_lastHello = now;
            sendHello();
        }
    } else {
        sendPing(now);
    }

    bool updated = false;
    if (m_pendingSnapshot && m_state) {
        applySnapshot(*m_pendingSnapshot);
        m_pendingSnapshot.reset();
        updated = true;
    }

    if (m_terrainDirty && now - m_lastTerrainUpdate > TerrainUpdateIntervalMs && m_state) {
        m_terrainDirty = false;
        m_lastTerrainUpdate = now;
        m_state->map()->updateMapData();
        updated = true;
    }

    glideUnits(now);

    if (!m_reconnecting) {
        flush(now);
    }
    return updated;
}

void NetClient::applyTerrain(const TerrainMsg &terrain)
{
    if (!m_state) {
        // The first tiles come right after Start, while connect() still waits
        // for it; the server sends them only once
        m_pendingTerrain.push_back(terrain);
        return;
    }
    const MapPtr &map = m_state->map();
    for (const TerrainMsg::Tile &tile : terrain.tiles) {
        if (!map->isValidTile(tile.x, tile.y)) {
            continue;
        }
        MapTile &mapTile = map->getTileAt(tile.x, tile.y);
        mapTile.terrainId = tile.terrain;
        mapTile.elevation = tile.elevation;
    }
    m_terrainDirty = true;
}

void NetClient::applySnapshot(const SnapshotMsg &snapshot)
{
    const std::shared_ptr<UnitManager> &unitManager = m_state->unitManager();
    const Player::Ptr me = playerFor(m_welcome.playerId);

    // Our player
    if (me) {
        me->setAvailableResource(genie::ResourceType::FoodStorage, snapshot.food);
        me->setAvailableResource(genie::ResourceType::WoodStorage, snapshot.wood);
        me->setAvailableResource(genie::ResourceType::GoldStorage, snapshot.gold);
        me->setAvailableResource(genie::ResourceType::StoneStorage, snapshot.stone);
        me->setAvailableResource(genie::ResourceType::PopulationHeadroom, snapshot.popCap);
        me->setUsedResource(genie::ResourceType::PopulationHeadroom, snapshot.popUsed);
        for (const uint16_t tech : snapshot.techs) {
            if (!me->hasResearched(tech)) {
                me->applyResearch(tech);
            }
        }
    }
    for (const SnapshotMsg::PlayerInfo &info : snapshot.players) {
        if (const Player::Ptr player = playerFor(info.playerId)) {
            player->alive = info.alive != 0;
        }
    }

    // The team's fog
    if (m_visibility) {
        TeamVision::apply(snapshot.visibility, snapshot.visCols, snapshot.visRows, *m_visibility);
    }

    std::unordered_set<uint32_t> present;
    std::vector<Unit::Ptr> lost; // ours until now

    for (const SnapshotUnit &u : snapshot.units) {
        present.insert(u.id);

        const Player::Ptr owner = playerFor(u.owner);
        if (!owner) {
            continue;
        }

        MapPos position(u.x * Constants::TILE_SIZE, u.y * Constants::TILE_SIZE, u.z * Constants::TILE_SIZE);

        Known *known = nullptr;
        std::unordered_map<uint32_t, Known>::iterator it = m_units.find(u.id);
        if (it == m_units.end() || !it->second.unit) {
            Unit::Ptr unit = UnitFactory::Inst().createUnit(u.typeId, owner, *unitManager);
            if (!unit) {
                continue;
            }
            unit->isVisible = true;
            unitManager->add(unit, position);
            Known &entry = m_units[u.id];
            entry.unit = unit;
            entry.target = position;
            m_serverIds[unit.get()] = u.id;
            known = &entry;
        } else {
            known = &it->second;
        }

        const Unit::Ptr &unit = known->unit;

        if (unit->playerId() != u.owner) {
            if (unit->playerId() == m_welcome.playerId) {
                lost.push_back(unit);
            }
            unit->setPlayer(owner);
        }
        if (unit->data()->ID != u.typeId) {
            unit->setUnitData(owner->civilization.unitData(u.typeId));
        }

        // Moving units glide there in glideUnits(), the rest jump
        known->target = position;
        const float distance = unit->position().distance(position);
        if (unit->isBuilding() || distance > 3.f * Constants::TILE_SIZE) {
            if (distance > 0.01f) {
                unit->setPosition(position);
            }
        }

        if (std::abs(unit->angle() - u.angle) > 0.001f) {
            unit->setAngle(u.angle);
        }

        const float progress = u.progress * float(unit->data()->Creatable.TrainTime);
        if (std::abs(unit->creationProgress() - u.progress) > 0.0001f) {
            unit->setCreationProgress(progress);
        }

        unit->setRemoteState(IAction::Type(u.actionType), genie::ActionType(u.taskType), IAction::UnitState(u.unitState));

        unit->setRemoteHitpoints(u.hp, u.flags & UnitFlags::Dying);

        unit->resources.clear();
        if (u.carryType != NoResource && u.carryAmount > 0) {
            unit->resources[genie::ResourceType(u.carryType)] = u.carryAmount;
        }

        if (u.flags & UnitFlags::Own) {
            unit->stance = Unit::Stance(u.stance);
            if (u.formation <= uint8_t(LastFormationType)) {
                unit->formation = FormationType(u.formation);
            }
        }

        // Garrison
        const Building::Ptr container = unit->garrisonedIn.lock();
        if (u.garrisonedIn != 0) {
            std::unordered_map<uint32_t, Known>::iterator holder = m_units.find(u.garrisonedIn);
            const Building::Ptr building = holder != m_units.end() ? Building::fromUnit(holder->second.unit) : nullptr;
            if (building && container != building) {
                if (container) {
                    container->ungarrison(unit);
                }
                building->garrisonedUnits.push_back(unit);
                unit->garrisonedIn = building;
                EventManager::unitGarrisoned(unit.get(), building.get());
            }
        } else if (container) {
            container->ungarrison(unit);
        }

        known->seen = true;
    }

    // Units that are not in the snapshot
    std::vector<uint32_t> removed;
    for (std::pair<const uint32_t, Known> &entry : m_units) {
        if (present.count(entry.first)) {
            continue;
        }
        const Unit::Ptr &unit = entry.second.unit;
        if (!unit) {
            removed.push_back(entry.first);
            continue;
        }

        if (unit->isDying() || unit->isDead()) {
            // Let the death animation finish, the unit manager removes it
            removed.push_back(entry.first);
            continue;
        }

        // Out of sight: remember buildings and resources where the fog is, forget the rest
        const VisibilityMap::Visibility visibility = m_visibility ? m_visibility->visibilityAt(unit->position()) : VisibilityMap::Unexplored;
        const bool own = unit->playerId() == m_welcome.playerId;
        if (!own && visibility == VisibilityMap::Explored && SnapshotBuilder::isRemembered(unit)) {
            continue;
        }

        if (own) {
            lost.push_back(unit);
        }
        unitManager->remove(unit);
        removed.push_back(entry.first);
    }
    for (const uint32_t id : removed) {
        std::unordered_map<uint32_t, Known>::iterator it = m_units.find(id);
        if (it != m_units.end()) {
            m_serverIds.erase(it->second.unit.get());
            m_units.erase(it);
        }
    }

    // Converted (or gone) units can't stay selected as ours
    if (!lost.empty()) {
        UnitVector selection;
        for (const Unit::Ptr &unit : unitManager->selected()) {
            if (std::find(lost.begin(), lost.end(), unit) == lost.end()) {
                selection.push_back(unit);
            }
        }
        if (selection.size() != unitManager->selected().size()) {
            unitManager->setSelectedUnits(selection);
        }
    }

    // Start looking at our town center (or anything of ours)
    if (!m_cameraPlaced) {
        Unit::Ptr focus;
        for (const std::pair<const uint32_t, Known> &entry : m_units) {
            const Unit::Ptr &unit = entry.second.unit;
            if (!unit || unit->playerId() != m_welcome.playerId) {
                continue;
            }
            if (!focus || (unit->isBuilding() && !focus->isBuilding())) {
                focus = unit;
            }
        }
        if (focus) {
            m_state->moveCameraTo(focus->position());
            m_cameraPlaced = true;
        }
    }
}

void NetClient::glideUnits(const uint64_t now)
{
    const float elapsed = m_lastGlide ? float(now - m_lastGlide) : 0.f;
    m_lastGlide = now;
    if (elapsed <= 0.f) {
        return;
    }

    // Close the gap to the server position in about one snapshot interval
    const float factor = std::min(1.f, elapsed / 100.f);
    for (std::pair<const uint32_t, Known> &entry : m_units) {
        const Unit::Ptr &unit = entry.second.unit;
        if (!unit || unit->isBuilding() || unit->garrisonedIn.lock()) {
            continue;
        }
        const MapPos &target = entry.second.target;
        const MapPos current = unit->position();
        const float distance = current.distance(target);
        if (distance < 0.05f) {
            continue;
        }
        MapPos next = current + (target - current) * factor;
        if (factor >= 1.f || distance < 0.5f) {
            next = target;
        }
        unit->setPosition(next);
    }
}

////////////////////////////////////////////////////////////////////////////////
/// Orders from the UI

uint32_t NetClient::serverId(const Unit::Ptr &unit) const
{
    if (!unit) {
        return 0;
    }
    std::unordered_map<const Unit *, uint32_t>::const_iterator it = m_serverIds.find(unit.get());
    return it == m_serverIds.end() ? 0 : it->second;
}

std::vector<uint32_t> NetClient::serverIds(const Units &units) const
{
    std::vector<uint32_t> ids;
    for (const Unit::Ptr &unit : units) {
        const uint32_t id = serverId(unit);
        if (id) {
            ids.push_back(id);
        }
    }
    return ids;
}

void NetClient::sendCommand(CommandMsg command)
{
    if (m_token == 0 || m_gameOver) {
        return;
    }
    command.commandId = m_nextCommandId++;
    ByteWriter writer;
    command.write(writer);
    m_channel.queue(MsgType::Command, writer.take());
}

void NetClient::move(const Units &units, const MapPos &position)
{
    CommandMsg command;
    command.type = CommandType::Move;
    command.units = serverIds(units);
    command.x = position.x / Constants::TILE_SIZE;
    command.y = position.y / Constants::TILE_SIZE;
    if (!command.units.empty()) {
        sendCommand(command);
    }
}

void NetClient::actOn(const Units &units, const std::shared_ptr<Unit> &target)
{
    CommandMsg command;
    command.type = CommandType::ActOn;
    command.units = serverIds(units);
    command.target = serverId(target);
    if (!command.units.empty() && command.target) {
        sendCommand(command);
    }
}

void NetClient::build(const Units &builders, const int unitType, const MapPos &position, const int orientation)
{
    CommandMsg command;
    command.type = CommandType::Build;
    command.units = serverIds(builders);
    command.typeId = uint16_t(unitType);
    command.param = uint8_t(std::max(orientation, 0));
    command.x = position.x / Constants::TILE_SIZE;
    command.y = position.y / Constants::TILE_SIZE;
    if (!command.units.empty()) {
        sendCommand(command);
    }
}

void NetClient::train(const std::shared_ptr<Unit> &building, const int unitType)
{
    CommandMsg command;
    command.type = CommandType::Train;
    command.target = serverId(building);
    command.typeId = uint16_t(unitType);
    command.count = 1;
    if (command.target) {
        sendCommand(command);
    }
}

void NetClient::research(const std::shared_ptr<Unit> &building, const int techId)
{
    CommandMsg command;
    command.type = CommandType::Research;
    command.target = serverId(building);
    command.typeId = uint16_t(techId);
    if (command.target && techId >= 0) {
        sendCommand(command);
    }
}

void NetClient::stop(const Units &units)
{
    CommandMsg command;
    command.type = CommandType::Stop;
    command.units = serverIds(units);
    if (!command.units.empty()) {
        sendCommand(command);
    }
}

void NetClient::setStance(const Units &units, const int stance)
{
    CommandMsg command;
    command.type = CommandType::Stance;
    command.units = serverIds(units);
    command.param = uint8_t(std::clamp(stance, 0, 3));
    if (!command.units.empty()) {
        sendCommand(command);
    }
}

void NetClient::setFormation(const Units &units, const int formation)
{
    CommandMsg command;
    command.type = CommandType::Formation;
    command.units = serverIds(units);
    command.param = uint8_t(std::clamp(formation, 0, int(LastFormationType)));
    if (!command.units.empty()) {
        sendCommand(command);
    }
}

void NetClient::garrison(const Units &units, const std::shared_ptr<Unit> &target)
{
    CommandMsg command;
    command.type = CommandType::Garrison;
    command.units = serverIds(units);
    command.target = serverId(target);
    if (!command.units.empty() && command.target) {
        sendCommand(command);
    }
}

void NetClient::ungarrison(const std::shared_ptr<Unit> &building, const std::shared_ptr<Unit> &unit)
{
    CommandMsg command;
    command.type = CommandType::Ungarrison;
    command.target = serverId(building);
    if (unit) {
        const uint32_t id = serverId(unit);
        if (id) {
            command.units.push_back(id);
        }
    }
    if (command.target) {
        sendCommand(command);
    }
}

void NetClient::deleteUnits(const Units &units)
{
    CommandMsg command;
    command.type = CommandType::Delete;
    command.units = serverIds(units);
    if (!command.units.empty()) {
        sendCommand(command);
    }
}

////////////////////////////////////////////////////////////////////////////////

std::shared_ptr<Player> NetClient::playerFor(const int playerId) const
{
    if (playerId < 0 || size_t(playerId) >= m_players.size()) {
        return m_players.empty() ? nullptr : m_players[0];
    }
    return m_players[size_t(playerId)];
}

void NetClient::message(const std::string &text)
{
    std::cout << text << std::endl;
    if (m_engine) {
        m_engine->addMessage(text);
    }
}

std::string NetClient::resultText() const
{
    if (!m_gameOver) {
        return {};
    }
    if (m_winningTeam <= 0) {
        return "Nobody wins";
    }
    if (observing()) {
        return "Team " + std::to_string(m_winningTeam) + (m_winningTeam == m_welcome.team ? " (the watched player's) wins!" : " wins!");
    }
    return m_winningTeam == m_welcome.team ? "Your team is victorious!" : "Your team has been defeated!";
}

std::string NetClient::statusText() const
{
    if (m_lastHeard && m_lastGlide > m_lastHeard + LostAfterMs) {
        return "Connection to the server lost, reconnecting...";
    }
    const Player::Ptr me = playerFor(m_welcome.playerId);
    if (observing()) {
        std::string text = "Observing player " + std::to_string(m_welcome.playerId);
        if (me && !me->name.empty()) {
            text += " " + me->name;
        }
        text += " (team " + std::to_string(m_welcome.team) + "): sees what that player sees";
        if (me && !me->alive) {
            text += ", defeated";
        }
        return text;
    }
    if (me && !me->alive && !m_gameOver) {
        return "You were defeated, watching your team";
    }
    return {};
}

std::string NetClient::windowTitle() const
{
    std::string title = "freeaoe - " + std::string(observing() ? "watching player " : "player ") + std::to_string(m_welcome.playerId);
    if (!m_options.name.empty() && !observing()) {
        title += " " + m_options.name;
    }
    return title + " (team " + std::to_string(m_welcome.team) + ")";
}

} // namespace net
