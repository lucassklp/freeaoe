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

#include <chrono>
#include <limits>
#include <genie/dat/Unit.h>
#include <map>
#include <memory>
#include <set>
#include <unordered_set>

#include "Formation.h"
#include "Unit.h"
#include "UnitCommandSink.h"

#include "global/EventListener.h"
#include "render/IRenderTarget.h"

struct Player;
struct Building;
struct Missile;
namespace pathfinding {
struct PathJob;
}
struct Camera;


typedef std::shared_ptr<Camera> CameraPtr;

class GraphicRender;
using GraphicRenderPtr = std::shared_ptr<GraphicRender>;

class Map;
using MapPtr = std::shared_ptr<Map>;

namespace genie {
class Tech;
}

namespace sf {
class RenderTexture;
}

struct UnplacedBuilding {
    GraphicRenderPtr graphic;
    MapPos position;
    int unitID = 0;
    const genie::Unit *data = nullptr;
    int orientation = 0; // "fake" orientation..
    bool isWall = false;
    bool canPlace = true;
};


struct MapPositionSorter
{
    // Higher means further back (drawn first). Uses where the unit stands on
    // the map; adding the sprite size made big buildings sort behind things
    // that are behind them (e. g. berry bushes drawn on top of a mill).
    static float depth(const Unit::Ptr &unit) {
        // Flat on the ground, everything else is on top of them
        if (unit->data()->Class == genie::Unit::Farm) {
            return std::numeric_limits<float>::max();
        }
        return unit->position().toScreen().y;
    }

    bool operator()(const Unit::Ptr &lhs, const Unit::Ptr &rhs) const {
        const float depth1 = depth(lhs);
        const float depth2 = depth(rhs);
        if (depth1 != depth2) {
            return depth1 < depth2;
        }

        const float x1 = lhs->position().toScreen().x;
        const float x2 = rhs->position().toScreen().x;
        if (x1 != x2) {
            return x1 < x2;
        }

        // std sucks
        return lhs < rhs;
    }
};

//class CameraPtr;
// IDEA: Class containing all entities, (adds, removes, updates them).
// Base class (EntitySpace?)
typedef std::vector<std::shared_ptr<Unit>> UnitVector;
//typedef std::unordered_set<std::shared_ptr<Unit>> UnitSet;

/// STL's API design is a flying, then crashing, shitshow.
/// should probably make it templated idk idc
struct UnitSet {
    using iterator = std::vector<std::shared_ptr<Unit>>::iterator;
    using const_iterator = std::vector<std::shared_ptr<Unit>>::const_iterator;

    inline iterator begin() { return units.begin(); }
    inline iterator end() { return units.end(); }

    inline const_iterator begin() const { return units.begin(); }
    inline const_iterator end() const { return units.end(); }

    inline bool isEmpty() const { return units.empty(); }
    size_t size() const { return units.size(); }

    const std::shared_ptr<Unit> &first() const { return units[0]; }

    bool contains(const std::shared_ptr<Unit> &unit) const {
        return std::find(units.begin(), units.end(), unit) != units.end();
    }

    // STL sucks, so let's wrap it
    inline void add(const std::shared_ptr<Unit> &unit) {
        const std::vector<std::shared_ptr<Unit>>::const_iterator it = std::find(units.begin(), units.end(), unit);
        if (it != units.end()) {
            return;
        }
        units.push_back(unit);
    }

    inline bool remove(const std::shared_ptr<Unit> &unit) {
        const std::vector<std::shared_ptr<Unit>>::const_iterator it = std::find(units.begin(), units.end(), unit);
        if (it == units.end()) {
            return false;
        }
        units.erase(it);
        return true;
    }

    std::vector<std::shared_ptr<Unit>> units;
};

class UnitManager : public EventListener, public SignalEmitter<UnitManager>
{
public:
    enum Signals {
        ActionsChanged,
        SignalCount
    };
    static constexpr int GaiaID = 0;

    enum class State {
        PlacingBuilding,
        PlacingWall,
        SelectingAttackTarget,
        SelectingGarrisonTarget,
        Default
    };

    UnitManager(const UnitManager&) = delete;
    const UnitManager &operator=(const UnitManager&) = delete;

    UnitManager();
    virtual ~UnitManager();

    void add(const Unit::Ptr &unit, const MapPos &position);

    /// Builds what the pathfinding needs for the walkers on the map, before
    /// the game starts: a graph takes long to build, and a search can't wait
    /// for it while the game runs (it has to come out the same everywhere).
    /// Walkers of new kinds that come later get theirs built in the background
    void preparePathfinding();
    void remove(const Unit::Ptr &unit);
    void remove(const DopplegangerEntity::Ptr &unit);

    bool init();

    void setPlayers(const std::vector<std::shared_ptr<Player>> &players);
    void setHumanPlayer(const std::shared_ptr<Player> &player);
    int humanPlayerID() const { return m_humanPlayerID; }
    std::shared_ptr<Player> humanPlayer() const { return m_humanPlayer.lock(); }

    bool update(Time time);

    bool onLeftClick(const ScreenPos &screenPos, const CameraPtr &camera);
    void onRightClick(const ScreenPos &screenPos, const CameraPtr &camera);
    void onMouseMove(const MapPos &mapPos);
    bool onMouseRelease();

    void selectUnits(const ScreenRect &selectionRect, const CameraPtr &camera);
    void setMap(const MapPtr &map);
    const MapPtr &map() { return m_map; }

    void setSelectedUnits(const UnitVector &units);
    const UnitSet &selected() const { return m_selectedUnits; }

    const UnitVector &units() const { return m_units; }
    const std::unordered_set<std::shared_ptr<Missile>> &missiles() const { return m_missiles; }
    const std::unordered_set<StaticEntity::Ptr> &staticEntities() const { return m_staticEntities; }
    const std::vector<UnplacedBuilding> &buildingsToPlace() const { return m_buildingsToPlace; }
    const MoveTargetMarker::Ptr &moveTargetMarker() const { return m_moveTargetMarker; }

    void startPlaceBuilding(const int unitId, const std::shared_ptr<Player> &player);
    void enqueueProduceUnit(const genie::Unit *unitData, const UnitVector &producers);
    void enqueueResearch(const genie::Tech *techData, const UnitVector &producers);

    Unit::Ptr clickedUnitAt(const ScreenPos &pos, const CameraPtr &camera);

    const TaskSet &availableActions() const { return m_currentActions; }

    void onCursorPositionChanged(const ScreenPos &pos, const CameraPtr &camera);
    /// What is under the cursor, best first: on its pixels before close to
    /// them, and then the one drawn in front (or the closest)
    UnitVector unitsUnderCursor(const ScreenPos &pos, const CameraPtr &camera) const;
    const TaskSet &currentActionUnderCursor() const { return m_tasksUnderCursor; }
    void moveUnitTo(const Unit::Ptr &unit, const MapPos &targetPos);

    /// From this many units moved together they spread out around the
    /// target, and the ones of a kind share one flow field to get there
    static constexpr size_t GroupMoveMinimum = 8;

    /// Moves them all to around the target, together: the soldiers (two or
    /// more that Formation::canJoin) in their formation, the others spread
    /// out around it (see GroupMoveMinimum)
    void moveUnitsTo(const std::vector<Unit::Ptr> &units, const MapPos &targetPos);

    /// Gives them that formation, and they form up in it where they are
    /// (or, if they were marching in one, on the way)
    void setFormation(const std::vector<Unit::Ptr> &units, const FormationType type);

    /// The formations on the move, oldest first
    const std::vector<std::shared_ptr<Formation>> &formations() const { return m_formations; }

    /// One flow field for each kind of walker there are at least
    /// GroupMoveMinimum of, to the goal and the area around it (by kind of
    /// ground); for each walker its field, or null
    static std::vector<std::shared_ptr<pathfinding::PathJob>> requestGroupFields(const std::vector<Unit::Ptr> &walkers, const MapPos &goal, const std::map<int, float> &goalRadius, const Map &map);
    void selectAttackTarget();
    void selectGarrisonTarget();

    State state() const { return m_state; }

    void addMissile(const std::shared_ptr<Missile> &missile) { m_missiles.insert(missile); }
    void addStaticEntity(const StaticEntity::Ptr &entity) { if (entity) m_staticEntities.insert(entity); }

    void onCombatantUnitsMoved() { m_unitsMoved = true; }

    int targetBlinkTimeLeft(int unitID) const noexcept;

    /// Network client: orders from the UI go to the sink instead of changing the game
    void setCommandSink(IUnitCommandSink *sink) { m_commandSink = sink; }
    IUnitCommandSink *commandSink() const { return m_commandSink; }

    /// Network client: the server runs the game, here units only show what it sends
    void setSimulationEnabled(const bool enabled) { m_simulationEnabled = enabled; }
    bool simulationEnabled() const { return m_simulationEnabled; }

    /// Selected units owned by the human player
    UnitVector ownSelectedUnits() const;

private:
    void onResearchCompleted(Player * /*player*/, int /*researchId*/) override { m_availableActionsChanged = true; }
    void onUnitMoved(Unit *unit, const MapPos &oldTile, const MapPos &newTile) override;
    void onTileHidden(const int playerID, const int tileX, const int tileY) override;
    void onTileDiscovered(const int playerID, const int tileX, const int tileY) override;
    void onUnitDiscovered(Player *player, Unit *unit) override;

    void updateBuildingToPlace();
    /// Spread out around the target, not in formation
    void moveLooseUnitsTo(const std::vector<Unit::Ptr> &units, const MapPos &targetPos);
    /// Takes them out of the formations they are in
    void leaveFormations(const std::vector<Unit::Ptr> &units);
    void placeBuilding(const UnplacedBuilding &building);
    void updateAvailableActions();

    Unit::Ptr unitAt(const ScreenPos &pos, const CameraPtr &camera, const PlayerAlignment alignment) const;
    void forEachUnitAt(const ScreenPos &position, const CameraPtr camera, const std::function<bool(const Unit::Ptr&)> &action);

    void playSound(const Unit::Ptr &unit);
    const Task taskForPosition(const Unit::Ptr &unit, const ScreenPos &pos, const CameraPtr &camera) const noexcept;

    // Generic stuff
    State m_state = State::Default;
    MapPtr m_map;

    /// Units (and similar)
    std::unordered_set<std::shared_ptr<Missile>> m_missiles;

    /// Kinds of ground and sizes of walkers the pathfinding has graphs for
    std::set<std::pair<int, int>> m_pathfindingPrepared;
    bool m_pathfindingStarted = false;
    /// Queues the graph for this walker's kind, if it isn't there yet
    std::shared_ptr<pathfinding::PathJob> prepareWalker(const Unit &unit);
    std::unordered_set<StaticEntity::Ptr> m_staticEntities;
    UnitVector m_units;
    MoveTargetMarker::Ptr m_moveTargetMarker;
    std::vector<std::shared_ptr<Formation>> m_formations;

    /// Players info
    std::vector<std::weak_ptr<Player>> m_players;
    std::weak_ptr<Player> m_humanPlayer;
    int m_humanPlayerID = -1;

    /// The blinking animation thing when it is selected as a target
    std::unordered_map<int, int> m_targetBlinkTimeLeft; // TODO: find a better way to do this

    /// The last unit selected with a click, and when, to spot double clicks
    std::weak_ptr<Unit> m_lastClickedUnit;
    std::chrono::steady_clock::time_point m_lastClickTime;

    /// The visible units on screen of the same kind and owner as this one,
    /// it first
    UnitVector sameKindOnScreen(const Unit::Ptr &unit, const CameraPtr &camera) const;

    /// Actions/task stuff
    UnitSet m_selectedUnits;
    UnitSet m_unitsWithActions;
    TaskSet m_currentActions;
    TaskSet m_tasksUnderCursor;
    std::vector<UnplacedBuilding> m_buildingsToPlace;
    MapPos m_wallPlacingStart;

    /// Tracking state between updates
    IUnitCommandSink *m_commandSink = nullptr;
    bool m_simulationEnabled = true;

    bool m_unitsMoved = true;
    bool m_availableActionsChanged = true; // Because we might get a bunch of events in a single update, do it only once
    Time m_lastUpdateTime = 0;
};

inline LogPrinter operator <<(LogPrinter os, const UnitManager::State state)
{
    const char *separator = os.separator;
    os.separator = "";

    os << "UnitManager::State::";
    switch(state) {
    case UnitManager::State::Default: os << "Default"; break;
    case UnitManager::State::PlacingWall: os << "PlacingWall"; break;
    case UnitManager::State::PlacingBuilding: os << "PlacingBuilding"; break;
    case UnitManager::State::SelectingAttackTarget: os << "SelectingAttackTarget"; break;
    case UnitManager::State::SelectingGarrisonTarget: os << "SelectingGarrisonTarget"; break;
    }

    os << separator;
    os.separator = separator;

    return os;
}
