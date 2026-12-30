// Tests for the network game: protocol, reliable channel, and (with the game
// data) team vision, command checks, conversion and the team win.
//
//   net-test                 protocol tests only
//   net-test <game path>     everything

#include "actions/ActionConvert.h"
#include "actions/ActionMove.h"
#include "core/Constants.h"
#include "core/Logger.h"
#include "debug/GeneratedMapGame.h"
#include "global/Config.h"
#include "mechanics/Building.h"
#include "mechanics/Formation.h"
#include "mechanics/GameState.h"
#include "mechanics/Map.h"
#include "mechanics/Player.h"
#include "mechanics/Unit.h"
#include "mechanics/UnitFactory.h"
#include "mechanics/UnitManager.h"
#include "net/CommandExecutor.h"
#include "net/NetChannel.h"
#include "net/NetClient.h"
#include "net/NetProtocol.h"
#include "net/NetServer.h"
#include "net/SnapshotBuilder.h"
#include "resource/AssetManager.h"
#include "resource/DataManager.h"
#include "resource/LanguageManager.h"

#include <genie/dat/TechageEffect.h>
#include <genie/util/Logger.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <random>
#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <thread>

#include <SFML/Network/UdpSocket.hpp>

using namespace net;

static int s_failures = 0;
static int s_checks = 0;

#define CHECK(condition) do { \
    s_checks++; \
    if (!(condition)) { \
        s_failures++; \
        std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << ": " << #condition << std::endl; \
    } \
} while (false)

#define CHECK_CODE(result, expected) do { \
    const CommandExecutor::Result r_ = (result); \
    s_checks++; \
    if (r_.code != (expected)) { \
        s_failures++; \
        std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << ": got " << resultCodeName(r_.code) << " (" << r_.detail << "), expected " << resultCodeName(expected) << std::endl; \
    } \
} while (false)

template<typename Message>
static Message roundTrip(const Message &in)
{
    ByteWriter writer;
    in.write(writer);
    Message out;
    ByteReader reader(writer.data());
    CHECK(out.read(reader));
    CHECK(reader.remaining() == 0);
    return out;
}

////////////////////////////////////////////////////////////////////////////////
/// Protocol, no game data needed

static void testMessages()
{
    HelloMsg hello;
    hello.name = "Ana \xc3\xa7"; // utf-8
    hello.kind = ClientKind::Gui;
    hello.team = 2;
    const HelloMsg hello2 = roundTrip(hello);
    CHECK(hello2.name == hello.name && hello2.kind == ClientKind::Gui && hello2.team == 2);

    WelcomeMsg welcome;
    welcome.playerId = 3; welcome.team = 2; welcome.color = 2; welcome.teamSize = 2;
    welcome.token = 0xDEADBEEF; welcome.mapCols = 192; welcome.mapRows = 191; welcome.running = 1;
    const WelcomeMsg welcome2 = roundTrip(welcome);
    CHECK(welcome2.token == 0xDEADBEEF && welcome2.mapCols == 192 && welcome2.mapRows == 191 && welcome2.running == 1);

    CommandMsg command;
    command.commandId = 77; command.type = CommandType::Build; command.param = 2; command.typeId = 70;
    command.count = 0; command.target = 0; command.x = 12.5f; command.y = -3.25f; command.units = { 5, 6, 700000 };
    const CommandMsg command2 = roundTrip(command);
    CHECK(command2.commandId == 77 && command2.type == CommandType::Build && command2.typeId == 70 && command2.param == 2);
    CHECK(command2.x == 12.5f && command2.y == -3.25f && command2.units == command.units);

    CommandMsg formation;
    formation.commandId = 78; formation.type = CommandType::Formation; formation.param = uint8_t(FormationType::Flank); formation.units = { 5, 6 };
    const CommandMsg formation2 = roundTrip(formation);
    CHECK(formation2.type == CommandType::Formation && formation2.param == uint8_t(FormationType::Flank) && formation2.units == formation.units);
    CHECK(std::string(commandTypeName(CommandType::Formation)) == "FORMATION");

    CommandResultMsg result;
    result.commandId = 77; result.code = ResultCode::TargetNotVisible; result.createdId = 9; result.detail = "nope";
    const CommandResultMsg result2 = roundTrip(result);
    CHECK(result2.code == ResultCode::TargetNotVisible && result2.createdId == 9 && result2.detail == "nope");

    TerrainMsg terrain;
    terrain.tiles.push_back({ 1, 2, 3, -1 });
    terrain.tiles.push_back({ 254, 254, 9, 4 });
    const TerrainMsg terrain2 = roundTrip(terrain);
    CHECK(terrain2.tiles.size() == 2 && terrain2.tiles[0].elevation == -1 && terrain2.tiles[1].x == 254);

    SnapshotMsg snapshot;
    snapshot.number = 5; snapshot.gameTime = 1234; snapshot.playerId = 1; snapshot.food = 200; snapshot.techs = { 1, 101 };
    snapshot.players.push_back({ 1, 1, 1, 1 });
    snapshot.visCols = 3; snapshot.visRows = 2; snapshot.visibility = { 0, 0, 1, 2, 2, 2 };
    SnapshotUnit own;
    own.id = 10; own.typeId = 83; own.owner = 1; own.flags = UnitFlags::Own; own.queueLength = 3; own.targetId = 44;
    own.formation = uint8_t(FormationType::Box);
    SnapshotUnit enemy;
    enemy.id = 11; enemy.typeId = 74; enemy.owner = 2; enemy.flags = UnitFlags::Enemy; enemy.x = 1.5f;
    snapshot.units = { own, enemy };
    const SnapshotMsg snapshot2 = roundTrip(snapshot);
    CHECK(snapshot2.units.size() == 2 && snapshot2.units[0].queueLength == 3 && snapshot2.units[0].targetId == 44);
    CHECK(snapshot2.units[0].formation == uint8_t(FormationType::Box));
    CHECK(snapshot2.units[1].x == 1.5f && snapshot2.units[1].queueLength == 0);
    CHECK(snapshot2.visibility == snapshot.visibility && snapshot2.techs == snapshot.techs);

    // Header and rejection of garbage
    Header header;
    header.type = MsgType::Command; header.token = 42; header.seq = 7; header.ack = 3; header.ackBits = 5;
    ByteWriter writer;
    header.write(writer);
    CHECK(writer.size() == HeaderSize);
    ByteReader reader(writer.data());
    const std::optional<Header> header2 = Header::read(reader);
    CHECK(header2 && header2->token == 42 && header2->seq == 7 && header2->ackBits == 5);
    std::vector<uint8_t> garbage = writer.data();
    garbage[0] ^= 0xFF;
    ByteReader garbageReader(garbage);
    CHECK(!Header::read(garbageReader));

    // A truncated message fails instead of reading past the end
    ByteWriter commandWriter;
    command.write(commandWriter);
    std::vector<uint8_t> truncated = commandWriter.data();
    truncated.resize(truncated.size() - 2);
    CommandMsg broken;
    ByteReader truncatedReader(truncated);
    CHECK(!broken.read(truncatedReader));

    CHECK(teamOfPlayer(0, 2) == 0 && teamOfPlayer(1, 2) == 1 && teamOfPlayer(2, 2) == 1 && teamOfPlayer(3, 2) == 2 && teamOfPlayer(5, 2) == 0);
}

static void testRle()
{
    std::vector<uint8_t> tiles(255 * 255, 0);
    for (size_t i = 1000; i < 70000 && i < tiles.size(); i++) {
        tiles[i] = (i / 300) % 3;
    }
    ByteWriter writer;
    writeVisibilityRle(writer, tiles);
    CHECK(writer.size() < tiles.size() / 10);
    ByteReader reader(writer.data());
    std::vector<uint8_t> back;
    CHECK(readVisibilityRle(reader, tiles.size(), back));
    CHECK(back == tiles);

    // Runs longer than a u16
    std::vector<uint8_t> flat(200000, 2);
    ByteWriter flatWriter;
    writeVisibilityRle(flatWriter, flat);
    ByteReader flatReader(flatWriter.data());
    CHECK(readVisibilityRle(flatReader, flat.size(), back) && back == flat);
}

static void testFragments()
{
    std::mt19937 random(3);
    std::vector<uint8_t> payload(10000);
    for (uint8_t &byte : payload) {
        byte = uint8_t(random());
    }

    std::vector<Fragment> fragments = splitIntoFragments(1, payload);
    CHECK(fragments.size() > 1);
    for (const Fragment &fragment : fragments) {
        ByteWriter writer;
        fragment.write(writer);
        CHECK(writer.size() + HeaderSize <= MaxDatagramSize);
    }

    // Out of order
    std::shuffle(fragments.begin(), fragments.end(), random);
    FragmentAssembler assembler;
    std::optional<std::vector<uint8_t>> complete;
    for (const Fragment &fragment : fragments) {
        CHECK(!complete);
        complete = assembler.add(fragment);
    }
    CHECK(complete && *complete == payload);

    // One lost: never completes, and the next snapshot replaces it
    std::vector<Fragment> lossy = splitIntoFragments(2, payload);
    lossy.erase(lossy.begin() + 1);
    complete.reset();
    for (const Fragment &fragment : lossy) {
        complete = assembler.add(fragment);
    }
    CHECK(!complete);
    std::vector<uint8_t> small = { 1, 2, 3 };
    complete = assembler.add(splitIntoFragments(3, small)[0]);
    CHECK(complete && *complete == small);

    // An older one arriving late is dropped
    CHECK(!assembler.add(splitIntoFragments(2, small)[0]));
}

static void testChannel()
{
    // Two ends over a link that loses, duplicates and reorders datagrams
    std::mt19937 random(7);
    ReliableChannel a, b;
    std::vector<std::vector<uint8_t>> aToB, bToA;

    const int count = 300;
    for (int i = 0; i < count; i++) {
        ByteWriter writer;
        writer.u32(uint32_t(i));
        a.queue(MsgType::Command, writer.take());
    }

    std::vector<int> received;
    auto deliver = [&](ReliableChannel &to, std::vector<std::vector<uint8_t>> &queue, std::vector<int> *out) {
        std::shuffle(queue.begin(), queue.end(), random);
        for (const std::vector<uint8_t> &datagram : queue) {
            if (random() % 100 < 30) {
                continue; // lost
            }
            for (int copies = random() % 100 < 10 ? 2 : 1; copies > 0; copies--) {
                ByteReader reader(datagram);
                const std::optional<Header> header = Header::read(reader);
                CHECK(header.has_value());
                to.onReceivedHeader(*header);
                if (header->seq) {
                    to.onReliable(header->seq, header->type, reader.rest());
                }
            }
        }
        queue.clear();
        ReliableChannel::Message message;
        while (to.popDelivered(message)) {
            ByteReader reader(message.payload);
            if (out) {
                out->push_back(int(reader.u32()));
            }
        }
    };

    uint64_t now = 0;
    for (int round = 0; round < 400 && (a.pendingCount() > 0 || int(received.size()) < count); round++) {
        now += 50;
        for (std::vector<uint8_t> &datagram : a.collectOutgoing(1, now)) {
            aToB.push_back(std::move(datagram));
        }
        deliver(b, aToB, &received);
        if (b.needsAck()) {
            bToA.push_back(b.buildUnreliable(MsgType::Ack, 1));
        }
        deliver(a, bToA, nullptr);
    }

    CHECK(int(received.size()) == count);
    bool inOrder = true;
    for (int i = 0; i < int(received.size()); i++) {
        inOrder = inOrder && received[i] == i;
    }
    CHECK(inOrder);
    CHECK(a.pendingCount() == 0);
}

////////////////////////////////////////////////////////////////////////////////
/// With game data

namespace {
enum : int {
    Villager = 83,
    Monk = 125,
    Militia = 74,
    TownCenter = 109,
    House = 70,
    Barracks = 12,
    WatchTower = 79,
    GuardTower = 234,
    Keep = 235,
    Grass = 0,
};

struct World {
    std::shared_ptr<GameState> state;
    std::vector<Player::Ptr> players;
    Unit::Ptr villager1, monk1, villager2, militia3, farVillager3, townCenter4;
};

Unit::Ptr spawn(GameState &state, const Player::Ptr &owner, const int type, const float x, const float y)
{
    Unit::Ptr unit = UnitFactory::Inst().createUnit(type, owner, *state.unitManager());
    REQUIRE(unit, return nullptr);
    MapPos position(x * Constants::TILE_SIZE, y * Constants::TILE_SIZE);
    if (unit->isBuilding()) {
        position = state.map()->snapPositionToGrid(position, Size(unit->data()->Size));
    }
    state.unitManager()->add(unit, position);
    return unit;
}

/// 2x2 on an empty map: players 1 and 2 against 3 and 4
World makeWorld()
{
    World world;
    world.state = std::make_shared<GameState>(nullptr);
    world.state->setWinRule(GameState::WinRule::Teams, 2);
    world.state->setSetupOverride([&world](GameState &state) {
        state.map()->setupEmpty(60, 60, Grass);

        world.players.push_back(std::make_shared<Player>(UnitManager::GaiaID, 0, state.map()));
        for (int i = 1; i <= 4; i++) {
            world.players.push_back(std::make_shared<Player>(i, 1, state.map(), GameState::defaultStartingResources[GameType::Default]));
        }
        for (const Player::Ptr &player : world.players) {
            for (const Player::Ptr &other : world.players) {
                if (player != other && player->playerId && other->playerId) {
                    player->setDiplomaticStance(uint8_t(other->playerId), teamOfPlayer(player->playerId, 2) == teamOfPlayer(other->playerId, 2) ? Player::Allied : Player::Enemy);
                }
            }
        }
        state.setPlayers(world.players, world.players[1]);

        world.villager1 = spawn(state, world.players[1], Villager, 5, 5);
        world.monk1 = spawn(state, world.players[1], Monk, 20, 20);
        world.villager2 = spawn(state, world.players[2], Villager, 6, 6);
        world.militia3 = spawn(state, world.players[3], Militia, 22, 20);
        world.farVillager3 = spawn(state, world.players[3], Villager, 55, 55);
        world.townCenter4 = spawn(state, world.players[4], TownCenter, 50, 10);
    });
    REQUIRE(world.state->init(), return world);
    return world;
}

CommandMsg command(const CommandType type, const std::vector<Unit::Ptr> &units, const Unit::Ptr &target = nullptr)
{
    CommandMsg msg;
    msg.type = type;
    for (const Unit::Ptr &unit : units) {
        msg.units.push_back(uint32_t(unit->id));
    }
    if (target) {
        msg.target = uint32_t(target->id);
    }
    return msg;
}

const SnapshotUnit *findIn(const SnapshotMsg &snapshot, const Unit::Ptr &unit)
{
    for (const SnapshotUnit &u : snapshot.units) {
        if (u.id == unit->id) {
            return &u;
        }
    }
    return nullptr;
}
}

static void testGame()
{
    World world = makeWorld();
    REQUIRE(world.state && world.villager1 && world.monk1 && world.militia3 && world.farVillager3, return);
    GameState &state = *world.state;

    TeamVision vision(state, 2);
    CommandExecutor executor(state, vision);
    SnapshotBuilder builder(state, vision);

    // Team vision: player 1 sees what its ally sees, not what the enemy sees
    CHECK(vision.tile(1, 6, 6) == TileVisibility::Visible);
    CHECK(vision.tile(1, 55, 55) == TileVisibility::Unexplored);
    CHECK(vision.tile(2, 55, 55) == TileVisibility::Visible);
    CHECK(vision.seesUnit(1, world.militia3)); // next to our monk
    CHECK(!vision.seesUnit(1, world.farVillager3));

    // Commands: own units only
    CommandMsg move = command(CommandType::Move, { world.villager2 });
    move.x = 8; move.y = 8;
    CHECK_CODE(executor.execute(1, move, 1000), ResultCode::NotOwner); // the ally's villager
    move.units = { uint32_t(world.villager1->id) };
    CHECK_CODE(executor.execute(1, move, 1000), ResultCode::Ok);
    move.units = { 999999 };
    CHECK_CODE(executor.execute(1, move, 1000), ResultCode::NotOwner); // unknown looks the same
    move.units = { uint32_t(world.villager1->id) };
    move.x = 1000;
    CHECK_CODE(executor.execute(1, move, 1000), ResultCode::InvalidPosition);

    // No poking into the fog
    CHECK_CODE(executor.execute(1, command(CommandType::ActOn, { world.villager1 }, world.farVillager3), 1000), ResultCode::TargetNotVisible);
    CHECK_CODE(executor.execute(1, command(CommandType::ActOn, { world.villager1 }, world.townCenter4), 1000), ResultCode::TargetNotVisible);

    // No converting the ally
    CHECK_CODE(executor.execute(1, command(CommandType::ActOn, { world.monk1 }, world.villager2), 1000), ResultCode::FriendlyTarget);

    // Build: unexplored ground and unknown types are refused
    CommandMsg build = command(CommandType::Build, { world.villager1 });
    build.typeId = 70;
    build.x = 40; build.y = 40;
    CHECK_CODE(executor.execute(1, build, 1000), ResultCode::InvalidPosition);
    build.typeId = 74; // militia is not a building
    CHECK_CODE(executor.execute(1, build, 1000), ResultCode::InvalidType);
    build.typeId = 70;
    build.x = 8; build.y = 4;
    const CommandExecutor::Result built = executor.execute(1, build, 1000);
    if (built.code != ResultCode::Ok) { std::cerr << "build: " << resultCodeName(built.code) << " " << built.detail << std::endl; }
    CHECK(built.code == ResultCode::Ok && built.createdId != 0);

    // Snapshots
    const SnapshotMsg snapshot1 = builder.build(1, vision.tiles(1));
    const SnapshotUnit *ownVillager = findIn(snapshot1, world.villager1);
    const SnapshotUnit *allyVillager = findIn(snapshot1, world.villager2);
    CHECK(ownVillager && (ownVillager->flags & UnitFlags::Own));
    CHECK(allyVillager && (allyVillager->flags & UnitFlags::Ally) && !(allyVillager->flags & UnitFlags::Own));
    CHECK(findIn(snapshot1, world.militia3) && (findIn(snapshot1, world.militia3)->flags & UnitFlags::Enemy));
    CHECK(!findIn(snapshot1, world.farVillager3));
    CHECK(!findIn(snapshot1, world.townCenter4));
    CHECK(snapshot1.food == world.players[1]->resourcesAvailable(genie::ResourceType::FoodStorage));

    // Nothing of an enemy outside a visible tile, for anyone
    for (int playerId = 1; playerId <= 4; playerId++) {
        const int team = teamOfPlayer(playerId, 2);
        const std::vector<uint8_t> tiles = vision.tiles(team);
        const SnapshotMsg snapshot = builder.build(playerId, tiles);
        for (const SnapshotUnit &u : snapshot.units) {
            if (!(u.flags & (UnitFlags::Enemy | UnitFlags::Gaia))) {
                continue;
            }
            bool anyVisible = false;
            for (int dy = -2; dy <= 2; dy++) {
                for (int dx = -2; dx <= 2; dx++) {
                    const int x = int(u.x) + dx, y = int(u.y) + dy;
                    if (x >= 0 && y >= 0 && x < snapshot.visCols && y < snapshot.visRows) {
                        anyVisible = anyVisible || tiles[size_t(y) * snapshot.visCols + x] == uint8_t(TileVisibility::Visible);
                    }
                }
            }
            CHECK(anyVisible);
        }
    }

    // Conversion: the militia goes to the monk's owner, its old owner loses command
    int converted = 0;
    ActionConvert::onConverted = [&](const Unit::Ptr &, const Unit::Ptr &unit, int from, int to) {
        if (unit == world.militia3 && from == 3 && to == 1) {
            converted++;
        }
    };
    ActionConvert::setSeed(1);
    world.militia3->stance = Unit::Stance::NoAttack;
    CHECK_CODE(executor.execute(1, command(CommandType::ActOn, { world.monk1 }, world.militia3), 2000), ResultCode::Ok);
    for (Time time = 2000; time < 16000 && world.militia3->playerId() != 1; time += 50) {
        state.update(time);
    }
    CHECK(world.militia3->playerId() == 1);
    CHECK(converted == 1);
    CommandMsg moveMilitia = command(CommandType::Move, { world.militia3 });
    moveMilitia.x = 25; moveMilitia.y = 25;
    CHECK_CODE(executor.execute(3, moveMilitia, 16000), ResultCode::NotOwner);
    CHECK_CODE(executor.execute(1, moveMilitia, 16000), ResultCode::Ok);
    const SnapshotMsg snapshotAlly = builder.build(2, vision.tiles(1));
    CHECK(findIn(snapshotAlly, world.militia3) && (findIn(snapshotAlly, world.militia3)->flags & UnitFlags::Ally));
    // The monk rests before converting again
    CHECK(ActionConvert::canConvert(world.monk1, world.farVillager3, 17000) == ActionConvert::Refusal::Resting);
    ActionConvert::onConverted = nullptr;

    // Team win: the match goes on while one player of a team is left
    CHECK(state.winningTeam() == -1);
    CHECK_CODE(executor.execute(3, command(CommandType::Resign, {}), 17000), ResultCode::Ok);
    state.update(17100);
    CHECK(state.winningTeam() == -1);
    CHECK(executor.execute(4, command(CommandType::Move, { world.townCenter4 }), 17200).code != ResultCode::NotRunning);
    world.players[4]->resign();
    state.update(17300);
    CHECK(state.winningTeam() == 1);
    CHECK_CODE(executor.execute(3, moveMilitia, 17400), ResultCode::NotRunning);
}

/// FORMATION: the server gives the units the formation and forms them up;
/// their next MOVE is in it
static void testFormationCommand()
{
    World world = makeWorld();
    REQUIRE(world.state && world.militia3, return);
    GameState &state = *world.state;
    TeamVision vision(state, 2);
    CommandExecutor executor(state, vision);
    SnapshotBuilder builder(state, vision);

    std::vector<Unit::Ptr> soldiers;
    for (int i = 0; i < 6; i++) {
        soldiers.push_back(spawn(state, world.players[1], Militia, 30.5f + i % 3, 30.5f + i / 3));
        REQUIRE(soldiers.back(), return);
    }

    CommandMsg formation = command(CommandType::Formation, soldiers);
    formation.param = 9;
    CHECK_CODE(executor.execute(1, formation, 1000), ResultCode::InvalidCommand);
    formation.param = uint8_t(FormationType::Box);
    CHECK_CODE(executor.execute(3, formation, 1000), ResultCode::NotOwner);
    CHECK_CODE(executor.execute(1, command(CommandType::Formation, { world.militia3 }), 1000), ResultCode::NotOwner);
    CHECK_CODE(executor.execute(1, formation, 1000), ResultCode::Ok);

    bool allBox = true;
    for (const Unit::Ptr &unit : soldiers) {
        allBox = allBox && unit->formation == FormationType::Box;
    }
    CHECK(allBox);
    CHECK(state.unitManager()->formations().size() == 1);

    const SnapshotMsg snapshot = builder.build(1, vision.tiles(1));
    const SnapshotUnit *own = findIn(snapshot, soldiers[0]);
    CHECK(own && own->formation == uint8_t(FormationType::Box));

    CommandMsg move = command(CommandType::Move, soldiers);
    move.x = 40.5f; move.y = 30.5f;
    CHECK_CODE(executor.execute(1, move, 1100), ResultCode::Ok);
    bool movedInBox = false;
    for (const std::shared_ptr<Formation> &group : state.unitManager()->formations()) {
        movedInBox = movedInBox || (!group->isDone() && group->type() == FormationType::Box && group->memberCount() == soldiers.size());
    }
    CHECK(movedInBox);

    Time time = 1100;
    for (; time < 60000 && !state.unitManager()->formations().empty(); time += 50) {
        state.update(time);
    }
    CHECK(state.unitManager()->formations().empty());
    bool allThere = true;
    for (const Unit::Ptr &unit : soldiers) {
        allThere = allThere && unit->position().distance(MapPos(40.5f * Constants::TILE_SIZE, 30.5f * Constants::TILE_SIZE)) < 4 * Constants::TILE_SIZE;
    }
    std::cout << "  6 militia in a box over the network: " << (allThere ? "there after " + std::to_string((time - 1100) / 1000) + " s" : "not there") << std::endl;
    CHECK(allThere);
}

/// Each one for a bug found in review
static void testFixes()
{
    // BUILD on fogged ground: refused the same way whether or not an enemy
    // built there since, so it can't be used to look under the fog
    {
        World world = makeWorld();
        REQUIRE(world.state, return);
        GameState &state = *world.state;
        TeamVision vision(state, 2);
        CommandExecutor executor(state, vision);

        for (int y = 36; y <= 44; y++) {
            for (int x = 26; x <= 34; x++) {
                world.players[1]->visibility->addUnitLookingAt(x, y);
                world.players[1]->visibility->removeUnitLookingAt(x, y);
            }
        }
        CHECK(vision.tile(1, 30, 40) == TileVisibility::Explored);

        CommandMsg build = command(CommandType::Build, { world.villager1 });
        build.typeId = House;
        build.x = 30; build.y = 40;
        const CommandExecutor::Result empty = executor.execute(1, build, 1000);
        spawn(state, world.players[3], House, 30, 40);
        const CommandExecutor::Result occupied = executor.execute(1, build, 1000);
        CHECK_CODE(empty, ResultCode::InvalidPosition);
        CHECK(empty.code == occupied.code && empty.detail == occupied.detail);
    }

    // Conversion: walking after a target that ran away starts it over
    {
        World world = makeWorld();
        REQUIRE(world.state, return);
        GameState &state = *world.state;
        const Unit::Ptr monk = spawn(state, world.players[1], Monk, 10, 30);
        const Unit::Ptr scout = spawn(state, world.players[3], Militia, 12, 30);
        REQUIRE(monk && scout, return);
        const MapPos near(12 * Constants::TILE_SIZE, 30 * Constants::TILE_SIZE);
        const MapPos far(40 * Constants::TILE_SIZE, 30 * Constants::TILE_SIZE);

        Task task;
        task.target = scout;
        ActionConvert convert(monk, task);
        convert.update(1000);  // in range: starts converting
        scout->setPosition(far);
        convert.update(1100);  // out of range: follows
        scout->setPosition(near);
        convert.update(13000); // back in range 12 s later: starts over
        convert.update(13050);
        CHECK(scout->playerId() == 3);
        for (Time time = 13100; time <= 24000 && scout->playerId() == 3; time += 50) {
            convert.update(time);
        }
        CHECK(scout->playerId() == 1); // still converts, after up to 10 s
    }

    // A building's gather point (MOVE on it): trained units walk there
    {
        World world = makeWorld();
        REQUIRE(world.state, return);
        GameState &state = *world.state;
        TeamVision vision(state, 2);
        CommandExecutor executor(state, vision);
        world.players[1]->setAvailableResource(genie::ResourceType::PopulationHeadroom, 50);

        const Unit::Ptr barracks = spawn(state, world.players[1], Barracks, 10, 14);
        REQUIRE(barracks, return);
        barracks->setCreationProgress(barracks->data()->Creatable.TrainTime);

        CommandMsg gather = command(CommandType::Move, { barracks });
        gather.x = 18; gather.y = 14;
        CHECK_CODE(executor.execute(1, gather, 1000), ResultCode::Ok);
        CommandMsg train = command(CommandType::Train, {}, barracks);
        train.typeId = Militia;
        train.count = 1;
        CHECK_CODE(executor.execute(1, train, 1000), ResultCode::Ok);

        const MapPos gatherPoint(18 * Constants::TILE_SIZE, 14 * Constants::TILE_SIZE);
        Unit::Ptr trained;
        for (Time time = 1000; time < 120000; time += 100) {
            state.update(time);
            for (const Unit::Ptr &unit : state.unitManager()->units()) {
                if (unit->playerId() == 1 && unit->data()->ID == Militia) {
                    trained = unit;
                }
            }
            if (trained && trained->position().distance(gatherPoint) < Constants::TILE_SIZE * 1.5f) {
                break;
            }
        }
        CHECK(trained != nullptr);
        CHECK(trained && trained->position().distance(gatherPoint) < Constants::TILE_SIZE * 1.5f);
    }

    // Pathfinding on open ground: a straight line, no zigzag
    {
        World world = makeWorld();
        REQUIRE(world.state, return);
        GameState &state = *world.state;
        const Unit::Ptr walker = spawn(state, world.players[1], Villager, 10, 40);
        REQUIRE(walker, return);
        const std::shared_ptr<ActionMove> move = ActionMove::moveUnitTo(walker, MapPos(30 * Constants::TILE_SIZE, 40 * Constants::TILE_SIZE));
        for (int i = 0; i < 20 && move->path().empty(); i++) {
            move->update(1000 + i * 10);
        }
        // Smoothed, a straight line is just the end point
        CHECK(!move->path().empty());
        // A zigzag changes rows at almost every step
        int rowChanges = 0;
        for (size_t i = 1; i < move->path().size(); i++) {
            if (std::abs(move->path()[i].y - move->path()[i - 1].y) > 1.f) {
                rowChanges++;
            }
        }
        if (rowChanges > 4) { std::cerr << "path changes rows " << rowChanges << " times in " << move->path().size() << " points" << std::endl; }
        CHECK(rowChanges <= 4);
    }

    // Chained building upgrades (watch tower -> guard tower -> keep): the
    // towers keep their id, the second upgrade still has to reach them
    {
        World world = makeWorld();
        REQUIRE(world.state, return);
        GameState &state = *world.state;
        const Player::Ptr &player = world.players[1];
        const Unit::Ptr tower = spawn(state, player, WatchTower, 40, 40);
        REQUIRE(tower, return);
        const float keepHp = player->civilization.unitData(Keep).HitPoints;
        CHECK(keepHp != player->civilization.unitData(GuardTower).HitPoints);

        genie::EffectCommand upgrade;
        upgrade.Type = genie::EffectCommand::UpgradeUnit;
        upgrade.TargetUnit = WatchTower;
        upgrade.UnitClassID = GuardTower;
        player->applyTechEffectCommand(upgrade);
        upgrade.TargetUnit = GuardTower;
        upgrade.UnitClassID = Keep;
        player->applyTechEffectCommand(upgrade);

        CHECK(tower->data()->ID == WatchTower);
        CHECK(tower->data()->HitPoints == keepHp);
    }
}

namespace {

uint64_t nowMs()
{
    static const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count()) + 1000;
}

/// Sits between one client and the server, to lose, hold back or repeat datagrams
struct Proxy {
    enum class Action { Forward, Drop, ForwardAndRepeatLater };
    /// Asked for every datagram; toClient is the direction
    std::function<Action(bool toClient, MsgType type, uint64_t now)> filter;

    sf::UdpSocket front; // the client talks to this
    sf::UdpSocket back;  // this talks to the server
    sf::IpAddress client;
    unsigned short clientPort = 0;
    unsigned short serverPort = 0;
    std::deque<std::pair<uint64_t, std::vector<uint8_t>>> later; // to the client

    bool open(const unsigned short serverPort_)
    {
        serverPort = serverPort_;
        if (front.bind(sf::Socket::AnyPort) != sf::Socket::Done || back.bind(sf::Socket::AnyPort) != sf::Socket::Done) {
            return false;
        }
        front.setBlocking(false);
        back.setBlocking(false);
        return true;
    }

    Action decide(const bool toClient, const std::array<uint8_t, 2048> &data, const size_t size, const uint64_t now)
    {
        if (!filter || size < 6) {
            return Action::Forward;
        }
        return filter(toClient, MsgType(data[5]), now);
    }

    void pump(const uint64_t now)
    {
        std::array<uint8_t, 2048> data;
        std::size_t size = 0;
        sf::IpAddress from;
        unsigned short port = 0;
        while (front.receive(data.data(), data.size(), size, from, port) == sf::Socket::Done) {
            client = from;
            clientPort = port;
            if (decide(false, data, size, now) != Action::Drop) {
                back.send(data.data(), size, sf::IpAddress::LocalHost, serverPort);
            }
        }
        while (back.receive(data.data(), data.size(), size, from, port) == sf::Socket::Done) {
            const Action action = decide(true, data, size, now);
            if (action == Action::Drop || !clientPort) {
                continue;
            }
            front.send(data.data(), size, client, clientPort);
            if (action == Action::ForwardAndRepeatLater) {
                later.emplace_back(now + 300, std::vector<uint8_t>(data.begin(), data.begin() + long(size)));
            }
        }
        while (!later.empty() && later.front().first <= now) {
            front.send(later.front().second.data(), later.front().second.size(), client, clientPort);
            later.pop_front();
        }
    }
};

/// 1v1 on a small empty map, with a patch of other terrain next to player 1
std::shared_ptr<GameState> makeNetWorld(const int patchTerrain)
{
    std::shared_ptr<GameState> state = std::make_shared<GameState>(nullptr);
    state->setSetupOverride([patchTerrain](GameState &s) {
        s.map()->setupEmpty(40, 40, Grass);
        for (int y = 6; y <= 7; y++) {
            for (int x = 7; x <= 8; x++) {
                s.map()->getTileAt(x, y).terrainId = patchTerrain;
            }
        }
        std::vector<Player::Ptr> players;
        players.push_back(std::make_shared<Player>(UnitManager::GaiaID, 0, s.map()));
        for (int i = 1; i <= 2; i++) {
            players.push_back(std::make_shared<Player>(i, 1, s.map(), GameState::defaultStartingResources[GameType::Default]));
        }
        players[1]->setDiplomaticStance(2, Player::Enemy);
        players[2]->setDiplomaticStance(1, Player::Enemy);
        s.setPlayers(players, players[1]);
        spawn(s, players[1], Villager, 5, 5);
        spawn(s, players[2], Villager, 34, 34);
    });
    return state;
}

Unit::Ptr firstUnitOf(GameState &state, const int playerId)
{
    for (const Unit::Ptr &unit : state.unitManager()->units()) {
        if (unit->playerId() == playerId) {
            return unit;
        }
    }
    return nullptr;
}

} // namespace

/// Server and clients over real UDP on localhost, with a proxy in front of
/// player 1 that loses and repeats datagrams
static void testNetwork()
{
    const int patchTerrain = 1;
    const unsigned short port = uint16_t(40000 + (std::random_device()() % 20000));

    NetServer::Options options;
    options.port = port;
    options.teamSize = 1;
    options.logDir = (std::filesystem::temp_directory_path() / "freeaoe-net-test").string();
    NetServer server(options);
    REQUIRE(server.open(), return);
    const std::shared_ptr<GameState> serverState = makeNetWorld(patchTerrain);
    server.prepare(*serverState);
    REQUIRE(serverState->init(), return);
    server.attach(serverState, nullptr);

    Proxy proxy;
    REQUIRE(proxy.open(port), return);

    // 1. A late, repeated Welcome while in the lobby must not reset the channel
    //    (the server keeps its own), or the client never gets Start
    bool repeated = false;
    proxy.filter = [&](const bool toClient, const MsgType type, uint64_t) {
        if (toClient && type == MsgType::Welcome && !repeated) {
            repeated = true;
            return Proxy::Action::ForwardAndRepeatLater;
        }
        return Proxy::Action::Forward;
    };

    NetClient::Options clientOptions;
    clientOptions.port = proxy.front.getLocalPort();
    clientOptions.name = "One";
    clientOptions.team = 1;
    NetClient client1(clientOptions);
    clientOptions.port = port;
    clientOptions.name = "Two";
    clientOptions.team = 2;
    NetClient client2(clientOptions);

    // Both clients wait in connect(), the server and the proxy run meanwhile
    std::atomic<bool> pumping(true);
    std::atomic<bool> connected(false);
    std::thread pump([&]() {
        const uint64_t deadline = nowMs() + 20000;
        while (pumping) {
            server.update(Time(nowMs()));
            proxy.pump(nowMs());
            if (nowMs() > deadline && !connected) {
                std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << ": the clients never got Start" << std::endl;
                std::_Exit(1);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    });
    std::thread second([&]() {
        // After the repeated Welcome has reached player 1
        std::this_thread::sleep_for(std::chrono::milliseconds(800));
        client2.connect();
    });
    const bool joined = client1.connect();
    second.join();
    connected = true;
    pumping = false;
    pump.join();
    CHECK(joined && repeated);
    if (!joined) {
        return;
    }

    const std::shared_ptr<GameState> state1 = std::make_shared<GameState>(nullptr);
    const std::shared_ptr<GameState> state2 = std::make_shared<GameState>(nullptr);
    client1.prepare(*state1);
    client2.prepare(*state2);
    REQUIRE(state1->init() && state2->init(), return);
    client1.attach(state1, nullptr);
    client2.attach(state2, nullptr);

    auto run = [&](const uint64_t ms) {
        const uint64_t end = nowMs() + ms;
        while (nowMs() < end) {
            const Time now = Time(nowMs());
            server.update(now);
            if (server.runSimulation()) {
                serverState->update(now);
            }
            proxy.pump(nowMs());
            client1.update(now);
            client2.update(now);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    };
    run(1000);

    // 2. The terrain that came together with Start
    CHECK(state1->map()->getTileAt(7, 6).terrainId == patchTerrain);

    // 3. Reconnecting when the server's first Welcome gets lost: until a
    //    Welcome comes the client keeps knocking, then both sides start over
    // An order first, so our reliable channel is not at its start anymore
    {
        const Unit::Ptr shown = firstUnitOf(*state1, 1);
        REQUIRE(shown, return);
        client1.move({ shown }, MapPos(8 * Constants::TILE_SIZE, 5 * Constants::TILE_SIZE));
        run(1500);
    }
    state1->map()->getTileAt(7, 6).terrainId = Grass; // the server sends it again on reconnection
    const uint64_t outageEnd = nowMs() + 4000;
    bool welcomeLost = false;
    proxy.filter = [&](const bool toClient, const MsgType type, const uint64_t now) {
        // The client's Hello gets through first, the way back opens later: the
        // Welcome is lost, and snapshots come back before the next one
        if (!toClient) {
            return now < outageEnd ? Proxy::Action::Drop : Proxy::Action::Forward;
        }
        if (now < outageEnd + 1500) {
            welcomeLost = welcomeLost || (now >= outageEnd && type == MsgType::Welcome);
            return Proxy::Action::Drop;
        }
        return Proxy::Action::Forward;
    };
    run(7000);
    CHECK(welcomeLost);
    CHECK(state1->map()->getTileAt(7, 6).terrainId == patchTerrain); // reliable traffic from the server again

    // And orders get through again
    const Unit::Ptr villager = firstUnitOf(*serverState, 1);
    const Unit::Ptr shown = firstUnitOf(*state1, 1);
    REQUIRE(villager && shown, return);
    const MapPos before = villager->position();
    client1.move({ shown }, MapPos(15 * Constants::TILE_SIZE, 5 * Constants::TILE_SIZE));
    run(3000);
    CHECK(villager->position().distance(before) > Constants::TILE_SIZE);
}

static void testHalves()
{
    for (int teamSize = 1; teamSize <= 4; teamSize++) {
        Config::Inst().setValue(Config::TeamSize, std::to_string(teamSize));
        Config::Inst().setValue(Config::MapSeed, std::to_string(100 + teamSize));
        Config::Inst().setValue(Config::Server, "1"); // no reveal

        std::shared_ptr<Map> map = std::make_shared<Map>();
        std::shared_ptr<UnitManager> unitManager = std::make_shared<UnitManager>();
        unitManager->init();
        unitManager->setMap(map);
        GeneratedMapGame game(map, unitManager, GeneratedMapGame::Style::Arabia);
        game.setupMap();
        game.setupActors(GameState::defaultStartingResources[GameType::Default]);
        std::vector<Player::Ptr> players = { game.getGaiaPlayer() };
        for (const Player::Ptr &player : game.players()) {
            players.push_back(player);
        }
        CHECK(int(players.size()) == teamSize * 2 + 1);
        unitManager->setPlayers(players);
        unitManager->setHumanPlayer(players[1]);
        game.setupUnits();

        std::vector<MapPos> townCenters(size_t(teamSize) * 2 + 1);
        int found = 0;
        for (const Unit::Ptr &unit : unitManager->units()) {
            if (unit->data()->ID == TownCenter && unit->playerId() > 0) {
                townCenters[size_t(unit->playerId())] = unit->position() / Constants::TILE_SIZE;
                found++;
            }
        }
        CHECK(found == teamSize * 2);

        // Every base of team 1 on one side of the middle, every base of team 2 on the other
        const float center = map->columnCount() / 2.f;
        MapPos direction;
        for (int id = 1; id <= teamSize; id++) {
            direction += townCenters[size_t(id)] - MapPos(center, center);
        }
        for (int id = 1; id <= teamSize * 2; id++) {
            const MapPos offset = townCenters[size_t(id)] - MapPos(center, center);
            const float side = offset.x * direction.x + offset.y * direction.y;
            CHECK(id <= teamSize ? side > 0 : side < 0);
        }
        std::cout << "  " << teamSize << "x" << teamSize << ": " << found << " town centers on a " << map->columnCount() << " map" << std::endl;
    }
}

int main(int argc, char *argv[])
{
    genie::Logger::setLogLevel(genie::Logger::L_WARNING);
    Config::Inst().testMode = true;

    std::cout << "protocol" << std::endl;
    testMessages();
    testRle();
    testFragments();
    testChannel();

    if (argc > 1) {
        try {
            if (!std::filesystem::exists(argv[1])) {
                throw std::runtime_error("data path does not exist");
            }
            Config::Inst().setValue(Config::GamePath, argv[1]);
            LanguageManager::Inst()->initialize();
            if (!DataManager::Inst().initialize()) {
                throw std::runtime_error("failed to load game data");
            }
            AssetManager::create(DataManager::Inst().isHd());
            if (!AssetManager::Inst()->initialize(DataManager::Inst().gameVersion())) {
                throw std::runtime_error("failed to load game assets");
            }
        } catch (const std::exception &e) {
            std::cerr << "failed to load the game data: " << e.what() << std::endl;
            return 1;
        }

        std::cout << "game" << std::endl;
        testGame();
        std::cout << "formations" << std::endl;
        testFormationCommand();
        std::cout << "review fixes" << std::endl;
        testFixes();
        std::cout << "network" << std::endl;
        testNetwork();
        std::cout << "team halves" << std::endl;
        testHalves();
    } else {
        std::cout << "(pass the game path to also run the game tests)" << std::endl;
    }

    std::cout << s_checks - s_failures << "/" << s_checks << " checks passed" << std::endl;
    return s_failures ? 1 : 0;
}
