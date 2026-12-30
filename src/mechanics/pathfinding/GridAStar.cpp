#include "GridAStar.h"

#include <algorithm>
#include <cmath>

namespace pathfinding {

namespace {

// Steps cost 2 straight and 3 diagonal (close to 1 and 1.41, but integer)
constexpr int32_t StraightCost = 2;
constexpr int32_t DiagonalCost = 3;

// The priority is 2 * (g + 1.5 * h): a little greedy, the paths stay within
// 1.5 times the shortest in return for far fewer points looked at
constexpr int32_t CostFactor = 2;
constexpr int32_t HeuristicFactor = 3;

// How far apart the points on a line are checked, in pixels
constexpr float LineStep = 4.f;

struct Neighbour {
    int dx, dy;
};
// A fixed order, the same input always gives the same path
constexpr Neighbour Neighbours[8] = {
    { 1,  0}, {-1,  0}, { 0,  1}, { 0, -1},
    { 1,  1}, {-1,  1}, { 1, -1}, {-1, -1},
};

} // namespace

bool SearchRules::terrainPassable(const float x, const float y) const noexcept
{
    if (x < 0.f || y < 0.f) {
        return false;
    }
    const int terrain = map.terrainAt(int(x) / Constants::TILE_SIZE, int(y) / Constants::TILE_SIZE);
    if (terrain < 0 || !terrainMultipliers || size_t(terrain) >= terrainMultipliers->size()) {
        return false;
    }
    return (*terrainMultipliers)[terrain] != 0.f;
}

bool SearchRules::unitsAllow(const float x, const float y) const noexcept
{
    const float ownRadius = std::max(halfWidth, halfHeight);
    for (const UnitObstacle &unit : units) {
        const float clearance = std::max(ownRadius, unit.radius);
        const float dx = x - unit.x;
        const float dy = y - unit.y;
        if (dx * dx + dy * dy < clearance * clearance) {
            return false;
        }
    }
    return true;
}

bool SearchRules::cellPassable(const int cellX, const int cellY) const noexcept
{
    const float x = ObstacleCells::centerOf(cellX);
    const float y = ObstacleCells::centerOf(cellY);
    if (!terrainPassable(x, y)) {
        return false;
    }
    if (!map.cells->cellFits(cellX, cellY, halfWidth, halfHeight)) {
        return false;
    }
    if (map.cells->blockedByGate(x, y, halfWidth, halfHeight, playerId)) {
        return false;
    }
    return unitsAllow(x, y);
}

bool SearchRules::pointPassable(const float x, const float y) const noexcept
{
    if (!terrainPassable(x, y)) {
        return false;
    }
    if (!map.cells->fits(x, y, halfWidth, halfHeight)) {
        return false;
    }
    if (map.cells->blockedByGate(x, y, halfWidth, halfHeight, playerId)) {
        return false;
    }
    return unitsAllow(x, y);
}

bool SearchRules::lineClear(const MapPos &from, const MapPos &to) const noexcept
{
    const float dx = to.x - from.x;
    const float dy = to.y - from.y;
    const int steps = std::max(1, int(std::ceil(std::sqrt(dx * dx + dy * dy) / LineStep)));
    for (int i = 1; i <= steps; i++) {
        const float t = float(i) / steps;
        if (!pointPassable(from.x + dx * t, from.y + dy * t)) {
            return false;
        }
    }
    return true;
}

bool SearchRules::lineClearOfUnits(const MapPos &from, const MapPos &to) const noexcept
{
    if (units.empty()) {
        return true;
    }
    const float dx = to.x - from.x;
    const float dy = to.y - from.y;
    const int steps = std::max(1, int(std::ceil(std::sqrt(dx * dx + dy * dy) / LineStep)));
    for (int i = 1; i <= steps; i++) {
        const float t = float(i) / steps;
        if (!unitsAllow(from.x + dx * t, from.y + dy * t)) {
            return false;
        }
    }
    return true;
}

void GridAStar::prepare(const size_t cellCount) noexcept
{
    if (m_seen.size() < cellCount) {
        m_seen.assign(cellCount, 0);
        m_closed.assign(cellCount, 0);
        m_checked.assign(cellCount, 0);
        m_passable.assign(cellCount, 0);
        m_cost.assign(cellCount, 0);
        m_parent.assign(cellCount, -1);
        m_generation = 0;
    }

    m_generation++;
    if (m_generation == 0) { // wrapped around, the old marks would look new
        std::fill(m_seen.begin(), m_seen.end(), 0);
        std::fill(m_closed.begin(), m_closed.end(), 0);
        std::fill(m_checked.begin(), m_checked.end(), 0);
        m_generation = 1;
    }
    m_heap.clear();
}

SearchResult GridAStar::find(const SearchRules &rules, const SearchRequest &request) noexcept
{
    SearchResult result;
    if (!rules.map.cells) {
        return result;
    }
    const ObstacleCells &cells = *rules.map.cells;
    const int width = cells.width();
    const int height = cells.height();
    if (width <= 0 || height <= 0) {
        return result;
    }
    prepare(size_t(width) * height);

    int windowX0 = 0, windowY0 = 0, windowX1 = width - 1, windowY1 = height - 1;
    if (request.windowX1 >= request.windowX0 && request.windowY1 >= request.windowY0) {
        windowX0 = std::max(request.windowX0, 0);
        windowY0 = std::max(request.windowY0, 0);
        windowX1 = std::min(request.windowX1, width - 1);
        windowY1 = std::min(request.windowY1, height - 1);
    }

    const int startX = std::clamp(ObstacleCells::cellOf(request.start.x), windowX0, windowX1);
    const int startY = std::clamp(ObstacleCells::cellOf(request.start.y), windowY0, windowY1);
    const int goalX = std::clamp(ObstacleCells::cellOf(request.goal.x), 0, width - 1);
    const int goalY = std::clamp(ObstacleCells::cellOf(request.goal.y), 0, height - 1);

    const auto heuristic = [goalX, goalY](const int x, const int y) {
        const int dx = std::abs(x - goalX);
        const int dy = std::abs(y - goalY);
        return StraightCost * std::max(dx, dy) + (DiagonalCost - StraightCost) * std::min(dx, dy);
    };

    const auto isGoal = [&](const int x, const int y) {
        if (x == goalX && y == goalY) {
            return true;
        }
        const float centerX = ObstacleCells::centerOf(x);
        const float centerY = ObstacleCells::centerOf(y);
        if (std::abs(centerX - request.goal.x) <= request.goalHalfWidth && std::abs(centerY - request.goal.y) <= request.goalHalfHeight &&
                (request.goalRadius <= 0.f || MapPos(centerX, centerY).distance(request.goal) <= request.goalRadius)) {
            return true;
        }
        // Next to the goal cell, when the goal is fine but its cell center isn't
        if (std::abs(x - goalX) <= 1 && std::abs(y - goalY) <= 1) {
            return rules.lineClear(MapPos(centerX, centerY), request.goal);
        }
        return false;
    };

    const auto passable = [&](const int x, const int y) {
        const size_t cell = size_t(y) * width + x;
        if (m_checked[cell] != m_generation) {
            m_checked[cell] = m_generation;
            m_passable[cell] = rules.cellPassable(x, y);
        }
        return m_passable[cell] != 0;
    };

    // Comes out of the heap first: lowest priority, then the furthest along,
    // then the lowest cell, so equal paths are always broken the same way
    const auto later = [](const Entry &a, const Entry &b) {
        if (a.priority != b.priority) {
            return a.priority > b.priority;
        }
        if (a.cost != b.cost) {
            return a.cost < b.cost;
        }
        return a.cell > b.cell;
    };

    const int32_t startCell = startY * width + startX;
    m_seen[startCell] = m_generation;
    m_cost[startCell] = 0;
    m_parent[startCell] = -1;
    m_heap.push_back({HeuristicFactor * heuristic(startX, startY), 0, startCell});

    int32_t bestCell = startCell;
    int bestDistance = heuristic(startX, startY);
    int32_t bestCost = 0;
    int32_t goalCell = -1;

    while (!m_heap.empty()) {
        std::pop_heap(m_heap.begin(), m_heap.end(), later);
        const Entry entry = m_heap.back();
        m_heap.pop_back();

        const size_t cell = size_t(entry.cell);
        if (isClosed(cell) || entry.cost > m_cost[cell]) {
            continue; // already expanded through a cheaper entry
        }

        const int x = entry.cell % width;
        const int y = entry.cell / width;

        // The start never counts as reached, we want to go somewhere
        if (entry.cell != startCell && isGoal(x, y)) {
            goalCell = entry.cell;
            break;
        }

        m_closed[cell] = m_generation;
        result.expanded++;

        const int distance = heuristic(x, y);
        if (distance < bestDistance || (distance == bestDistance && entry.cost < bestCost)) {
            bestDistance = distance;
            bestCost = entry.cost;
            bestCell = entry.cell;
        }

        if (result.expanded >= request.maxNodes) {
            break;
        }

        for (const Neighbour &neighbour : Neighbours) {
            const int nx = x + neighbour.dx;
            const int ny = y + neighbour.dy;
            if (nx < windowX0 || ny < windowY0 || nx > windowX1 || ny > windowY1) {
                continue;
            }
            const size_t next = size_t(ny) * width + nx;
            if (isClosed(next)) {
                continue;
            }
            if (!passable(nx, ny)) {
                continue;
            }

            const bool diagonal = neighbour.dx && neighbour.dy;
            // Don't cut corners: a diagonal step needs both straight neighbours free
            if (diagonal && (!passable(nx, y) || !passable(x, ny))) {
                continue;
            }
            // The cell we start in isn't checked (we are there), but squeezed
            // in between units it may reach past them: the first step goes
            // from where we really are
            if (entry.cell == startCell && !rules.lineClearOfUnits(request.start, MapPos(ObstacleCells::centerOf(nx), ObstacleCells::centerOf(ny)))) {
                continue;
            }

            const int32_t cost = entry.cost + (diagonal ? DiagonalCost : StraightCost);
            if (isOpen(next) && cost >= m_cost[next]) {
                continue;
            }
            m_seen[next] = m_generation;
            m_cost[next] = cost;
            m_parent[next] = entry.cell;
            m_heap.push_back({CostFactor * cost + HeuristicFactor * heuristic(nx, ny), cost, int32_t(next)});
            std::push_heap(m_heap.begin(), m_heap.end(), later);
        }
    }

    int32_t endCell = goalCell;
    if (endCell < 0) {
        if (!request.closestIfUnreachable || bestCell == startCell) {
            return result;
        }
        endCell = bestCell;
    }
    result.reachedGoal = goalCell >= 0;

    std::vector<MapPos> points;
    for (int32_t cell = endCell; cell != startCell && cell >= 0; cell = m_parent[cell]) {
        points.emplace_back(ObstacleCells::centerOf(cell % width), ObstacleCells::centerOf(cell / width));
    }
    std::reverse(points.begin(), points.end());

    // End on the goal itself rather than the center of its cell, if we can stand there
    if (result.reachedGoal) {
        const MapPos &last = points.empty() ? request.start : points.back();
        if (rules.pointPassable(request.goal.x, request.goal.y) && rules.lineClear(last, request.goal)) {
            if (!points.empty() && ObstacleCells::cellOf(points.back().x) == goalX && ObstacleCells::cellOf(points.back().y) == goalY) {
                points.back() = request.goal;
            } else {
                points.push_back(request.goal);
            }
        }
    }

    result.waypoints = request.smooth ? smooth(rules, request.start, points) : std::move(points);
    return result;
}

std::vector<MapPos> GridAStar::smooth(const SearchRules &rules, const MapPos &start, const std::vector<MapPos> &points) noexcept
{
    if (points.size() <= 1) {
        return points;
    }

    // Only the points where the direction changes
    std::vector<MapPos> corners;
    MapPos previous = start;
    for (size_t i = 0; i < points.size(); i++) {
        if (i + 1 < points.size()) {
            const float inX = points[i].x - previous.x;
            const float inY = points[i].y - previous.y;
            const float outX = points[i + 1].x - points[i].x;
            const float outY = points[i + 1].y - points[i].y;
            if (inX == outX && inY == outY) {
                previous = points[i];
                continue;
            }
        }
        corners.push_back(points[i]);
        previous = points[i];
    }

    // From each point, straight to the furthest one we can see
    std::vector<MapPos> smoothed;
    MapPos anchor = start;
    size_t i = 0;
    while (i < corners.size()) {
        size_t furthest = i;
        while (furthest + 1 < corners.size() && rules.lineClear(anchor, corners[furthest + 1])) {
            furthest++;
        }
        smoothed.push_back(corners[furthest]);
        anchor = corners[furthest];
        i = furthest + 1;
    }
    return smoothed;
}

} // namespace pathfinding
