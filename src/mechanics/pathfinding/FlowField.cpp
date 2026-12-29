#include "FlowField.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace pathfinding {

namespace {

constexpr int32_t StraightCost = 2;
constexpr int32_t DiagonalCost = 3;

struct Neighbour {
    int dx, dy;
};
// Fixed order, so ties always go the same way
constexpr Neighbour Neighbours[8] = {
    { 1,  0}, {-1,  0}, { 0,  1}, { 0, -1},
    { 1,  1}, {-1,  1}, { 1, -1}, {-1, -1},
};

// How many rings of spots to try at most around a goal
constexpr int MaxRings = 12;

} // namespace

std::shared_ptr<const FlowField> FlowField::build(const SearchRules &rules, const FlowFieldRequest &request) noexcept
{
    std::shared_ptr<FlowField> field = std::make_shared<FlowField>();
    field->m_request = request;
    if (!rules.map.cells) {
        return field;
    }
    field->m_version = rules.map.cells->version();

    // Within the map
    field->m_request.x0 = std::max(request.x0, 0);
    field->m_request.y0 = std::max(request.y0, 0);
    field->m_request.x1 = std::min(request.x1, rules.map.cells->width() - 1);
    field->m_request.y1 = std::min(request.y1, rules.map.cells->height() - 1);
    const FlowFieldRequest &bounds = field->m_request;
    if (bounds.x1 < bounds.x0 || bounds.y1 < bounds.y0) {
        return field;
    }
    const int width = bounds.x1 - bounds.x0 + 1;
    const int height = bounds.y1 - bounds.y0 + 1;
    field->m_width = width;
    field->m_height = height;
    field->m_costs.assign(size_t(width) * height, -1);

    SearchRules walker = rules;
    walker.units.clear();

    std::vector<uint8_t> open(size_t(width) * height);
    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            open[size_t(y) * width + x] = walker.cellPassable(bounds.x0 + x, bounds.y0 + y);
        }
    }
    const auto isOpen = [&](const int x, const int y) {
        return x >= 0 && y >= 0 && x < width && y < height && open[size_t(y) * width + x];
    };

    // Dijkstra from every cell of the area at once, with a bucket for each
    // cost in a ring as big as the largest step
    std::vector<int32_t> buckets[DiagonalCost + 1];
    size_t queued = 0;

    // The area: the cells close enough to the goal that we can walk to it
    // from in a straight line
    const int radiusCells = int(std::ceil(request.goalRadius / CellSize)) + 1;
    const int goalX = ObstacleCells::cellOf(request.goal.x) - bounds.x0;
    const int goalY = ObstacleCells::cellOf(request.goal.y) - bounds.y0;
    for (int y = goalY - radiusCells; y <= goalY + radiusCells; y++) {
        for (int x = goalX - radiusCells; x <= goalX + radiusCells; x++) {
            if (!isOpen(x, y)) {
                continue;
            }
            const MapPos center(ObstacleCells::centerOf(bounds.x0 + x), ObstacleCells::centerOf(bounds.y0 + y));
            if (center.distance(request.goal) > request.goalRadius + CellSize / 2.f) {
                continue;
            }
            if (!walker.lineClear(center, request.goal)) {
                continue;
            }
            const int32_t cell = y * width + x;
            field->m_costs[cell] = 0;
            buckets[0].push_back(cell);
            queued++;
        }
    }

    for (int32_t cost = 0; queued > 0; cost++) {
        std::vector<int32_t> &bucket = buckets[cost % (DiagonalCost + 1)];
        // Every step costs something, so none of this cost gets added
        // while we go through them
        while (!bucket.empty()) {
            const int32_t cell = bucket.back();
            bucket.pop_back();
            queued--;
            if (field->m_costs[cell] != cost) {
                continue; // got there cheaper
            }
            const int x = cell % width;
            const int y = cell / width;
            for (const Neighbour &neighbour : Neighbours) {
                const int nx = x + neighbour.dx;
                const int ny = y + neighbour.dy;
                if (!isOpen(nx, ny)) {
                    continue;
                }
                const bool diagonal = neighbour.dx && neighbour.dy;
                if (diagonal && (!isOpen(nx, y) || !isOpen(x, ny))) {
                    continue; // no cutting corners
                }
                const int32_t next = ny * width + nx;
                const int32_t nextCost = cost + (diagonal ? DiagonalCost : StraightCost);
                int32_t &known = field->m_costs[next];
                if (known >= 0 && known <= nextCost) {
                    continue;
                }
                known = nextCost;
                buckets[nextCost % (DiagonalCost + 1)].push_back(next);
                queued++;
            }
        }
    }

    field->m_reachable = size_t(std::count_if(field->m_costs.begin(), field->m_costs.end(), [](const int32_t cost) { return cost >= 0; }));
    return field;
}

int32_t FlowField::costAt(const int cellX, const int cellY) const noexcept
{
    const int x = cellX - m_request.x0;
    const int y = cellY - m_request.y0;
    if (x < 0 || y < 0 || x >= m_width || y >= m_height) {
        return -1;
    }
    return m_costs[size_t(y) * m_width + x];
}

bool FlowField::pathFrom(const SearchRules &rules, const MapPos &start, std::vector<MapPos> &path) const noexcept
{
    path.clear();
    int x = ObstacleCells::cellOf(start.x);
    int y = ObstacleCells::cellOf(start.y);

    // Standing at the edge of something, the cell may be too tight for us
    // even though we fit where we are: start from the best one next to it
    if (costAt(x, y) < 0) {
        int32_t best = -1;
        int bestX = x, bestY = y;
        for (const Neighbour &neighbour : Neighbours) {
            const int32_t cost = costAt(x + neighbour.dx, y + neighbour.dy);
            if (cost >= 0 && (best < 0 || cost < best)) {
                best = cost;
                bestX = x + neighbour.dx;
                bestY = y + neighbour.dy;
            }
        }
        if (best < 0) {
            return false;
        }
        x = bestX;
        y = bestY;
        path.emplace_back(ObstacleCells::centerOf(x), ObstacleCells::centerOf(y));
    }

    // Downhill, always to the neighbour on the cheapest way
    int32_t cost = costAt(x, y);
    while (cost > 0) {
        int32_t best = -1;
        int32_t bestVia = 0;
        int bestX = x, bestY = y;
        for (const Neighbour &neighbour : Neighbours) {
            const int nx = x + neighbour.dx;
            const int ny = y + neighbour.dy;
            const int32_t next = costAt(nx, ny);
            if (next < 0 || next >= cost) {
                continue;
            }
            const bool diagonal = neighbour.dx && neighbour.dy;
            if (diagonal && (costAt(nx, y) < 0 || costAt(x, ny) < 0)) {
                continue;
            }
            const int32_t via = next + (diagonal ? DiagonalCost : StraightCost);
            if (best < 0 || via < bestVia) {
                best = next;
                bestVia = via;
                bestX = nx;
                bestY = ny;
            }
        }
        if (best < 0) {
            return false; // can't happen, there's always a way down
        }
        x = bestX;
        y = bestY;
        cost = best;
        path.emplace_back(ObstacleCells::centerOf(x), ObstacleCells::centerOf(y));
    }

    if (path.empty()) {
        return true; // already there
    }

    SearchRules walker = rules;
    walker.units.clear();
    path = GridAStar::smooth(walker, start, path);
    return true;
}

std::vector<MapPos> formationSpots(const SearchRules &rules, const MapPos &goal, const size_t count, const float spacing) noexcept
{
    std::vector<MapPos> spots;
    if (count == 0 || spacing <= 0.f || !rules.map.cells) {
        return spots;
    }

    SearchRules walker = rules;
    walker.units.clear();

    if (walker.pointPassable(goal.x, goal.y)) {
        spots.push_back(goal);
    }
    for (int ring = 1; ring <= MaxRings && spots.size() < count; ring++) {
        const float radius = ring * spacing;
        // As many as fit around the ring, about spacing apart
        const int around = std::max(6, int(2.f * float(M_PI) * radius / spacing));
        // Every other ring turned a bit, so they don't line up
        const float offset = (ring % 2) ? 0.f : float(M_PI) / around;
        for (int i = 0; i < around && spots.size() < count; i++) {
            const float angle = offset + 2.f * float(M_PI) * i / around;
            const MapPos spot(goal.x + std::cos(angle) * radius, goal.y + std::sin(angle) * radius, goal.z);
            if (!walker.pointPassable(spot.x, spot.y)) {
                continue;
            }
            if (!walker.lineClear(goal, spot)) {
                continue;
            }
            spots.push_back(spot);
        }
    }
    return spots;
}

std::vector<int> assignSpots(const std::vector<MapPos> &units, const std::vector<MapPos> &spots) noexcept
{
    std::vector<int> assigned(units.size(), -1);
    if (units.empty() || spots.empty()) {
        return assigned;
    }

    MapPos center;
    for (const MapPos &unit : units) {
        center.x += unit.x;
        center.y += unit.y;
    }
    center.x /= units.size();
    center.y /= units.size();

    // The ones in the middle of the group choose first, then outwards
    std::vector<size_t> order(units.size());
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), [&](const size_t a, const size_t b) {
        return units[a].distance(center) < units[b].distance(center);
    });

    // Where each would stand if the group kept its shape (squeezed into
    // the spots), and the free spot closest to that
    float groupRadius = 0.f;
    for (const MapPos &unit : units) {
        groupRadius = std::max(groupRadius, unit.distance(center));
    }
    MapPos spotsCenter;
    for (const MapPos &spot : spots) {
        spotsCenter.x += spot.x;
        spotsCenter.y += spot.y;
    }
    spotsCenter.x /= spots.size();
    spotsCenter.y /= spots.size();
    float spotsRadius = 0.f;
    for (const MapPos &spot : spots) {
        spotsRadius = std::max(spotsRadius, spot.distance(spotsCenter));
    }
    const float scale = groupRadius > 0.f ? std::min(1.f, spotsRadius / groupRadius) : 0.f;

    std::vector<uint8_t> taken(spots.size(), 0);
    for (const size_t unit : order) {
        const MapPos wanted(spotsCenter.x + (units[unit].x - center.x) * scale, spotsCenter.y + (units[unit].y - center.y) * scale);
        int best = -1;
        float bestDistance = 0.f;
        for (size_t spot = 0; spot < spots.size(); spot++) {
            if (taken[spot]) {
                continue;
            }
            const float distance = spots[spot].distance(wanted);
            if (best < 0 || distance < bestDistance) {
                best = int(spot);
                bestDistance = distance;
            }
        }
        if (best < 0) {
            break; // more units than spots
        }
        taken[best] = 1;
        assigned[unit] = best;
    }
    return assigned;
}

} // namespace pathfinding
