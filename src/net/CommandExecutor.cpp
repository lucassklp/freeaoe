#include "CommandExecutor.h"

#include "SnapshotBuilder.h"

#include "actions/ActionConvert.h"
#include "actions/IAction.h"
#include "core/Constants.h"
#include "core/Logger.h"
#include "global/Config.h"
#include "mechanics/Building.h"
#include "mechanics/GameState.h"
#include "mechanics/Map.h"
#include "mechanics/Player.h"
#include "mechanics/Unit.h"
#include "mechanics/UnitFactory.h"
#include "mechanics/UnitManager.h"
#include "render/GraphicRender.h"
#include "resource/Sprite.h"

#include <genie/dat/Research.h>
#include <genie/dat/Unit.h>
#include <genie/dat/UnitCommand.h>

#include <algorithm>
#include <cmath>

namespace net {

namespace {
CommandExecutor::Result refuse(const ResultCode code, const std::string &detail)
{
    CommandExecutor::Result result;
    result.code = code;
    result.detail = detail;
    return result;
}

CommandExecutor::Result ok()
{
    return CommandExecutor::Result();
}

constexpr size_t MaxUnitsPerCommand = 200;
constexpr int MaxTrainCount = 20;
}

CommandExecutor::CommandExecutor(GameState &state, const TeamVision &vision) :
    m_state(state),
    m_vision(vision)
{
}

CommandExecutor::Result CommandExecutor::execute(const int playerId, const CommandMsg &command, const int64_t now)
{
    m_now = now;

    const Player::Ptr player = m_state.player(playerId);
    if (!player) {
        return refuse(ResultCode::InvalidCommand, "unknown player");
    }
    if (!player->alive && command.type != CommandType::Resign) {
        return refuse(ResultCode::NotRunning, "player was defeated");
    }
    if (command.units.size() > MaxUnitsPerCommand) {
        return refuse(ResultCode::InvalidCommand, "too many units in one command");
    }

    switch (command.type) {
    case CommandType::Move: return move(playerId, command);
    case CommandType::ActOn: return actOn(playerId, command);
    case CommandType::Build: return build(playerId, command);
    case CommandType::Train: return train(playerId, command);
    case CommandType::Research: return research(playerId, command);
    case CommandType::Stop: return stop(playerId, command);
    case CommandType::Stance: return stance(playerId, command);
    case CommandType::Garrison: return garrison(playerId, command);
    case CommandType::Ungarrison: return ungarrison(playerId, command);
    case CommandType::Delete: return deleteUnits(playerId, command);
    case CommandType::Resign: return resign(playerId);
    case CommandType::Formation: return formation(playerId, command);
    }

    return refuse(ResultCode::InvalidCommand, "unknown command type");
}

Unit::Ptr CommandExecutor::findUnit(const uint32_t id) const
{
    if (id == 0) {
        return nullptr;
    }
    for (const Unit::Ptr &unit : m_state.unitManager()->units()) {
        if (unit && unit->id == id) {
            return unit;
        }
    }
    return nullptr;
}

CommandExecutor::Result CommandExecutor::ownUnits(const int playerId, const std::vector<uint32_t> &ids, std::vector<Unit::Ptr> &units, const bool allowGarrisoned) const
{
    if (ids.empty()) {
        return refuse(ResultCode::InvalidCommand, "no units given");
    }
    units.clear();
    for (const uint32_t id : ids) {
        const Unit::Ptr unit = findUnit(id);
        // Unknown and foreign units get the same answer, so ids can't be probed
        if (!unit || unit->playerId() != playerId) {
            return refuse(ResultCode::NotOwner, "unit " + std::to_string(id) + " is not yours");
        }
        if (!unit->isAlive()) {
            return refuse(ResultCode::NotOwner, "unit " + std::to_string(id) + " is dead");
        }
        if (!allowGarrisoned && unit->garrisonedIn.lock()) {
            return refuse(ResultCode::InvalidCommand, "unit " + std::to_string(id) + " is garrisoned");
        }
        if (std::find(units.begin(), units.end(), unit) == units.end()) {
            units.push_back(unit);
        }
    }
    return ok();
}

CommandExecutor::Result CommandExecutor::ownBuilding(const int playerId, const uint32_t id, Unit::Ptr &building) const
{
    building = findUnit(id);
    if (!building || building->playerId() != playerId || !building->isAlive()) {
        return refuse(ResultCode::NotOwner, "building " + std::to_string(id) + " is not yours");
    }
    if (!Building::fromUnit(building)) {
        return refuse(ResultCode::InvalidType, "unit " + std::to_string(id) + " is not a building");
    }
    return ok();
}

CommandExecutor::Result CommandExecutor::move(const int playerId, const CommandMsg &command)
{
    std::vector<Unit::Ptr> units;
    Result result = ownUnits(playerId, command.units, units);
    if (result.code != ResultCode::Ok) {
        return result;
    }

    const MapPtr &map = m_state.map();
    if (!std::isfinite(command.x) || !std::isfinite(command.y) ||
            command.x < 0 || command.y < 0 || command.x >= map->columnCount() || command.y >= map->rowCount()) {
        return refuse(ResultCode::InvalidPosition, "outside the map");
    }
    MapPos target(command.x * Constants::TILE_SIZE, command.y * Constants::TILE_SIZE);
    target.z = map->elevationAt(target);

    int moved = 0;
    std::vector<Unit::Ptr> walkers;
    for (const Unit::Ptr &unit : units) {
        if (const Building::Ptr building = Building::fromUnit(unit)) {
            // Buildings get a gather point
            building->setGatherPoint(target);
            moved++;
            continue;
        }
        if (unit->data()->Speed <= 0.f) {
            continue;
        }
        walkers.push_back(unit);
        moved++;
    }
    m_state.unitManager()->moveUnitsTo(walkers, target);
    if (!moved) {
        return refuse(ResultCode::NoTask, "none of the units can move");
    }
    return ok();
}

CommandExecutor::Result CommandExecutor::actOn(const int playerId, const CommandMsg &command)
{
    std::vector<Unit::Ptr> units;
    Result result = ownUnits(playerId, command.units, units);
    if (result.code != ResultCode::Ok) {
        return result;
    }

    const Unit::Ptr target = findUnit(command.target);
    const int team = teamOfPlayer(playerId, m_vision.teamSize());

    // An unknown id and an enemy in the fog look the same
    if (!target || target->isDead() || !m_vision.knowsUnit(team, target)) {
        return refuse(ResultCode::TargetNotVisible, "target " + std::to_string(command.target) + " is not in sight");
    }

    const Player::Ptr player = m_state.player(playerId);
    const bool friendly = target->playerId() == playerId ||
            (target->playerId() != UnitManager::GaiaID && teamOfPlayer(target->playerId(), m_vision.teamSize()) == team);

    int assigned = 0;
    Result lastRefusal = refuse(ResultCode::NoTask, "the units can't do anything with this target");
    for (const Unit::Ptr &unit : units) {
        const Task task = unit->actions.findTaskWithTarget(target);
        if (!task.data) {
            // Say why when it would have been an attack or a conversion on our own side
            if (friendly) {
                for (const Task &potential : unit->actions.availableActions()) {
                    const genie::ActionType type = potential.data->ActionType;
                    if (type == genie::ActionType::Combat || type == genie::ActionType::Convert) {
                        lastRefusal = refuse(ResultCode::FriendlyTarget, "target belongs to your team");
                        break;
                    }
                }
            }
            continue;
        }

        const genie::ActionType type = task.data->ActionType;
        if (friendly && (type == genie::ActionType::Combat || type == genie::ActionType::Convert)) {
            lastRefusal = refuse(ResultCode::FriendlyTarget, "target belongs to your team");
            continue;
        }

        if (type == genie::ActionType::Convert) {
            switch (ActionConvert::canConvert(unit, target, Time(m_now))) {
            case ActionConvert::Refusal::Building:
                lastRefusal = refuse(ResultCode::CantConvert, "buildings can't be converted");
                continue;
            case ActionConvert::Refusal::Monk:
                lastRefusal = refuse(ResultCode::CantConvert, "monks can't be converted");
                continue;
            case ActionConvert::Refusal::Ally:
                lastRefusal = refuse(ResultCode::FriendlyTarget, "target belongs to your team");
                continue;
            case ActionConvert::Refusal::Resting:
                lastRefusal = refuse(ResultCode::CantConvert, "the monk is resting after a conversion");
                continue;
            case ActionConvert::Refusal::None:
                break;
            }
        }

        IAction::assignTask(task, unit, IAction::AssignType::Replace);
        assigned++;
    }

    (void)player;
    if (!assigned) {
        return lastRefusal;
    }
    return ok();
}

CommandExecutor::Result CommandExecutor::build(const int playerId, const CommandMsg &command)
{
    std::vector<Unit::Ptr> builders;
    Result result = ownUnits(playerId, command.units, builders);
    if (result.code != ResultCode::Ok) {
        return result;
    }

    const Player::Ptr player = m_state.player(playerId);
    const genie::Unit &data = player->civilization.unitData(command.typeId);
    if (data.ID == -1 || data.Type != genie::Unit::BuildingType) {
        return refuse(ResultCode::InvalidType, "type " + std::to_string(command.typeId) + " is not a building");
    }

    // At least one of the builders must be able to make it
    std::vector<Task> buildTasks(builders.size());
    bool canMake = false;
    for (size_t i = 0; i < builders.size(); i++) {
        for (const Task &potential : builders[i]->actions.availableActions()) {
            if (potential.data->ActionType == genie::ActionType::Build) {
                buildTasks[i] = potential;
                break;
            }
        }
        if (!buildTasks[i].data) {
            continue;
        }
        for (const genie::Unit *creatable : player->civilization.creatableUnits(builders[i]->data()->ID)) {
            if (creatable->ID == data.ID) {
                canMake = true;
                break;
            }
        }
    }
    if (!canMake) {
        return refuse(ResultCode::InvalidType, "these units can't build type " + std::to_string(command.typeId));
    }

    const MapPtr &map = m_state.map();
    if (!std::isfinite(command.x) || !std::isfinite(command.y) ||
            command.x < 0 || command.y < 0 || command.x >= map->columnCount() || command.y >= map->rowCount()) {
        return refuse(ResultCode::InvalidPosition, "outside the map");
    }
    const MapPos position = map->snapPositionToGrid(MapPos(command.x * Constants::TILE_SIZE, command.y * Constants::TILE_SIZE), Size(data.Size));

    // Only on ground the team sees right now: placing checks what stands
    // there, so on fogged ground a refusal would tell where enemies built
    const int team = teamOfPlayer(playerId, m_vision.teamSize());
    const float px = position.x / Constants::TILE_SIZE;
    const float py = position.y / Constants::TILE_SIZE;
    const float halfX = std::max(0.5f, float(data.Size.x));
    const float halfY = std::max(0.5f, float(data.Size.y));
    for (int y = int(std::floor(py - halfY)); y <= int(std::ceil(py + halfY)) - 1; y++) {
        for (int x = int(std::floor(px - halfX)); x <= int(std::ceil(px + halfX)) - 1; x++) {
            const TileVisibility visibility = m_vision.tile(team, x, y);
            if (visibility == TileVisibility::Unexplored) {
                return refuse(ResultCode::InvalidPosition, "the ground is not explored");
            }
            if (visibility != TileVisibility::Visible) {
                return refuse(ResultCode::InvalidPosition, "the ground is not in sight");
            }
        }
    }

    if (!Building::canPlace(position, map, &data)) {
        return refuse(ResultCode::InvalidPosition, "can't place it there");
    }
    if (!player->canAffordUnit(data.ID)) {
        return refuse(ResultCode::CantAfford, "not enough resources");
    }

    const Unit::Ptr unit = UnitFactory::Inst().createUnit(data.ID, player, *m_state.unitManager());
    const Building::Ptr building = Building::fromUnit(unit);
    if (!building) {
        return refuse(ResultCode::InvalidType, "failed to create the building");
    }

    player->payForUnit(data.ID);
    building->isVisible = true;
    m_state.unitManager()->add(building, position);
    building->setCreationProgress(Config::fastTest() ? building->data()->Creatable.TrainTime : 0);
    if (unit->renderer().sprite()) {
        unit->setAngle(unit->renderer().sprite()->orientationToAngle(command.param));
    }

    for (size_t i = 0; i < builders.size(); i++) {
        Task task = buildTasks[i];
        if (!task.data) {
            continue;
        }
        task.target = building;
        IAction::assignTask(task, builders[i], IAction::AssignType::Replace);
    }

    Result created = ok();
    created.createdId = uint32_t(building->id);
    return created;
}

CommandExecutor::Result CommandExecutor::train(const int playerId, const CommandMsg &command)
{
    Unit::Ptr unit;
    Result result = ownBuilding(playerId, command.target, unit);
    if (result.code != ResultCode::Ok) {
        return result;
    }
    const Building::Ptr building = Building::fromUnit(unit);
    if (building->creationProgress() < 1.f) {
        return refuse(ResultCode::NotAvailable, "the building is not finished");
    }

    const Player::Ptr player = m_state.player(playerId);
    const genie::Unit *data = nullptr;
    for (const genie::Unit *creatable : player->civilization.creatableUnits(building->data()->ID)) {
        if (creatable->ID == command.typeId && creatable->Type != genie::Unit::BuildingType) {
            data = creatable;
            break;
        }
    }
    if (!data) {
        return refuse(ResultCode::InvalidType, "this building can't train type " + std::to_string(command.typeId));
    }

    const int count = std::clamp(int(command.count), 1, MaxTrainCount);
    int queued = 0;
    for (int i = 0; i < count; i++) {
        if (!player->canAffordUnit(data->ID)) {
            break;
        }
        if (!building->enqueueProduceUnit(data)) {
            break;
        }
        queued++;
    }
    if (!queued) {
        return refuse(ResultCode::CantAfford, "not enough resources");
    }
    Result done = ok();
    if (queued < count) {
        done.detail = "queued " + std::to_string(queued) + " of " + std::to_string(count);
    }
    return done;
}

CommandExecutor::Result CommandExecutor::research(const int playerId, const CommandMsg &command)
{
    Unit::Ptr unit;
    Result result = ownBuilding(playerId, command.target, unit);
    if (result.code != ResultCode::Ok) {
        return result;
    }
    const Building::Ptr building = Building::fromUnit(unit);
    if (building->creationProgress() < 1.f) {
        return refuse(ResultCode::NotAvailable, "the building is not finished");
    }

    const Player::Ptr player = m_state.player(playerId);
    const std::unordered_map<uint16_t, genie::Tech> &techs = player->civilization.availableTechs();
    const std::unordered_map<uint16_t, genie::Tech>::const_iterator it = techs.find(command.typeId);
    if (it == techs.end()) {
        return refuse(ResultCode::InvalidType, "unknown research " + std::to_string(command.typeId));
    }
    const genie::Tech &tech = it->second;
    if (tech.ResearchLocation != building->data()->ID) {
        return refuse(ResultCode::InvalidType, "research " + std::to_string(command.typeId) + " is not done in this building");
    }
    if (!player->researchAvailable(command.typeId) || building->isResearchQueued(&tech)) {
        return refuse(ResultCode::NotAvailable, "research " + std::to_string(command.typeId) + " is not available");
    }
    if (!player->canAffordResearch(command.typeId)) {
        return refuse(ResultCode::CantAfford, "not enough resources");
    }
    if (!building->enqueueProduceResearch(&tech)) {
        return refuse(ResultCode::NotAvailable, "could not queue the research");
    }
    return ok();
}

CommandExecutor::Result CommandExecutor::stop(const int playerId, const CommandMsg &command)
{
    std::vector<Unit::Ptr> units;
    Result result = ownUnits(playerId, command.units, units);
    if (result.code != ResultCode::Ok) {
        return result;
    }
    for (const Unit::Ptr &unit : units) {
        unit->actions.clearActionQueue();
    }
    return ok();
}

CommandExecutor::Result CommandExecutor::stance(const int playerId, const CommandMsg &command)
{
    if (command.param > uint8_t(Stance::NoAttack)) {
        return refuse(ResultCode::InvalidCommand, "unknown stance");
    }
    std::vector<Unit::Ptr> units;
    Result result = ownUnits(playerId, command.units, units, true);
    if (result.code != ResultCode::Ok) {
        return result;
    }
    for (const Unit::Ptr &unit : units) {
        unit->stance = Unit::Stance(command.param);
    }
    return ok();
}

CommandExecutor::Result CommandExecutor::formation(const int playerId, const CommandMsg &command)
{
    if (command.param > uint8_t(LastFormationType)) {
        return refuse(ResultCode::InvalidCommand, "unknown formation");
    }
    std::vector<Unit::Ptr> units;
    Result result = ownUnits(playerId, command.units, units);
    if (result.code != ResultCode::Ok) {
        return result;
    }
    m_state.unitManager()->setFormation(units, FormationType(command.param));
    return ok();
}

CommandExecutor::Result CommandExecutor::garrison(const int playerId, const CommandMsg &command)
{
    std::vector<Unit::Ptr> units;
    Result result = ownUnits(playerId, command.units, units);
    if (result.code != ResultCode::Ok) {
        return result;
    }

    const Unit::Ptr target = findUnit(command.target);
    const int team = teamOfPlayer(playerId, m_vision.teamSize());
    if (!target || !target->isAlive() || !m_vision.knowsUnit(team, target)) {
        return refuse(ResultCode::TargetNotVisible, "target " + std::to_string(command.target) + " is not in sight");
    }
    if (target->playerId() != playerId && teamOfPlayer(target->playerId(), m_vision.teamSize()) != team) {
        return refuse(ResultCode::InvalidCommand, "can only garrison in your team's buildings");
    }
    if (target->data()->GarrisonCapacity <= 0) {
        return refuse(ResultCode::InvalidType, "target can't hold units");
    }

    int assigned = 0;
    for (const Unit::Ptr &unit : units) {
        for (const Task &potential : unit->actions.availableActions()) {
            if (potential.data->ActionType != genie::ActionType::Garrison) {
                continue;
            }
            Task task = potential;
            task.target = target;
            IAction::assignTask(task, unit, IAction::AssignType::Replace);
            assigned++;
            break;
        }
    }
    if (!assigned) {
        return refuse(ResultCode::NoTask, "none of the units can garrison");
    }
    return ok();
}

CommandExecutor::Result CommandExecutor::ungarrison(const int playerId, const CommandMsg &command)
{
    Unit::Ptr unit;
    Result result = ownBuilding(playerId, command.target, unit);
    if (result.code != ResultCode::Ok) {
        return result;
    }
    const Building::Ptr building = Building::fromUnit(unit);

    std::vector<Unit::Ptr> toRelease;
    if (command.units.empty()) {
        for (const std::weak_ptr<Unit> &weak : building->garrisonedUnits) {
            if (const Unit::Ptr garrisoned = weak.lock()) {
                toRelease.push_back(garrisoned);
            }
        }
    } else {
        result = ownUnits(playerId, command.units, toRelease, true);
        if (result.code != ResultCode::Ok) {
            return result;
        }
    }

    int released = 0;
    for (const Unit::Ptr &garrisoned : toRelease) {
        // Allied units in our building are let out too
        if (building->ungarrison(garrisoned)) {
            released++;
        }
    }
    if (!released) {
        return refuse(ResultCode::NoTask, "no units garrisoned there");
    }
    return ok();
}

CommandExecutor::Result CommandExecutor::deleteUnits(const int playerId, const CommandMsg &command)
{
    std::vector<Unit::Ptr> units;
    Result result = ownUnits(playerId, command.units, units, true);
    if (result.code != ResultCode::Ok) {
        return result;
    }
    for (const Unit::Ptr &unit : units) {
        unit->kill();
    }
    return ok();
}

CommandExecutor::Result CommandExecutor::resign(const int playerId)
{
    const Player::Ptr player = m_state.player(playerId);
    if (!player->alive) {
        return refuse(ResultCode::NotRunning, "already out of the game");
    }
    player->resign();
    return ok();
}

} // namespace net
