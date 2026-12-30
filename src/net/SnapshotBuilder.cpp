#include "SnapshotBuilder.h"

#include "core/Constants.h"
#include "mechanics/Building.h"
#include "mechanics/GameState.h"
#include "mechanics/Map.h"
#include "mechanics/Player.h"
#include "mechanics/Unit.h"
#include "mechanics/UnitManager.h"

#include <genie/dat/ResourceType.h>

#include <algorithm>
#include <cmath>

namespace net {

TeamVision::TeamVision(GameState &state, const int teamSize) :
    m_state(state),
    m_teamSize(teamSize)
{
}

TileVisibility TeamVision::tile(const int team, const int tileX, const int tileY) const
{
    TileVisibility best = TileVisibility::Unexplored;
    for (const Player::Ptr &player : m_state.players()) {
        if (!player || teamOfPlayer(player->playerId, m_teamSize) != team) {
            continue;
        }
        switch (player->visibility->visibilityAt(tileX, tileY)) {
        case VisibilityMap::Visible:
            return TileVisibility::Visible;
        case VisibilityMap::Explored:
            best = TileVisibility::Explored;
            break;
        default:
            break;
        }
    }
    return best;
}

namespace {

/// Calls the function for every tile the unit stands on, until it returns true
template<typename Function>
bool anyTileOf(const Unit::Ptr &unit, Function function)
{
    const float px = unit->position().x / Constants::TILE_SIZE;
    const float py = unit->position().y / Constants::TILE_SIZE;
    if (!unit->isBuilding()) {
        return function(int(px), int(py));
    }

    // Buildings: every tile under them, so one seen from the side shows up
    const float halfX = std::max(0.5f, float(unit->data()->Size.x));
    const float halfY = std::max(0.5f, float(unit->data()->Size.y));
    for (int y = int(std::floor(py - halfY)); y <= int(std::ceil(py + halfY)) - 1; y++) {
        for (int x = int(std::floor(px - halfX)); x <= int(std::ceil(px + halfX)) - 1; x++) {
            if (function(x, y)) {
                return true;
            }
        }
    }
    return function(int(px), int(py));
}

} // namespace

bool TeamVision::seesUnit(const int team, const Unit::Ptr &unit) const
{
    if (!unit) {
        return false;
    }
    const int ownerTeam = teamOfPlayer(unit->playerId(), m_teamSize);
    if (ownerTeam == team && team != 0) {
        return true;
    }
    if (unit->garrisonedIn.lock()) {
        // Can't see inside enemy buildings
        return false;
    }
    return anyTileOf(unit, [&](const int x, const int y) {
        return tile(team, x, y) == TileVisibility::Visible;
    });
}

bool TeamVision::knowsUnit(const int team, const Unit::Ptr &unit) const
{
    if (seesUnit(team, unit)) {
        return true;
    }
    if (!SnapshotBuilder::isRemembered(unit) || unit->garrisonedIn.lock()) {
        return false;
    }
    return anyTileOf(unit, [&](const int x, const int y) {
        return tile(team, x, y) != TileVisibility::Unexplored;
    });
}

std::vector<uint8_t> TeamVision::tiles(const int team) const
{
    const MapPtr &map = m_state.map();
    const int cols = map->columnCount();
    const int rows = map->rowCount();
    std::vector<uint8_t> result(size_t(cols) * size_t(rows), uint8_t(TileVisibility::Unexplored));

    for (const Player::Ptr &player : m_state.players()) {
        if (!player || teamOfPlayer(player->playerId, m_teamSize) != team) {
            continue;
        }
        const VisibilityMap &visibility = *player->visibility;
        for (int y = 0; y < rows; y++) {
            for (int x = 0; x < cols; x++) {
                uint8_t &value = result[size_t(y) * cols + x];
                if (value == uint8_t(TileVisibility::Visible)) {
                    continue;
                }
                switch (visibility.visibilityAt(x, y)) {
                case VisibilityMap::Visible:
                    value = uint8_t(TileVisibility::Visible);
                    break;
                case VisibilityMap::Explored:
                    value = uint8_t(TileVisibility::Explored);
                    break;
                default:
                    break;
                }
            }
        }
    }
    return result;
}

void TeamVision::apply(const std::vector<uint8_t> &tiles, const int cols, const int rows, VisibilityMap &target)
{
    if (tiles.size() < size_t(cols) * size_t(rows)) {
        return;
    }
    for (int y = 0; y < rows; y++) {
        for (int x = 0; x < cols; x++) {
            switch (TileVisibility(tiles[size_t(y) * cols + x])) {
            case TileVisibility::Visible:
                target.setVisibility(x, y, VisibilityMap::Visible);
                break;
            case TileVisibility::Explored:
                target.setVisibility(x, y, VisibilityMap::Explored);
                break;
            default:
                target.setVisibility(x, y, VisibilityMap::Unexplored);
                break;
            }
        }
    }
}

SnapshotBuilder::SnapshotBuilder(GameState &state, const TeamVision &vision) :
    m_state(state),
    m_vision(vision)
{
}

bool SnapshotBuilder::isRemembered(const Unit::Ptr &unit)
{
    if (!unit) {
        return false;
    }
    if (unit->isBuilding()) {
        return true;
    }
    // Trees, mines, bushes
    return unit->playerId() == UnitManager::GaiaID && unit->data()->Speed <= 0.f;
}

SnapshotMsg SnapshotBuilder::build(const int playerId, const std::vector<uint8_t> &teamTiles) const
{
    SnapshotMsg msg;
    msg.playerId = uint8_t(playerId);

    const int teamSize = m_vision.teamSize();
    const int team = teamOfPlayer(playerId, teamSize);

    const Player::Ptr player = m_state.player(playerId);
    if (player) {
        msg.food = player->resourcesAvailable(genie::ResourceType::FoodStorage);
        msg.wood = player->resourcesAvailable(genie::ResourceType::WoodStorage);
        msg.gold = player->resourcesAvailable(genie::ResourceType::GoldStorage);
        msg.stone = player->resourcesAvailable(genie::ResourceType::StoneStorage);
        msg.popUsed = player->resourcesUsed(genie::ResourceType::PopulationHeadroom);
        msg.popCap = player->resourcesAvailable(genie::ResourceType::PopulationHeadroom);
        msg.age = uint8_t(std::clamp(int(player->resourcesAvailable(genie::ResourceType::CurrentAge)), 0, 255));
        for (const int tech : player->researchedTechs()) {
            if (tech >= 0 && tech < 0xFFFF) {
                msg.techs.push_back(uint16_t(tech));
            }
        }
        std::sort(msg.techs.begin(), msg.techs.end());
    }

    const MapPtr &map = m_state.map();
    msg.visCols = uint16_t(map->columnCount());
    msg.visRows = uint16_t(map->rowCount());
    msg.visibility = teamTiles;

    auto tileVisible = [&](const int x, const int y) {
        if (x < 0 || y < 0 || x >= msg.visCols || y >= msg.visRows) {
            return false;
        }
        return teamTiles[size_t(y) * msg.visCols + x] == uint8_t(TileVisibility::Visible);
    };

    for (const Unit::Ptr &unit : m_state.unitManager()->units()) {
        if (!unit || unit->isDead()) {
            continue;
        }
        const int owner = unit->playerId();
        const bool own = owner == playerId;
        const bool ally = !own && team != 0 && teamOfPlayer(owner, teamSize) == team;

        if (!own && !ally) {
            // Enemies and gaia: only what is in sight right now
            if (unit->garrisonedIn.lock()) {
                continue;
            }
            bool visible = false;
            const float px = unit->position().x / Constants::TILE_SIZE;
            const float py = unit->position().y / Constants::TILE_SIZE;
            if (unit->isBuilding()) {
                const float halfX = std::max(0.5f, float(unit->data()->Size.x));
                const float halfY = std::max(0.5f, float(unit->data()->Size.y));
                for (int y = int(std::floor(py - halfY)); !visible && y <= int(std::ceil(py + halfY)) - 1; y++) {
                    for (int x = int(std::floor(px - halfX)); !visible && x <= int(std::ceil(px + halfX)) - 1; x++) {
                        visible = tileVisible(x, y);
                    }
                }
            }
            if (!visible) {
                visible = tileVisible(int(px), int(py));
            }
            if (!visible) {
                continue;
            }
        }

        SnapshotUnit out;
        fillUnit(unit, own, out);
        if (own) {
            out.flags |= UnitFlags::Own;
        } else if (ally) {
            out.flags |= UnitFlags::Ally;
        } else if (owner == UnitManager::GaiaID) {
            out.flags |= UnitFlags::Gaia;
        } else {
            out.flags |= UnitFlags::Enemy;
        }
        msg.units.push_back(out);
    }

    return msg;
}

void SnapshotBuilder::fillUnit(const Unit::Ptr &unit, const bool own, SnapshotUnit &out) const
{
    out.id = uint32_t(unit->id);
    out.typeId = uint16_t(unit->data()->ID);
    out.owner = uint8_t(std::max(unit->playerId(), 0));
    out.x = unit->position().x / Constants::TILE_SIZE;
    out.y = unit->position().y / Constants::TILE_SIZE;
    out.z = unit->position().z / Constants::TILE_SIZE;
    out.angle = unit->angle();
    out.hp = unit->hitpointsLeft();
    out.maxHp = unit->data()->HitPoints;
    out.progress = std::clamp(unit->creationProgress(), 0.f, 1.f);

    if (unit->isBuilding()) {
        out.flags |= UnitFlags::Building;
    }
    if (unit->isDying()) {
        out.flags |= UnitFlags::Dying;
    }

    const std::shared_ptr<IAction> &action = unit->actions.currentAction();
    if (action) {
        out.actionType = uint8_t(action->type);
        out.unitState = uint8_t(action->unitState());
        out.taskType = uint16_t(action->taskType());
    }

    // What a villager carries is visible on screen too (the graphic changes)
    float carried = 0.f;
    for (const genie::ResourceType type : { genie::ResourceType::FoodStorage, genie::ResourceType::WoodStorage,
                                           genie::ResourceType::GoldStorage, genie::ResourceType::StoneStorage }) {
        const ResourceMap::const_iterator it = unit->resources.find(type);
        if (it != unit->resources.end() && it->second > carried) {
            carried = it->second;
            out.carryType = uint8_t(type);
        }
    }
    out.carryAmount = carried;

    if (const std::shared_ptr<Building> container = unit->garrisonedIn.lock()) {
        out.garrisonedIn = uint32_t(container->id);
        out.flags |= UnitFlags::Garrisoned;
    }

    if (!own) {
        return;
    }

    out.stance = uint8_t(std::max(int(unit->stance), 0));
    out.formation = uint8_t(unit->formation);
    if (action) {
        if (const Unit::Ptr target = action->task().target.lock()) {
            out.targetId = uint32_t(target->id);
        }
    }
    if (const Building::Ptr building = Building::fromUnit(unit)) {
        out.queueLength = uint8_t(std::min<size_t>(building->productionQueueLength(), 255));
        if (building->isProducing()) {
            const int product = building->currentProductId();
            out.producing = product >= 0 ? uint16_t(product) : NoType;
            out.producingResearch = building->isResearching() ? 1 : 0;
            out.productionProgress = std::clamp(building->productionProgress(), 0.f, 1.f);
        }
    }
}

} // namespace net
