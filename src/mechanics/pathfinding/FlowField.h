#pragma once

#include "GridAStar.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace pathfinding {

/// What a flow field is worked out for
struct FlowFieldRequest {
    /// Where the group goes: the cells around it, as far as the group needs
    /// to stand, are where every way ends
    MapPos goal;
    float goalRadius = 0.f;

    /// Cells to stay within, inclusive
    int x0 = 0, y0 = 0, x1 = -1, y1 = -1;
};

/// The cheapest way to an area from every cell around it, worked out once
/// for a whole group of units walking there together, instead of one search
/// for each of them. Only knows the solid things and the terrain (the
/// walking units are left to each unit to get around), and stays valid only
/// as long as those don't change (see version()).
class FlowField
{
public:
    /// rules.units are left out
    static std::shared_ptr<const FlowField> build(const SearchRules &rules, const FlowFieldRequest &request) noexcept;

    /// The cost of getting to the area from the cell, -1 if there is no way
    /// (or it is outside the field)
    int32_t costAt(const int cellX, const int cellY) const noexcept;

    /// The way into the area from start, down the field, with the corners
    /// cut where the way is clear. In walking order, without the start, and
    /// empty when the start is already there. False when the field has no
    /// way from the start.
    bool pathFrom(const SearchRules &rules, const MapPos &start, std::vector<MapPos> &path) const noexcept;

    /// The obstacles it was worked out with, see ObstacleCells::version()
    uint64_t version() const noexcept { return m_version; }

    const FlowFieldRequest &request() const noexcept { return m_request; }

    /// How many cells it has a way from
    size_t reachableCells() const noexcept { return m_reachable; }

private:
    FlowFieldRequest m_request;
    int m_width = 0;
    int m_height = 0;
    std::vector<int32_t> m_costs;
    uint64_t m_version = 0;
    size_t m_reachable = 0;
};

/// Spots around a point for a group to stand on, closest first: the point
/// and rings around it, spacing apart, where the rules fit and can be seen
/// from the point. Fewer than count if there isn't room.
std::vector<MapPos> formationSpots(const SearchRules &rules, const MapPos &goal, const size_t count, const float spacing) noexcept;

/// Who goes where: for each unit, the index of its spot (or -1 when there
/// are fewer spots). Keeps the shape of the group: the ones in the middle
/// of it get the middle spots.
std::vector<int> assignSpots(const std::vector<MapPos> &units, const std::vector<MapPos> &spots) noexcept;

} // namespace pathfinding
