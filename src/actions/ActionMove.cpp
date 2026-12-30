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

#include "ActionMove.h"

#include <cmath>

#include "core/Logger.h"
#include "core/Utility.h"
#include "mechanics/Unit.h"
#include "mechanics/UnitManager.h"
#include "mechanics/MapTile.h"
#include "mechanics/Map.h"
#include "mechanics/pathfinding/FlowField.h"
#include "mechanics/pathfinding/GridAStar.h"
#include "mechanics/pathfinding/PathfindingService.h"
#include "resource/DataManager.h"

#include <genie/Types.h>
#include <genie/dat/TerrainRestriction.h>
#include <genie/dat/Unit.h>

#include <SFML/System/Clock.hpp>
#include <SFML/System/Time.hpp>

#include <algorithm>
#include <iosfwd>
#include <limits>
#include <queue>
#include <stack>

#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include <math.h>
#include <stdint.h>
#include <stdlib.h>

#if DEBUG_PATHFINDING
std::vector<MapPos> ActionMove::testedPoints;
#endif

// How far (in pixels) from where a search starts other units are obstacles,
// by the time we get further they have moved
static const float SEARCH_UNIT_RANGE = 3 * Constants::TILE_SIZE_F;

/// How close a unit we go to has to be to walk straight at it
static const float CHASE_RANGE = 6 * Constants::TILE_SIZE_F;

// How far (in tiles) a search for a way around something in the way goes
static const int LOCAL_SEARCH_TILES = 3;

// Points a search may expand before giving up: the whole way, or just
// around something in the way
static const size_t GLOBAL_SEARCH_NODES = 60000;
static const size_t LOCAL_SEARCH_NODES = 2000;

// Updates between asking for a path and taking it
static const uint64_t PATH_LATENCY = 2;

// Milliseconds to wait for units in the way to move on before going around
// them, between tries to go around, and before giving up
static const Time UNITS_WAIT_TIME = 300;
static const Time UNITS_RETRY_TIME = 500;
static const Time UNITS_GIVE_UP_TIME = 15000;
// Still in the way after this long: look for a whole new way, seeing them
static const Time UNITS_REPATH_TIME = 1500;

namespace {
// Reused from one search to the next, the arrays are big
thread_local pathfinding::GridAStar s_search;
}

ActionMove::ActionMove(MapPos destination, const Unit::Ptr &unit, const Task &task) :
    IAction(Type::Move, unit, task),
    m_map(unit->map()),
    m_mapColumns(m_map->columnCount()),
    m_mapRows(m_map->rowCount())
{
    m_destination = destination;

    m_terrainMoveMultipliers = std::make_shared<std::vector<float>>(DataManager::Inst().getTerrainRestriction(unit->data()->TerrainRestriction).PassableBuildableDmgMultiplier);
    m_speed = unit->data()->Speed;
    m_halfWidth = unit->data()->Size.x * Constants::TILE_SIZE_F;
    m_halfHeight = unit->data()->Size.y * Constants::TILE_SIZE_F;
    m_playerId = unit->playerId();
}

MapPos ActionMove::findClosestWalkableBorder(const MapPos &start, const MapPos &target, int coarseness) noexcept
{
    std::shared_ptr<Unit> unit = m_unit.lock();
    if (!unit) {
        WARN << "Lost our unit";
        return start;
    }

//    if (minDistance > 0.f && target.distance(start) < minDistance) {
//        const float angleToTarget = start.angleTo(target);
//        DBG << "too close" << minDistance << target.distance(start) << angleToTarget;

//        target.x = start.x + cos(angleToTarget) * minDistance + 0.1;
//        target.y = start.y + sin(angleToTarget) * minDistance + 0.1;

//        if (isPassable(target.x, target.y)) {
//            m_destination = target;
//            DBG << "position away is okay";
//            return target;
//        }
//    }

    const float xSize = unit->data()->Size.x * Constants::TILE_SIZE;
    const float ySize = unit->data()->Size.y * Constants::TILE_SIZE;
    const float radius = std::max(xSize, ySize);
    float clearanceLength = 0.f;

    const int mapColumns = m_map->columnCount();
    const int mapRows = m_map->rowCount();

    const int tileX = target.x / Constants::TILE_SIZE_F;
    const int tileY = target.y / Constants::TILE_SIZE_F;
    for (int dx = tileX-1; dx<=tileX+1; dx++) {
        for (int dy = tileY-1; dy<=tileY+1; dy++) {
            if (IS_UNLIKELY(dx < 0 || dy < 0 || dx >= mapColumns || dy >= mapRows)) {
                continue;
            }
            const std::vector<std::weak_ptr<Entity>> &entities = m_map->entitiesAt(dx, dy);

            if (entities.size() == 0) { // NOLINT
                continue;
            }

            for (const std::weak_ptr<Entity> &entity : entities) {
                Unit::Ptr otherUnit = Unit::fromEntity(entity);
                if (IS_UNLIKELY(!otherUnit)) {
                    continue;
                }

                if (IS_UNLIKELY(otherUnit->id == unit->id)) {
                    continue;
                }

                if (otherUnit->data()->Size.z == 0) {
                    continue;
                }

                if (otherUnit->distanceTo(otherUnit) < 0.1f) {// radius + otherUnit->clearanceSize().width) {
                    const Size targetSize = otherUnit->clearanceSize();
                    const float targetRadius = std::max(targetSize.width, targetSize.height);
                    clearanceLength = std::max(targetRadius + std::max(targetRadius, radius), clearanceLength);
                }
            }
        }
    }

    MapPos newPos = target;
    if (clearanceLength > 0.f) {
        clearanceLength += coarseness;
//        DBG << "Found target unit";
#if DEBUG_PATHFINDING
        testedPoints.push_back(target);
#endif
        const float angleToTarget = start.angleTo(target);

        const float stepSize = M_PI / radius;

        float lowestDistance = std::numeric_limits<float>::max();

        bool left = false;
        for (float angleOffset = 0; angleOffset < M_PI*2.; angleOffset += stepSize) {
            MapPos potential(cos(angleToTarget), sin(angleToTarget));
            if (left) {
                potential.x += cos(angleOffset);
                potential.y += sin(angleOffset);
                left = false;
            } else {
                potential.x -= cos(angleOffset);
                potential.y -= sin(angleOffset);
                left = true;
            }
            potential = potential * clearanceLength + target;
            if (!isPassable(potential.x, potential.y)) {
                continue;
            }

#if DEBUG_PATHFINDING
            testedPoints.push_back(potential);
#endif

            const float distance = start.distance(potential);
            if (distance < lowestDistance) {
                newPos = potential;
                lowestDistance = distance;
            }
        }
    }
    if (isPassable(newPos.x, newPos.y)) {
//        DBG << "Found way around target";
        return newPos;
    }
    // follow a straight line from the target to our location, to find the closest position we can get to
    // standard bresenham, not the prettiest implementation

    const int x0 = std::round(target.x / coarseness) * coarseness;
    const int y0 = std::round(target.y / coarseness) * coarseness;
    const int x1 = std::round(start.x / coarseness) * coarseness;
    const int y1 = std::round(start.y / coarseness) * coarseness;

    int dx = x1 - x0;
    int dy = y1 - y0;

    int u, v;
    int distanceU, distanceV;
    int uincrX, uincrY, vincrX, vincrY;

    if (std::abs(dx) > std::abs(dy)) {
        distanceU = std::abs(dx);
        distanceV = std::abs(dy);
        u = x1;
        v = y1;
        uincrX = 1;
        uincrY = 0;
        vincrX = 0;
        vincrY = 1;
        if (dx < 0) { uincrX = -uincrX; }
        if (dy < 0) { vincrY = -vincrY; }
    } else {
        distanceU = std::abs(dy);
        distanceV = std::abs(dx);
        u = y1;
        v = x1;
        uincrX = 0;
        uincrY = 1;
        vincrX = 1;
        vincrY = 0;
        if (dx < 0) { vincrX = -vincrX; }
        if (dy < 0) { uincrY = -uincrY; }
    }

    const int uend = u + distanceU;
    int d = (2 * distanceV) - distanceU;	    /* Initial value as in Bresenham's */
    const int incrS = coarseness * 2 * distanceV;	/* Δd for straight increments */
    const int incrD = coarseness * 2 *(distanceV - distanceU);	/* Δd for diagonal increments */

    int x = x0, y = y0;

    do {
        if (d < 0) {
            /* choose straight (u direction) */
            d = d + incrS;
        } else {
            /* choose diagonal (u+v direction) */
            d = d + incrD;
            v = v+1;
            x += vincrX;
            y += vincrY;
        }

        u = u+1;
        x += uincrX;
        y += uincrY;

#if DEBUG_PATHFINDING
        testedPoints.push_back(MapPos(x, y));
#endif

        if (isPassable(x, y)) {
            x += uincrX;
            y += uincrY;
            break;
        }
    } while (u <= uend);

    return MapPos(x, y);
}

ActionMove::~ActionMove()
{
    pathfinding::PathfindingService::Inst().cancel(m_pendingPath);
}

IAction::UpdateResult ActionMove::update(Time time) noexcept
{
    const UpdateResult result = step(time);
    if (result == UpdateResult::Completed || result == UpdateResult::Failed) {
        m_finished = true;
        m_failed = result == UpdateResult::Failed;
    }
    return result;
}

float ActionMove::distanceLeft(const MapPos &from) const noexcept
{
    if (m_path.empty()) {
        return util::hypot(m_destination.x - from.x, m_destination.y - from.y);
    }

    // Walked from the back
    float distance = util::hypot(m_path.back().x - from.x, m_path.back().y - from.y);
    for (size_t i = m_path.size() - 1; i > 0; i--) {
        distance += util::hypot(m_path[i - 1].x - m_path[i].x, m_path[i - 1].y - m_path[i].y);
    }
    return distance;
}

void ActionMove::keepBlockersFrom(const ActionMove &other) noexcept
{
    for (const std::pair<std::weak_ptr<Unit>, MapPos> &blocker : other.m_blockers) {
        const Unit::Ptr unit = blocker.first.lock();
        if (!unit || m_blockers.size() >= 128) {
            continue;
        }
        const bool known = std::any_of(m_blockers.begin(), m_blockers.end(), [&unit](const std::pair<std::weak_ptr<Unit>, MapPos> &mine) {
            return mine.first.lock() == unit;
        });
        if (!known) {
            m_blockers.push_back(blocker);
        }
    }
}

void ActionMove::rememberBlockersAround() noexcept
{
    if (const Unit::Ptr unit = m_unit.lock()) {
        rememberBlockers(*unit);
    }
}

IAction::UpdateResult ActionMove::step(Time time) noexcept
{
    m_updateCount++;

    Unit::Ptr unit = m_unit.lock();
    if (!unit) {
        WARN << "My unit got deleted";
        return UpdateResult::Failed;
    }

    // TODO differentiate between max manhattan distance (square obstruction type) and euclidian distance (round obstruction type)
    MapRect targetRect(m_destination, Size(maxDistance + 1, maxDistance + 1));
    MapPos unitPosition = unit->position();

    Unit::Ptr targetUnit = m_targetUnit.lock();
    m_targetId = targetUnit ? targetUnit->id : SIZE_MAX;

    // First update
    if (!m_prevTime) {
        if (unitPosition.distance(m_destination) < 1 || targetRect.contains(unitPosition)) { // just in case
            return UpdateResult::Completed;
        }
        if (targetUnit) {
            m_lastTargetUnitPosition = targetUnit->position();
            m_destination = m_lastTargetUnitPosition;
        }

        m_prevTime = time;
        if (targetUnit && !m_fieldTicket && canChaseDirectly(*unit, *targetUnit)) {
            return UpdateResult::NotUpdated; // no path needed, off we go next update
        }
        if (m_fieldTicket) {
            // The group's field was asked for with the order, it comes in
            // when a path of our own would
            m_waitingForField = true;
            m_pathDueAt = m_updateCount + PATH_LATENCY;
        } else {
            requestPath(false);
        }
        return UpdateResult::NotUpdated;
    }

    if (m_waitingForField) {
        if (m_updateCount < m_pathDueAt) {
            return UpdateResult::NotUpdated;
        }
        m_waitingForField = false;
        m_field = pathfinding::PathfindingService::Inst().takeField(m_fieldTicket);
        m_fieldTicket.reset();
        if (!pathFromField()) {
            requestPath(false);
            return UpdateResult::NotUpdated;
        }
    }

    // The path is searched for while the game goes on, and taken a fixed
    // number of updates later so it plays out the same on any computer
    if (m_pendingPath) {
        if (m_updateCount < m_pathDueAt) {
            if (!m_walkWhileWaiting || m_path.empty()) {
                return UpdateResult::NotUpdated;
            }
        } else if (!collectPath()) {
            return UpdateResult::NotUpdated; // found with outdated obstacles, asked again
        } else if (m_path.empty() && !m_hadPath) {
            return UpdateResult::Failed; // nowhere to go from the start
        }
    }

    if (targetUnit) {
        if (reachGap(*unit, *targetUnit) <= maxDistance + reachSlack(*targetUnit)) {
            return UpdateResult::Completed;
        }

        const Size size = targetUnit->clearanceSize();
        targetRect.width = size.width;
        targetRect.height = size.height;
        targetRect.x -= targetRect.width/2;
        targetRect.y -= targetRect.height/2;

        if (canChaseDirectly(*unit, *targetUnit)) {
            m_lastTargetUnitPosition = targetUnit->position();
            m_destination = m_lastTargetUnitPosition;
            if (!m_chasing || m_path.empty()) {
                pathfinding::PathfindingService::Inst().cancel(m_pendingPath);
                m_pendingPath.reset();
                m_path.assign(1, m_destination);
                m_chasing = true;
            } else {
                // Walked from the back: a way around somebody stays in front
                m_path.front() = m_destination;
            }
            m_targetReached = false;
        } else if (m_chasing) {
            // Something in between now, or it got away: a path again
            m_chasing = false;
            m_lastTargetUnitPosition = targetUnit->position();
            m_destination = m_lastTargetUnitPosition;
            requestPath(true);
            return UpdateResult::NotUpdated;
        } else if ((targetUnit->position()/50).rounded() != (m_lastTargetUnitPosition/50).rounded()) {
            m_lastTargetUnitPosition = targetUnit->position();
            m_destination = m_lastTargetUnitPosition;

            if (std::floor(unitPosition.distance(m_destination)) < 0.1) {// std::max(unit->clearanceSize().width, unit->clearanceSize().height) + 1) {
                return UpdateResult::Completed;
            }

            // Keep following the old path until the new one is in
            requestPath(true);

            return UpdateResult::NotUpdated;
        }
    } else if (maxDistance > 0.f && unit->distanceTo(m_destination) <= maxDistance) {
        return UpdateResult::Completed; // in range of a spot, e. g. attacking the ground
    }

    if (!isPassable(unitPosition.x, unitPosition.y)) {
        WARN << "we got stuck!" << unit->debugName;
        unitPosition = findClosestWalkableBorder(m_destination, unitPosition, 1);
        if (isPassable(unitPosition.x, unitPosition.y)) {
            unitPosition.z = m_map->elevationAt(unitPosition);
            unit->setPosition(unitPosition);
            requestPath(false);
            m_prevTime = time;
            return UpdateResult::Updated;
        }

        return UpdateResult::Failed;
    }

//    if (targetUnit) { // check if it moved
//        const double targetMovedDistance = m_lastTargetPosition.distance(targetUnit->position());
//        m_lastTargetUnitPosition = targetUnit->position();
//        m_destination = m_lastTargetUnitPosition;
//        if (targetMovedDistance > 1) {  // chosen by dice roll
//            DBG << "Unit moved, repathing";
//            updatePath();
//        }
//    }

    if (m_targetReached) {
        return UpdateResult::Completed;
    }

    if (m_path.size() == 0) { // NOLINT
        m_targetReached = true;

        if (unitPosition.distance(m_destination) < 1 || targetRect.contains(unitPosition)) {
            if (isPassable(m_destination.x, m_destination.y)) {
                m_destination.z = m_map->elevationAt(m_destination);


                unit->setPosition(m_destination);
                return UpdateResult::Completed;
            }
        }

        WARN << "failed to reach target" << unit->debugName;
        return UpdateResult::Failed;
    }

    float elapsed = time - m_prevTime;
    float movement = elapsed * std::min(m_speed, m_speedLimit) * Constants::SPEED_TO_MAP_UNITS_PER_MS;
    if (m_chasing && targetUnit) {
        // Straight at it: stop where it is in reach, not on top of it
        movement = std::min(movement, std::max(reachGap(*unit, *targetUnit) - maxDistance, 0.f) + 1.f);
    }


    float distanceLeft = util::hypot(m_path.back().x - unitPosition.x, m_path.back().y - unitPosition.y);
    while (movement > distanceLeft && m_path.size() > 0 && isPassable(m_path.back().x, m_path.back().y)) {
        movement -= distanceLeft;
        unitPosition = m_path.back();
        unitPosition.z = m_map->elevationAt(unitPosition);
        m_path.pop_back();
        if (m_path.size() == 0) { // NOLINT
            break;
        }
        distanceLeft = util::hypot(m_path.back().x - unitPosition.x, m_path.back().y - unitPosition.y);
    }

    if (m_path.size() == 0) { // NOLINT
        m_targetReached = true;
        if (!isPassable(unitPosition.x, unitPosition.y)) {
            WARN << "path empty after loop, complete, distance left:" << unitPosition.distance(m_destination) << unit->debugName;
            return UpdateResult::Failed;
        }

        m_prevTime = time;
        unitPosition.z = m_map->elevationAt(unitPosition);
        unit->setPosition(unitPosition);
        return UpdateResult::Completed;
    }

    MapPos nextPos = m_path.back();

    // Somebody standing on a corner of the path: the search doesn't see
    // units, so asking again would give the same corner. Walk on (the way
    // around them is found when we bump into them), and close to the corner
    // is as good as on it. Somebody walking is gone soon, and on the group's
    // field asking again starts from where we are, so then we do ask again
    bool waypointTakenByUnits = false;
    while (!m_pathFromField && m_path.size() > 1 && !isPassable(nextPos.x, nextPos.y) && isPassableUncached(nextPos.x, nextPos.y, false) && takenByStandingUnit(nextPos)) {
        const float closeEnough = waypointSlack() * float(M_SQRT2);
        if (util::hypot(nextPos.x - unitPosition.x, nextPos.y - unitPosition.y) > closeEnough) {
            waypointTakenByUnits = true;
            break;
        }
        m_path.pop_back();
        nextPos = m_path.back();
    }

    if (!waypointTakenByUnits && !isPassable(nextPos.x, nextPos.y)) {
//        DBG << "next waypoint inaccessible, repathing" << unit->debugName;

        if (m_destination.rounded() == unit->position().rounded() || targetRect.contains(unit->position())) {
            DBG << "already in place";
            unitPosition.z = m_map->elevationAt(unitPosition);
            unit->setPosition(m_destination);
            return UpdateResult::Completed;
        }

        if (!isPassable(unitPosition.x, unitPosition.y)) {
            WARN << "ended up in unpassable land";
            return UpdateResult::Failed;
        }

        // The old path is no good any more, wait for the new one
        requestPath(false);

        m_prevTime = time;
        unitPosition.z = m_map->elevationAt(unitPosition);
        unit->setPosition(unitPosition);
        return UpdateResult::NotUpdated;
    }


    MapPos newPos = unitPosition;

    const float direction = std::atan2(nextPos.y - unitPosition.y, nextPos.x - unitPosition.x);
    if (util::hypot(nextPos.x - newPos.x, nextPos.y - newPos.y) < movement) {
        newPos = nextPos;
    } else {
        newPos.x += std::cos(direction) * movement;
        newPos.y += std::sin(direction) * movement;
    }

    // Blocked: slide along the obstacle, moving only along x or only along y
    // towards the waypoint (moving sideways instead makes the unit go back
    // and forth forever at corners)
    if (!isPassable(newPos.x, newPos.y)) {
        const float stepX = std::clamp(nextPos.x - unitPosition.x, -movement, movement);
        const float stepY = std::clamp(nextPos.y - unitPosition.y, -movement, movement);
        const MapPos alongX(unitPosition.x + stepX, unitPosition.y, unitPosition.z);
        const MapPos alongY(unitPosition.x, unitPosition.y + stepY, unitPosition.z);
        const bool canX = std::abs(stepX) > 0.01f && isPassable(alongX.x, alongX.y);
        const bool canY = std::abs(stepY) > 0.01f && isPassable(alongY.x, alongY.y);
        if (canX && (!canY || std::abs(stepX) >= std::abs(stepY))) {
            DBG << "Slide along x";
            newPos = alongX;
        } else if (canY) {
            DBG << "Slide along y";
            newPos = alongY;
        }
    }

    if (!isPassable(newPos.x, newPos.y)) {
        if (!isPassable(m_destination.x, m_destination.y)) {
            DBG << "destination isn't passable, trying again next round";
            return UpdateResult::NotUpdated;
        }
        if (unitPosition.distance(m_destination) < 1) {
            DBG << "can't move forward, but close enough to destination" << distanceLeft;
            m_destination.z = m_map->elevationAt(m_destination);
            unit->setPosition(m_destination);
            return UpdateResult::Completed;
        }
        DBG << "can't move forward and too far from the destination" << distanceLeft << "finding intermediat path for" << unit->debugName;
        DBG << unitPosition << newPos << movement;

        DBG << "can't move forward, finding intermediat path for" << unit->debugName;

        // Walking units move on: give them a moment before going around,
        // and don't look for a way around them all the time
        const bool blockedByUnits = isPassableUncached(newPos.x, newPos.y, false);
        if (blockedByUnits) {
            if (!m_blockedSince) {
                m_blockedSince = time;
            }
            if (time - m_blockedSince < UNITS_WAIT_TIME || time - m_lastWayAround < UNITS_RETRY_TIME) {
                m_prevTime = time;
                return UpdateResult::NotUpdated;
            }
            m_lastWayAround = time;
        }

        std::vector<MapPos> partial = findPath(unitPosition, nextPos, true);
        if (partial.size() < 1 && blockedByUnits && time - m_blockedSince < UNITS_GIVE_UP_TIME) {
            m_prevTime = time;
            // They aren't going anywhere (stopped there, or a whole group in
            // the way): around them, on our own (the group's field doesn't
            // know about them)
            if (time - m_blockedSince >= UNITS_REPATH_TIME && time - m_lastRepathForUnits >= UNITS_REPATH_TIME) {
                m_lastRepathForUnits = time;
                rememberBlockers(*unit);
                m_field.reset();
                m_pathFromField = false;
                requestPath(false);
            }
            return UpdateResult::NotUpdated;
        }
        if (partial.size() < 1) {
            WARN << "failed to find intermediary path";
            m_targetReached = true;
            m_prevTime = time;

            if (!isPassable(unitPosition.x, unitPosition.y)) {
                WARN << "ended up in unpassable land";
                return UpdateResult::Failed;
            }
            unitPosition.z = m_map->elevationAt(unitPosition);
            unit->setPosition(unitPosition);
            return UpdateResult::Failed;
        } else {
            DBG << "found intermediary from" << unitPosition << "to" << nextPos;
            // The path is walked from the back; the partial path is too, and
            // its first point is usually nextPos, which is already the current back
            if (partial.front() == nextPos) {
                m_path.insert(m_path.end(), ++partial.begin(), partial.end());
            } else {
                m_path.insert(m_path.end(), partial.begin(), partial.end());
            }

            m_prevTime = time;

            if (!isPassable(unitPosition.x, unitPosition.y)) {
                WARN << "ended up in unpassable land";
                return UpdateResult::Failed;
            }
            unitPosition.z = m_map->elevationAt(unitPosition);
            unit->setPosition(unitPosition);
            return UpdateResult::Updated;
        }
    }


    // Facing where we are walking to: the waypoint, not the step, so sliding
    // along something doesn't turn us sideways, and not when right on top of
    // it (the direction jumps around there)
    if (util::hypot(nextPos.x - unitPosition.x, nextPos.y - unitPosition.y) > 2.f) {
        MapPos facing = nextPos;
        facing.z = m_map->elevationAt(facing);
        MapPos from = unitPosition;
        from.z = m_map->elevationAt(from);
        unit->setAngle(from.toScreen().angleTo(facing.toScreen()));
    }
    newPos.z = m_map->elevationAt(newPos);

    if (!isPassable(newPos.x, newPos.y)) {
        WARN << "ended up in unpassable land";
        return UpdateResult::Failed;
    }
    unit->setPosition(newPos);
    m_blockedSince = 0;

    m_prevTime = time;

    // Caught up with it: done now, by the next update it has walked on
    if (m_chasing && targetUnit && reachGap(*unit, *targetUnit) <= maxDistance + reachSlack(*targetUnit)) {
        return UpdateResult::Completed;
    }

    return UpdateResult::Updated;
}

std::shared_ptr<ActionMove> ActionMove::moveUnitTo(const UnitPtr &unit, const Task &task) noexcept
{
    if (!unit->data()->Speed) {
        DBG << "Handed unit that can't move" << unit->debugName;
        return nullptr;
    }


    Unit::Ptr targetUnit = task.target.lock();
    if (!targetUnit) {
        WARN << "Asked to move to unit, but no unit passed";
        return nullptr;
    }

    std::shared_ptr<ActionMove> action (new ActionMove(targetUnit->position(), unit, task));
    action->m_targetUnit = targetUnit;

    return action;
}

std::shared_ptr<ActionMove> ActionMove::moveUnitTo(const Unit::Ptr &unit, MapPos destination, const Task &task) noexcept
{
    if (!unit->data()->Speed) {
        DBG << "Handed unit that can't move" << unit->debugName;
        return nullptr;
    }


    std::shared_ptr<ActionMove> action (new ActionMove(destination, unit, task));
    action->m_targetUnit = task.target;

    return action;
}

std::shared_ptr<ActionMove> ActionMove::moveUnitTo(const Unit::Ptr &unit, MapPos destination) noexcept
{
    static genie::Task defaultGenieMoveTask;
    defaultGenieMoveTask.ActionType = genie::ActionType::MoveTo;

    return moveUnitTo(unit, destination, Task(&defaultGenieMoveTask, -1));
}

std::shared_ptr<ActionMove> ActionMove::moveUnitTo(const Unit::Ptr &unit, const Unit::Ptr &targetUnit) noexcept
{
    static genie::Task defaultGenieMoveTask;
    defaultGenieMoveTask.ActionType = genie::ActionType::MoveTo;

    Task moveTask(&defaultGenieMoveTask, -1);
    moveTask.target = targetUnit;

    return moveUnitTo(unit, moveTask);
}



pathfinding::SearchRules ActionMove::searchRules(const Unit::Ptr &unit, const MapPos &around) const noexcept
{
    pathfinding::SearchRules rules;
    rules.map = m_map->pathfindingSnapshot();
    // Loaded once with the data and never changed, fine to keep a pointer to
    rules.terrainMultipliers = m_terrainMoveMultipliers;
    rules.halfWidth = m_halfWidth;
    rules.halfHeight = m_halfHeight;
    rules.playerId = m_playerId;

    // The walking units close by, except us and who we are going to
    const Unit::Ptr targetUnit = m_targetUnit.lock();
    std::unordered_set<size_t> seen;
    const int tileX0 = std::max(int((around.x - SEARCH_UNIT_RANGE) / Constants::TILE_SIZE_F), 0);
    const int tileY0 = std::max(int((around.y - SEARCH_UNIT_RANGE) / Constants::TILE_SIZE_F), 0);
    const int tileX1 = std::min(int((around.x + SEARCH_UNIT_RANGE) / Constants::TILE_SIZE_F), m_mapColumns - 1);
    const int tileY1 = std::min(int((around.y + SEARCH_UNIT_RANGE) / Constants::TILE_SIZE_F), m_mapRows - 1);
    for (int tileY = tileY0; tileY <= tileY1; tileY++) {
        for (int tileX = tileX0; tileX <= tileX1; tileX++) {
            for (const std::weak_ptr<Entity> &entity : m_map->entitiesAt(tileX, tileY)) {
                const Unit::Ptr other = Unit::fromEntity(entity);
                if (!other || other->id == unit->id || (targetUnit && other->id == targetUnit->id)) {
                    continue;
                }
                if (!blocksWalking(*other) || isWalkingTeammate(*other)) {
                    continue;
                }
                const Size size = other->clearanceSize();
                rules.units.push_back({other->position().x, other->position().y, std::max(size.width, size.height)});
                seen.insert(other->id);
            }
        }
    }

    // And the ones that blocked us before, if they are still there
    for (const std::pair<std::weak_ptr<Unit>, MapPos> &blocker : m_blockers) {
        const Unit::Ptr other = blocker.first.lock();
        if (!other || seen.count(other->id) || other->position().distance(blocker.second) > 1.f) {
            continue;
        }
        const Size size = other->clearanceSize();
        rules.units.push_back({other->position().x, other->position().y, std::max(size.width, size.height)});
    }
    return rules;
}

void ActionMove::rememberBlockers(const Unit &unit) noexcept
{
    // Forget the ones that moved on
    m_blockers.erase(std::remove_if(m_blockers.begin(), m_blockers.end(), [](const std::pair<std::weak_ptr<Unit>, MapPos> &blocker) {
        const Unit::Ptr other = blocker.first.lock();
        return !other || other->position().distance(blocker.second) > 1.f;
    }), m_blockers.end());

    const Unit::Ptr targetUnit = m_targetUnit.lock();
    const MapPos around = unit.position();
    const int range = 2;
    const int tileX = int(around.x / Constants::TILE_SIZE_F);
    const int tileY = int(around.y / Constants::TILE_SIZE_F);
    for (int y = std::max(tileY - range, 0); y <= std::min(tileY + range, m_mapRows - 1); y++) {
        for (int x = std::max(tileX - range, 0); x <= std::min(tileX + range, m_mapColumns - 1); x++) {
            for (const std::weak_ptr<Entity> &entity : m_map->entitiesAt(x, y)) {
                const Unit::Ptr other = Unit::fromEntity(entity);
                if (!other || other->id == unit.id || (targetUnit && other->id == targetUnit->id) || !blocksWalking(*other) || isWalkingTeammate(*other)) {
                    continue;
                }
                const bool known = std::any_of(m_blockers.begin(), m_blockers.end(), [&other](const std::pair<std::weak_ptr<Unit>, MapPos> &blocker) {
                    return blocker.first.lock() == other;
                });
                if (!known && m_blockers.size() < 128) {
                    m_blockers.emplace_back(other, other->position());
                }
            }
        }
    }
}

bool ActionMove::isWalkingTeammate(const Unit &other) const noexcept
{
    if (!m_group) {
        return false;
    }
    const std::shared_ptr<ActionMove> move = std::dynamic_pointer_cast<ActionMove>(other.actions.currentAction());
    // Not the ones about to stop where they are going
    return move && move->m_group == m_group && move->distanceLeft(other.position()) > 2.f * Constants::TILE_SIZE_F;
}

bool ActionMove::blocksWalking(const Unit &other) noexcept
{
    const genie::Unit *data = other.data();
    if (!data || data->Size.z == 0 || other.wasKilled()) {
        return false;
    }
    switch (data->ObstructionType) {
    case genie::Unit::PassableObstruction:
    case genie::Unit::PassableObstruction2:
    case genie::Unit::PassableNoOutlineObstruction:
    case genie::Unit::BuildingObstruction: // these are in the grid
    case genie::Unit::MountainObstruction:
        return false;
    default:
        return true;
    }
}

bool ActionMove::takenByStandingUnit(const MapPos &pos) noexcept
{
    const Unit::Ptr unit = m_unit.lock();
    REQUIRE(unit, return false);
    const float ownRadius = std::max(m_halfWidth, m_halfHeight);
    const int tileX = int(pos.x / Constants::TILE_SIZE_F);
    const int tileY = int(pos.y / Constants::TILE_SIZE_F);
    bool taken = false;
    for (int y = std::max(tileY - 1, 0); y <= std::min(tileY + 1, m_mapRows - 1); y++) {
        for (int x = std::max(tileX - 1, 0); x <= std::min(tileX + 1, m_mapColumns - 1); x++) {
            for (const std::weak_ptr<Entity> &entity : m_map->entitiesAt(x, y)) {
                const Unit::Ptr other = Unit::fromEntity(entity);
                if (!other || other->id == unit->id || !blocksWalking(*other)) {
                    continue;
                }
                // The same as isPassableUncached()
                const Size otherSize = other->clearanceSize();
                const float clearance = std::max(ownRadius, std::max(otherSize.width, otherSize.height));
                if (util::hypot(pos.x - other->position().x, pos.y - other->position().y) >= clearance) {
                    continue;
                }
                const std::shared_ptr<IAction> action = other->actions.currentAction();
                if (action && action->type == IAction::Type::Move) {
                    return false;
                }
                taken = true;
            }
        }
    }
    return taken;
}

float ActionMove::waypointSlack() const noexcept
{
    return std::max(m_halfWidth, m_halfHeight) + 2.f * pathfinding::CellSize;
}

pathfinding::SearchRequest ActionMove::searchRequest(const MapPos &start, const MapPos &end, const bool local) const noexcept
{
    pathfinding::SearchRequest request;
    request.start = start;
    request.goal = end;
    // Where we can stop: how close we have to get, and the size of a target unit
    request.goalHalfWidth = maxDistance;
    request.goalHalfHeight = maxDistance;
    const Unit::Ptr targetUnit = m_targetUnit.lock();
    if (targetUnit) {
        const Size size = targetUnit->clearanceSize();
        request.goalHalfWidth += size.width;
        request.goalHalfHeight += size.height;
    }
    // Walls and buildings: we can only get as close as touching them, and
    // the gap is to their sides (see reachGap())
    const float slack = targetUnit ? reachSlack(*targetUnit) : 0.f;
    if (slack > 0.f) {
        request.goalHalfWidth += m_halfWidth + slack;
        request.goalHalfHeight += m_halfHeight + slack;
    } else if (maxDistance > 0.f) {
        // Units and spots on the ground: the range is a distance, so a
        // circle; the corners of the square are further away
        request.goalRadius = std::min(request.goalHalfWidth, request.goalHalfHeight);
    }

    // A way around something on the way to a point of the path has to get
    // to that point, or right next to it; only the end, where we are going,
    // can be anywhere in range
    if (end != m_destination) {
        request.goalHalfWidth = request.goalHalfHeight = waypointSlack();
        request.goalRadius = 0.f;
    }

    if (local) {
        // Just around what is in the way, and only if we get there
        const int range = LOCAL_SEARCH_TILES * pathfinding::CellsPerTile;
        const int cellX = pathfinding::ObstacleCells::cellOf(start.x);
        const int cellY = pathfinding::ObstacleCells::cellOf(start.y);
        request.windowX0 = cellX - range;
        request.windowY0 = cellY - range;
        request.windowX1 = cellX + range;
        request.windowY1 = cellY + range;
        request.maxNodes = LOCAL_SEARCH_NODES;
        request.closestIfUnreachable = false;
    } else {
        request.maxNodes = GLOBAL_SEARCH_NODES;
    }
    return request;
}

std::vector<MapPos> ActionMove::toWalkingOrder(const pathfinding::SearchResult &result, const MapPos &start, const MapPos &end, const bool local) noexcept
{
    if (!result.reachedGoal) {
        if (local || result.waypoints.empty()) {
            DBG << "Failed to find path from" << start << "to" << end;
            return {};
        }
        DBG << "Can't get to" << end << ", going as close as we can";
    }

    // We walk from the back
    return std::vector<MapPos>(result.waypoints.rbegin(), result.waypoints.rend());
}

std::vector<MapPos> ActionMove::findPath(const MapPos &start, const MapPos &end, const bool local) noexcept
{
#if DEBUG_PATHFINDING
    testedPoints.clear();
#endif
    if (start == end) {
        return {};
    }

    const Unit::Ptr unit = m_unit.lock();
    if (!unit) {
        return {};
    }

    sf::Clock clock;
    const pathfinding::SearchResult result = s_search.find(searchRules(unit, start), searchRequest(start, end, local));
    const int32_t elapsed = clock.getElapsedTime().asMilliseconds();
    if (elapsed > 10) {
        DBG << "expanded" << result.expanded << "points in" << elapsed << "ms";
    }

    return toWalkingOrder(result, start, end, local);
}

void ActionMove::requestPath(const bool walkWhileWaiting) noexcept
{
    pathfinding::PathfindingService &service = pathfinding::PathfindingService::Inst();
    service.cancel(m_pendingPath);
    m_pendingPath.reset();

    std::shared_ptr<Unit> unit = m_unit.lock();
    if (!unit) {
        WARN << "Lost our unit";
        m_path.clear();
        return;
    }

    if (!isPassable(m_destination.x, m_destination.y)) {
        m_destination = findClosestWalkableBorder(unit->position(), m_destination, pathfinding::CellSize);
    }

    // Still on the group's field: no need to search
    if (m_field && pathFromField()) {
        return;
    }
    m_pathFromField = false;

    m_pendingStart = unit->position();
    pathfinding::SearchRules rules = searchRules(unit, m_pendingStart);
    m_pendingVersion = rules.map.cells->version();
    m_pendingPath = service.request(std::move(rules), searchRequest(m_pendingStart, m_destination, false));
    m_pathDueAt = m_updateCount + PATH_LATENCY;
    m_walkWhileWaiting = walkWhileWaiting;
    if (!walkWhileWaiting) {
        m_path.clear();
    }
}

void ActionMove::followField(const std::shared_ptr<pathfinding::PathJob> &fieldTicket) noexcept
{
    m_fieldTicket = fieldTicket;
}

pathfinding::SearchRules ActionMove::searchRulesFor(const Unit &unit, const Map &map) noexcept
{
    pathfinding::SearchRules rules;
    rules.map = map.pathfindingSnapshot();
    rules.terrainMultipliers = std::make_shared<std::vector<float>>(DataManager::Inst().getTerrainRestriction(unit.data()->TerrainRestriction).PassableBuildableDmgMultiplier);
    rules.halfWidth = unit.data()->Size.x * Constants::TILE_SIZE_F;
    rules.halfHeight = unit.data()->Size.y * Constants::TILE_SIZE_F;
    rules.playerId = unit.playerId();
    return rules;
}

float ActionMove::reachGap(const Unit &unit, const Unit &target) noexcept
{
    const float halfWidth = unit.data()->Size.x * Constants::TILE_SIZE_F;
    const float halfHeight = unit.data()->Size.y * Constants::TILE_SIZE_F;
    pathfinding::Footprint footprint;
    if (!pathfinding::PassabilityGrid::footprintOf(target, footprint)) {
        // Same as Unit::distanceTo()
        const Size targetSize = target.clearanceSize();
        return unit.position().distance(target.position()) - std::max(halfWidth, halfHeight) - std::max(targetSize.width, targetSize.height);
    }
    const float gapX = std::abs(unit.position().x - footprint.x) - footprint.halfWidth - halfWidth;
    const float gapY = std::abs(unit.position().y - footprint.y) - footprint.halfHeight - halfHeight;
    return std::max(std::max(gapX, gapY), 0.f);
}

bool ActionMove::canChaseDirectly(const Unit &unit, const Unit &target) const noexcept
{
    if (m_pathFromField || unit.position().distance(target.position()) > CHASE_RANGE) {
        return false;
    }
    // Buildings and walls are in the grid: those we go around
    pathfinding::Footprint footprint;
    if (pathfinding::PassabilityGrid::footprintOf(target, footprint)) {
        return false;
    }
    // The other units are dealt with on the way
    pathfinding::SearchRules rules;
    rules.map = m_map->pathfindingSnapshot();
    rules.terrainMultipliers = m_terrainMoveMultipliers;
    rules.halfWidth = m_halfWidth;
    rules.halfHeight = m_halfHeight;
    rules.playerId = m_playerId;
    return rules.lineClear(unit.position(), target.position());
}

float ActionMove::reachSlack(const Unit &target) noexcept
{
    pathfinding::Footprint footprint;
    return pathfinding::PassabilityGrid::footprintOf(target, footprint) ? float(pathfinding::CellSize) : 0.f;
}

bool ActionMove::pathFromField() noexcept
{
    const Unit::Ptr unit = m_unit.lock();
    if (!m_field || !unit) {
        return false;
    }

    // The others in the group are walking too, the field doesn't see them
    // and neither do we (they are gone by the time we get there)
    pathfinding::SearchRules rules = searchRules(unit, unit->position());
    rules.units.clear();
    const MapPos position = unit->position();

    std::vector<MapPos> points;
    bool ok = m_field->pathFrom(rules, position, points);

    // From where the field ends to our own spot
    if (ok) {
        const MapPos &end = points.empty() ? position : points.back();
        if (end.distance(m_destination) > 0.5f) {
            if (rules.lineClear(end, m_destination)) {
                // No need to go to where the field ends if we see our spot
                // from before it
                if (!points.empty() && rules.lineClear(points.size() > 1 ? points[points.size() - 2] : position, m_destination)) {
                    points.pop_back();
                }
                points.push_back(m_destination);
            } else {
                ok = false;
            }
        }
    }

    // Something solid came or went since the field was made
    if (ok && m_field->version() != rules.map.cells->version()) {
        MapPos previous = position;
        for (const MapPos &point : points) {
            if (!rules.lineClear(previous, point)) {
                ok = false;
                break;
            }
            previous = point;
        }
    }

    if (!ok) {
        // On our own from here
        m_field.reset();
        m_pathFromField = false;
        return false;
    }

    // To our own spot too, along the directions we are drawn in
    points = pathfinding::GridAStar::alignToDirections(rules, position, points);
    m_path.assign(points.rbegin(), points.rend());
    m_hadPath = true;
    m_pathFromField = true;
    return true;
}

bool ActionMove::collectPath() noexcept
{
    const pathfinding::SearchResult result = pathfinding::PathfindingService::Inst().take(m_pendingPath);
    m_pendingPath.reset();

    std::vector<MapPos> path = toWalkingOrder(result, m_pendingStart, m_destination, false);

    const Unit::Ptr unit = m_unit.lock();
    if (!unit) {
        m_path.clear();
        return true;
    }

    // Something solid came or went since we asked: make sure we can still
    // walk it (things going away never break a path, but we can't tell)
    const pathfinding::SearchRules nearby = searchRules(unit, unit->position());
    pathfinding::SearchRules rules = nearby;
    rules.units.clear();
    if (!path.empty() && rules.map.cells->version() != m_pendingVersion) {
        MapPos previous = m_pendingStart;
        for (std::vector<MapPos>::const_reverse_iterator it = path.rbegin(); it != path.rend(); ++it) {
            if (!rules.lineClear(previous, *it)) {
                DBG << "path got blocked while searching, again";
                requestPath(false);
                return false;
            }
            previous = *it;
        }
    }

    // We may have walked on while waiting, don't go back for the first points
    // (unless the way there is around the units next to us)
    // (only if we did walk: the corners of the path are there to keep us
    // along the directions we are drawn in, see alignToDirections())
    bool skipped = false;
    while (path.size() > 1 && unit->position() != m_pendingStart && nearby.lineClear(unit->position(), path[path.size() - 2])) {
        path.pop_back();
        skipped = true;
    }
    // Straight from here to there now, along the directions we are drawn in
    if (skipped) {
        const std::vector<MapPos> firstStretch = pathfinding::GridAStar::alignToDirections(nearby, unit->position(), {path.back()});
        if (firstStretch.size() > 1) {
            path.push_back(firstStretch.front());
        }
    }

    m_path = std::move(path);
    m_hadPath = m_hadPath || !m_path.empty();
    return true;
}

bool ActionMove::isPassable(const float x, const float y) noexcept
{
    if (IS_UNLIKELY(x < 0 || y < 0)) {
        return false;
    }

    const int tileX = int(x / Constants::TILE_SIZE_F);
    const int tileY = int(y / Constants::TILE_SIZE_F);
    if (IS_UNLIKELY(tileX >= m_mapColumns || tileY >= m_mapRows)) {
        return false;
    }

    return isPassableUncached(x, y, true);
}

bool ActionMove::isPassableUncached(const float x, const float y, const bool seeUnits) noexcept
{
    const int mapColumns = m_mapColumns;
    const int mapRows = m_mapRows;

    const int tileX = int(x / Constants::TILE_SIZE_F);
    const int tileY = int(y / Constants::TILE_SIZE_F);

    const MapTile &tile = m_map->getTileAt(tileX, tileY);
    if (tile.terrainId >= m_terrainMoveMultipliers->size() || (*m_terrainMoveMultipliers)[tile.terrainId] == 0) {
        return false;
    }

    // Buildings, trees, mines and cliffs
    const pathfinding::PassabilityGrid &grid = m_map->passability();
    if (!grid.fits(x, y, m_halfWidth, m_halfHeight)) {
        return false;
    }
    if (grid.blockedByGate(x, y, m_halfWidth, m_halfHeight, m_playerId)) {
        return false;
    }

    if (!seeUnits) {
        return true;
    }

    // Other units, only registered on the tile of their center, so the
    // ones that can touch us are on the tiles around
    const Unit::Ptr unit = m_unit.lock();
    REQUIRE(unit, return false);
    const float z = m_map->elevationAt(MapPos(x, y));
    const float ownRadius = std::max(m_halfWidth, m_halfHeight);

    for (int dx = tileX-1; dx<=tileX+1; dx++) {
        for (int dy = tileY-1; dy<=tileY+1; dy++) {
            if (IS_UNLIKELY(dx < 0 || dy < 0 || dx >= mapColumns || dy >= mapRows)) {
                continue;
            }
            const std::vector<std::weak_ptr<Entity>> &entities = m_map->entitiesAt(dx, dy);

            for (size_t i=0; i<entities.size(); i++) {
                const Unit::Ptr otherUnit = Unit::fromEntity(entities[i]);
                if (IS_UNLIKELY(!otherUnit)) {
                    continue;
                }

                if (IS_UNLIKELY(otherUnit->id == unit->id || otherUnit->id == m_targetId)) {
                    continue;
                }

                if (!blocksWalking(*otherUnit)) {
                    continue;
                }

                const MapPos &otherPos = otherUnit->position();
                const float centreDistance = util::hypot(x - otherPos.x, y - otherPos.y, z - otherPos.z);
                const Size otherSize = otherUnit->clearanceSize();
                const float clearance = std::max(ownRadius, std::max(otherSize.width, otherSize.height));
                if (centreDistance < clearance) {
                    return false;
                }
            }
        }
    }

    return true;
}
