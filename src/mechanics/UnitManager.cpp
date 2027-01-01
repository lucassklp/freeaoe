/*
    <one line to give the program's name and a brief idea of what it does.>
    Copyright (C) 2011  <copyright holder> <email>

    This program is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

#include "UnitManager.h"

#include "render/Camera.h"

#include "Building.h"
#include "Civilization.h"
#include "Missile.h"
#include "Player.h"
#include "Farm.h"
#include "UnitFactory.h"
#include "global/Config.h"
#include "actions/ActionAttack.h"
#include "actions/ActionMove.h"
#include "audio/AudioPlayer.h"
#include "core/Constants.h"
#include "core/Logger.h"
#include "core/Utility.h"
#include "global/EventManager.h"
#include "mechanics/Player.h"
#include "resource/Sprite.h"
#include "Map.h"
#include "mechanics/pathfinding/FlowField.h"
#include "mechanics/pathfinding/HierarchicalGraph.h"
#include "mechanics/pathfinding/PathfindingService.h"

#include <genie/Types.h>
#include <genie/dat/Unit.h>
#include <genie/dat/unit/Action.h>

#include <algorithm>
#include <map>
#include <tuple>
#include <utility>

namespace genie {
class Tech;
}  // namespace genie

UnitManager::UnitManager()
{
    EventManager::registerListener(this, EventManager::ResearchComplete);
    EventManager::registerListener(this, EventManager::TileHidden);
    EventManager::registerListener(this, EventManager::TileDiscovered);
    EventManager::registerListener(this, EventManager::DiscoveredUnit);
//    EventManager::registerListener(this, EventManager::PlayerResourceChanged); // TODO auto actions that cost things
}

UnitManager::~UnitManager()
{
}

void UnitManager::add(const Unit::Ptr &unit, const MapPos &position)
{
    if (IS_UNLIKELY(!unit)) {
        WARN << "trying to add null unit";
        return;
    }
    unit->setMap(m_map);
    unit->setPosition(position, true);
    m_units.push_back(unit);
    if (unit->actions.hasAutoTargets()) {
        // stl is shit
        m_unitsWithActions.add(unit);
    }

    if (m_pathfindingStarted) {
        prepareWalker(*unit);
    }

    EventManager::unitCreated(unit.get());
}

void UnitManager::preparePathfinding()
{
    std::vector<pathfinding::PathTicket> jobs;
    for (const Unit::Ptr &unit : m_units) {
        if (pathfinding::PathTicket job = prepareWalker(*unit)) {
            jobs.push_back(std::move(job));
        }
    }
    // The workers build them side by side, and so do we
    for (const pathfinding::PathTicket &job : jobs) {
        pathfinding::PathfindingService::Inst().wait(job);
    }
    m_pathfindingStarted = true;
}

pathfinding::PathTicket UnitManager::prepareWalker(const Unit &unit)
{
    // One graph for each kind of ground and size of the units that walk
    const genie::Unit *data = unit.data();
    if (!data || data->Speed <= 0.f || !m_map) {
        return nullptr;
    }
    const int clearance = pathfinding::HierarchicalGraph::requiredClearance(data->Size.x * Constants::TILE_SIZE_F, data->Size.y * Constants::TILE_SIZE_F);
    if (!m_pathfindingPrepared.emplace(data->TerrainRestriction, clearance).second) {
        return nullptr;
    }
    return pathfinding::PathfindingService::Inst().prepare(ActionMove::searchRulesFor(unit, *m_map));
}

void UnitManager::remove(const Unit::Ptr &unit)
{
    // Could just mark it as dead, but don't want a corpse, I think
    if (m_selectedUnits.contains(unit)) {
        EventManager::unitDeselected(unit.get());
        m_selectedUnits.remove(unit);
    }

    m_unitsWithActions.remove(unit);

    UnitVector::iterator it = std::find(m_units.begin(), m_units.end(), unit);
    if (it != m_units.end()) {
        EventManager::unitDying(unit.get()); // not sure about this, but whatever
        m_units.erase(it);
    }

    // Check if the human player saw it, and in that case notify it
    // TODO: non-human players, we need to check all visibility maps
    std::shared_ptr<Player> humanPlayer = m_humanPlayer.lock();
    REQUIRE(humanPlayer, return);
    if (humanPlayer->visibility->visibilityAt(unit->position()) == VisibilityMap::Visible) {
        EventManager::unitDisappeared(humanPlayer.get(), unit.get()); // good thing this is synchronous, I hate raw pointers
    }
    m_availableActionsChanged = true;
}

void UnitManager::onUnitMoved(Unit *unit, const MapPos &oldTile, const MapPos &newTile)
{
    if (unit->playerId() == m_humanPlayerID) {
        DBG << "Was human player" << unit->debugName;
        return;
    }

    Player::Ptr human = m_humanPlayer.lock();
    REQUIRE(human, return);

    const VisibilityMap::Visibility oldVisibility = human->visibility->visibilityAt(oldTile);
    if (oldVisibility == VisibilityMap::Unexplored) {
        DBG << "old was unexplored";
        return;
    }
    const VisibilityMap::Visibility newVisibility = human->visibility->visibilityAt(newTile);
    if (newVisibility == VisibilityMap::Unexplored) {
        DBG << "new was unexplored";
        return;
    }

    if (oldVisibility == VisibilityMap::Visible && newVisibility == VisibilityMap::Explored) {
        return;
    }
}

void UnitManager::onTileHidden(const int playerID, const int tileX, const int tileY)
{
    if (!m_simulationEnabled) {
        return;
    }
    ///TODO: use unitdiscovered/unitdisappeared
    // TODO: this should be tracked by player? just care for the human for now
    std::vector<std::weak_ptr<Entity>> entities = m_map->entitiesAt(tileX, tileY);
    for (const std::weak_ptr<Entity> &e : entities) {
        Unit::Ptr unit = Unit::fromEntity(e);
        if (!unit) {
            continue;
        }
        if (unit->playerId() == playerID) {
            continue;
        }

        const bool deathDoppleganger =
                unit->data()->CreateDoppelgangerOnDeath == genie::Unit::DoppelgangerAfterDeath ||
                unit->data()->CreateDoppelgangerOnDeath == genie::Unit::DoppelgangerWhenDying;

        if (!unit->isBuilding() && !deathDoppleganger && unit->data()->FogVisibility != genie::Unit::DoppelgangerFogVisibility) {
            continue;
        }

        DBG << "Creating doppleganger at" << tileX << tileY << "for" << unit->debugName;
        addStaticEntity(UnitFactory::createDopplegangerFor(unit));
        unit->isVisible = true;
    }
}

void UnitManager::onTileDiscovered(const int playerID, const int tileX, const int tileY)
{
    if (!m_simulationEnabled) {
        return;
    }
    std::unordered_set<StaticEntity::Ptr>::iterator staticEntityIterator = m_staticEntities.begin();
    while (staticEntityIterator != m_staticEntities.end()) {
        const StaticEntity::Ptr &entity = *staticEntityIterator;

        const MapPos tilePos = entity->position() / Constants::TILE_SIZE;
        if (tilePos.x != tileX || tilePos.y != tileY) {
            staticEntityIterator++;
            continue;
        }
        if (!entity->isDoppleganger()) {
            staticEntityIterator++;
            continue;
        }

        DopplegangerEntity::Ptr doppleganger = DopplegangerEntity::fromEntity(entity);
        if (doppleganger->ownerID == playerID) {
            staticEntityIterator++;
            continue;
        }

        bool visibleByAll = true;
        for (const std::weak_ptr<Player> &weakPlayer : m_players) {
            Player::Ptr player = weakPlayer.lock();
            REQUIRE(player, continue);

            if (!player->canSeeUnitsFor(playerID)) {
                visibleByAll = false;
                break;
            }
        }

        // If someone still only see the doppleganger, keep it
        if (!visibleByAll) {
            staticEntityIterator++;
        } else {
            // TODO: visibility of corpses
            staticEntityIterator = m_staticEntities.erase(staticEntityIterator);
        }
    }
}

void UnitManager::onUnitDiscovered(Player *player, Unit *unit)
{
    if (!m_simulationEnabled) {
        return;
    }
    if (unit->actions.autoConvert) { // Not sure about the best way for this
        const uint8_t targetId = player->playerId;
        DBG << targetId << m_players.size();
        REQUIRE(targetId < m_players.size(), return);

        Player::Ptr newOwner = m_players[targetId].lock();
        REQUIRE(newOwner, return);

        unit->setPlayer(newOwner);
    }

}

bool UnitManager::init()
{
    m_moveTargetMarker = std::make_unique<MoveTargetMarker>();
//    m_moveTargetMarker->setMap(m_map);

    return true;
}

void UnitManager::setPlayers(const std::vector<std::shared_ptr<Player>> &players)
{
    for (const std::shared_ptr<Player> &player : players) {
        m_players.emplace_back(player);
    }
}

void UnitManager::setHumanPlayer(const std::shared_ptr<Player> &player)
{
    m_humanPlayer = player;
    m_humanPlayerID = player->playerId;
}

bool UnitManager::update(Time time)
{
    bool updated = false;

    if (m_unitsMoved && m_simulationEnabled) {
        m_unitsMoved = false;

        for (const Unit::Ptr &unit : m_unitsWithActions) {
            Task task = unit->actions.checkForAutoTargets();
            if (!task.data) {
                continue;
            }
            IAction::assignTask(task, unit, IAction::AssignType::Replace);
        }
    }

    if (m_availableActionsChanged) {
        m_availableActionsChanged = false;
        updateAvailableActions();
    }

    // Update missiles (siege rockthings, arrows, etc.)
    std::unordered_set<Missile::Ptr>::iterator missileIterator = m_missiles.begin();
    while (missileIterator != m_missiles.end()) {
        const Missile::Ptr &missile = *missileIterator;
        updated = missile->update(time) || updated;
        if (!missile->isFlying() && !missile->isExploding()) {
            missileIterator = m_missiles.erase(missileIterator);
            updated = true;
        } else {
            missileIterator++;
        }
    }

    // Update decaying entities (smoke stuff from siege, corpses, etc.) as well as the doppelgangers
    std::unordered_set<StaticEntity::Ptr>::iterator staticEntityIterator = m_staticEntities.begin();
    while (staticEntityIterator != m_staticEntities.end()) {
        const StaticEntity::Ptr &entity = *staticEntityIterator;
        updated = entity->update(time) || updated;
        if (entity->shouldBeRemoved()) {
            staticEntityIterator = m_staticEntities.erase(staticEntityIterator);
            updated = true;
        } else {
            staticEntityIterator++;
        }
    }

    // Formations first: they set how fast their members walk in this update
    if (m_simulationEnabled) {
        for (const std::shared_ptr<Formation> &formation : m_formations) {
            formation->update(time);
        }
        m_formations.erase(std::remove_if(m_formations.begin(), m_formations.end(), [](const std::shared_ptr<Formation> &formation) {
            return formation->isDone();
        }), m_formations.end());
    }

    // Clean up dead units
    UnitVector::iterator unitIterator = m_units.begin();
    while (unitIterator != m_units.end()) {
        const Unit::Ptr &unit = *unitIterator;

        const bool isDead = unit->isDead();
        const bool isDying = unit->isDying();

        // Remove from selected if it is dying
        if (isDead || isDying) {
            m_selectedUnits.remove(unit);
            EventManager::unitDeselected(unit.get());
            m_unitsWithActions.remove(unit);
            m_availableActionsChanged = true;
        }

        if (isDead) {
            EventManager::unitDying(unit.get());

            DecayingEntity::Ptr corpse = UnitFactory::Inst().createCorpseFor(unit);
            if (corpse) {
                m_staticEntities.insert(corpse);
                updated = true;
            }

            unitIterator = m_units.erase(unitIterator);
        } else {
            // Update the living units that are left
            updated = unit->update(time) || updated;
            unitIterator++;
        }
    }

    Time deltaTime = time - m_lastUpdateTime;
    m_lastUpdateTime = time;

    // Update targeted blinking times
    std::unordered_map<int, int>::iterator it = m_targetBlinkTimeLeft.begin();
    while (it != m_targetBlinkTimeLeft.end()) {
        const bool blinkVisibleBefore = ((it->second) / 500) % 2 == 0;
        it->second -= deltaTime;
        if (it->second <= 0) {
            it = m_targetBlinkTimeLeft.erase(it);
            continue;
        }

        const bool blinkVisibleAfter = ((it->second) / 500) % 2 == 0;
        if (blinkVisibleBefore != blinkVisibleAfter) {
            updated = true;
        }
        it++;
    }

    updated = m_moveTargetMarker->update(time) || updated;

    return updated;
}

bool UnitManager::onLeftClick(const ScreenPos &screenPos, const CameraPtr &camera)
{
    Player::Ptr humanPlayer = m_humanPlayer.lock();
    if (!humanPlayer) {
        WARN << "human player gone";
        return false;
    }

    switch (m_state) {
    case State::PlacingBuilding: {
        if (m_buildingsToPlace.empty()) {
            WARN << "no buildings to place while placing buildings!";
            m_state = State::Default;
            return false;
        }
        if (m_buildingsToPlace[0].isWall) {
            m_wallPlacingStart = camera->absoluteMapPos(screenPos);
            m_state = State::PlacingWall;
            return true;
        }

        if (m_buildingsToPlace.size() != 1) {
            WARN << "more than one building to place, and it's not a wall";
        }

        placeBuilding(m_buildingsToPlace[0]);
        m_buildingsToPlace.clear();

        m_state = State::Default;
        return true;
    }
    case State::SelectingAttackTarget: {
        DBG << "Selecting attack target";
        MapPos targetPos = camera->absoluteMapPos(screenPos);
        Unit::Ptr targetUnit = unitAt(screenPos, camera, Enemy);

        if (m_commandSink) {
            if (targetUnit) {
                m_commandSink->actOn(ownSelectedUnits(), targetUnit);
            } else {
                WARN << "Attacking the ground is not supported over the network";
            }
            break;
        }

        for (const Unit::Ptr &unit : m_selectedUnits) {
            if (unit->playerId() != humanPlayer->playerId) {
                continue;
            }



            std::shared_ptr<ActionAttack> action;
            if (targetUnit) {
                Task task = unit->actions.findAnyTask(genie::ActionType::Attack, targetUnit->data()->ID);
                task.target = targetUnit;
                action = std::make_shared<ActionAttack>(unit, task);
            } else {
                DBG << "Attacking ground";
                action = std::make_shared<ActionAttack>(unit, targetPos, unit->actions.findAnyTask(genie::ActionType::Attack, -1));
            }
            unit->actions.setCurrentAction(action);
        }
        break;
    }
    case State::SelectingGarrisonTarget: {
        DBG << "Selecting garrison target";
        Unit::Ptr targetUnit;

        forEachUnitAt(screenPos, camera, [&targetUnit, &humanPlayer](const Unit::Ptr &potentialTarget) {
            if (!humanPlayer->isAllied(potentialTarget->playerId())) {
                return false;
            }

            // TODO: check free garrison space (though reaaal edge with overlap + already full)
            if (potentialTarget->data()->GarrisonCapacity <= 0) {
                return false;
            }

            targetUnit = potentialTarget;
            return true;
        });

        if (!targetUnit) {
            WARN << "No valid garrison target at selected position";
            break;
        }

        if (m_commandSink) {
            m_commandSink->garrison(ownSelectedUnits(), targetUnit);
            break;
        }

        for (const Unit::Ptr &unit : m_selectedUnits) {
            if (unit->playerId() != humanPlayer->playerId) {
                continue;
            }

            Task garrison = unit->actions.findAnyTask(genie::ActionType::Garrison, targetUnit->data()->ID);
            if (!garrison.data) {
                continue;
            }
            garrison.target = targetUnit;
            IAction::assignTask(garrison, unit, IAction::AssignType::Replace);
        }
        break;
    }
    case State::Default:
        return false;
    default:
        WARN << "Unhandled state" << m_state;
        break;
    }

    m_state = State::Default;
    return true;
}

void UnitManager::onRightClick(const ScreenPos &screenPos, const CameraPtr &camera)
{
    m_buildingsToPlace.clear();

    if (m_selectedUnits.isEmpty()) {
        return;
    }

    // Where the click is, not where the cursor was at the last update
    onCursorPositionChanged(screenPos, camera);

    Player::Ptr humanPlayer = m_humanPlayer.lock();
    if (!humanPlayer) {
        WARN << "human player gone";
        return;
    }
    bool foundTasks = false;

    if (m_commandSink) {
        const UnitVector units = ownSelectedUnits();
        if (units.empty()) {
            return;
        }

        Unit::Ptr target;
        for (const Task &task : m_tasksUnderCursor) {
            target = task.target.lock();
            if (target) {
                break;
            }
        }

        if (target) {
            m_commandSink->actOn(units, target);
            m_targetBlinkTimeLeft[target->id] = 3000;
            AudioPlayer::instance().playSound(units.front()->data()->Action.AttackSound, humanPlayer->civilization.id());
            return;
        }

        const MapPos mapPos = camera->absoluteMapPos(screenPos).clamped(m_map->pixelSize());
        m_commandSink->move(units, mapPos);
        m_moveTargetMarker->moveTo(mapPos);
        AudioPlayer::instance().playSound(units.front()->data()->Action.MoveSound, humanPlayer->civilization.id());
        return;
    }

    if (!m_tasksUnderCursor.isEmpty()) {
        for (Task task : m_tasksUnderCursor) {
            REQUIRE(task.data && task.taskId != -1, continue);

            // Thanks task swap group satan
            for (const Unit::Ptr &unit : m_selectedUnits) {
                if (unit->playerId() != humanPlayer->playerId) {
                    continue;
                }

                if (!unit->canMatchGenieUnitID(task.unitId)) {
                    WARN << "could not match genie unit id" << unit->debugName;
                    continue;
                }


                if (task.data->ActionType == genie::ActionType::Combat) {
                    AudioPlayer::instance().playSound(unit->data()->Action.AttackSound, humanPlayer->civilization.id());
                }

                IAction::assignTask(task, unit, IAction::AssignType::Replace);
                Unit::Ptr target = task.target.lock();
                if (target) {
                    m_targetBlinkTimeLeft[target->id] = 3000;
                }

                foundTasks = true;
            }
        }
        if (!foundTasks) {
            WARN << "Have target under cursor, but found noone to assign?";
        }
    }

    if (foundTasks) {
        return;
    }


    MapPos mapPos = camera->absoluteMapPos(screenPos).clamped(m_map->pixelSize());

    std::vector<Unit::Ptr> moving;
    for (const Unit::Ptr &unit : m_selectedUnits) {
        if (unit->playerId() != humanPlayer->playerId) {
            continue;
        }

        unit->actions.clearActionQueue();
        moving.push_back(unit);

        AudioPlayer::instance().playSound(unit->data()->Action.MoveSound, humanPlayer->civilization.id());
    }
    moveUnitsTo(moving, mapPos);
    const bool movedSomeone = !moving.empty();

    if (movedSomeone) {
        m_moveTargetMarker->moveTo(mapPos);
    }
}

void UnitManager::onMouseMove(const MapPos &mapPos)
{
    if (m_buildingsToPlace.empty()) {
        return;
    }

    if (m_state == State::PlacingWall) {
        MapPos startTile = (m_wallPlacingStart / Constants::TILE_SIZE).rounded();
        startTile.clamp(Size(m_map->columnCount(), m_map->rowCount()));

        MapPos endTile = (mapPos / Constants::TILE_SIZE).rounded();
        endTile.clamp(Size(m_map->columnCount(), m_map->rowCount()));

        // Is the angle between the start and end less than 0.1 radians away from 45° (aka. M_PI / 4) from any quadrant?
        const bool diagonal = std::abs(std::abs(std::fmod(startTile.angleTo(endTile), M_PI_2)) - M_PI_2 / 2.) < 0.1;

        const size_t tileCount = std::max<size_t>(diagonal ? startTile.distance(endTile) : startTile.manhattanDistance(endTile), 1);
        if (tileCount > m_buildingsToPlace.size()) {
            for (size_t i = m_buildingsToPlace.size(); i < tileCount; i++) {
                m_buildingsToPlace.emplace_back(m_buildingsToPlace[0]); // duplicate
            }
        } else {
            // Shrink
            m_buildingsToPlace.resize(tileCount);
        }
        assert(tileCount == m_buildingsToPlace.size());
        assert(tileCount > 0);

        size_t index = 0;

        const int startX = startTile.x < endTile.x ? startTile.x : endTile.x;
        const int startY = startTile.y < endTile.y ? startTile.y : endTile.y;
        const int endX = startTile.x < endTile.x ? endTile.x : startTile.x;
        const int endY = startTile.y < endTile.y ? endTile.y : startTile.y;

        if (diagonal) {
            int x = startTile.x;
            int y = startTile.y;
            int dx = startTile.x < endTile.x ? 1 : -1;
            int dy = startTile.y < endTile.y ? 1 : -1;

            // Magic values
            const int orientation = dx == dy ? 3 : 4;

            for (index = 0; index < m_buildingsToPlace.size(); index++) {
                m_buildingsToPlace[index].position = MapPos(x, y);
                m_buildingsToPlace[index].orientation = orientation;

                x += dx;
                y += dy;
            }
        } else if (std::abs(startTile.x - endTile.x) > std::abs(startTile.y - endTile.y)) {
            for (int x = startX; x < endX; x++) {
                m_buildingsToPlace[index].orientation = 1;
                m_buildingsToPlace[index++].position = MapPos(startTile.x < endTile.x ?  x : x + 1, startTile.y); // im probably dumb, but this works for now
            }
            if (index > 0) {
                m_buildingsToPlace[index - 1].orientation = 2;
            }

            for (int y = startY; y < endY; y++) {
                m_buildingsToPlace[index].orientation = 0;
                m_buildingsToPlace[index++].position = MapPos(endTile.x, y);
            }
        } else {
            for (int x = startX; x < endX; x++) {
                m_buildingsToPlace[index].orientation = 1;
                m_buildingsToPlace[index++].position = MapPos(x, endTile.y);
            }
            if (index > 0) {
                m_buildingsToPlace[index - 1].orientation = 2;
            }

            for (int y = startY; y < endY; y++) {
                m_buildingsToPlace[index].orientation = 0;
                m_buildingsToPlace[index++].position = MapPos(startTile.x, startTile.y < endTile.y ? y : y + 1); // im probably dumb, but this works for now x2
            }
        }
        m_buildingsToPlace.front().orientation = 2;
        m_buildingsToPlace.back().orientation = 2;

        // Do it in another pass here, makes the code above a bit more readable
        for (UnplacedBuilding &building : m_buildingsToPlace) {
            building.position *= Constants::TILE_SIZE;
        }
    } else {
        m_buildingsToPlace[0].position = mapPos;
    }

    for (UnplacedBuilding &building : m_buildingsToPlace) {
        building.position = m_map->snapPositionToGrid(building.position, Size(building.data->Size));
        building.canPlace = Building::canPlace(building.position, m_map, building.data);
    }
}

bool UnitManager::onMouseRelease()
{
    if (m_buildingsToPlace.empty()) {
        return false;
    }

    for (const UnplacedBuilding &building : m_buildingsToPlace) {
        placeBuilding(building);
    }
    m_buildingsToPlace.clear();

    return true;
}

void UnitManager::selectUnits(const ScreenRect &selectionRect, const CameraPtr &camera)
{
    if (!m_buildingsToPlace.empty()) {
        return;
    }

    const UnitSet previouslySelected = std::move(m_selectedUnits);

    m_currentActions.tasks.clear();

    Player::Ptr humanPlayer = m_humanPlayer.lock();
    if (!humanPlayer) {
        WARN << "human player gone";
        return;
    }

    std::vector<Unit::Ptr> containedUnits;
    bool hasHumanPlayer = false;
    int8_t requiredInteraction = genie::Unit::ObjectInteraction;
    const bool isClick = selectionRect.width < 10 && selectionRect.height < 10;

    // A click: what is under the cursor, best first, like for right clicks
    const UnitVector candidates = isClick ? unitsUnderCursor(selectionRect.bottomRight(), camera) : m_units;
    for (const Unit::Ptr &unit : candidates) {
        if (!unit->isVisible) {
            continue;
        }

        const ScreenPos absoluteUnitPosition = camera->absoluteScreenPos(unit->position());
        if (!isClick && !selectionRect.overlaps(unit->screenRect() + absoluteUnitPosition)) {
            continue;
        }
        hasHumanPlayer = hasHumanPlayer || unit->playerId() == humanPlayer->playerId;

        requiredInteraction = std::max(unit->data()->InteractionMode, requiredInteraction);
        containedUnits.push_back(unit);
    }

    UnitSet newSelection;

    for (const Unit::Ptr &unit : containedUnits) {
        if (unit->data()->InteractionMode < requiredInteraction) {
            continue;
        }
        if (hasHumanPlayer && unit->playerId() != humanPlayer->playerId) {
            //continue;
        }

        newSelection.add(unit);
    }

    // A second click on the same unit soon after: all of its kind on screen
    bool doubleClick = false;
    if (isClick && !newSelection.isEmpty()) {
        const Unit::Ptr clicked = newSelection.first();
        const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
        doubleClick = m_lastClickedUnit.lock() == clicked && now - m_lastClickTime < std::chrono::milliseconds(500);
        // After a double click the next click starts over
        m_lastClickedUnit = doubleClick ? std::weak_ptr<Unit>() : std::weak_ptr<Unit>(clicked);
        m_lastClickTime = now;
        if (doubleClick) {
            newSelection.units = sameKindOnScreen(clicked, camera);
        }
    } else {
        m_lastClickedUnit.reset();
    }

    UnitSet newlySelected;
    if (isClick && !doubleClick) {
        if (!newSelection.isEmpty()) {
            const Unit::Ptr &mostVisibleUnit = newSelection.first();
            if (!previouslySelected.contains(mostVisibleUnit)) {
                newlySelected.add(mostVisibleUnit);
            }
        }
    } else {
        for (const Unit::Ptr &unit : newSelection) {
            if (!previouslySelected.contains(unit)) {
                newlySelected.add(unit);
            }
        }
    }

    for (const Unit::Ptr &unit : newlySelected) {
        DBG << "Selected" << unit->debugName << unit->id;
        EventManager::unitSelected(unit.get());
    }

    for (const Unit::Ptr &unit : previouslySelected) {
        if (!newlySelected.contains(unit)) {
            DBG << "Deselected" << unit->debugName << unit->id;
            EventManager::unitDeselected(unit.get());
        }
    }

    if (newSelection.isEmpty()) {
        DBG << "Unable to find anything to select in " << selectionRect;
        setSelectedUnits({}); // clear
        return;
    }


    if (isClick && !doubleClick) {
        setSelectedUnits({newSelection.first()});
    } else {
        setSelectedUnits(std::move(newSelection.units));
    }
}

UnitVector UnitManager::sameKindOnScreen(const Unit::Ptr &unit, const CameraPtr &camera) const
{
    // A villager changes its type with its task (builder, farmer...), but
    // they are all of the Civilian class
    const bool villager = unit->data()->Class == genie::Unit::Civilian;
    const auto sameKind = [&](const Unit &other) {
        if (villager) {
            return other.data()->Class == genie::Unit::Civilian;
        }
        return other.data()->ID == unit->data()->ID;
    };

    // On screen: where it stands is in the view, and above the panel at the
    // bottom (the Engine takes map clicks only above it too)
    constexpr float PanelTop = 800.f;
    ScreenRect mapArea = camera->m_visibleArea;
    mapArea.height = std::min(mapArea.height, PanelTop - mapArea.y);

    UnitVector found = { unit };
    for (const Unit::Ptr &other : m_units) {
        if (other == unit || !other->isVisible || !other->isAlive()) {
            continue;
        }
        if (other->playerId() != unit->playerId() || !sameKind(*other)) {
            continue;
        }
        if (!mapArea.contains(camera->absoluteScreenPos(other->position()))) {
            continue;
        }
        found.push_back(other);
    }
    return found;
}

void UnitManager::setMap(const MapPtr &map)
{
    m_map = map;
}

void UnitManager::updateAvailableActions()
{
    m_currentActions.clear();

    std::unordered_set<Task> updated;
    for (const Unit::Ptr &unit : m_selectedUnits) {
        const TaskSet tasks = unit->actions.availableActions();
        updated.merge(std::unordered_set<Task>(tasks.begin(), tasks.end()));
    }
    m_currentActions.tasks = std::vector<Task>(updated.begin(), updated.end());

    emit(ActionsChanged);
}

void UnitManager::forEachUnitAt(const ScreenPos &position, const CameraPtr camera, const std::function<bool(const Unit::Ptr &)> &action)
{
    for (const Unit::Ptr &unit : unitsUnderCursor(position, camera)) {
        if (action(unit)) {
            break;
        }
    }
}

void UnitManager::setSelectedUnits(const UnitVector &units)
{
    m_selectedUnits.units = units;
    m_buildingsToPlace.clear();
    m_availableActionsChanged = true;

    if (m_selectedUnits.isEmpty()) {
        return;
    }

    // Not sure what is the actual correct behavior here:
    // If all units are the same type, do we play "their" sound,
    // or do we only play it if there's only one selected unit
#if 1
    if (m_selectedUnits.size() == 1) {
        playSound(m_selectedUnits.first());
    }
#else
    int selectionSound = (*units.begin())->data()->SelectionSound;
    for (const Unit::Ptr &unit : units) {
        if (unit->data()->SelectionSound == -1) {
            continue;
        }

        if (selectionSound == -1) {
            selectionSound = unit->data()->SelectionSound;
            continue;
        }

        if (selectionSound != unit->data()->SelectionSound) {
            selectionSound = -1;
            break;
        }
    }

    if (selectionSound != -1) {
        AudioPlayer::instance().playSound(selectionSound, (*units.begin())->civilization->id());
    }
#endif
}

void UnitManager::startPlaceBuilding(const int unitId, const std::shared_ptr<Player> &player)
{
    if (!player) {
        WARN << "Can't place building without player!";
        return;
    }

    DBG << "starting to place unit" << unitId;
    m_buildingsToPlace.clear();

    UnplacedBuilding toPlace;
    toPlace.unitID = unitId;
    toPlace.data = &player->civilization.unitData(unitId);
    toPlace.isWall = toPlace.data->Class == genie::Unit::Wall;
    DBG << "is wall?" << toPlace.isWall;
    if (unitId == Unit::Farm) { // Farms are very special (shortbus special), so better to just use a special class
        DBG << "placing a farm";
        toPlace.graphic = std::make_shared<FarmRender>(Size(toPlace.data->Size));
    } else {
        toPlace.graphic = std::make_shared<GraphicRender>();
        toPlace.graphic->setSprite(toPlace.data->StandingGraphic.first);
    }

    m_buildingsToPlace.push_back(std::move(toPlace));
    m_state = State::PlacingBuilding;
}

void UnitManager::enqueueProduceUnit(const genie::Unit *unitData, const UnitVector &producers)
{
    if (producers.empty()) {
        WARN << "Handed no producers";
        return;
    }

    Building::Ptr producer = Building::fromUnit(producers[0]);
    if (!producer) {
        WARN << "Invalid producer";
        return;
    }

    if (m_commandSink) {
        m_commandSink->train(producer, unitData->ID);
        return;
    }

    producer->enqueueProduceUnit(unitData);
}

void UnitManager::enqueueResearch(const genie::Tech *techData, const UnitVector &producers)
{
    if (producers.empty()) {
        WARN << "Handed no producers";
        return;
    }

    Building::Ptr producer = Building::fromUnit(producers[0]);
    if (!producer) {
        WARN << "Invalid producer";
        return;
    }

    if (m_commandSink) {
        Player::Ptr owner = producer->player().lock();
        REQUIRE(owner, return);
        m_commandSink->research(producer, owner->civilization.techId(techData));
        return;
    }

    producer->enqueueProduceResearch(techData);
}

UnitVector UnitManager::unitsUnderCursor(const ScreenPos &pos, const CameraPtr &camera) const
{
    struct Candidate {
        Unit::Ptr unit;
        Unit::CursorHit hit;
        float distance; // from the cursor to the middle of it, for the close ones
    };
    std::vector<Candidate> candidates;
    for (const Unit::Ptr &unit : m_units) {
        if (!unit->isVisible) {
            continue;
        }
        const ScreenPos relativePosition = pos - camera->absoluteScreenPos(unit->position());
        const Unit::CursorHit hit = unit->cursorHit(relativePosition);
        if (hit == Unit::CursorHit::None) {
            continue;
        }
        candidates.push_back({unit, hit, unit->renderer().rect().center().distanceTo(relativePosition)});
    }

    const MapPositionSorter inFront;
    std::stable_sort(candidates.begin(), candidates.end(), [&inFront](const Candidate &a, const Candidate &b) {
        if (a.hit != b.hit) {
            return a.hit > b.hit;
        }
        if (a.hit == Unit::CursorHit::Near && a.distance != b.distance) {
            return a.distance < b.distance;
        }
        return inFront(a.unit, b.unit);
    });

    UnitVector units;
    units.reserve(candidates.size());
    for (const Candidate &candidate : candidates) {
        units.push_back(candidate.unit);
    }
    return units;
}

Unit::Ptr UnitManager::unitAt(const ScreenPos &pos, const CameraPtr &camera, const PlayerAlignment alignment) const
{
    Player::Ptr humanPlayer = m_humanPlayer.lock();
    REQUIRE(humanPlayer, return nullptr);

    const auto aligned = [&](const Unit::Ptr &unit) {
        switch(alignment) {
        case Allied:
            return humanPlayer->isAllied(unit->playerId());
        case Enemy:
            return !humanPlayer->isAllied(unit->playerId());
        case NoAlignment:
        default:
            return true;
        }
    };
    for (const Unit::Ptr &unit : unitsUnderCursor(pos, camera)) {
        if (aligned(unit)) {
            return unit;
        }
    }

    std::reverse_iterator<UnitVector::const_iterator> unitIterator;
    for (unitIterator = m_units.rbegin(); unitIterator != m_units.rend(); unitIterator++) {
        Unit::Ptr unit = *unitIterator;
        if (!unit->isVisible) {
            continue;
        }

        switch(alignment) {
        case Allied:
            if (!humanPlayer->isAllied(unit->playerId())) {
                continue;
            }
            break;
        case Enemy:
            if (humanPlayer->isAllied(unit->playerId())) {
                continue;
            }
            break;
        case NoAlignment:
        default:
            break;
        }

        const ScreenPos unitPosition = camera->absoluteScreenPos(unit->position());
        const ScreenRect unitRect = unit->screenRect() + unitPosition;
        if (unitRect.contains(pos)) {
            return unit;
        }
    }

    return nullptr;
}

Unit::Ptr UnitManager::clickedUnitAt(const ScreenPos &pos, const CameraPtr &camera)
{
    Unit::Ptr unit = unitAt(pos, camera, NoAlignment);
    if (!unit) {
        return nullptr;
    }
    const ScreenPos relativePosition = pos - camera->absoluteScreenPos(unit->position());
    if (!unit->containsCursorPos(relativePosition)) {
        return nullptr;
    }
    return unit;
}

void UnitManager::onCursorPositionChanged(const ScreenPos &pos, const CameraPtr &camera)
{
    m_tasksUnderCursor.clear();

    Player::Ptr humanPlayer = m_humanPlayer.lock();
    REQUIRE(humanPlayer, return);

    // The first one under the cursor that the selected units can do something
    // with, the same one a right click goes to
    for (const Unit::Ptr &target : unitsUnderCursor(pos, camera)) {
        if (m_selectedUnits.size() == 1 && m_selectedUnits.contains(target)) {
            continue;
        }

        // TODO: we could/should probably limit ourselves to m_availableActions, but whatever
        // Those of ours that can, the others are left alone by the click
        for (const Unit::Ptr &unit : m_selectedUnits) {
            if (unit->playerId() != humanPlayer->playerId) {
                continue;
            }
            Task task = unit->actions.findTaskWithTarget(target);
            if (!task.isValid()) {
                continue;
            }
            task.target = target;

            // TODO: should we check for multiple tasks and prioritize?
            m_tasksUnderCursor.add(task);
        }
        if (!m_tasksUnderCursor.isEmpty()) {
            return;
        }
    }
}

void UnitManager::moveUnitTo(const Unit::Ptr &unit, const MapPos &targetPos)
{
    unit->actions.setCurrentAction(ActionMove::moveUnitTo(unit, targetPos));
}

void UnitManager::moveUnitsTo(const std::vector<Unit::Ptr> &units, const MapPos &targetPos)
{
    leaveFormations(units);

    std::vector<Unit::Ptr> soldiers;
    std::vector<Unit::Ptr> others;
    for (const Unit::Ptr &unit : units) {
        if (unit && Formation::canJoin(*unit)) {
            soldiers.push_back(unit);
        } else {
            others.push_back(unit);
        }
    }

    if (soldiers.size() >= 2 && m_map) {
        // All in the formation of the first of them
        const Unit::Ptr &first = *std::min_element(soldiers.begin(), soldiers.end(), [](const Unit::Ptr &a, const Unit::Ptr &b) { return a->id < b->id; });
        const FormationType type = first->formation;
        for (const Unit::Ptr &unit : soldiers) {
            unit->formation = type;
        }
        const std::shared_ptr<Formation> formation = Formation::create(type, soldiers, targetPos, m_map);
        if (formation) {
            m_formations.push_back(formation);
        } else {
            others.insert(others.end(), soldiers.begin(), soldiers.end());
        }
    } else {
        others.insert(others.end(), soldiers.begin(), soldiers.end());
    }

    if (!others.empty()) {
        moveLooseUnitsTo(others, targetPos);
    }
}

void UnitManager::setFormation(const std::vector<Unit::Ptr> &units, const FormationType type)
{
    std::vector<Unit::Ptr> soldiers;
    for (const Unit::Ptr &unit : units) {
        if (!unit) {
            continue;
        }
        unit->formation = type;
        if (Formation::canJoin(*unit)) {
            soldiers.push_back(unit);
        }
    }
    if (soldiers.size() < 2 || !m_map) {
        return;
    }

    // Marching somewhere together: on there, in the new formation
    std::shared_ptr<Formation> marching;
    for (const std::shared_ptr<Formation> &formation : m_formations) {
        if (formation->isDone()) {
            continue;
        }
        bool all = true;
        for (const Unit::Ptr &unit : soldiers) {
            if (!formation->contains(*unit)) {
                all = false;
                break;
            }
        }
        if (all) {
            marching = formation;
            break;
        }
    }

    leaveFormations(soldiers);
    std::shared_ptr<Formation> formation;
    if (marching) {
        formation = Formation::create(type, soldiers, marching->target(), m_map, marching->facing());
    } else {
        // Where they are, turned the way most of them look
        MapPos center;
        float x = 0.f, y = 0.f;
        for (const Unit::Ptr &unit : soldiers) {
            center.x += unit->position().x;
            center.y += unit->position().y;
            // The angle is on the screen, back to the map
            const ScreenPos screenDirection(std::cos(unit->angle()), std::sin(unit->angle()));
            const MapPos direction = screenDirection.toMap();
            const float length = std::hypot(direction.x, direction.y);
            if (length > 0.f) {
                x += direction.x / length;
                y += direction.y / length;
            }
        }
        center.x /= soldiers.size();
        center.y /= soldiers.size();
        center.z = m_map->elevationAt(center);
        const float facing = (x != 0.f || y != 0.f) ? std::atan2(y, x) : 0.f;
        formation = Formation::create(type, soldiers, center, m_map, facing);
    }
    if (formation) {
        m_formations.push_back(formation);
    }
}

void UnitManager::leaveFormations(const std::vector<Unit::Ptr> &units)
{
    for (const std::shared_ptr<Formation> &formation : m_formations) {
        for (const Unit::Ptr &unit : units) {
            if (unit) {
                formation->remove(*unit);
            }
        }
    }
}

std::vector<pathfinding::PathTicket> UnitManager::requestGroupFields(const std::vector<Unit::Ptr> &walkers, const MapPos &targetPos, const std::map<int, float> &areaRadius, const Map &map)
{
    // One field for each kind of walker there are enough of
    std::map<std::tuple<int, int, int>, std::vector<size_t>> byWalker;
    for (size_t i = 0; i < walkers.size(); i++) {
        const genie::Unit *data = walkers[i]->data();
        const int clearance = pathfinding::HierarchicalGraph::requiredClearance(data->Size.x * Constants::TILE_SIZE_F, data->Size.y * Constants::TILE_SIZE_F);
        byWalker[std::make_tuple(int(data->TerrainRestriction), clearance, walkers[i]->playerId())].push_back(i);
    }
    std::vector<pathfinding::PathTicket> fields(walkers.size());
    for (const std::pair<const std::tuple<int, int, int>, std::vector<size_t>> &kind : byWalker) {
        if (kind.second.size() < GroupMoveMinimum) {
            continue;
        }

        pathfinding::FlowFieldRequest request;
        request.goal = targetPos;
        const std::map<int, float>::const_iterator radius = areaRadius.find(std::get<0>(kind.first));
        request.goalRadius = radius != areaRadius.end() ? radius->second : 0.f;

        // Around all of them and the target, with room to go around things
        const int areaCells = int(request.goalRadius / pathfinding::CellSize) + 1;
        request.x0 = pathfinding::ObstacleCells::cellOf(targetPos.x) - areaCells;
        request.y0 = pathfinding::ObstacleCells::cellOf(targetPos.y) - areaCells;
        request.x1 = pathfinding::ObstacleCells::cellOf(targetPos.x) + areaCells;
        request.y1 = pathfinding::ObstacleCells::cellOf(targetPos.y) + areaCells;
        for (const size_t i : kind.second) {
            const int x = pathfinding::ObstacleCells::cellOf(walkers[i]->position().x);
            const int y = pathfinding::ObstacleCells::cellOf(walkers[i]->position().y);
            request.x0 = std::min(request.x0, x);
            request.y0 = std::min(request.y0, y);
            request.x1 = std::max(request.x1, x);
            request.y1 = std::max(request.y1, y);
        }
        const int margin = pathfinding::HierarchicalGraph::ClusterCells;
        request.x0 -= margin;
        request.y0 -= margin;
        request.x1 += margin;
        request.y1 += margin;

        const pathfinding::PathTicket ticket = pathfinding::PathfindingService::Inst().requestField(ActionMove::searchRulesFor(*walkers[kind.second[0]], map), request);
        for (const size_t i : kind.second) {
            fields[i] = ticket;
        }
    }

    return fields;
}

void UnitManager::moveLooseUnitsTo(const std::vector<Unit::Ptr> &units, const MapPos &targetPos)
{
    std::vector<Unit::Ptr> walkers;
    for (const Unit::Ptr &unit : units) {
        if (unit && unit->data() && unit->data()->Speed > 0.f) {
            walkers.push_back(unit);
        }
    }
    if (walkers.size() < GroupMoveMinimum || !m_map) {
        for (const Unit::Ptr &unit : units) {
            moveUnitTo(unit, targetPos);
        }
        return;
    }

    // The same however they were picked
    std::sort(walkers.begin(), walkers.end(), [](const Unit::Ptr &a, const Unit::Ptr &b) { return a->id < b->id; });

    const auto radiusOf = [](const Unit &unit) {
        return std::max(unit.data()->Size.x, unit.data()->Size.y) * Constants::TILE_SIZE_F;
    };

    // Spots around the target, for all who walk on the same ground (as far
    // apart as the biggest of them needs)
    std::vector<MapPos> destinations(walkers.size(), targetPos);
    std::map<int, float> areaRadius;
    std::map<int, std::vector<size_t>> byGround;
    for (size_t i = 0; i < walkers.size(); i++) {
        byGround[walkers[i]->data()->TerrainRestriction].push_back(i);
    }
    for (const std::pair<const int, std::vector<size_t>> &ground : byGround) {
        size_t biggest = ground.second[0];
        for (const size_t i : ground.second) {
            if (radiusOf(*walkers[i]) > radiusOf(*walkers[biggest])) {
                biggest = i;
            }
        }
        const pathfinding::SearchRules rules = ActionMove::searchRulesFor(*walkers[biggest], *m_map);
        const float spacing = 2.f * radiusOf(*walkers[biggest]) + 4.f;
        const std::vector<MapPos> spots = pathfinding::formationSpots(rules, targetPos, ground.second.size(), spacing);

        std::vector<MapPos> positions;
        for (const size_t i : ground.second) {
            positions.push_back(walkers[i]->position());
        }
        const std::vector<int> assigned = pathfinding::assignSpots(positions, spots);
        float radius = spacing;
        for (size_t k = 0; k < ground.second.size(); k++) {
            if (assigned[k] < 0) {
                continue;
            }
            MapPos spot = spots[assigned[k]];
            spot.z = m_map->elevationAt(spot);
            destinations[ground.second[k]] = spot;
            radius = std::max(radius, spot.distance(targetPos) + spacing / 2.f);
        }
        areaRadius[ground.first] = radius;
    }

    const std::vector<pathfinding::PathTicket> fields = requestGroupFields(walkers, targetPos, areaRadius, *m_map);

    for (size_t i = 0; i < walkers.size(); i++) {
        const std::shared_ptr<ActionMove> action = ActionMove::moveUnitTo(walkers[i], destinations[i]);
        if (action && fields[i]) {
            action->followField(fields[i]);
        }
        walkers[i]->actions.setCurrentAction(action);
    }
}

void UnitManager::selectAttackTarget()
{
    m_state = State::SelectingAttackTarget;
}

void UnitManager::selectGarrisonTarget()
{
    m_state = State::SelectingGarrisonTarget;
}

int UnitManager::targetBlinkTimeLeft(int unitID) const noexcept
{
    std::unordered_map<int, int>::const_iterator it = m_targetBlinkTimeLeft.find(unitID);
    if (it == m_targetBlinkTimeLeft.end()) {
        return 0;
    }
    return it->second;
}

void UnitManager::placeBuilding(const UnplacedBuilding &building)
{
    if (!building.canPlace) {
        DBG << "Can't place this building";
        return;
    }

    if (m_commandSink) {
        // The server creates the foundation, it shows up in the next snapshot
        m_commandSink->build(ownSelectedUnits(), building.unitID, building.position, building.orientation);
        return;
    }

    Unit::Ptr unit = UnitFactory::Inst().createUnit(building.unitID, m_humanPlayer.lock(), *this);
    Building::Ptr buildingToPlace = Building::fromUnit(unit);

    if (!buildingToPlace) {
        WARN << "Can't place null building";
        return;
    }

    DBG << "placing bulding";

    Player::Ptr humanPlayer = m_humanPlayer.lock();
    if (!humanPlayer) {
        WARN << "human player gone";
        return;
    }

    if (!humanPlayer->canAffordUnit(building.unitID)) {
        WARN << "Player can't afford this";
        return;
    }

    humanPlayer->payForUnit(building.unitID);

    buildingToPlace->isVisible = true;
    add(buildingToPlace, building.position);
    buildingToPlace->setCreationProgress(Config::fastTest() ? buildingToPlace->data()->Creatable.TrainTime : 0);
    DBG << building.orientation;
    if (building.graphic->sprite()) {
        unit->setAngle(building.graphic->sprite()->orientationToAngle(building.orientation));
    } else {
        WARN << "No graphic set for" << buildingToPlace->debugName;
    }
    DBG << unit->angle();

    for (const Unit::Ptr &selectedUnit : m_selectedUnits) {
        if (selectedUnit->playerId() != humanPlayer->playerId) {
            continue;
        }

        Task task;
        for (const Task &potential : selectedUnit->actions.availableActions()) {
            if (potential.data->ActionType == genie::ActionType::Build) {
                task = potential;
                break;
            }
        }
        if (!task.data) {
            continue;
        }

        task.target = buildingToPlace;
        IAction::assignTask(task, selectedUnit, IAction::AssignType::Replace);
    }
}

UnitVector UnitManager::ownSelectedUnits() const
{
    UnitVector units;
    for (const Unit::Ptr &unit : m_selectedUnits) {
        if (unit->playerId() == m_humanPlayerID) {
            units.push_back(unit);
        }
    }
    return units;
}

void UnitManager::playSound(const Unit::Ptr &unit)
{
    const int id = unit->data()->SelectionSound;
    if (id < 0) {
        DBG << "no selection sound for" << unit->debugName;
        return;
    }

    Player::Ptr player = unit->player().lock();
    if (player) {
        AudioPlayer::instance().playSound(id, player->civilization.id());
    } else {
        WARN << "Lost the player";
    }
}
