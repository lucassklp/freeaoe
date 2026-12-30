#pragma once

#include "PassabilityGrid.h"

#include "core/Types.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace pathfinding {

/// A walking unit to keep out of, as a circle
struct UnitObstacle {
    float x = 0.f;
    float y = 0.f;
    float radius = 0.f;
};

/// Who is walking and on what: everything a search reads, none of it from
/// the live game, so it can run on another thread
struct SearchRules {
    MapSnapshot map;

    /// By terrain id, 0 is impassable
    std::shared_ptr<const std::vector<float>> terrainMultipliers;

    float halfWidth = 0.f;
    float halfHeight = 0.f;
    int playerId = -1;

    /// Units standing in the way, usually only the ones close to the start
    std::vector<UnitObstacle> units;

    bool cellPassable(const int cellX, const int cellY) const noexcept;
    bool pointPassable(const float x, const float y) const noexcept;

    /// Whether we can walk in a straight line from one point to the other
    bool lineClear(const MapPos &from, const MapPos &to) const noexcept;
    /// The same, only for the units
    bool lineClearOfUnits(const MapPos &from, const MapPos &to) const noexcept;

private:
    bool terrainPassable(const float x, const float y) const noexcept;
    bool unitsAllow(const float x, const float y) const noexcept;
};

struct SearchRequest {
    MapPos start;
    MapPos goal;

    /// Anywhere with the center within this far of the goal (in pixels) is
    /// close enough, on top of the goal itself
    float goalHalfWidth = 0.f;
    float goalHalfHeight = 0.f;
    /// If above 0, also no further than this from the goal: a circle, for
    /// ranges measured as distances (to a unit, not to a building)
    float goalRadius = 0.f;

    /// How many points to expand before giving up, a count and not a time
    /// so the same search always gives the same result
    size_t maxNodes = 60000;

    /// Cells to stay within, inclusive; empty (x1 < x0) is the whole map
    int windowX0 = 0, windowY0 = 0, windowX1 = -1, windowY1 = -1;

    /// When the goal can't be reached, walk to the closest point we can
    bool closestIfUnreachable = true;

    /// Cut corners where the way is clear, instead of cell to cell steps
    bool smooth = true;
};

struct SearchResult {
    /// In walking order, without the start
    std::vector<MapPos> waypoints;
    bool reachedGoal = false;
    size_t expanded = 0;
};

/// A* over the cells of the grid, with flat arrays that are reused from one
/// search to the next (one of these per thread, it is not shared)
class GridAStar
{
public:
    SearchResult find(const SearchRules &rules, const SearchRequest &request) noexcept;

    /// Leaves out the points we can walk past in a straight line, and then
    /// keeps to the directions the units are drawn in (see alignToDirections())
    static std::vector<MapPos> smooth(const SearchRules &rules, const MapPos &start, const std::vector<MapPos> &points) noexcept;

    /// The units are drawn facing one of 8 directions (along the map's axes
    /// and diagonals): walking at any other angle they look like they slide
    /// sideways. So a straight stretch at another angle becomes a diagonal
    /// part and a straight part, where both are clear; nearly aligned or
    /// short ones are left alone
    static std::vector<MapPos> alignToDirections(const SearchRules &rules, const MapPos &start, const std::vector<MapPos> &points) noexcept;

private:
    struct Entry {
        int32_t priority; // f, doubled to stay integer
        int32_t cost;     // g
        int32_t cell;
    };

    void prepare(const size_t cellCount) noexcept;

    inline bool isOpen(const size_t cell) const noexcept { return m_seen[cell] == m_generation; }
    inline bool isClosed(const size_t cell) const noexcept { return m_closed[cell] == m_generation; }

    std::vector<uint32_t> m_seen;     // generation the cell got a cost in
    std::vector<uint32_t> m_closed;   // generation the cell was expanded in
    std::vector<uint32_t> m_checked;  // generation the passability was looked at in
    std::vector<uint8_t> m_passable;
    std::vector<int32_t> m_cost;
    std::vector<int32_t> m_parent;
    std::vector<Entry> m_heap;
    uint32_t m_generation = 0;
};

} // namespace pathfinding
