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

#pragma once

#include <limits>

#include "actions/IAction.h"

#include "core/Constants.h"

#include <cstdint>
#include <memory>
#include <vector>

#define DEBUG_PATHFINDING 0

struct Unit;
using UnitPtr = std::shared_ptr<Unit>;
class Map;
using MapPtr = std::shared_ptr<Map>;

namespace pathfinding {
struct SearchRules;
struct SearchRequest;
struct SearchResult;
class PathJob;
class FlowField;
}

class ActionMove : public IAction
{
public:
    float maxDistance = 0.f;
//    float minDistance = 0.f; // TODO: avoid a roundtrip into actionattack if target moves

#if DEBUG_PATHFINDING
    static std::vector<MapPos> testedPoints;
#endif
    ~ActionMove() override;

    UpdateResult update(Time time) noexcept override;

    static std::shared_ptr<ActionMove> moveUnitTo(const UnitPtr &unit, MapPos destination, const Task &task) noexcept;
    static std::shared_ptr<ActionMove> moveUnitTo(const UnitPtr &unit, MapPos destination) noexcept;
    static std::shared_ptr<ActionMove> moveUnitTo(const UnitPtr &unit, const UnitPtr &targetUnit) noexcept;
    static std::shared_ptr<ActionMove> moveUnitTo(const UnitPtr &unit, const Task &task) noexcept;
    const std::vector<MapPos> &path() const noexcept { return m_path; }
    const MapPos &destination() const noexcept { return m_destination; }

    /// Walks no faster than this (in the data's speed units), e. g. to keep
    /// up with the slowest of a formation; the unit's own speed still caps it
    void setSpeedLimit(const float speed) noexcept { m_speedLimit = speed; }
    float speedLimit() const noexcept { return m_speedLimit; }

    /// Whether it is over, it got there or it gave up (see failed())
    bool finished() const noexcept { return m_finished; }
    bool failed() const noexcept { return m_failed; }

    /// How far there is still to walk from the position, along the path we
    /// have (straight there while there is none yet)
    float distanceLeft(const MapPos &from) const noexcept;

    /// Keeps out of the ones that stood in the way of another walk too (as
    /// long as they stay there), e. g. for a new walk after that one got stuck
    void keepBlockersFrom(const ActionMove &other) noexcept;
    /// The ones standing around the unit now are in the way
    void rememberBlockersAround() noexcept;

    /// Walking with a group (e. g. a formation): the others of it walking
    /// too go the same way, so a way isn't looked for around them (they
    /// are still bumped into), unless they are about to stop
    void setGroup(const void *group) noexcept { m_group = group; }
    const void *group() const noexcept { return m_group; }

    /// Walk down a flow field shared with the rest of the group, instead of
    /// searching on our own (unless it has no way from where we are)
    void followField(const std::shared_ptr<pathfinding::PathJob> &fieldTicket) noexcept;
    /// Whether the path we have came from the field
    bool followsField() const noexcept { return m_pathFromField; }

    /// What a unit walks through, without the other units
    static pathfinding::SearchRules searchRulesFor(const Unit &unit, const Map &map) noexcept;

    /// How far apart two units are (in pixels, 0 touching); against a wall
    /// or a building it is the gap between the two squares, like the
    /// pathfinding grid sees them
    static float reachGap(const Unit &unit, const Unit &target) noexcept;
    /// The grid can't take a unit closer to a wall or a building than a cell
    /// (and the other units don't stop it from touching them): how much the
    /// reach has to allow for that, in pixels
    static float reachSlack(const Unit &target) noexcept;
    genie::ActionType taskType() const noexcept override { return genie::ActionType::MoveTo; }

private:
    ActionMove(MapPos destination, const UnitPtr &unit, const Task &task);

    UpdateResult step(Time time) noexcept;

    MapPos findClosestWalkableBorder(const MapPos &start, const MapPos &target, int coarseness) noexcept;

    /// Right away, on this thread: for the way around something in the way
    std::vector<MapPos> findPath(const MapPos &start, const MapPos &end, const bool local) noexcept;
    pathfinding::SearchRules searchRules(const UnitPtr &unit, const MapPos &around) const noexcept;
    pathfinding::SearchRequest searchRequest(const MapPos &start, const MapPos &end, const bool local) const noexcept;
    /// How close to a point on the way is close enough, when it can't be
    /// stood on (somebody is there)
    float waypointSlack() const noexcept;
    /// Whether somebody who isn't walking (so won't be gone soon) stands there
    bool takenByStandingUnit(const MapPos &pos) noexcept;
    static std::vector<MapPos> toWalkingOrder(const pathfinding::SearchResult &result, const MapPos &start, const MapPos &end, const bool local) noexcept;

    /// Starts looking for a path to m_destination, on the pathfinding threads
    void requestPath(const bool walkWhileWaiting) noexcept;
    /// Takes the path asked for; false if it had to ask again
    bool collectPath() noexcept;
    /// The path down the field, false if it can't take us
    bool pathFromField() noexcept;
    static bool blocksWalking(const Unit &other) noexcept;
    /// One of our group, walking with it
    bool isWalkingTeammate(const Unit &other) const noexcept;
    const void *m_group = nullptr;
    bool isPassable(const float x, const float y) noexcept;
    bool isPassableUncached(const float x, const float y, const bool seeUnits) noexcept;
    /// A unit close by, with nothing solid in between: walked straight
    /// at, where it is now, instead of along a path to where it was
    bool canChaseDirectly(const Unit &unit, const Unit &target) const noexcept;
    bool m_chasing = false;
    /// Who we are going to: not in our way
    size_t m_targetId = SIZE_MAX;


    MapPtr m_map;
    MapPos m_destination;
    std::vector<MapPos> m_path;
    std::shared_ptr<const std::vector<float>> m_terrainMoveMultipliers;
    float m_speed;
    float m_speedLimit = std::numeric_limits<float>::infinity();
    bool m_finished = false;
    bool m_failed = false;

    bool m_targetReached = false;
    float m_halfWidth = 0.f;
    float m_halfHeight = 0.f;
    int m_playerId = -1;

    // The path being searched for
    std::shared_ptr<pathfinding::PathJob> m_pendingPath;
    MapPos m_pendingStart;
    uint64_t m_pendingVersion = 0;
    uint64_t m_pathDueAt = 0;
    uint64_t m_updateCount = 0;
    bool m_walkWhileWaiting = false;
    bool m_hadPath = false;

    // The field shared with the group, before and after it is done
    std::shared_ptr<pathfinding::PathJob> m_fieldTicket;
    std::shared_ptr<const pathfinding::FlowField> m_field;
    bool m_waitingForField = false;
    bool m_pathFromField = false;

    // Other units in the way: since when, and when we last looked for a
    // way around them
    Time m_blockedSince = 0;
    Time m_lastWayAround = 0;
    Time m_lastRepathForUnits = 0;

    /// Who was standing in the way when we had to look for another way,
    /// and where: kept out of while they stay there, even when we are too
    /// far away to see them (or we would go right back)
    std::vector<std::pair<std::weak_ptr<Unit>, MapPos>> m_blockers;
    void rememberBlockers(const Unit &unit) noexcept;
    std::weak_ptr<Unit> m_targetUnit;
    MapPos m_lastTargetUnitPosition;
    const int m_mapColumns = 0;
    const int m_mapRows = 0;
};

