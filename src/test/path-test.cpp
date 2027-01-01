// Pathfinding checks on small hand-made maps; needs the game data like the
// game part of net-test: path-test <game path>

#include "actions/ActionAttack.h"
#include "actions/ActionMove.h"
#include "core/Constants.h"
#include "core/Logger.h"
#include "debug/GeneratedMapGame.h"
#include "global/Config.h"
#include "mechanics/Formation.h"
#include "mechanics/GameState.h"
#include "mechanics/Map.h"
#include "mechanics/Player.h"
#include "mechanics/Unit.h"
#include "mechanics/UnitFactory.h"
#include "mechanics/UnitManager.h"
#include "mechanics/pathfinding/GridAStar.h"
#include "mechanics/pathfinding/FlowField.h"
#include "mechanics/pathfinding/HierarchicalGraph.h"
#include "mechanics/pathfinding/PassabilityGrid.h"
#include "mechanics/pathfinding/PathfindingService.h"
#include "render/Camera.h"
#include "render/GraphicRender.h"
#include "render/UnitsRenderer.h"
#include "resource/AssetManager.h"
#include "resource/Sprite.h"
#include "resource/DataManager.h"
#include "resource/LanguageManager.h"

#include <genie/util/Logger.h>
#include <genie/dat/Graphic.h>
#include <genie/dat/TerrainRestriction.h>
#include <genie/dat/Unit.h>

#include <chrono>
#include <thread>
#include <map>
#include <queue>
#include <random>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <unistd.h>
#include <functional>
#include <iostream>
#include <vector>

static int s_failures = 0;
static int s_checks = 0;

#define CHECK(condition) do { \
    s_checks++; \
    if (!(condition)) { \
        s_failures++; \
        std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << ": " << #condition << std::endl; \
    } \
} while (false)

namespace {

std::ostream &operator<<(std::ostream &os, const MapPos &pos)
{
    return os << "(" << pos.x / Constants::TILE_SIZE_F << ", " << pos.y / Constants::TILE_SIZE_F << ")";
}

enum UnitIds {
    Villager = 83,
    ForestTree = 411,
    House = 70,
    Grass = 0,
    Archer = 4,
    Militia = 74,
    BatteringRam = 35,
    StoneWall = 117,
    GateAlongX = 490,
    GateAlongY = 487, // what villagers build
    Mangonel = 280,
    FortifiedWall = 194, // the research
    Knight = 38,
};

constexpr float Tile = Constants::TILE_SIZE_F;

struct World {
    std::shared_ptr<GameState> state;
    std::vector<Player::Ptr> players;
    std::vector<Unit::Ptr> trees;
};

Unit::Ptr spawn(GameState &state, const Player::Ptr &owner, const int type, const float x, const float y)
{
    Unit::Ptr unit = UnitFactory::Inst().createUnit(type, owner, *state.unitManager());
    REQUIRE(unit, return nullptr);
    state.unitManager()->add(unit, MapPos(x * Tile, y * Tile));
    return unit;
}

/// An empty grass map with gaia and one player; obstacles places trees, in tiles
World makeWorld(const int size, const std::function<void(World &, GameState &)> &obstacles)
{
    World world;
    world.state = std::make_shared<GameState>(nullptr);
    world.state->setSetupOverride([&world, size, obstacles](GameState &state) {
        state.map()->setupEmpty(size, size, Grass);
        world.players.push_back(std::make_shared<Player>(UnitManager::GaiaID, 0, state.map()));
        world.players.push_back(std::make_shared<Player>(1, 1, state.map()));
        state.setPlayers(world.players, world.players[1]);
        obstacles(world, state);
    });
    REQUIRE(world.state->init(), return world);
    return world;
}

void placeTree(World &world, GameState &state, const int tileX, const int tileY)
{
    // Centered on the tile, like on generated maps
    world.trees.push_back(spawn(state, world.players[0], ForestTree, tileX + 0.5f, tileY + 0.5f));
}

/// Whether a straight line between two points stays out of every tree
bool clearOfTrees(const World &world, const MapPos &from, const MapPos &to, const float unitRadius)
{
    const float length = from.distance(to);
    const int steps = std::max(1, int(length / 4.f));
    for (int i = 0; i <= steps; i++) {
        const float t = float(i) / steps;
        const MapPos point(from.x + (to.x - from.x) * t, from.y + (to.y - from.y) * t);
        for (const Unit::Ptr &tree : world.trees) {
            const float treeRadius = std::max(tree->clearanceSize().width, tree->clearanceSize().height);
            const float radius = std::max(treeRadius, unitRadius);
            // A little slack: the search samples points, not the whole line
            if (point.distance(tree->position()) < radius * 0.75f) {
                return false;
            }
        }
    }
    return true;
}

bool pathClearOfTrees(const World &world, const MapPos &start, const std::vector<MapPos> &path, const float unitRadius)
{
    MapPos previous = start;
    // Walked from the back
    for (std::vector<MapPos>::const_reverse_iterator it = path.rbegin(); it != path.rend(); ++it) {
        if (!clearOfTrees(world, previous, *it, unitRadius)) {
            std::cerr << "path clips a tree between " << previous << " and " << *it << std::endl;
            return false;
        }
        previous = *it;
    }
    return true;
}

/// Runs the updates until the path is in (it is asked for in the first and
/// taken a couple of updates later), returns how long they took in milliseconds
double plan(const std::shared_ptr<ActionMove> &move, IAction::UpdateResult &result)
{
    const std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
    // Same time: just the search, no walking yet
    for (int i = 0; i < 5; i++) {
        result = move->update(1000);
        if (!move->path().empty() || result != IAction::UpdateResult::NotUpdated) {
            break;
        }
    }
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
}

/// Lets the unit walk with the whole game updating, until it is close to the target
bool walk(GameState &state, const Unit::Ptr &unit, const std::shared_ptr<ActionMove> &move, const MapPos &target, const float closeEnough)
{
    unit->actions.setCurrentAction(move);
    for (Time time = 1000; time < 120000; time += 50) {
        state.update(time);
        if (unit->position().distance(target) < closeEnough) {
            return true;
        }
        if (!unit->actions.currentAction()) {
            break;
        }
    }
    std::cerr << "walker stopped at " << unit->position() << ", target " << target << std::endl;
    return unit->position().distance(target) < closeEnough;
}

void testStraightLine()
{
    World world = makeWorld(60, [](World &, GameState &) {});
    REQUIRE(world.state, return);
    GameState &state = *world.state;
    const Unit::Ptr walker = spawn(state, world.players[1], Villager, 10, 30);
    REQUIRE(walker, return);

    const MapPos target(40 * Tile, 30 * Tile);
    const std::shared_ptr<ActionMove> move = ActionMove::moveUnitTo(walker, target);
    IAction::UpdateResult result;
    const double ms = plan(move, result);
    std::cout << "  straight line: " << move->path().size() << " points in " << ms << " ms" << std::endl;
    CHECK(result != IAction::UpdateResult::Failed);
    CHECK(!move->path().empty());

    float maxOffRow = 0.f;
    for (const MapPos &point : move->path()) {
        maxOffRow = std::max(maxOffRow, std::abs(point.y - 30 * Tile));
    }
    if (maxOffRow > Tile) { std::cerr << "straight path strays " << maxOffRow << " px off its row" << std::endl; }
    CHECK(maxOffRow <= Tile);

    CHECK(walk(state, walker, move, target, Tile));
}

/// A cup of trees open towards the walker, the target behind it: the worst
/// case for a greedy search, which walks into the cup first
void testForestCup()
{
    World world = makeWorld(60, [](World &world, GameState &state) {
        for (int y = 22; y <= 38; y++) {
            placeTree(world, state, 26, y); // the bottom of the cup
        }
        for (int x = 18; x <= 26; x++) {
            placeTree(world, state, x, 22); // the sides
            placeTree(world, state, x, 38);
        }
    });
    REQUIRE(world.state, return);
    GameState &state = *world.state;
    const Unit::Ptr walker = spawn(state, world.players[1], Villager, 20, 30);
    REQUIRE(walker, return);

    const MapPos target(36 * Tile, 30 * Tile);
    const std::shared_ptr<ActionMove> move = ActionMove::moveUnitTo(walker, target);
    IAction::UpdateResult result;
    const double ms = plan(move, result);
    std::cout << "  forest cup: " << move->path().size() << " points in " << ms << " ms" << std::endl;
    CHECK(result != IAction::UpdateResult::Failed);
    CHECK(!move->path().empty());
    const float walkerRadius = std::max(walker->clearanceSize().width, walker->clearanceSize().height);
    CHECK(pathClearOfTrees(world, walker->position(), move->path(), walkerRadius));

    CHECK(walk(state, walker, move, target, Tile));
}

/// Walking around the cup, a ram always faces the way it is going (it used
/// to face a waypoint further on, and drift sideways)
void testFacing()
{
    World world = makeWorld(60, [](World &world, GameState &state) {
        for (int y = 22; y <= 38; y++) {
            placeTree(world, state, 26, y);
        }
        for (int x = 18; x <= 26; x++) {
            placeTree(world, state, x, 22);
            placeTree(world, state, x, 38);
        }
    });
    REQUIRE(world.state, return);
    GameState &state = *world.state;
    const Unit::Ptr ram = spawn(state, world.players[1], BatteringRam, 20, 30);
    REQUIRE(ram, return);
    const MapPos target(36 * Tile, 30 * Tile);
    ram->actions.setCurrentAction(ActionMove::moveUnitTo(ram, target));

    int moving = 0, sideways = 0;
    MapPos previous = ram->position();
    for (Time time = 1000; time < 61000 && ram->actions.currentAction(); time += 50) {
        state.update(time);
        const MapPos position = ram->position();
        if (position.distance(previous) > 1.f) {
            moving++;
            const float walking = previous.toScreen().angleTo(position.toScreen());
            float difference = std::fmod(std::abs(walking - ram->angle()), 2.f * float(M_PI));
            difference = std::min(difference, 2.f * float(M_PI) - difference);
            sideways += difference > 0.35f;
        }
        previous = position;
    }
    std::cout << "  ram around the cup: facing away from where it walks in " << sideways << " of " << moving << " steps" << std::endl;
    CHECK(moving > 20);
    CHECK(sideways * 20 <= moving);
}

/// The target is walled in all around: the search has to give up, and not hang
void testUnreachable()
{
    World world = makeWorld(60, [](World &world, GameState &state) {
        for (int i = 40; i <= 50; i++) {
            placeTree(world, state, i, 25);
            placeTree(world, state, i, 35);
        }
        for (int i = 26; i <= 34; i++) {
            placeTree(world, state, 40, i);
            placeTree(world, state, 50, i);
        }
    });
    REQUIRE(world.state, return);
    GameState &state = *world.state;
    const Unit::Ptr walker = spawn(state, world.players[1], Villager, 10, 30);
    REQUIRE(walker, return);

    const MapPos target(45 * Tile, 30 * Tile);
    const std::shared_ptr<ActionMove> move = ActionMove::moveUnitTo(walker, target);
    IAction::UpdateResult result;
    const double ms = plan(move, result);
    std::cout << "  unreachable: " << move->path().size() << " points in " << ms << " ms" << std::endl;

    // Either no path, or one that stops outside the wall
    bool getsInside = false;
    for (const MapPos &point : move->path()) {
        if (point.x > 40.5f * Tile && point.x < 50 * Tile && point.y > 25.5f * Tile && point.y < 35 * Tile) {
            getsInside = true;
        }
    }
    CHECK(!getsInside);
    CHECK(ms < 1000.);
}

/// The units on the map, with the annexes (e. g. the doors of gates)
std::vector<Unit::Ptr> onMap(GameState &state)
{
    std::vector<Unit::Ptr> units;
    for (const Unit::Ptr &unit : state.unitManager()->units()) {
        if (!unit->map()) {
            continue;
        }
        units.push_back(unit);
        for (const Unit::Annex &annex : unit->annexes) {
            if (annex.unit && annex.unit->map()) {
                units.push_back(annex.unit);
            }
        }
    }
    return units;
}

/// The solid things still on the map, the old way: every unit's footprint
bool blockedByFootprints(GameState &state, const float x, const float y, const float halfWidth, const float halfHeight)
{
    for (const Unit::Ptr &unit : onMap(state)) {
        for (const pathfinding::Footprint &footprint : pathfinding::PassabilityGrid::gridFootprintsOf(*unit)) {
            if (footprint.gate) {
                continue;
            }
            if (std::abs(x - footprint.x) < footprint.halfWidth + halfWidth && std::abs(y - footprint.y) < footprint.halfHeight + halfHeight) {
                return true;
            }
        }
    }
    return false;
}

/// A grid built from scratch with what is on the map now
void buildFresh(GameState &state, pathfinding::PassabilityGrid &grid)
{
    grid.reset(state.map()->columnCount(), state.map()->rowCount());
    for (const Unit::Ptr &unit : onMap(state)) {
        const std::vector<pathfinding::Footprint> footprints = pathfinding::PassabilityGrid::gridFootprintsOf(*unit);
        if (!footprints.empty()) {
            grid.add(unit->id, footprints);
        }
    }
}

int compareWithFootprints(GameState &state, std::mt19937 &random, const int samples)
{
    const pathfinding::PassabilityGrid &grid = state.map()->passability();
    std::uniform_real_distribution<float> coordinate(0.f, state.map()->columnCount() * Tile);
    // A villager and a ram
    const float sizes[] = { 0.2f * Tile, 0.45f * Tile };
    int mismatches = 0;
    for (int i = 0; i < samples; i++) {
        const float x = coordinate(random);
        const float y = coordinate(random);
        for (const float size : sizes) {
            if (grid.fits(x, y, size, size) == blockedByFootprints(state, x, y, size, size)) {
                if (mismatches++ < 5) {
                    std::cerr << "grid disagrees at " << x << "," << y << " size " << size << ": fits " << grid.fits(x, y, size, size) << std::endl;
                }
            }
        }
    }
    return mismatches;
}

int compareClearance(GameState &state)
{
    pathfinding::PassabilityGrid fresh;
    buildFresh(state, fresh);
    const pathfinding::PassabilityGrid &grid = state.map()->passability();
    int mismatches = 0;
    for (int y = 0; y < grid.height(); y++) {
        for (int x = 0; x < grid.width(); x++) {
            if (grid.clearance(x, y) != fresh.clearance(x, y)) {
                if (mismatches++ < 5) {
                    std::cerr << "clearance at cell " << x << "," << y << " is " << int(grid.clearance(x, y)) << ", from scratch " << int(fresh.clearance(x, y)) << std::endl;
                }
            }
        }
    }
    return mismatches;
}

/// The grid says the same as checking every footprint, also after trees go
/// and houses come
void testGrid()
{
    std::mt19937 random(7);
    World world = makeWorld(60, [&random](World &world, GameState &state) {
        std::uniform_int_distribution<int> tile(1, 58);
        for (int i = 0; i < 300; i++) {
            placeTree(world, state, tile(random), tile(random));
        }
    });
    REQUIRE(world.state, return);
    GameState &state = *world.state;

    CHECK(compareWithFootprints(state, random, 4000) == 0);
    CHECK(compareClearance(state) == 0);

    // Cut down half the trees, one by one like villagers do
    for (size_t i = 0; i < world.trees.size(); i += 2) {
        world.trees[i]->setMap(nullptr);
        // Query in between, so each change is applied on its own
        state.map()->passability().clearance(0, 0);
    }
    std::uniform_int_distribution<int> tile(2, 56);
    for (int i = 0; i < 10; i++) {
        Unit::Ptr house = UnitFactory::Inst().createUnit(House, world.players[1], *state.unitManager());
        REQUIRE(house, return);
        const MapPos position = state.map()->snapPositionToGrid(MapPos(tile(random) * Tile, tile(random) * Tile), Size(house->data()->Size));
        state.unitManager()->add(house, position);
        state.map()->passability().clearance(0, 0);
    }
    CHECK(compareWithFootprints(state, random, 4000) == 0);
    CHECK(compareClearance(state) == 0);

    pathfinding::PassabilityGrid full;
    full.reset(Constants::MAP_MAX_SIZE, Constants::MAP_MAX_SIZE);
    std::uniform_int_distribution<int> anywhere(0, Constants::MAP_MAX_SIZE - 1);
    for (size_t i = 0; i < 5000; i++) {
        pathfinding::Footprint tree;
        tree.x = (anywhere(random) + 0.5f) * Tile;
        tree.y = (anywhere(random) + 0.5f) * Tile;
        tree.halfWidth = tree.halfHeight = Tile / 2.f;
        full.add(i, tree);
    }
    const std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
    full.clearance(0, 0);
    std::cout << "  full rebuild of a " << Constants::MAP_MAX_SIZE << " map with 5000 trees: " << std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count() << " ms" << std::endl;
}

pathfinding::SearchRules villagerRules(GameState &state, const Unit::Ptr &villager)
{
    pathfinding::SearchRules rules;
    rules.map = state.map()->pathfindingSnapshot();
    rules.terrainMultipliers = std::make_shared<std::vector<float>>(DataManager::Inst().getTerrainRestriction(villager->data()->TerrainRestriction).PassableBuildableDmgMultiplier);
    rules.halfWidth = villager->data()->Size.x * Tile;
    rules.halfHeight = villager->data()->Size.y * Tile;
    rules.playerId = villager->playerId();
    return rules;
}

/// The cheapest way between two cells, with the same steps as the search
/// (2 straight, 3 diagonal, no corner cutting); -1 if there is none
int shortestPath(const pathfinding::SearchRules &rules, const int fromX, const int fromY, const int toX, const int toY)
{
    const int width = rules.map.cells->width();
    const int height = rules.map.cells->height();
    std::vector<int> costs(size_t(width) * height, INT32_MAX);
    using Item = std::pair<int, int>; // cost, cell
    std::priority_queue<Item, std::vector<Item>, std::greater<Item>> queue;
    costs[fromY * width + fromX] = 0;
    queue.push({0, fromY * width + fromX});
    while (!queue.empty()) {
        const Item item = queue.top();
        queue.pop();
        if (item.first > costs[item.second]) {
            continue;
        }
        const int x = item.second % width;
        const int y = item.second / width;
        if (x == toX && y == toY) {
            return item.first;
        }
        for (int dy = -1; dy <= 1; dy++) {
            for (int dx = -1; dx <= 1; dx++) {
                const int nx = x + dx, ny = y + dy;
                if ((!dx && !dy) || nx < 0 || ny < 0 || nx >= width || ny >= height || !rules.cellPassable(nx, ny)) {
                    continue;
                }
                if (dx && dy && (!rules.cellPassable(nx, y) || !rules.cellPassable(x, ny))) {
                    continue;
                }
                const int cost = item.first + ((dx && dy) ? 3 : 2);
                if (cost < costs[ny * width + nx]) {
                    costs[ny * width + nx] = cost;
                    queue.push({cost, ny * width + nx});
                }
            }
        }
    }
    return -1;
}

float lengthOf(const MapPos &start, const std::vector<MapPos> &waypoints)
{
    float length = 0.f;
    MapPos previous = start;
    for (const MapPos &point : waypoints) {
        length += previous.distance(point);
        previous = point;
    }
    return length;
}

/// Close to the shortest path, and the smoothed one never goes through trees
void testSearchQuality()
{
    std::mt19937 random(11);
    World world = makeWorld(60, [&random](World &world, GameState &state) {
        std::uniform_int_distribution<int> tile(0, 59);
        for (int i = 0; i < 500; i++) {
            placeTree(world, state, tile(random), tile(random));
        }
    });
    REQUIRE(world.state, return);
    GameState &state = *world.state;
    const Unit::Ptr villager = spawn(state, world.players[1], Villager, 0.5f, 0.5f);
    REQUIRE(villager, return);

    const pathfinding::SearchRules rules = villagerRules(state, villager);
    const int cells = rules.map.cells->width();
    std::uniform_int_distribution<int> cell(0, cells - 1);
    pathfinding::GridAStar search;

    int tooLong = 0, wrongReach = 0, clipping = 0, longerSmoothed = 0, unreachable = 0;
    float worst = 0.f;
    for (int trial = 0; trial < 200; trial++) {
        int fromX, fromY, toX, toY;
        do { fromX = cell(random); fromY = cell(random); } while (!rules.cellPassable(fromX, fromY));
        do { toX = cell(random); toY = cell(random); } while (!rules.cellPassable(toX, toY));

        pathfinding::SearchRequest request;
        request.start = MapPos(pathfinding::ObstacleCells::centerOf(fromX), pathfinding::ObstacleCells::centerOf(fromY));
        request.goal = MapPos(pathfinding::ObstacleCells::centerOf(toX), pathfinding::ObstacleCells::centerOf(toY));
        request.closestIfUnreachable = false;
        request.smooth = false;
        const pathfinding::SearchResult raw = search.find(rules, request);

        const int optimal = shortestPath(rules, fromX, fromY, toX, toY);
        if (optimal < 0) {
            unreachable++;
            wrongReach += raw.reachedGoal;
            continue;
        }
        if (!raw.reachedGoal) {
            wrongReach++;
            continue;
        }

        // A step costs 2 or 3 for 16 or 22.6 pixels: 8 pixels per cost
        // at most, and the end can be a cell short of the goal
        const float rawLength = lengthOf(request.start, raw.waypoints);
        const float optimalLength = optimal * 8.f;
        if (optimalLength > 0.f) {
            worst = std::max(worst, rawLength / optimalLength);
        }
        if (rawLength > optimalLength * 1.5f + 24.f) {
            tooLong++;
        }

        request.smooth = true;
        const pathfinding::SearchResult smoothed = search.find(rules, request);
        if (lengthOf(request.start, smoothed.waypoints) > rawLength + 0.5f) {
            longerSmoothed++;
        }
        if (!pathClearOfTrees(world, request.start, std::vector<MapPos>(smoothed.waypoints.rbegin(), smoothed.waypoints.rend()), rules.halfWidth)) {
            clipping++;
        }
    }
    std::cout << "  200 searches, " << unreachable << " unreachable, longest " << worst << "x the shortest" << std::endl;
    CHECK(tooLong == 0);
    CHECK(wrongReach == 0);
    CHECK(clipping == 0);
    CHECK(longerSmoothed == 0);
}

World forestWorld(const unsigned seed, const int trees)
{
    std::mt19937 random(seed);
    return makeWorld(60, [&random, trees](World &world, GameState &state) {
        std::uniform_int_distribution<int> tile(0, 59);
        for (int i = 0; i < trees; i++) {
            placeTree(world, state, tile(random), tile(random));
        }
    });
}

/// The same requests give the same paths, whichever thread runs them
void testThreadsGiveSamePaths()
{
    World world = forestWorld(21, 500);
    REQUIRE(world.state, return);
    GameState &state = *world.state;
    const Unit::Ptr villager = spawn(state, world.players[1], Villager, 0.5f, 0.5f);
    REQUIRE(villager, return);
    const pathfinding::SearchRules rules = villagerRules(state, villager);

    pathfinding::PathfindingService &service = pathfinding::PathfindingService::Inst();
    const int defaultWorkers = service.workerCount();

    std::vector<std::vector<MapPos>> reference;
    for (const int workers : {0, 1, 2}) {
        service.setWorkerCount(workers);
        std::mt19937 random(5);
        std::uniform_real_distribution<float> anywhere(0.f, 60 * Tile);

        std::vector<pathfinding::PathTicket> tickets;
        for (int i = 0; i < 100; i++) {
            pathfinding::SearchRequest request;
            request.start = MapPos(anywhere(random), anywhere(random));
            request.goal = MapPos(anywhere(random), anywhere(random));
            tickets.push_back(service.request(rules, request));
        }
        // Some nobody wants any more
        for (size_t i = 0; i < tickets.size(); i += 7) {
            service.cancel(tickets[i]);
        }

        std::vector<std::vector<MapPos>> paths;
        for (size_t i = 0; i < tickets.size(); i++) {
            const pathfinding::SearchResult result = service.take(tickets[i]);
            paths.push_back(i % 7 == 0 ? std::vector<MapPos>() : result.waypoints);
        }

        if (reference.empty()) {
            reference = paths;
            continue;
        }
        int different = 0;
        for (size_t i = 0; i < paths.size(); i++) {
            if (paths[i].size() != reference[i].size()) {
                different++;
                continue;
            }
            for (size_t j = 0; j < paths[i].size(); j++) {
                if (paths[i][j].x != reference[i][j].x || paths[i][j].y != reference[i][j].y) {
                    different++;
                    break;
                }
            }
        }
        if (different) { std::cerr << different << " paths differ with " << workers << " workers" << std::endl; }
        CHECK(different == 0);
    }

    service.setWorkerCount(defaultWorkers);
}

/// Where a bunch of villagers walking through a forest end up, after a while
std::vector<MapPos> walkVillagers(const int workers)
{
    pathfinding::PathfindingService::Inst().setWorkerCount(workers);

    World world = forestWorld(31, 400);
    REQUIRE(world.state, return {});
    GameState &state = *world.state;

    std::mt19937 random(9);
    std::uniform_real_distribution<float> anywhere(1.f, 59.f);
    std::vector<Unit::Ptr> villagers;
    for (int i = 0; i < 20; i++) {
        const Unit::Ptr villager = spawn(state, world.players[1], Villager, anywhere(random), anywhere(random));
        REQUIRE(villager, return {});
        villager->actions.setCurrentAction(ActionMove::moveUnitTo(villager, MapPos(anywhere(random) * Tile, anywhere(random) * Tile)));
        villagers.push_back(villager);
    }

    std::vector<MapPos> positions;
    for (Time time = 1000; time < 31000; time += 50) {
        state.update(time);
        if (time % 5000 == 0) {
            for (const Unit::Ptr &villager : villagers) {
                positions.push_back(villager->position());
            }
        }
    }
    return positions;
}

/// The whole game plays out the same with and without the threads
void testThreadsKeepGameSame()
{
    const int defaultWorkers = pathfinding::PathfindingService::Inst().workerCount();
    const std::vector<MapPos> mainThread = walkVillagers(0);
    const std::vector<MapPos> threads = walkVillagers(2);
    pathfinding::PathfindingService::Inst().setWorkerCount(defaultWorkers);

    CHECK(!mainThread.empty());
    CHECK(mainThread.size() == threads.size());
    int different = 0;
    for (size_t i = 0; i < std::min(mainThread.size(), threads.size()); i++) {
        if (mainThread[i].x != threads[i].x || mainThread[i].y != threads[i].y) {
            different++;
        }
    }
    if (different) { std::cerr << different << " of " << mainThread.size() << " positions differ with threads" << std::endl; }
    CHECK(different == 0);

    // And they did walk somewhere
    int moved = 0;
    const size_t count = 20;
    for (size_t i = 0; i < count && i + count * 5 < mainThread.size(); i++) {
        if (mainThread[i].distance(mainThread[i + count * 5]) > Tile) {
            moved++;
        }
    }
    std::cout << "  " << moved << " of " << count << " villagers moved over a tile between 5 and 30 seconds" << std::endl;
    CHECK(moved > 0);
}

double msSince(const std::chrono::steady_clock::time_point &started)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
}

/// A big map with long walls of trees, open at alternating ends: the way
/// across snakes through all of it
void testHierarchical()
{
    const int size = Constants::MAP_MAX_SIZE;
    std::vector<int> wallColumns;
    for (int x = 40; x < size - 20; x += 40) {
        wallColumns.push_back(x);
    }
    World world = makeWorld(size, [&](World &world, GameState &state) {
        for (size_t i = 0; i < wallColumns.size(); i++) {
            // Open at the bottom, then at the top
            const int gapStart = (i % 2) ? 0 : size - 8;
            for (int y = 0; y < size; y++) {
                if (y >= gapStart && y < gapStart + 8) {
                    continue;
                }
                placeTree(world, state, wallColumns[i], y);
            }
        }
    });
    REQUIRE(world.state, return);
    GameState &state = *world.state;
    const Unit::Ptr villager = spawn(state, world.players[1], Villager, 5.5f, 5.5f);
    REQUIRE(villager, return);
    const pathfinding::SearchRules rules = villagerRules(state, villager);

    std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
    const std::shared_ptr<const pathfinding::HierarchicalGraph> graph = pathfinding::HierarchicalGraph::forRules(rules);
    REQUIRE(graph, return);
    std::cout << "  graph of a " << size << " map: " << graph->nodeCount() << " crossings in " << msSince(started) << " ms" << std::endl;

    pathfinding::SearchRequest request;
    request.start = villager->position();
    request.goal = MapPos((size - 5) * Tile, (size - 5) * Tile);

    pathfinding::GridAStar search;
    started = std::chrono::steady_clock::now();
    const pathfinding::SearchResult hierarchical = pathfinding::HierarchicalGraph::find(search, rules, request);
    const double hierarchicalMs = msSince(started);

    pathfinding::SearchRequest unlimited = request;
    unlimited.maxNodes = SIZE_MAX;
    started = std::chrono::steady_clock::now();
    const pathfinding::SearchResult plain = search.find(rules, unlimited);
    const double plainMs = msSince(started);

    // What the old limit gets
    const pathfinding::SearchResult limited = search.find(rules, request);

    const float hierarchicalLength = lengthOf(request.start, hierarchical.waypoints);
    const float plainLength = lengthOf(request.start, plain.waypoints);
    std::cout << "  across the walls: hierarchical " << hierarchical.expanded << " points, " << hierarchicalLength / Tile << " tiles in " << hierarchicalMs << " ms; "
              << "plain " << plain.expanded << " points, " << plainLength / Tile << " tiles in " << plainMs << " ms; "
              << "plain with the usual limit " << (limited.reachedGoal ? "gets there" : "doesn't get there") << std::endl;
    CHECK(hierarchical.reachedGoal);
    CHECK(plain.reachedGoal);
    CHECK(hierarchicalLength <= plainLength * 1.2f);
    CHECK(pathClearOfTrees(world, request.start, std::vector<MapPos>(hierarchical.waypoints.rbegin(), hierarchical.waypoints.rend()), rules.halfWidth));

    // Open a new gap in the middle of the first wall, the graph is updated
    // where it changed and has to be the same as one built from scratch
    for (const Unit::Ptr &tree : world.trees) {
        const int tileX = int(tree->position().x / Tile);
        const int tileY = int(tree->position().y / Tile);
        if (tileX == wallColumns[0] && tileY >= 120 && tileY < 126) {
            tree->setMap(nullptr);
        }
    }
    const pathfinding::SearchRules changed = villagerRules(state, villager);
    started = std::chrono::steady_clock::now();
    const std::shared_ptr<const pathfinding::HierarchicalGraph> updated = pathfinding::HierarchicalGraph::forRules(changed);
    const double updateMs = msSince(started);
    const std::shared_ptr<pathfinding::HierarchicalGraph> fresh = pathfinding::HierarchicalGraph::build(changed.map, changed.terrainMultipliers,
            pathfinding::HierarchicalGraph::requiredClearance(changed.halfWidth, changed.halfHeight), nullptr);
    std::cout << "  graph updated for the new gap in " << updateMs << " ms" << std::endl;
    CHECK(updated && updated != graph);
    CHECK(updated && fresh && updated->sameAs(*fresh));
    CHECK(!graph->sameAs(*fresh));

    // The way through the new gap is shorter
    const pathfinding::SearchResult shortcut = pathfinding::HierarchicalGraph::find(search, changed, request);
    CHECK(shortcut.reachedGoal);
    CHECK(lengthOf(request.start, shortcut.waypoints) < hierarchicalLength);
}

/// The graphs take long to build on a big forested map: they are built while
/// the game loads, so the first long order doesn't hold up the game
void testGraphsReadyAtStart()
{
    const int size = Constants::MAP_MAX_SIZE;
    std::mt19937 random(43);
    // Walls to zigzag through, too far for a plain search, and a forest
    World world = makeWorld(size, [&random, size](World &world, GameState &state) {
        int wall = 0;
        for (int x = 40; x < size - 20; x += 40, wall++) {
            const int gapStart = (wall % 2) ? 0 : size - 8;
            for (int y = 0; y < size; y++) {
                if (y < gapStart || y >= gapStart + 8) {
                    placeTree(world, state, x, y);
                }
            }
        }
        std::uniform_int_distribution<int> tile(4, size - 5);
        for (int i = 0; i < 6000; i++) {
            placeTree(world, state, tile(random), tile(random));
        }
        REQUIRE(spawn(state, world.players[1], Villager, 2.5f, 2.5f), return);
    });
    REQUIRE(world.state, return);
    GameState &state = *world.state;
    Unit::Ptr villager;
    for (const Unit::Ptr &unit : state.unitManager()->units()) {
        if (unit->data()->ID == Villager) {
            villager = unit;
        }
    }
    REQUIRE(villager, return);

    state.unitManager()->moveUnitTo(villager, MapPos((size - 2.5f) * Tile, (size - 2.5f) * Tile));
    double slowest = 0.;
    for (Time time = 1000; time < 2000; time += 50) {
        const std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
        state.update(time);
        slowest = std::max(slowest, msSince(started));
    }
    std::cout << "  first long order on a " << size << " map with walls and 6000 trees: slowest update " << slowest << " ms" << std::endl;
    CHECK(slowest < 50.);
    CHECK(villager->position().distance(MapPos(2.5f * Tile, 2.5f * Tile)) > 0.f);
}

/// Trees everywhere, as on a real map: few clusters are open
void testHierarchicalForest()
{
    const int size = Constants::MAP_MAX_SIZE;
    std::mt19937 random(41);
    World world = makeWorld(size, [&random, size](World &world, GameState &state) {
        std::uniform_int_distribution<int> tile(0, size - 1);
        for (int i = 0; i < 6000; i++) {
            placeTree(world, state, tile(random), tile(random));
        }
    });
    REQUIRE(world.state, return);
    GameState &state = *world.state;
    const Unit::Ptr villager = spawn(state, world.players[1], Villager, 2.5f, 2.5f);
    REQUIRE(villager, return);
    const pathfinding::SearchRules rules = villagerRules(state, villager);

    std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
    const std::shared_ptr<const pathfinding::HierarchicalGraph> graph = pathfinding::HierarchicalGraph::forRules(rules);
    REQUIRE(graph, return);
    std::cout << "  graph of a " << size << " map with 6000 trees: " << graph->nodeCount() << " crossings in " << msSince(started) << " ms" << std::endl;

    pathfinding::GridAStar search;
    std::uniform_real_distribution<float> anywhere(2.f, size - 2.f);
    float worst = 0.f;
    double hierarchicalMs = 0., plainMs = 0.;
    int compared = 0;
    for (int i = 0; i < 20; i++) {
        pathfinding::SearchRequest request;
        request.start = MapPos(anywhere(random) * Tile, anywhere(random) * Tile);
        request.goal = MapPos(anywhere(random) * Tile, anywhere(random) * Tile);
        if (!rules.pointPassable(request.start.x, request.start.y) || !rules.pointPassable(request.goal.x, request.goal.y)) {
            continue;
        }
        started = std::chrono::steady_clock::now();
        const pathfinding::SearchResult hierarchical = pathfinding::HierarchicalGraph::find(search, rules, request);
        hierarchicalMs += msSince(started);
        request.maxNodes = SIZE_MAX;
        started = std::chrono::steady_clock::now();
        const pathfinding::SearchResult plain = search.find(rules, request);
        plainMs += msSince(started);
        if (hierarchical.reachedGoal != plain.reachedGoal) {
            std::cerr << "  the two searches disagree on getting from " << request.start << " to " << request.goal << std::endl;
            CHECK(false);
            continue;
        }
        if (!plain.reachedGoal) {
            continue;
        }
        compared++;
        const float plainLength = lengthOf(request.start, plain.waypoints);
        if (plainLength > 0.f) {
            worst = std::max(worst, lengthOf(request.start, hierarchical.waypoints) / plainLength);
        }
        CHECK(pathClearOfTrees(world, request.start, std::vector<MapPos>(hierarchical.waypoints.rbegin(), hierarchical.waypoints.rend()), rules.halfWidth));
    }
    std::cout << "  " << compared << " searches through the forest: hierarchical " << hierarchicalMs << " ms, plain " << plainMs << " ms, longest " << worst << "x the plain one" << std::endl;
    CHECK(compared > 10);
    CHECK(worst <= 1.2f);
}

struct GroupWalk {
    std::vector<MapPos> track; // every villager, every couple of seconds
    std::vector<MapPos> ends;
    int followedField = 0;
    int arrived = 0;
    Time allThereAt = 0;
    double ms = 0.;
};

/// 40 villagers in a block, sent all at once through the gaps of a wall of
/// trees to the other side
GroupWalk walkGroup(const int workers, const bool together)
{
    pathfinding::PathfindingService::Inst().setWorkerCount(workers);
    GroupWalk walked;

    World world = makeWorld(60, [](World &world, GameState &state) {
        for (int y = 0; y < 60; y++) {
            if ((y >= 10 && y < 13) || (y >= 30 && y < 33) || (y >= 50 && y < 53)) {
                continue;
            }
            for (int x = 28; x <= 30; x++) {
                placeTree(world, state, x, y);
            }
        }
        std::mt19937 random(51);
        std::uniform_int_distribution<int> tile(0, 59);
        for (int i = 0; i < 60; i++) {
            const int x = tile(random);
            const int y = tile(random);
            // Not on the wall, where they start or where they go
            if (x < 4 || x > 42 || (x > 26 && x < 32) || (x <= 14 && y >= 18 && y <= 27)) {
                continue;
            }
            placeTree(world, state, x, y);
        }
    });
    REQUIRE(world.state, return walked);
    GameState &state = *world.state;

    std::vector<Unit::Ptr> villagers;
    for (int i = 0; i < 40; i++) {
        const Unit::Ptr villager = spawn(state, world.players[1], Villager, 5.5f + i % 8, 20.5f + i / 8);
        REQUIRE(villager, return walked);
        villagers.push_back(villager);
    }
    const MapPos target(47.5f * Tile, 31.5f * Tile);

    const std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
    if (together) {
        state.unitManager()->moveUnitsTo(villagers, target);
    } else {
        for (const Unit::Ptr &villager : villagers) {
            state.unitManager()->moveUnitTo(villager, target);
        }
    }

    for (Time time = 1000; time < 121000; time += 50) {
        state.update(time);
        if (time == 1500) {
            for (const Unit::Ptr &villager : villagers) {
                const std::shared_ptr<ActionMove> move = std::dynamic_pointer_cast<ActionMove>(villager->actions.currentAction());
                if (move && move->followsField()) {
                    walked.followedField++;
                }
            }
        }
        if (time % 2000 == 0) {
            for (const Unit::Ptr &villager : villagers) {
                walked.track.push_back(villager->position());
            }
        }
        if (!walked.allThereAt) {
            bool moving = false;
            for (const Unit::Ptr &villager : villagers) {
                moving = moving || villager->actions.currentAction();
            }
            if (!moving) {
                walked.allThereAt = time;
            }
        }
    }
    walked.ms = msSince(started);

    for (const Unit::Ptr &villager : villagers) {
        walked.ends.push_back(villager->position());
        if (villager->position().distance(target) < 6 * Tile) {
            walked.arrived++;
        }
    }
    return walked;
}

/// The flow field: one search for the group, everyone gets there and
/// spreads out, the same with and without threads
void testGroupMove()
{
    const int defaultWorkers = pathfinding::PathfindingService::Inst().workerCount();
    const GroupWalk alone = walkGroup(defaultWorkers, false);
    const GroupWalk together = walkGroup(defaultWorkers, true);
    const GroupWalk togetherMainThread = walkGroup(0, true);
    pathfinding::PathfindingService::Inst().setWorkerCount(defaultWorkers);

    std::cout << "  40 villagers one by one: " << alone.arrived << " got there, all done after " << alone.allThereAt / 1000 << " s, " << alone.ms << " ms" << std::endl;
    std::cout << "  40 villagers together: " << together.arrived << " got there, " << together.followedField << " on the field, all done after "
              << together.allThereAt / 1000 << " s, " << together.ms << " ms" << std::endl;

    CHECK(together.followedField >= 32);
    CHECK(together.arrived == 40);
    CHECK(together.allThereAt > 0);

    // Spread out, not on top of each other
    float closest = 1e9f;
    for (size_t i = 0; i < together.ends.size(); i++) {
        for (size_t j = i + 1; j < together.ends.size(); j++) {
            closest = std::min(closest, together.ends[i].distance(together.ends[j]));
        }
    }
    std::cout << "  closest two at the end: " << closest << " px" << std::endl;
    CHECK(closest > 8.f);

    CHECK(together.track.size() == togetherMainThread.track.size());
    int different = 0;
    for (size_t i = 0; i < std::min(together.track.size(), togetherMainThread.track.size()); i++) {
        if (together.track[i].x != togetherMainThread.track[i].x || together.track[i].y != togetherMainThread.track[i].y) {
            different++;
        }
    }
    if (different) { std::cerr << different << " of " << together.track.size() << " positions differ with threads" << std::endl; }
    CHECK(different == 0);

    // Formation spots: the middle first, all apart and in the open
    World world = makeWorld(30, [](World &, GameState &) {});
    REQUIRE(world.state, return);
    const Unit::Ptr villager = spawn(*world.state, world.players[1], Villager, 3.5f, 3.5f);
    REQUIRE(villager, return);
    const pathfinding::SearchRules rules = ActionMove::searchRulesFor(*villager, *world.state->map());
    const MapPos goal(15 * Tile, 15 * Tile);
    const std::vector<MapPos> spots = pathfinding::formationSpots(rules, goal, 20, 24.f);
    CHECK(spots.size() == 20);
    CHECK(!spots.empty() && spots[0] == goal);
    bool apart = true;
    for (size_t i = 0; i < spots.size(); i++) {
        for (size_t j = i + 1; j < spots.size(); j++) {
            apart = apart && spots[i].distance(spots[j]) > 20.f;
        }
    }
    CHECK(apart);
    std::vector<MapPos> units;
    for (int i = 0; i < 20; i++) {
        units.emplace_back((5 + i % 5) * Tile, (5 + i / 5) * Tile);
    }
    const std::vector<int> assigned = pathfinding::assignSpots(units, spots);
    std::vector<int> sorted = assigned;
    std::sort(sorted.begin(), sorted.end());
    CHECK(std::unique(sorted.begin(), sorted.end()) == sorted.end() && sorted.front() == 0);
}

size_t residentKb()
{
    std::ifstream statm("/proc/self/statm");
    size_t pages = 0, resident = 0;
    statm >> pages >> resident;
    return resident * size_t(sysconf(_SC_PAGESIZE)) / 1024;
}

struct RealMapRun {
    double slowestUpdate = 0.;
    double slowUpdates = 0; // over 16 ms
    size_t updates = 0;
    int arrived = 0;
    int orders = 0;
    long memoryGrowthKb = 0;
};

/// A generated map with its forests, 30 villagers sent to far away places
/// one after the other, the whole game updating like when playing
RealMapRun realMapRun(const bool together)
{
    RealMapRun run;
    Config::Inst().setValue(Config::TeamSize, "1");
    Config::Inst().setValue(Config::MapSeed, "7");
    Config::Inst().setValue(Config::Server, "1"); // no reveal

    std::shared_ptr<GameState> state = std::make_shared<GameState>(nullptr);
    state->setSetupOverride([](GameState &state) {
        GeneratedMapGame game(state.map(), state.unitManager(), GeneratedMapGame::Style::Arabia);
        game.setupMap();
        game.setupActors(GameState::defaultStartingResources[GameType::Default]);
        std::vector<Player::Ptr> players = { game.getGaiaPlayer() };
        for (const Player::Ptr &player : game.players()) {
            players.push_back(player);
        }
        state.setPlayers(players, players[1]);
        game.setupUnits();
    });
    REQUIRE(state->init(), return run);
    const MapPtr &map = state->map();

    Player::Ptr owner;
    MapPos home;
    for (const Unit::Ptr &unit : state->unitManager()->units()) {
        if (unit->data()->ID == 109 && unit->playerId() == 1) {
            owner = unit->player().lock();
            home = unit->position();
        }
    }
    REQUIRE(owner, return run);

    std::vector<Unit::Ptr> villagers;
    for (const Unit::Ptr &unit : state->unitManager()->units()) {
        if (unit->playerId() == 1 && unit->data()->Speed > 0.f && unit->data()->Class == genie::Unit::Civilian) {
            villagers.push_back(unit);
        }
    }
    REQUIRE(!villagers.empty(), return run);
    const pathfinding::SearchRules rules = ActionMove::searchRulesFor(*villagers[0], *map);
    std::mt19937 random(13);
    std::uniform_real_distribution<float> around(-8.f * Tile, 8.f * Tile);
    while (villagers.size() < 30) {
        const MapPos spot(home.x + around(random), home.y + around(random));
        if (!rules.pointPassable(spot.x, spot.y) || home.distance(spot) < 3 * Tile) {
            continue;
        }
        villagers.push_back(spawn(*state, owner, Villager, spot.x / Tile, spot.y / Tile));
    }

    // Far away places, across the forests
    std::uniform_real_distribution<float> anywhere(8.f * Tile, (map->columnCount() - 8) * Tile);
    std::vector<MapPos> targets;
    MapPos from = home;
    while (targets.size() < (getenv("REAL_ORDERS") ? size_t(atoi(getenv("REAL_ORDERS"))) : 4)) {
        const MapPos target(anywhere(random), anywhere(random));
        if (!rules.pointPassable(target.x, target.y) || target.distance(from) < 50 * Tile) {
            continue;
        }
        targets.push_back(target);
        from = target;
    }

    Time time = 1000;
    state->update(time);
    // From after the first order: the arrays of the searches and the graphs
    // are made once and kept
    size_t memoryBefore = 0;
    for (const MapPos &target : targets) {
        if (together) {
            state->unitManager()->moveUnitsTo(villagers, target);
        } else {
            for (const Unit::Ptr &villager : villagers) {
                state->unitManager()->moveUnitTo(villager, target);
            }
        }
        run.orders++;
        for (int i = 0; i < 3600; i++) { // three minutes: far, at walking speed
            time += 50;
            const std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
            state->update(time);
            const double ms = msSince(started);
            run.slowestUpdate = std::max(run.slowestUpdate, ms);
            run.slowUpdates += ms > 16.;
            run.updates++;
        }
        for (const Unit::Ptr &villager : villagers) {
            run.arrived += villager->position().distance(target) < 8 * Tile;
        }
        if (run.orders == 1) {
            memoryBefore = residentKb();
        }
    }
    run.memoryGrowthKb = long(residentKb()) - long(memoryBefore);
    return run;
}

void testRealMap()
{
    for (const bool together : {false, true}) {
        const RealMapRun run = realMapRun(together);
        std::cout << "  30 villagers " << (together ? "together" : "one by one") << " on a generated map, " << run.orders << " orders: "
                  << run.arrived << " of " << run.orders * 30 << " got there, slowest update " << run.slowestUpdate << " ms, "
                  << run.slowUpdates << " of " << run.updates << " over 16 ms, memory grew " << run.memoryGrowthKb << " kB after the first order" << std::endl;
        CHECK(run.orders == int(getenv("REAL_ORDERS") ? atoi(getenv("REAL_ORDERS")) : 4));
        CHECK(run.slowUpdates == 0);
        CHECK(run.memoryGrowthKb < 4 * 1024);
        if (together) {
            CHECK(run.arrived >= run.orders * 30 * 9 / 10);
        }
    }
}

/// Runs the game until every unit is within closeEnough of its target (or
/// the time is up), returns how long it took in game milliseconds, 0 if not
Time walkAll(GameState &state, const std::vector<Unit::Ptr> &units, const MapPos &target, const float closeEnough, const Time limit, const bool quiet = false)
{
    for (Time time = 1000; time < 1000 + limit; time += 50) {
        state.update(time);
        bool all = true;
        for (const Unit::Ptr &unit : units) {
            all = all && unit->position().distance(target) < closeEnough;
        }
        if (all) {
            return time - 1000;
        }
    }
    for (const Unit::Ptr &unit : units) {
        if (!quiet && unit->position().distance(target) >= closeEnough) {
            std::cerr << "  " << unit->debugName << " stopped at " << unit->position() << ", target " << target << (unit->actions.currentAction() ? ", still walking" : ", idle") << std::endl;
        }
    }
    return 0;
}

/// Soldiers sent through a gap that archers are standing in: they have to
/// go around through the other gap, and not wait there forever
void testBlockedByStandingUnits()
{
    World world = makeWorld(40, [](World &world, GameState &state) {
        for (int y = 0; y < 40; y++) {
            if ((y >= 10 && y < 13) || (y >= 28 && y < 31)) {
                continue;
            }
            placeTree(world, state, 20, y);
        }
    });
    REQUIRE(world.state, return);
    GameState &state = *world.state;

    // Close enough together that nobody fits between them
    for (float y = 10.1f; y < 13.f; y += 0.35f) {
        REQUIRE(spawn(state, world.players[1], Archer, 20.5f, y), return);
    }
    std::vector<Unit::Ptr> soldiers;
    for (int i = 0; i < 10; i++) {
        soldiers.push_back(spawn(state, world.players[1], Militia, 8.5f + i % 5, 10.5f + i / 5));
        REQUIRE(soldiers.back(), return);
    }
    const MapPos target(32.5f * Tile, 11.5f * Tile);
    state.unitManager()->moveUnitsTo(soldiers, target);
    const Time took = walkAll(state, soldiers, target, 5 * Tile, 90000);
    std::cout << "  10 soldiers around archers standing in the way: " << (took ? "there after " + std::to_string(took / 1000) + " s" : "not all there after 90 s") << std::endl;
    CHECK(took > 0);
}

/// The shapes, without a map
void testFormationLayouts()
{
    const float spacing = 24.f;
    const auto all = [](const Formation::RankSlots &slots) {
        std::vector<MapPos> result;
        for (const std::vector<MapPos> &rank : slots) {
            result.insert(result.end(), rank.begin(), rank.end());
        }
        return result;
    };
    const auto closestPair = [](const std::vector<MapPos> &spots) {
        float closest = 1e9f;
        for (size_t i = 0; i < spots.size(); i++) {
            for (size_t j = i + 1; j < spots.size(); j++) {
                closest = std::min(closest, util::hypot(spots[i].x - spots[j].x, spots[i].y - spots[j].y));
            }
        }
        return closest;
    };
    const auto minMax = [](const std::vector<MapPos> &spots, const bool alongX) {
        float lo = 1e9f, hi = -1e9f;
        for (const MapPos &spot : spots) {
            lo = std::min(lo, alongX ? spot.x : spot.y);
            hi = std::max(hi, alongX ? spot.x : spot.y);
        }
        return std::make_pair(lo, hi);
    };

    // 6 melee, 6 ranged, 2 siege
    const Formation::RankCounts mixed = { 6, 6, 2 };

    const Formation::RankSlots line = Formation::layout(FormationType::Line, mixed, spacing);
    CHECK(line[Formation::Front].size() == 6 && line[Formation::Middle].size() == 6 && line[Formation::Back].size() == 2);
    // The front is +x: melee ahead of the archers, the archers ahead of the siege
    const bool lineRanks = minMax(line[Formation::Front], true).first > minMax(line[Formation::Middle], true).second &&
                           minMax(line[Formation::Middle], true).first > minMax(line[Formation::Back], true).second;
    const float lineWidth = minMax(all(line), false).second - minMax(all(line), false).first;
    const float lineDepth = minMax(all(line), true).second - minMax(all(line), true).first;
    std::cout << "  line of 6+6+2: " << lineWidth / spacing + 1 << " wide, " << lineDepth / spacing + 1 << " deep, "
              << (lineRanks ? "melee in front, siege at the back" : "ranks mixed up") << std::endl;
    CHECK(lineRanks);
    CHECK(lineWidth > lineDepth);
    CHECK(closestPair(all(line)) >= spacing - 0.01f);

    const Formation::RankSlots staggered = Formation::layout(FormationType::Staggered, mixed, spacing);
    CHECK(all(staggered).size() == 14);
    std::cout << "  staggered: closest two " << closestPair(all(staggered)) / spacing << " spacings apart" << std::endl;
    CHECK(closestPair(all(staggered)) >= 1.4f * spacing);

    const Formation::RankSlots box = Formation::layout(FormationType::Box, { 12, 4, 1 }, spacing);
    CHECK(all(box).size() == 17);
    const std::pair<float, float> boxX = minMax(box[Formation::Front], true);
    const std::pair<float, float> boxY = minMax(box[Formation::Front], false);
    bool insideBox = true;
    for (const size_t rank : { size_t(Formation::Middle), size_t(Formation::Back) }) {
        for (const MapPos &spot : box[rank]) {
            insideBox = insideBox && spot.x > boxX.first && spot.x < boxX.second && spot.y > boxY.first && spot.y < boxY.second;
        }
    }
    std::cout << "  box of 12+4+1: " << (insideBox ? "archers and siege inside the melee" : "not inside") << std::endl;
    CHECK(insideBox);
    CHECK(closestPair(all(box)) >= spacing - 0.01f);

    const Formation::RankSlots flank = Formation::layout(FormationType::Flank, { 6, 6, 0 }, spacing);
    std::vector<float> across;
    for (const MapPos &spot : all(flank)) {
        across.push_back(spot.y);
    }
    std::sort(across.begin(), across.end());
    float gap = 0.f;
    for (size_t i = 1; i < across.size(); i++) {
        gap = std::max(gap, across[i] - across[i - 1]);
    }
    std::cout << "  flank of 6+6: a gap of " << gap / Tile << " tiles between the halves" << std::endl;
    CHECK(all(flank).size() == 12);
    CHECK(gap >= 4.f * Tile);
    CHECK(closestPair(all(flank)) >= spacing - 0.01f);

    // Everybody gets a slot, also lots of them and only one kind
    for (const FormationType type : { FormationType::Line, FormationType::Box, FormationType::Staggered, FormationType::Flank }) {
        const Formation::RankSlots big = Formation::layout(type, { 0, 37, 0 }, spacing);
        CHECK(big[Formation::Middle].size() == 37);
        CHECK(closestPair(all(big)) >= spacing - 0.01f);
    }

    // Turned: the front faces the way they go
    const MapPos ahead = Formation::rotated(MapPos(10.f, 0.f), float(M_PI_2));
    CHECK(std::abs(ahead.x) < 0.01f && std::abs(ahead.y - 10.f) < 0.01f);
}

struct ArmyMarch {
    std::vector<MapPos> track; // every soldier, every second
    std::map<size_t, Time> arrivedAt;
    float widestApart = 0.f; // furthest any of them got from the middle of the group, on the way
    MapPos meleeEnd, rangedEnd;
    bool allArrived = false;
    bool hadFormation = false;
};

/// 5 knights, 5 militia and 4 archers mixed up on the left, sent 30 tiles
/// to the right
ArmyMarch marchArmy(const int workers, const bool trees)
{
    pathfinding::PathfindingService::Inst().setWorkerCount(workers);
    ArmyMarch result;

    World world = makeWorld(60, [trees](World &world, GameState &state) {
        if (!trees) {
            return;
        }
        // A wall of trees with a gap, across the way
        for (int y = 0; y < 60; y++) {
            if (y >= 27 && y < 33) {
                continue;
            }
            placeTree(world, state, 25, y);
            placeTree(world, state, 26, y);
        }
    });
    REQUIRE(world.state, return result);
    GameState &state = *world.state;

    std::vector<Unit::Ptr> soldiers;
    std::vector<Unit::Ptr> melee, ranged;
    const int kinds[] = { Knight, Militia, Archer, Militia, Knight, Archer, Militia, Knight, Militia, Archer, Knight, Militia, Archer, Knight };
    for (int i = 0; i < 14; i++) {
        const Unit::Ptr unit = spawn(state, world.players[1], kinds[i], 6.5f + (i % 4) * 1.3f, 24.5f + (i / 4) * 1.7f);
        REQUIRE(unit, return result);
        soldiers.push_back(unit);
        (kinds[i] == Archer ? ranged : melee).push_back(unit);
    }

    const MapPos target(40.5f * Tile, 30.5f * Tile);
    state.unitManager()->moveUnitsTo(soldiers, target);
    result.hadFormation = state.unitManager()->formations().size() == 1;

    for (Time time = 1000; time < 1000 + 150000; time += 50) {
        state.update(time);

        MapPos middle;
        for (const Unit::Ptr &unit : soldiers) {
            middle.x += unit->position().x / soldiers.size();
            middle.y += unit->position().y / soldiers.size();
        }
        for (const Unit::Ptr &unit : soldiers) {
            const float distance = util::hypot(unit->position().x - middle.x, unit->position().y - middle.y);
            result.widestApart = std::max(result.widestApart, distance);
            if (!result.arrivedAt.count(unit->id) && !unit->actions.currentAction() && unit->position().distance(target) < 6 * Tile) {
                result.arrivedAt[unit->id] = time - 1000;
            }
            if (time % 1000 == 0) {
                result.track.push_back(unit->position());
            }
        }
        if (result.arrivedAt.size() == soldiers.size()) {
            result.allArrived = true;
            break;
        }
    }
    for (const Unit::Ptr &unit : melee) {
        result.meleeEnd.x += unit->position().x / melee.size();
        result.meleeEnd.y += unit->position().y / melee.size();
    }
    for (const Unit::Ptr &unit : ranged) {
        result.rangedEnd.x += unit->position().x / ranged.size();
        result.rangedEnd.y += unit->position().y / ranged.size();
    }
    for (const Unit::Ptr &unit : soldiers) {
        if (!result.arrivedAt.count(unit->id)) {
            std::cerr << "  " << unit->debugName << " stopped at " << unit->position() << ", target " << target;
            if (const std::shared_ptr<ActionMove> move = std::dynamic_pointer_cast<ActionMove>(unit->actions.currentAction())) {
                std::cerr << ", walking to " << move->destination() << " path " << move->path().size() << " limit " << move->speedLimit();
                for (const Unit::Ptr &other : soldiers) {
                    if (other != unit && other->position().distance(move->destination()) < Tile) {
                        std::cerr << " | " << other->debugName << " at " << other->position() << (other->actions.currentAction() ? " walking" : " idle");
                    }
                }
            } else if (unit->actions.currentAction()) {
                std::cerr << ", doing action " << int(unit->actions.currentAction()->type);
            }
            std::cerr << std::endl;
        }
    }
    return result;
}

/// Soldiers moved together: in their formation, at the pace of the slowest
void testFormations()
{
    World world = makeWorld(20, [](World &, GameState &) {});
    REQUIRE(world.state, return);
    GameState &state = *world.state;
    const Unit::Ptr militia = spawn(state, world.players[1], Militia, 3.5f, 3.5f);
    const Unit::Ptr archer = spawn(state, world.players[1], Archer, 5.5f, 3.5f);
    const Unit::Ptr mangonel = spawn(state, world.players[1], Mangonel, 8.5f, 3.5f);
    const Unit::Ptr villager = spawn(state, world.players[1], Villager, 3.5f, 8.5f);
    REQUIRE(militia && archer && mangonel && villager, return);
    CHECK(Formation::canJoin(*militia));
    CHECK(Formation::canJoin(*archer));
    CHECK(Formation::canJoin(*mangonel));
    CHECK(!Formation::canJoin(*villager));
    CHECK(Formation::rankOf(*militia->data()) == Formation::Front);
    CHECK(Formation::rankOf(*archer->data()) == Formation::Middle);
    CHECK(Formation::rankOf(*mangonel->data()) == Formation::Back);

    const int defaultWorkers = pathfinding::PathfindingService::Inst().workerCount();
    const ArmyMarch open = marchArmy(defaultWorkers, false);
    const ArmyMarch openMainThread = marchArmy(0, false);
    const ArmyMarch forest = marchArmy(defaultWorkers, true);
    pathfinding::PathfindingService::Inst().setWorkerCount(defaultWorkers);

    const auto spread = [](const ArmyMarch &march) {
        Time first = std::numeric_limits<Time>::max(), last = 0;
        for (const std::pair<const size_t, Time> &arrived : march.arrivedAt) {
            first = std::min(first, arrived.second);
            last = std::max(last, arrived.second);
        }
        return march.arrivedAt.empty() ? Time(0) : last - first;
    };

    std::cout << "  14 knights, militia and archers, 30 tiles in the open: " << (open.allArrived ? "all there" : "not all there")
              << ", the first and the last " << spread(open) / 1000.f << " s apart, never more than " << open.widestApart / Tile << " tiles from the middle" << std::endl;
    CHECK(open.hadFormation);
    CHECK(open.allArrived);
    // Alone the knights would be there more than 10 s before the militia
    CHECK(spread(open) < 4000);
    CHECK(open.widestApart < 7.f * Tile);
    // Going right (+x): the melee in front of the archers
    std::cout << "  at the end the melee is " << (open.meleeEnd.x - open.rangedEnd.x) / Tile << " tiles in front of the archers" << std::endl;
    CHECK(open.meleeEnd.x > open.rangedEnd.x);

    CHECK(open.track.size() == openMainThread.track.size());
    int different = 0;
    for (size_t i = 0; i < std::min(open.track.size(), openMainThread.track.size()); i++) {
        if (open.track[i].x != openMainThread.track[i].x || open.track[i].y != openMainThread.track[i].y) {
            different++;
        }
    }
    if (different) { std::cerr << different << " of " << open.track.size() << " positions differ with threads" << std::endl; }
    CHECK(different == 0);

    std::cout << "  the same through a gap in a wall of trees: " << (forest.allArrived ? "all there" : "not all there")
              << ", the first and the last " << spread(forest) / 1000.f << " s apart" << std::endl;
    CHECK(forest.allArrived);

    // Changing the formation where they stand: they form up in it, and the
    // next move is in it too
    {
        World world = makeWorld(40, [](World &, GameState &) {});
        REQUIRE(world.state, return);
        GameState &state = *world.state;
        std::vector<Unit::Ptr> soldiers;
        for (int i = 0; i < 12; i++) {
            soldiers.push_back(spawn(state, world.players[1], i < 8 ? Militia : Archer, 15.5f + (i % 4), 15.5f + (i / 4)));
            REQUIRE(soldiers.back(), return);
        }
        state.unitManager()->setFormation(soldiers, FormationType::Box);
        bool allBox = true;
        for (const Unit::Ptr &unit : soldiers) {
            allBox = allBox && unit->formation == FormationType::Box;
        }
        CHECK(allBox);
        CHECK(state.unitManager()->formations().size() == 1);
        Time time = 1000;
        for (; time < 30000 && !state.unitManager()->formations().empty(); time += 50) {
            state.update(time);
        }
        std::cout << "  12 soldiers changed to a box where they stand: " << (state.unitManager()->formations().empty() ? "formed up after " + std::to_string((time - 1000) / 1000.f) + " s" : "still forming up") << std::endl;
        CHECK(state.unitManager()->formations().empty());

        float minX = 1e9f, maxX = -1e9f, minY = 1e9f, maxY = -1e9f;
        for (int i = 0; i < 8; i++) {
            minX = std::min(minX, soldiers[i]->position().x);
            maxX = std::max(maxX, soldiers[i]->position().x);
            minY = std::min(minY, soldiers[i]->position().y);
            maxY = std::max(maxY, soldiers[i]->position().y);
        }
        bool archersInside = true;
        for (int i = 8; i < 12; i++) {
            const MapPos pos = soldiers[i]->position();
            archersInside = archersInside && pos.x > minX && pos.x < maxX && pos.y > minY && pos.y < maxY;
        }
        CHECK(archersInside);

        // One of them told to go elsewhere on the way leaves, the others go on
        state.unitManager()->moveUnitsTo(soldiers, MapPos(32.5f * Tile, 15.5f * Tile));
        REQUIRE(state.unitManager()->formations().size() == 1, return);
        const std::shared_ptr<Formation> formation = state.unitManager()->formations().front();
        CHECK(formation->type() == FormationType::Box);
        for (Time end = time + 2000; time < end; time += 50) {
            state.update(time);
        }
        state.unitManager()->moveUnitTo(soldiers[0], MapPos(5.5f * Tile, 30.5f * Tile));
        state.update(time += 50);
        CHECK(!formation->contains(*soldiers[0]));
        CHECK(formation->memberCount() == 11);
        std::vector<Unit::Ptr> others(soldiers.begin() + 1, soldiers.end());
        const Time took = walkAll(state, others, MapPos(32.5f * Tile, 15.5f * Tile), 6 * Tile, 90000);
        std::cout << "  one of them sent elsewhere on the way: the other 11 " << (took ? "there" : "not there") << std::endl;
        CHECK(took > 0);
    }
}

/// Own units walk through their gate (rams too), others don't
/// The gate is drawn with the door twice, in its own graphic and as the door
/// annex: -1 if the two differ (open and closed at once), else 1 open, 0 closed
int gateDrawn(Unit &gate)
{
    for (const Unit::Annex &annex : gate.annexes) {
        const genie::Unit *door = annex.unit ? annex.unit->data() : nullptr;
        if (door && door->Class == genie::Unit::Gate && door->Building.TransformUnit >= 0) {
            if (!gate.renderer().hasDeltaGraphic(door->StandingGraphic.first)) {
                return -1;
            }
            return door->ObstructionType == 0 ? 1 : 0;
        }
    }
    return -1;
}

bool gateDrawnOpen(Unit &gate)
{
    return gateDrawn(gate) == 1;
}

const genie::Unit *gateDoorData(Unit &gate)
{
    for (const Unit::Annex &annex : gate.annexes) {
        const genie::Unit *door = annex.unit ? annex.unit->data() : nullptr;
        if (door && door->Class == genie::Unit::Gate && door->Building.TransformUnit >= 0) {
            return door;
        }
    }
    return nullptr;
}

/// Fortified walls change the gate, also while it stands open: once it
/// closes, the door has to be the fortified one
void testGateAcrossAges(const int gateType)
{
    World world = makeWorld(30, [gateType](World &world, GameState &state) {
        REQUIRE(spawn(state, world.players[1], gateType, 15.f, 15.5f), return);
    });
    REQUIRE(world.state, return);
    GameState &state = *world.state;
    Unit::Ptr gate;
    for (const Unit::Ptr &unit : state.unitManager()->units()) {
        if (unit->data()->ID == gateType) {
            gate = unit;
        }
    }
    REQUIRE(gate, return);
    const std::string headBefore = gate->data()->Name;
    const genie::Unit *closedBefore = gateDoorData(*gate);
    REQUIRE(closedBefore, return);
    const uint16_t closedId = closedBefore->ID;
    const std::string nameBefore = closedBefore->Name;
    const int graphicBefore = closedBefore->StandingGraphic.first;

    // Somebody standing in the doorway keeps it open
    const Unit::Ptr villager = spawn(state, world.players[1], Villager, 15.f, 15.5f);
    REQUIRE(villager, return);
    Time time = 1000;
    for (; time < 3000; time += 50) {
        state.update(time);
    }
    CHECK(gateDrawnOpen(*gate));

    world.players[1]->applyResearch(FortifiedWall);
    bool drawnTwoWays = false;
    for (const Time end = time + 2000; time < end; time += 50) {
        state.update(time);
        drawnTwoWays = drawnTwoWays || gateDrawn(*gate) < 0;
    }
    CHECK(!drawnTwoWays);

    // And away again, so it closes
    villager->setPosition(MapPos(15.f * Tile, 5.5f * Tile));
    for (const Time end = time + 3000; time < end; time += 50) {
        state.update(time);
    }
    const genie::Unit *closedAfter = gateDoorData(*gate);
    REQUIRE(closedAfter, return);
    const genie::Unit &current = world.players[1]->civilization.unitData(closedId);
    std::cout << "  gate " << gateType << " " << headBefore << " -> " << gate->data()->Name << ", closed after fortified walls: door " << nameBefore << " (graphic " << graphicBefore << ") -> " << closedAfter->Name << " (graphic " << closedAfter->StandingGraphic.first << "), the civilization has " << current.Name << " (graphic " << current.StandingGraphic.first << ")" << std::endl;
    CHECK(!gateDrawnOpen(*gate));
    CHECK(gateDrawn(*gate) == 0);
    CHECK(closedAfter->StandingGraphic.first == current.StandingGraphic.first);
    CHECK(closedAfter->ObstructionType == current.ObstructionType);
}

void testGate()
{
    const auto gateWorld = [](const int gateOwner) {
        return makeWorld(30, [gateOwner](World &world, GameState &state) {
            // A wall along x at y 15, with a 4 tile gate from x 13 to 17
            for (int x = 0; x < 30; x++) {
                if (x >= 13 && x < 17) {
                    continue;
                }
                REQUIRE(spawn(state, world.players[0], StoneWall, x + 0.5f, 15.5f), return);
            }
            REQUIRE(spawn(state, world.players[size_t(gateOwner)], GateAlongX, 15.f, 15.5f), return);
        });
    };

    {
        World world = gateWorld(1);
        REQUIRE(world.state, return);
        std::vector<Unit::Ptr> walkers = {
            spawn(*world.state, world.players[1], Villager, 14.5f, 5.5f),
            spawn(*world.state, world.players[1], BatteringRam, 16.5f, 5.5f),
        };
        REQUIRE(walkers[0] && walkers[1], return);
        const MapPos target(15.f * Tile, 25.5f * Tile);
        for (const Unit::Ptr &walker : walkers) {
            world.state->unitManager()->moveUnitTo(walker, target);
        }
        Unit::Ptr gate;
        for (const Unit::Ptr &unit : world.state->unitManager()->units()) {
            if (unit->data()->ID == GateAlongX) {
                gate = unit;
            }
        }
        REQUIRE(gate, return);
        const auto doorOpen = [&gate]() { return gateDrawnOpen(*gate); };
        CHECK(!doorOpen());

        // 4 tiles, x 13 to 17: a post, the door over the 2 in the middle, a post
        {
            const pathfinding::SearchRules ours = ActionMove::searchRulesFor(*walkers[0], *world.state->map());
            std::string across;
            for (float x = 12.75f; x < 17.5f; x += 0.5f) {
                across += ours.pointPassable(x * Tile, 15.5f * Tile) ? '.' : '#';
            }
            std::cout << "  across our gate, x 12.75 to 17.25: " << across << std::endl;
            CHECK(!ours.pointPassable(13.5f * Tile, 15.5f * Tile)); // posts
            CHECK(!ours.pointPassable(16.5f * Tile, 15.5f * Tile));
            CHECK(ours.pointPassable(14.75f * Tile, 15.5f * Tile)); // door
            CHECK(ours.pointPassable(15.25f * Tile, 15.5f * Tile));
        }

        // Somebody else's unit right behind them, trying to slip through
        const Unit::Ptr intruder = spawn(*world.state, world.players[0], Villager, 15.f, 7.5f);
        REQUIRE(intruder, return);
        world.state->unitManager()->moveUnitTo(intruder, MapPos(15.f * Tile, 28.5f * Tile));

        // Watch the door while they walk
        Time time = 1000;
        bool openedForThem = false;
        bool drawnTwoWays = false;
        float intruderFurthest = 0.f;
        while (time < 61000 && !std::all_of(walkers.begin(), walkers.end(), [&](const Unit::Ptr &walker) { return walker->position().distance(target) < 3 * Tile; })) {
            world.state->update(time);
            openedForThem = openedForThem || doorOpen();
            drawnTwoWays = drawnTwoWays || gateDrawn(*gate) < 0;
            intruderFurthest = std::max(intruderFurthest, intruder->position().y);
            time += 50;
        }
        std::cout << "  the gate drawn open and closed at once: " << (drawnTwoWays ? "yes" : "never") << std::endl;
        CHECK(!drawnTwoWays);
        std::cout << "  somebody else's unit behind them: got to " << intruderFurthest / Tile << " (the gate is at 15.5)" << std::endl;
        CHECK(intruderFurthest < 15.f * Tile);
        const bool there = time < 61000;
        std::cout << "  through our gate: " << (there ? "there after " + std::to_string((time - 1000) / 1000) + " s" : "not there after 60 s") << ", the gate " << (openedForThem ? "opened" : "never opened") << std::endl;
        CHECK(there);
        CHECK(openedForThem);

        for (const Time end = time + 3000; time < end; time += 50) {
            world.state->update(time);
            drawnTwoWays = drawnTwoWays || gateDrawn(*gate) < 0;
            intruderFurthest = std::max(intruderFurthest, intruder->position().y);
        }
        CHECK(!drawnTwoWays);
        CHECK(intruderFurthest < 15.f * Tile);
        std::cout << "  once they are through: the gate is " << (doorOpen() ? "still open" : "closed") << std::endl;
        CHECK(!doorOpen());
    }
    {
        // The one a villager builds
        World world = makeWorld(30, [](World &, GameState &) {});
        REQUIRE(world.state, return);
        const Unit::Ptr gate = spawn(*world.state, world.players[1], GateAlongY, 15.5f, 15.f);
        REQUIRE(gate, return);
        Time time = 1000;
        for (; time < 2000; time += 50) {
            world.state->update(time);
        }
        CHECK(!gateDrawnOpen(*gate));
        const Unit::Ptr villager = spawn(*world.state, world.players[1], Villager, 14.5f, 15.f);
        REQUIRE(villager, return);
        for (; time < 3000; time += 50) {
            world.state->update(time);
        }
        std::cout << "  built gate with a villager next to it: " << (gateDrawnOpen(*gate) ? "open" : "closed") << std::endl;
        CHECK(gateDrawnOpen(*gate));

        // Along y this one, y 13 to 17
        const pathfinding::SearchRules ours = ActionMove::searchRulesFor(*villager, *world.state->map());
        std::string across;
        for (float y = 12.75f; y < 17.5f; y += 0.5f) {
            across += ours.pointPassable(15.5f * Tile, y * Tile) ? '.' : '#';
        }
        std::cout << "  across the built gate, y 12.75 to 17.25: " << across << std::endl;
        CHECK(!ours.pointPassable(15.5f * Tile, 13.5f * Tile));
        CHECK(!ours.pointPassable(15.5f * Tile, 16.5f * Tile));
        CHECK(ours.pointPassable(15.5f * Tile, 15.f * Tile));
    }
    {
        World world = gateWorld(0);
        REQUIRE(world.state, return);
        const Unit::Ptr villager = spawn(*world.state, world.players[1], Villager, 14.5f, 5.5f);
        REQUIRE(villager, return);
        world.state->unitManager()->moveUnitTo(villager, MapPos(15.f * Tile, 25.5f * Tile));
        walkAll(*world.state, {villager}, MapPos(15.f * Tile, 25.5f * Tile), Tile, 30000, true);
        CHECK(villager->position().y < 15.f * Tile);
    }
}

/// A ram walks up to a wall and knocks it down
void testRamAttacksWall()
{
    World world = makeWorld(30, [](World &world, GameState &state) {
        for (int x = 5; x < 25; x++) {
            REQUIRE(spawn(state, world.players[0], StoneWall, x + 0.5f, 15.5f), return);
        }
    });
    REQUIRE(world.state, return);
    GameState &state = *world.state;
    Unit::Ptr wall;
    for (const Unit::Ptr &unit : state.unitManager()->units()) {
        if (unit->data()->ID == StoneWall && int(unit->position().x / Tile) == 15) {
            wall = unit;
        }
    }
    const Unit::Ptr ram = spawn(state, world.players[1], BatteringRam, 15.5f, 8.5f);
    REQUIRE(wall && ram, return);

    const Task task = ram->actions.findTaskWithTarget(wall);
    CHECK(task.data);
    REQUIRE(task.data, return);
    IAction::assignTask(task, ram, IAction::AssignType::Replace);

    const float hitPoints = wall->hitpointsLeft();
    Time time = 1000;
    for (; time < 61000 && wall->hitpointsLeft() >= hitPoints; time += 50) {
        state.update(time);
    }
    std::cout << "  ram against a wall: " << (wall->hitpointsLeft() < hitPoints ? "hitting it after " + std::to_string((time - 1000) / 1000) + " s" : "never hit it") << ", " << ActionMove::reachGap(*ram, *wall) << " px from it" << std::endl;
    CHECK(wall->hitpointsLeft() < hitPoints);
}

void testGateDrawOrder()
{
    // Along x at y 15.5: back post at x 13.5, the door from 14 to 16, front post at 16.5
    World world = makeWorld(30, [](World &world, GameState &state) {
        REQUIRE(spawn(state, world.players[1], GateAlongX, 15.f, 15.5f), return);
        REQUIRE(spawn(state, world.players[1], StoneWall, 12.5f, 15.5f), return); // behind the back post
        REQUIRE(spawn(state, world.players[1], StoneWall, 17.5f, 15.5f), return); // in front of the front post
    });
    REQUIRE(world.state, return);
    GameState &state = *world.state;
    Unit::Ptr gate, wallBehind, wallInFront;
    for (const Unit::Ptr &unit : state.unitManager()->units()) {
        if (unit->data()->ID == GateAlongX) {
            gate = unit;
        } else if (unit->data()->ID == StoneWall) {
            (unit->position().x < 15.f * Tile ? wallBehind : wallInFront) = unit;
        }
    }
    REQUIRE(gate && wallBehind && wallInFront, return);
    const Unit::Ptr inDoorway = spawn(state, world.players[1], Villager, 15.f, 15.7f); // a bit behind the middle
    const Unit::Ptr beforeBackPost = spawn(state, world.players[1], Villager, 13.5f, 14.4f);
    const Unit::Ptr behindFrontPost = spawn(state, world.players[1], Villager, 16.5f, 16.6f);
    const Unit::Ptr behindDoor = spawn(state, world.players[1], Villager, 14.2f, 16.6f);
    const Unit::Ptr beforeDoor = spawn(state, world.players[1], Villager, 15.8f, 14.4f);
    REQUIRE(inDoorway && beforeBackPost && behindFrontPost && behindDoor && beforeDoor, return);

    std::vector<Unit::Ptr> units = {gate, wallBehind, wallInFront, inDoorway, beforeBackPost, behindFrontPost, behindDoor, beforeDoor};
    for (const Unit::Annex &annex : gate->annexes) {
        units.push_back(annex.unit); // on the map, so in what is drawn
    }
    const std::vector<UnitsRenderer::DrawPiece> pieces = UnitsRenderer::drawPieces(units);
    const auto unitAt = [&](const Unit::Ptr &unit) {
        for (size_t i = 0; i < pieces.size(); i++) {
            if (pieces[i].unit == unit && pieces[i].whole) {
                return int(i);
            }
        }
        return -1;
    };
    const auto partAt = [&](const ScreenPos &offset) {
        for (size_t i = 0; i < pieces.size(); i++) {
            if (pieces[i].unit == gate && !pieces[i].whole && pieces[i].partOffset == offset) {
                return int(i);
            }
        }
        return -1;
    };
    const int door = partAt(ScreenPos(0, 0));
    const int backPost = partAt(ScreenPos(-72, -36));
    const int frontPost = partAt(ScreenPos(72, 36));
    std::cout << "  gate drawn in " << std::count_if(pieces.begin(), pieces.end(), [&](const UnitsRenderer::DrawPiece &piece) { return piece.unit == gate; })
              << " parts; order: back post " << backPost << ", door " << door << ", front post " << frontPost
              << "; in the doorway " << unitAt(inDoorway) << ", in front of the back post " << unitAt(beforeBackPost)
              << ", behind the front post " << unitAt(behindFrontPost) << std::endl;
    REQUIRE(door >= 0 && backPost >= 0 && frontPost >= 0, return);
    CHECK(backPost < door && door < frontPost);
    CHECK(unitAt(inDoorway) > door); // in the doorway: on top of the door
    CHECK(unitAt(beforeBackPost) > backPost); // in front of the back post
    CHECK(unitAt(beforeBackPost) > door); // and of the end of the door next to it
    CHECK(unitAt(behindFrontPost) < frontPost); // behind the front post
    CHECK(unitAt(behindDoor) < door); // behind the gate, at the far end of the door
    CHECK(unitAt(beforeDoor) > door); // in front of it, at the near end
    // The posts are blocks like the wall pieces next to them
    std::cout << "  walls next to it: behind the back post " << unitAt(wallBehind) << ", in front of the front post " << unitAt(wallInFront) << std::endl;
    CHECK(unitAt(wallBehind) < backPost);
    CHECK(unitAt(wallInFront) > frontPost);
    // The door annex is drawn by the gate
    CHECK(std::none_of(pieces.begin(), pieces.end(), [&](const UnitsRenderer::DrawPiece &piece) {
        return piece.unit != gate && piece.unit->data()->Class == genie::Unit::Gate;
    }));
}

/// Gates are kept in a list apart, which has to lose the ones that go, or
/// turn solid, right away
void testGateListFollowsChanges()
{
    pathfinding::PassabilityGrid grid;
    grid.reset(30, 30);
    pathfinding::Footprint gate;
    gate.x = 5.f * Tile;
    gate.y = 5.f * Tile;
    gate.halfWidth = Tile;
    gate.halfHeight = Tile / 2.f;
    gate.gate = true;
    gate.owner = 1;
    pathfinding::Footprint otherGate = gate;
    otherGate.x = 20.f * Tile;
    grid.add(1, gate);
    grid.add(2, otherGate);
    CHECK(grid.blockedByGate(gate.x, gate.y, 4.f, 4.f, 2));
    CHECK(!grid.blockedByGate(gate.x, gate.y, 4.f, 4.f, 1));

    grid.remove(1);
    std::cout << "  removed gate: " << (grid.blockedByGate(gate.x, gate.y, 4.f, 4.f, 2) ? "still blocks" : "gone") << std::endl;
    CHECK(!grid.blockedByGate(gate.x, gate.y, 4.f, 4.f, 2));
    CHECK(grid.blockedByGate(otherGate.x, otherGate.y, 4.f, 4.f, 2));

    // Turning solid: blocks everybody, as a solid thing, not as a gate
    pathfinding::Footprint solid = otherGate;
    solid.gate = false;
    grid.add(2, solid);
    CHECK(!grid.blockedByGate(otherGate.x, otherGate.y, 4.f, 4.f, 2));
    CHECK(!grid.fits(otherGate.x, otherGate.y, 4.f, 4.f));

    // And back
    grid.add(2, otherGate);
    CHECK(grid.blockedByGate(otherGate.x, otherGate.y, 4.f, 4.f, 2));
    CHECK(grid.fits(otherGate.x, otherGate.y, 4.f, 4.f));
}

/// Who a gate lets through follows its owner, e. g. after a conversion
void testConvertedGate()
{
    World world = makeWorld(30, [](World &world, GameState &state) {
        for (int x = 0; x < 30; x++) {
            if (x >= 13 && x < 17) {
                continue;
            }
            REQUIRE(spawn(state, world.players[0], StoneWall, x + 0.5f, 15.5f), return);
        }
        REQUIRE(spawn(state, world.players[0], GateAlongX, 15.f, 15.5f), return);
    });
    REQUIRE(world.state, return);
    GameState &state = *world.state;
    Unit::Ptr gate;
    for (const Unit::Ptr &unit : state.unitManager()->units()) {
        if (unit->data()->ID == GateAlongX) {
            gate = unit;
        }
    }
    REQUIRE(gate, return);
    const pathfinding::PassabilityGrid &grid = state.map()->passability();
    const MapPos door = gate->position();
    const int us = world.players[1]->playerId;
    CHECK(grid.blockedByGate(door.x, door.y, 4.f, 4.f, us));

    gate->setPlayer(world.players[1]);
    std::cout << "  gate given to us: " << (grid.blockedByGate(door.x, door.y, 4.f, 4.f, us) ? "still closed for us" : "ours to go through") << std::endl;
    CHECK(!grid.blockedByGate(door.x, door.y, 4.f, 4.f, us));
    CHECK(grid.blockedByGate(door.x, door.y, 4.f, 4.f, world.players[0]->playerId));

    const Unit::Ptr villager = spawn(state, world.players[1], Villager, 15.f, 5.5f);
    REQUIRE(villager, return);
    const MapPos target(15.f * Tile, 25.5f * Tile);
    state.unitManager()->moveUnitTo(villager, target);
    for (Time time = 1000; time < 61000 && villager->position().distance(target) > Tile; time += 50) {
        state.update(time);
    }
    CHECK(villager->position().y > 16.f * Tile);
}

void testDemolishedGate()
{
    // Somebody else's gate in a wall: closed for us until it is gone
    World world = makeWorld(30, [](World &world, GameState &state) {
        for (int x = 0; x < 30; x++) {
            if (x >= 13 && x < 17) {
                continue;
            }
            REQUIRE(spawn(state, world.players[0], StoneWall, x + 0.5f, 15.5f), return);
        }
        REQUIRE(spawn(state, world.players[0], GateAlongX, 15.f, 15.5f), return);
    });
    REQUIRE(world.state, return);
    GameState &state = *world.state;
    Unit::Ptr gate; // held on to, like the selection or the UI does
    for (const Unit::Ptr &unit : state.unitManager()->units()) {
        if (unit->data()->ID == GateAlongX) {
            gate = unit;
        }
    }
    REQUIRE(gate, return);

    gate->kill();
    Time time = 1000;
    for (; time < 6000; time += 50) {
        state.update(time);
    }
    const Unit::Ptr villager = spawn(state, world.players[1], Villager, 15.f, 5.5f);
    REQUIRE(villager, return);
    const MapPos target(15.f * Tile, 25.5f * Tile);
    state.unitManager()->moveUnitTo(villager, target);
    for (const Time end = time + 30000; time < end && villager->position().distance(target) > Tile; time += 50) {
        state.update(time);
    }
    std::cout << "  through where a gate was demolished: " << (villager->position().y > 16.f * Tile ? "went through" : "still blocked") << std::endl;
    CHECK(villager->position().y > 16.f * Tile);
}

/// In range is a circle for units: coming in on the diagonal, the corner of
/// a square around the target is out of range
void testRangeOnTheDiagonal()
{
    // An enemy in a clearing, with 3 tiles of forest around it: nobody gets
    // in, but arrows fly over. A real enemy: gaia soldiers join whoever comes close
    World world = makeWorld(30, [](World &world, GameState &state) {
        world.players.push_back(std::make_shared<Player>(2, 1, state.map()));
        state.setPlayers(world.players, world.players[1]);
        for (int y = 11; y <= 17; y++) {
            for (int x = 11; x <= 17; x++) {
                if (x != 14 || y != 14) {
                    placeTree(world, state, x, y);
                }
            }
        }
        REQUIRE(spawn(state, world.players[2], Militia, 14.5f, 14.5f), return);
    });
    REQUIRE(world.state, return);
    GameState &state = *world.state;
    Unit::Ptr target;
    for (const Unit::Ptr &unit : state.unitManager()->units()) {
        if (unit->data()->ID == Militia) {
            target = unit;
        }
    }
    REQUIRE(target, return);

    const Unit::Ptr archer = spawn(state, world.players[1], Archer, 6.5f, 6.5f);
    REQUIRE(archer, return);
    const Task task = archer->actions.findTaskWithTarget(target);
    CHECK(task.data);
    REQUIRE(task.data, return);

    // One walk has to do: an attack that finds itself out of range again
    // walks again, but a path that ends out of range is given up on
    const std::shared_ptr<ActionMove> move = ActionMove::moveUnitTo(archer, target);
    REQUIRE(move, return);
    move->maxDistance = archer->data()->Combat.MaxRange * Tile;
    archer->actions.setCurrentAction(move);
    Time time = 1000;
    for (; time < 61000 && archer->actions.currentAction() == move; time += 50) {
        state.update(time);
    }
    const float walkedTo = ActionMove::reachGap(*archer, *target) / Tile;
    std::cout << "  one walk to shooting range on the diagonal: stopped " << walkedTo << " tiles from it, at " << archer->position() << std::endl;
    CHECK(walkedTo <= archer->data()->Combat.MaxRange);

    IAction::assignTask(task, archer, IAction::AssignType::Replace);
    for (; time < 61000 && archer->lastAttackTime <= 0; time += 50) {
        state.update(time);
    }
    // Whether the arrows hit is up to them; walking into range is ours
    const float gap = ActionMove::reachGap(*archer, *target) / Tile;
    std::cout << "  archer (range " << archer->data()->Combat.MaxRange << ") at a unit in a clearing, from the diagonal: " << (archer->lastAttackTime > 0 ? "shooting" : "never shot") << ", " << gap << " tiles from it" << std::endl;
    CHECK(archer->lastAttackTime > 0);
    CHECK(gap <= archer->data()->Combat.MaxRange);
}

/// Walking to shooting range, around somebody standing on a corner of the
/// path: the way around has to get to that corner, not just somewhere in
/// range of the target
void testRangedWayAround()
{
    // A line of trees to go around, the target behind it
    World world = makeWorld(40, [](World &world, GameState &state) {
        world.players.push_back(std::make_shared<Player>(2, 1, state.map()));
        state.setPlayers(world.players, world.players[1]);
        for (int y = 0; y < 25; y++) {
            placeTree(world, state, 15, y);
        }
        REQUIRE(spawn(state, world.players[2], Militia, 22.5f, 10.5f), return);
    });
    REQUIRE(world.state, return);
    GameState &state = *world.state;
    Unit::Ptr target;
    for (const Unit::Ptr &unit : state.unitManager()->units()) {
        if (unit->data()->ID == Militia) {
            target = unit;
        }
    }
    REQUIRE(target, return);

    const Unit::Ptr archer = spawn(state, world.players[1], Archer, 8.5f, 10.5f);
    REQUIRE(archer, return);
    const std::shared_ptr<ActionMove> move = ActionMove::moveUnitTo(archer, target);
    REQUIRE(move, return);
    move->maxDistance = archer->data()->Combat.MaxRange * Tile;
    IAction::UpdateResult result;
    plan(move, result);
    REQUIRE(move->path().size() >= 2, return);
    // Walked from the back: the corner at the end of the trees comes first
    const MapPos corner = move->path().back();
    REQUIRE(spawn(state, world.players[1], Villager, corner.x / Tile, corner.y / Tile), return);

    archer->actions.setCurrentAction(move);
    Time time = 1000;
    for (; time < 61000 && ActionMove::reachGap(*archer, *target) > move->maxDistance; time += 50) {
        state.update(time);
    }
    const float gap = ActionMove::reachGap(*archer, *target) / Tile;
    std::cout << "  to shooting range, somebody standing on the corner of the path at " << corner << ": " << (gap <= archer->data()->Combat.MaxRange ? "in range after " + std::to_string((time - 1000) / 1000) + " s" : "not in range after 60 s, stopped at " + std::to_string(archer->position().x / Tile) + ", " + std::to_string(archer->position().y / Tile)) << std::endl;
    CHECK(gap <= archer->data()->Combat.MaxRange);
    CHECK(time < 31000);
}

void testAttackGround()
{
    World world = makeWorld(30, [](World &, GameState &) {});
    REQUIRE(world.state, return);
    GameState &state = *world.state;
    const Unit::Ptr mangonel = spawn(state, world.players[0], Mangonel, 4.5f, 4.5f);
    REQUIRE(mangonel, return);

    // Out of range: the unit has to walk to the spot first, and there is no unit to walk to
    const MapPos spot(25.5f * Tile, 25.5f * Tile);
    const float before = mangonel->position().distance(spot);
    mangonel->actions.prependAction(std::make_shared<ActionAttack>(mangonel, spot, mangonel->actions.findAnyTask(genie::ActionType::Attack, -1)));
    for (Time time = 1000; time < 41000; time += 50) {
        state.update(time);
    }
    const float after = mangonel->position().distance(spot);
    std::cout << "  mangonel attacking the ground out of range: " << int(before / Tile) << " -> " << int(after / Tile) << " tiles from the spot, range " << mangonel->data()->Combat.MaxRange << ", speed " << mangonel->data()->Speed << std::endl;
    CHECK(after < before - Tile);
    CHECK(after <= (mangonel->data()->Combat.MaxRange + 1.f) * Tile);
    CHECK(after >= mangonel->data()->Combat.MinRange * Tile);
}

/// A knight attacking a soldier that walks away: it catches up, stops to
/// hit, stays put while it hits, and goes after it again
void testChaseWalkingTarget()
{
    World world = makeWorld(60, [](World &world, GameState &state) {
        world.players.push_back(std::make_shared<Player>(2, 1, state.map()));
        state.setPlayers(world.players, world.players[1]);
    });
    REQUIRE(world.state, return);
    GameState &state = *world.state;
    const Unit::Ptr runner = spawn(state, world.players[2], Militia, 15.5f, 30.5f);
    const Unit::Ptr knight = spawn(state, world.players[1], Knight, 8.5f, 30.5f);
    REQUIRE(runner && knight, return);
    REQUIRE(knight->data()->Speed > runner->data()->Speed, return);

    const MapPos away(55.5f * Tile, 30.5f * Tile);
    const std::shared_ptr<ActionMove> walkAway = ActionMove::moveUnitTo(runner, away);
    REQUIRE(walkAway, return);
    runner->actions.setCurrentAction(walkAway);
    const Task task = knight->actions.findTaskWithTarget(runner);
    REQUIRE(task.data, return);
    IAction::assignTask(task, knight, IAction::AssignType::Replace);

    // How long a swing is, the same way the attack sees it
    const genie::Graphic &attackGraphic = DataManager::Inst().getGraphic(knight->data()->Combat.AttackGraphic);
    const Time swing = Time(std::min(attackGraphic.FrameCount * attackGraphic.FrameDuration, knight->data()->Combat.ReloadTime) / 0.0015f);

    int hits = 0;
    int hitsOnTheRun = 0;
    Time firstHit = 0;
    Time lastHit = 0;
    MapPos atHit;
    float movedWhileSwinging = 0.f;
    bool chasedAgain = false;
    Time time = 1000;
    for (; time < 61000 && runner->isAlive() && runner->healthLeft() > 0.f; time += 50) {
        state.update(time);
        if (knight->lastAttackTime != lastHit) {
            lastHit = knight->lastAttackTime;
            hits++;
            if (!firstHit) {
                firstHit = time;
            }
            if (runner->actions.currentAction() == walkAway) {
                hitsOnTheRun++;
            }
            atHit = knight->position();
        } else if (hits > 0 && time - lastHit < swing) {
            movedWhileSwinging = std::max(movedWhileSwinging, knight->position().distance(atHit));
        } else if (hits > 0 && knight->position().distance(atHit) > Tile / 4) {
            chasedAgain = true;
        }
    }
    std::cout << "  knight chasing a walking militia: first hit after " << (firstHit - 1000) / 1000.f << " s, " << hits << " hits (" << hitsOnTheRun << " while it was walking away), killed after " << (time - 1000) / 1000.f << " s, moved " << movedWhileSwinging / Tile << " tiles while swinging" << std::endl;
    CHECK(runner->healthLeft() <= 0.f || !runner->isAlive());
    CHECK(hitsOnTheRun >= 2);
    CHECK(firstHit > 0 && firstHit < 21000);
    CHECK(movedWhileSwinging < 0.01f);
    CHECK(chasedAgain);
}

/// Clicking a unit: on its pixels, and next to them (between the legs, past
/// the tip of the spear), and the cursor shows what a right click would do
void testClickingUnits()
{
    World world = makeWorld(30, [](World &world, GameState &state) {
        world.players.push_back(std::make_shared<Player>(2, 1, state.map()));
        state.setPlayers(world.players, world.players[1]);
    });
    REQUIRE(world.state, return);
    GameState &state = *world.state;
    UnitManager &units = *state.unitManager();
    const Unit::Ptr enemy = spawn(state, world.players[2], Militia, 15.5f, 15.5f);
    const Unit::Ptr archer = spawn(state, world.players[1], Archer, 10.5f, 15.5f);
    const Unit::Ptr tree = spawn(state, world.players[0], ForestTree, 16.5f, 15.5f);
    REQUIRE(enemy && archer && tree, return);
    for (const Unit::Ptr &unit : units.units()) {
        unit->isVisible = true;
    }

    CameraPtr camera = std::make_shared<Camera>();
    camera->setViewportSize(Size(800, 600));
    camera->setTargetPosition(enemy->position());
    units.setSelectedUnits({archer});

    const ScreenPos at = camera->absoluteScreenPos(enemy->position());
    const ScreenRect drawn = enemy->renderer().rect();
    REQUIRE(!drawn.isEmpty(), return);
    const Size frameSize = enemy->renderer().sprite()->size(enemy->renderer().currentFrame(), enemy->renderer().angle());
    std::cout << "  militia drawn in " << drawn.width << "x" << drawn.height << " px, frame " << frameSize.width << "x" << frameSize.height << std::endl;
    CHECK(drawn.height >= frameSize.height);

    // A spot in its frame that is not on it, as low as it can be (between the feet)
    ScreenPos offPixels(-1000, -1000);
    ScreenPos onPixels(-1000, -1000);
    for (float y = drawn.y + drawn.height - 1; y >= drawn.y; y -= 1.f) {
        for (float x = drawn.x; x < drawn.x + drawn.width; x += 1.f) {
            const ScreenPos relative(x, y);
            if (enemy->containsCursorPos(relative)) {
                if (onPixels.x < -999) {
                    onPixels = relative;
                }
            } else if (offPixels.x < -999) {
                offPixels = relative;
            }
        }
    }
    REQUIRE(onPixels.x > -999 && offPixels.x > -999, return);

    const auto firstUnder = [&](const ScreenPos &relative) {
        const UnitVector under = units.unitsUnderCursor(at + relative, camera);
        return under.empty() ? Unit::Ptr() : under.front();
    };
    const auto attacksAt = [&](const ScreenPos &relative) {
        units.onCursorPositionChanged(at + relative, camera);
        const TaskSet &tasks = units.currentActionUnderCursor();
        return !tasks.isEmpty() && tasks.first().data->ActionType == genie::ActionType::Combat && tasks.first().target.lock() == enemy;
    };
    std::cout << "  clicking a militia: on it " << (firstUnder(onPixels) == enemy ? "hits" : "misses") << ", next to it " << (firstUnder(offPixels) == enemy ? "hits" : "misses") << ", 3 px out " << (firstUnder(ScreenPos(drawn.x - 2, drawn.y + drawn.height / 2)) == enemy ? "hits" : "misses") << ", 10 px out " << (firstUnder(ScreenPos(drawn.x - 10, drawn.y + drawn.height / 2)) == enemy ? "hits" : "misses") << std::endl;
    CHECK(firstUnder(onPixels) == enemy);
    CHECK(firstUnder(offPixels) == enemy);
    CHECK(firstUnder(ScreenPos(drawn.x - 2, drawn.y + drawn.height / 2)) == enemy);
    CHECK(firstUnder(ScreenPos(drawn.x - 10, drawn.y + drawn.height / 2)) != enemy);
    CHECK(attacksAt(onPixels));
    CHECK(attacksAt(offPixels));

    // In front of a tree, on the tree's pixels but next to the soldier's: the soldier
    const ScreenPos treeAt = camera->absoluteScreenPos(tree->position());
    enemy->setPosition(MapPos(tree->position().x + 0.5f * Tile, tree->position().y - 0.5f * Tile));
    const ScreenPos inFront = camera->absoluteScreenPos(enemy->position()) - at;
    ScreenPos onTreeOnly(-1000, -1000);
    for (float y = drawn.y; y < drawn.y + drawn.height && onTreeOnly.x < -999; y += 1.f) {
        for (float x = drawn.x; x < drawn.x + drawn.width; x += 1.f) {
            const ScreenPos relative(x, y);
            if (!enemy->containsCursorPos(relative) && tree->containsCursorPos(inFront + relative + at - treeAt)) {
                onTreeOnly = relative;
                break;
            }
        }
    }
    REQUIRE(onTreeOnly.x > -999, return);
    std::cout << "  militia in front of a tree (" << (inFront.y + at.y - treeAt.y) << " px lower on screen), on the tree next to the militia: " << (firstUnder(inFront + onTreeOnly) == enemy ? "the militia" : "not the militia") << " under the cursor" << std::endl;
    CHECK(inFront.y + at.y > treeAt.y);
    CHECK(attacksAt(inFront + onTreeOnly));
}

/// A double click on a unit selects the ones of its kind and owner on screen
void testDoubleClickSelectsSameKind()
{
    World world = makeWorld(60, [](World &world, GameState &state) {
        world.players.push_back(std::make_shared<Player>(2, 1, state.map()));
        state.setPlayers(world.players, world.players[1]);
    });
    REQUIRE(world.state, return);
    GameState &state = *world.state;
    UnitManager &units = *state.unitManager();
    const Player::Ptr &own = world.players[1];
    const Unit::Ptr archer = spawn(state, own, Archer, 20.5f, 20.5f);
    const Unit::Ptr archer2 = spawn(state, own, Archer, 17.5f, 21.5f);
    const Unit::Ptr archer3 = spawn(state, own, Archer, 21.5f, 17.5f);
    const Unit::Ptr farArcher = spawn(state, own, Archer, 50.5f, 50.5f);
    const Unit::Ptr enemyArcher = spawn(state, world.players[2], Archer, 23.5f, 23.5f);
    const Unit::Ptr militia = spawn(state, own, Militia, 17.5f, 17.5f);
    const Unit::Ptr villager = spawn(state, own, Villager, 24.5f, 18.5f);
    const Unit::Ptr lumberjack = spawn(state, own, 123, 18.5f, 24.5f);
    REQUIRE(archer && archer2 && archer3 && farArcher && enemyArcher && militia && villager && lumberjack, return);
    for (const Unit::Ptr &unit : units.units()) {
        unit->isVisible = true;
    }

    CameraPtr camera = std::make_shared<Camera>();
    camera->setViewportSize(Size(800, 600));
    camera->setTargetPosition(archer->position());
    const ScreenPos farAt = camera->absoluteScreenPos(farArcher->position());
    CHECK(!camera->m_visibleArea.contains(farAt));

    const auto click = [&](const Unit::Ptr &unit) {
        const ScreenPos at = camera->absoluteScreenPos(unit->position()) + ScreenPos(0, -10);
        units.selectUnits(ScreenRect(at, Size(1, 1)), camera);
    };
    const auto selected = [&](const UnitVector &expected) {
        const UnitSet &set = units.selected();
        if (set.size() != expected.size()) {
            return false;
        }
        for (const Unit::Ptr &unit : expected) {
            if (!set.contains(unit)) {
                return false;
            }
        }
        return set.first() == expected.front();
    };

    click(archer);
    CHECK(selected({archer}));
    click(archer);
    std::cout << "  double click on an archer: " << units.selected().size() << " selected" << std::endl;
    CHECK(selected({archer, archer2, archer3})); // not the enemy's, the militia or the one off screen
    click(archer);
    CHECK(selected({archer})); // a third click starts over

    click(archer2);
    CHECK(selected({archer2})); // another unit: not a double click
    click(archer);
    CHECK(selected({archer}));

    click(villager);
    click(villager);
    std::cout << "  double click on a villager: " << units.selected().size() << " selected" << std::endl;
    CHECK(selected({villager, lumberjack})); // a villager at work too

    click(militia);
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    click(militia);
    CHECK(selected({militia})); // too slow
}

/// Units are drawn facing one of 8 directions: walking at another angle they
/// look like they slide sideways. Off at an angle in the open, a unit goes
/// diagonally and then straight, not along a line in between
void testWalksAlongDirections()
{
    World world = makeWorld(40, [](World &world, GameState &state) {
        // Something to go around too
        for (int y = 14; y <= 22; y++) {
            placeTree(world, state, 22, y);
        }
    });
    REQUIRE(world.state, return);
    GameState &state = *world.state;

    const auto offDirections = [](const float dx, const float dy) {
        const float fromAxis = std::atan2(std::min(std::abs(dx), std::abs(dy)), std::max(std::abs(dx), std::abs(dy)));
        return std::min(fromAxis, float(M_PI_4) - fromAxis) * 180.f / float(M_PI);
    };

    const struct {
        const char *name;
        MapPos from;
        MapPos to;
    } walks[] = {
        { "in the open, at 27 degrees", MapPos(4.5f * Tile, 4.5f * Tile), MapPos(24.5f * Tile, 14.5f * Tile) },
        { "in the open, at 11 degrees", MapPos(4.5f * Tile, 30.5f * Tile), MapPos(34.5f * Tile, 36.5f * Tile) },
        { "around the end of a tree line", MapPos(15.5f * Tile, 19.5f * Tile), MapPos(30.5f * Tile, 12.5f * Tile) },
    };
    for (const auto &walk : walks) {
        const Unit::Ptr villager = spawn(state, world.players[1], Villager, walk.from.x / Tile, walk.from.y / Tile);
        REQUIRE(villager, return);
        const std::shared_ptr<ActionMove> move = ActionMove::moveUnitTo(villager, walk.to);
        REQUIRE(move, return);
        villager->actions.setCurrentAction(move);

        float walked = 0.f;
        float walkedOff = 0.f;
        float straightLine = villager->position().distance(walk.to);
        MapPos previous = villager->position();
        for (Time time = 1000; time < 61000 && villager->actions.currentAction() == move; time += 50) {
            state.update(time);
            const MapPos now = villager->position();
            const float step = now.distance(previous);
            if (step > 0.01f) {
                walked += step;
                // The last bit to the exact spot is short, and allowed to be off
                if (offDirections(now.x - previous.x, now.y - previous.y) > 5.f && now.distance(walk.to) > Tile / 2) {
                    walkedOff += step;
                }
            }
            previous = now;
        }
        const float arrived = villager->position().distance(walk.to);
        std::cout << "  walking " << walk.name << ": " << int(100.f * walkedOff / std::max(walked, 1.f)) << "% of the way off the 8 directions, " << int(100.f * walked / straightLine) << "% of the straight line, ended " << arrived / Tile << " tiles from the spot" << std::endl;
        CHECK(arrived < Tile / 2);
        CHECK(walkedOff < walked * 0.1f);
        CHECK(walked < straightLine * 1.3f);
        state.unitManager()->remove(villager);
    }
}

} // namespace

int main(int argc, char *argv[])
{
    genie::Logger::setLogLevel(genie::Logger::L_WARNING);
    Config::Inst().testMode = true;

    if (argc < 2) {
        std::cout << "usage: " << argv[0] << " <game path>" << std::endl;
        return 0;
    }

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

    std::cout << "grid" << std::endl;
    testGrid();

    std::cout << "search" << std::endl;
    testStraightLine();
    testWalksAlongDirections();
    testForestCup();
    testFacing();
    testUnreachable();
    testSearchQuality();

    std::cout << "hierarchical" << std::endl;
    testHierarchical();
    testHierarchicalForest();
    testGraphsReadyAtStart();

    std::cout << "groups" << std::endl;
    testGroupMove();

    std::cout << "formations" << std::endl;
    testFormationLayouts();
    testFormations();

    std::cout << "in the way" << std::endl;
    testBlockedByStandingUnits();
    testGate();
    testRamAttacksWall();
    testAttackGround();
    testRangeOnTheDiagonal();
    testRangedWayAround();
    testChaseWalkingTarget();
    testClickingUnits();
    testDoubleClickSelectsSameKind();
    testGateListFollowsChanges();
    testGateAcrossAges(GateAlongX);
    testGateAcrossAges(GateAlongY);
    testConvertedGate();
    testDemolishedGate();
    testGateDrawOrder();

    std::cout << "generated map" << std::endl;
    testRealMap();

    std::cout << "threads" << std::endl;
    testThreadsGiveSamePaths();
    testThreadsKeepGameSame();

    std::cout << (s_checks - s_failures) << "/" << s_checks << " checks passed" << std::endl;
    return s_failures ? 1 : 0;
}
