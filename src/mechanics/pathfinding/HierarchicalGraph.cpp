#include "HierarchicalGraph.h"

#include <algorithm>
#include <climits>
#include <map>
#include <mutex>

namespace pathfinding {

namespace {

constexpr int32_t StraightCost = 2;
constexpr int32_t DiagonalCost = 3;

// Borders open over a long stretch get a crossing every this many cells, so
// paths don't have to go to the ends of the opening
constexpr int CrossingSpacing = 16;

inline int32_t octile(const int dx, const int dy)
{
    const int x = std::abs(dx);
    const int y = std::abs(dy);
    return StraightCost * std::max(x, y) + (DiagonalCost - StraightCost) * std::min(x, y);
}

struct CacheEntry {
    std::mutex mutex;
    std::shared_ptr<const HierarchicalGraph> graph;
};

using CacheKey = std::pair<std::vector<float>, int>;

// Never freed: threads may still use it while the program exits
std::mutex &cacheMutex()
{
    static std::mutex *mutex = new std::mutex;
    return *mutex;
}
std::map<CacheKey, std::unique_ptr<CacheEntry>> &cache()
{
    static std::map<CacheKey, std::unique_ptr<CacheEntry>> *entries = new std::map<CacheKey, std::unique_ptr<CacheEntry>>;
    return *entries;
}

struct Neighbour {
    int dx, dy;
};
constexpr Neighbour Neighbours[8] = {
    { 1,  0}, {-1,  0}, { 0,  1}, { 0, -1},
    { 1,  1}, {-1,  1}, { 1, -1}, {-1, -1},
};

} // namespace

int HierarchicalGraph::requiredClearance(const float halfWidth, const float halfHeight) noexcept
{
    // The same as ObstacleCells::cellFits: from the center of the cell to
    // the edge of the closest solid one
    const float radius = std::max(halfWidth, halfHeight);
    for (int clearance = 1; clearance < MaxClearance; clearance++) {
        if ((clearance - 0.5f) * CellSize >= radius) {
            return clearance;
        }
    }
    return MaxClearance;
}

bool HierarchicalGraph::passable(const int cellX, const int cellY) const noexcept
{
    if (cellX < 0 || cellY < 0 || cellX >= m_width || cellY >= m_height) {
        return false;
    }
    return m_open[size_t(cellY) * m_width + cellX];
}

bool HierarchicalGraph::workOutPassable(const int cellX, const int cellY) const noexcept
{
    const int terrain = m_map.terrainAt(cellX / CellsPerTile, cellY / CellsPerTile);
    if (terrain < 0 || size_t(terrain) >= m_terrainMultipliers->size() || (*m_terrainMultipliers)[terrain] == 0.f) {
        return false;
    }
    return m_map.cells->clearance(cellX, cellY) >= m_requiredClearance;
}

HierarchicalGraph::Bounds HierarchicalGraph::clusterBounds(const int cluster) const noexcept
{
    const int clusterX = cluster % m_clustersX;
    const int clusterY = cluster / m_clustersX;
    Bounds bounds;
    bounds.x0 = clusterX * ClusterCells;
    bounds.y0 = clusterY * ClusterCells;
    bounds.x1 = std::min(bounds.x0 + ClusterCells, m_width) - 1;
    bounds.y1 = std::min(bounds.y0 + ClusterCells, m_height) - 1;
    return bounds;
}

int HierarchicalGraph::clusterOf(const int cellX, const int cellY) const noexcept
{
    return (cellY / ClusterCells) * m_clustersX + cellX / ClusterCells;
}

std::shared_ptr<const HierarchicalGraph> HierarchicalGraph::forRules(const SearchRules &rules) noexcept
{
    if (!rules.map.cells || !rules.map.terrain || !rules.terrainMultipliers) {
        return nullptr;
    }
    const int required = requiredClearance(rules.halfWidth, rules.halfHeight);

    CacheEntry *entry = nullptr;
    {
        std::lock_guard<std::mutex> lock(cacheMutex());
        std::unique_ptr<CacheEntry> &slot = cache()[CacheKey(*rules.terrainMultipliers, required)];
        if (!slot) {
            slot = std::make_unique<CacheEntry>();
        }
        entry = slot.get();
    }

    std::lock_guard<std::mutex> lock(entry->mutex);
    if (entry->graph && entry->graph->m_map.cells == rules.map.cells && entry->graph->m_map.terrain == rules.map.terrain) {
        return entry->graph;
    }
    entry->graph = build(rules.map, rules.terrainMultipliers, required, entry->graph.get());
    return entry->graph;
}

std::shared_ptr<HierarchicalGraph> HierarchicalGraph::build(const MapSnapshot &map, const std::shared_ptr<const std::vector<float>> &terrainMultipliers,
                                                            const int requiredClearance, const HierarchicalGraph *previous) noexcept
{
    std::shared_ptr<HierarchicalGraph> graph = std::make_shared<HierarchicalGraph>();
    graph->m_map = map;
    graph->m_terrainMultipliers = terrainMultipliers;
    graph->m_requiredClearance = requiredClearance;
    graph->m_width = map.cells->width();
    graph->m_height = map.cells->height();
    graph->m_clustersX = (graph->m_width + ClusterCells - 1) / ClusterCells;
    graph->m_clustersY = (graph->m_height + ClusterCells - 1) / ClusterCells;
    const int clusterCount = graph->m_clustersX * graph->m_clustersY;
    graph->m_eastBorders.resize(clusterCount);
    graph->m_southBorders.resize(clusterCount);
    graph->m_clusters.resize(clusterCount);

    graph->m_open.resize(size_t(graph->m_width) * graph->m_height);
    for (int y = 0; y < graph->m_height; y++) {
        for (int x = 0; x < graph->m_width; x++) {
            graph->m_open[size_t(y) * graph->m_width + x] = graph->workOutPassable(x, y);
        }
    }

    // Only what changed for this walker since the previous graph is redone
    const bool reuse = previous && previous->m_width == graph->m_width && previous->m_height == graph->m_height &&
            previous->m_requiredClearance == requiredClearance && *previous->m_terrainMultipliers == *terrainMultipliers &&
            previous->m_map.columns == map.columns && previous->m_map.rows == map.rows;
    std::vector<uint8_t> dirty(clusterCount, reuse ? 0 : 1);
    if (reuse) {
        for (int y = 0; y < graph->m_height; y++) {
            const size_t row = size_t(y) * graph->m_width;
            for (int x = 0; x < graph->m_width; x++) {
                if (graph->m_open[row + x] != previous->m_open[row + x]) {
                    dirty[graph->clusterOf(x, y)] = 1;
                }
            }
        }
    }

    const auto neighbourDirty = [&](const int cluster, const bool east) {
        const int other = east ? cluster + 1 : cluster + graph->m_clustersX;
        return dirty[cluster] || dirty[other];
    };

    for (int cluster = 0; cluster < clusterCount; cluster++) {
        const int clusterX = cluster % graph->m_clustersX;
        const int clusterY = cluster / graph->m_clustersX;
        if (clusterX + 1 < graph->m_clustersX) {
            if (reuse && !neighbourDirty(cluster, true)) {
                graph->m_eastBorders[cluster] = previous->m_eastBorders[cluster];
            } else {
                graph->findCrossings(cluster, true, graph->m_eastBorders[cluster]);
            }
        }
        if (clusterY + 1 < graph->m_clustersY) {
            if (reuse && !neighbourDirty(cluster, false)) {
                graph->m_southBorders[cluster] = previous->m_southBorders[cluster];
            } else {
                graph->findCrossings(cluster, false, graph->m_southBorders[cluster]);
            }
        }
    }

    for (int cluster = 0; cluster < clusterCount; cluster++) {
        const int clusterX = cluster % graph->m_clustersX;
        const int clusterY = cluster / graph->m_clustersX;
        Cluster &data = graph->m_clusters[cluster];
        for (const std::pair<int32_t, int32_t> &crossing : graph->m_eastBorders[cluster].crossings) {
            data.cells.push_back(crossing.first);
        }
        for (const std::pair<int32_t, int32_t> &crossing : graph->m_southBorders[cluster].crossings) {
            data.cells.push_back(crossing.first);
        }
        if (clusterX > 0) {
            for (const std::pair<int32_t, int32_t> &crossing : graph->m_eastBorders[cluster - 1].crossings) {
                data.cells.push_back(crossing.second);
            }
        }
        if (clusterY > 0) {
            for (const std::pair<int32_t, int32_t> &crossing : graph->m_southBorders[cluster - graph->m_clustersX].crossings) {
                data.cells.push_back(crossing.second);
            }
        }
        std::sort(data.cells.begin(), data.cells.end());
        data.cells.erase(std::unique(data.cells.begin(), data.cells.end()), data.cells.end());

        if (reuse && !dirty[cluster] && previous->m_clusters[cluster].cells == data.cells) {
            data.costs = previous->m_clusters[cluster].costs;
        } else {
            graph->connectCluster(cluster, data);
        }
    }

    graph->assemble();
    return graph;
}

bool HierarchicalGraph::sameAs(const HierarchicalGraph &other) const noexcept
{
    return m_nodes == other.m_nodes;
}

void HierarchicalGraph::findCrossings(const int cluster, const bool east, Border &border) const noexcept
{
    border.crossings.clear();
    const Bounds bounds = clusterBounds(cluster);

    // Along the border: the cell on our side and the one on the other
    const int length = east ? bounds.y1 - bounds.y0 + 1 : bounds.x1 - bounds.x0 + 1;
    const auto cellsAt = [&](const int i) {
        if (east) {
            return std::make_pair(std::make_pair(bounds.x1, bounds.y0 + i), std::make_pair(bounds.x1 + 1, bounds.y0 + i));
        }
        return std::make_pair(std::make_pair(bounds.x0 + i, bounds.y1), std::make_pair(bounds.x0 + i, bounds.y1 + 1));
    };
    const auto open = [&](const int i) {
        const std::pair<std::pair<int, int>, std::pair<int, int>> cells = cellsAt(i);
        return passable(cells.first.first, cells.first.second) && passable(cells.second.first, cells.second.second);
    };
    const auto add = [&](const int i) {
        const std::pair<std::pair<int, int>, std::pair<int, int>> cells = cellsAt(i);
        border.crossings.emplace_back(cells.first.second * m_width + cells.first.first, cells.second.second * m_width + cells.second.first);
    };

    int i = 0;
    while (i < length) {
        if (!open(i)) {
            i++;
            continue;
        }
        const int start = i;
        while (i < length && open(i)) {
            i++;
        }
        const int end = i - 1;
        const int runLength = end - start + 1;
        if (runLength <= CrossingSpacing) {
            add(start + (runLength - 1) / 2);
            continue;
        }
        for (int at = start; at < end; at += CrossingSpacing) {
            add(at);
        }
        add(end);
    }
}

void HierarchicalGraph::costsInCluster(const int cluster, const int32_t fromCell, std::vector<int32_t> &costs,
                                       const int32_t *targets, const size_t targetCount) const noexcept
{
    const Bounds bounds = clusterBounds(cluster);
    const int width = bounds.x1 - bounds.x0 + 1;
    const int height = bounds.y1 - bounds.y0 + 1;
    costs.assign(size_t(width) * height, -1);

    const auto isPassable = [&](const int x, const int y) {
        return m_open[size_t(y) * m_width + x] != 0;
    };

    // Dijkstra with a bucket for each cost (the steps are small integers),
    // in a ring as big as the largest step
    thread_local std::vector<int32_t> buckets[DiagonalCost + 1];
    for (std::vector<int32_t> &bucket : buckets) {
        bucket.clear();
    }

    const int fromX = fromCell % m_width;
    const int fromY = fromCell / m_width;
    if (fromX < bounds.x0 || fromY < bounds.y0 || fromX > bounds.x1 || fromY > bounds.y1) {
        return;
    }
    const auto localOf = [&](const int32_t cell) {
        const int x = cell % m_width;
        const int y = cell / m_width;
        if (x < bounds.x0 || y < bounds.y0 || x > bounds.x1 || y > bounds.y1) {
            return -1;
        }
        return (y - bounds.y0) * width + (x - bounds.x0);
    };

    // A cell's cost is sure when it comes out of its bucket
    thread_local std::vector<uint8_t> wanted;
    size_t wantedLeft = 0;
    if (targets) {
        wanted.assign(size_t(width) * height, 0);
        for (size_t i = 0; i < targetCount; i++) {
            const int local = localOf(targets[i]);
            if (local >= 0 && !wanted[local]) {
                wanted[local] = 1;
                wantedLeft++;
            }
        }
        if (wantedLeft == 0) {
            return;
        }
    }

    const int32_t from = localOf(fromCell);
    costs[from] = 0;
    buckets[0].push_back(from);
    size_t queued = 1;

    for (int32_t cost = 0; queued > 0; cost++) {
        std::vector<int32_t> &bucket = buckets[cost % (DiagonalCost + 1)];
        // Taken one by one from the back, new ones of this cost can't come
        // in (every step costs something)
        while (!bucket.empty()) {
            const int32_t local = bucket.back();
            bucket.pop_back();
            queued--;
            if (costs[local] != cost) {
                continue; // was reached cheaper
            }
            if (targets && wanted[local]) {
                wanted[local] = 0;
                if (--wantedLeft == 0) {
                    return;
                }
            }
            const int x = bounds.x0 + local % width;
            const int y = bounds.y0 + local / width;
            for (const Neighbour &neighbour : Neighbours) {
                const int nx = x + neighbour.dx;
                const int ny = y + neighbour.dy;
                if (nx < bounds.x0 || ny < bounds.y0 || nx > bounds.x1 || ny > bounds.y1) {
                    continue;
                }
                if (!isPassable(nx, ny)) {
                    continue;
                }
                const bool diagonal = neighbour.dx && neighbour.dy;
                if (diagonal && (!isPassable(nx, y) || !isPassable(x, ny))) {
                    continue;
                }
                const int32_t next = (ny - bounds.y0) * width + (nx - bounds.x0);
                const int32_t nextCost = cost + (diagonal ? DiagonalCost : StraightCost);
                if (costs[next] >= 0 && costs[next] <= nextCost) {
                    continue;
                }
                costs[next] = nextCost;
                buckets[nextCost % (DiagonalCost + 1)].push_back(next);
                queued++;
            }
        }
    }
}

void HierarchicalGraph::connectCluster(const int cluster, Cluster &data) const noexcept
{
    const size_t count = data.cells.size();
    data.costs.assign(count * count, -1);
    if (count < 2) {
        return;
    }

    const Bounds bounds = clusterBounds(cluster);
    const int width = bounds.x1 - bounds.x0 + 1;

    // Nothing in the way: the straight cost is the cheapest
    bool open = true;
    for (int y = bounds.y0; y <= bounds.y1 && open; y++) {
        const size_t row = size_t(y) * m_width;
        for (int x = bounds.x0; x <= bounds.x1; x++) {
            if (!m_open[row + x]) {
                open = false;
                break;
            }
        }
    }
    if (open) {
        for (size_t i = 0; i < count; i++) {
            for (size_t j = 0; j < count; j++) {
                data.costs[i * count + j] = octile(data.cells[i] % m_width - data.cells[j] % m_width, data.cells[i] / m_width - data.cells[j] / m_width);
            }
        }
        return;
    }

    std::vector<int32_t> costs;
    // The steps go both ways at the same cost, so half the searches do
    for (size_t i = 0; i + 1 < count; i++) {
        costsInCluster(cluster, data.cells[i], costs, data.cells.data() + i + 1, count - i - 1);
        data.costs[i * count + i] = 0;
        for (size_t j = i + 1; j < count; j++) {
            const int x = data.cells[j] % m_width - bounds.x0;
            const int y = data.cells[j] / m_width - bounds.y0;
            const int32_t cost = costs[size_t(y) * width + x];
            data.costs[i * count + j] = cost;
            data.costs[j * count + i] = cost;
        }
    }
    data.costs[(count - 1) * count + count - 1] = 0;
}

void HierarchicalGraph::assemble() noexcept
{
    m_nodes.clear();
    m_clusterNodes.assign(m_clusters.size(), {});

    for (size_t cluster = 0; cluster < m_clusters.size(); cluster++) {
        for (const int32_t cell : m_clusters[cluster].cells) {
            m_clusterNodes[cluster].push_back(int32_t(m_nodes.size()));
            m_nodes.push_back({cell, int32_t(cluster), {}});
        }
    }

    const auto nodeOf = [this](const int32_t cell) {
        const int cluster = clusterOf(cell % m_width, cell / m_width);
        const std::vector<int32_t> &cells = m_clusters[cluster].cells;
        const std::vector<int32_t>::const_iterator it = std::lower_bound(cells.begin(), cells.end(), cell);
        if (it == cells.end() || *it != cell) {
            return -1;
        }
        return m_clusterNodes[cluster][it - cells.begin()];
    };

    for (size_t cluster = 0; cluster < m_clusters.size(); cluster++) {
        const Cluster &data = m_clusters[cluster];
        const size_t count = data.cells.size();
        for (size_t i = 0; i < count; i++) {
            for (size_t j = 0; j < count; j++) {
                const int32_t cost = data.costs[i * count + j];
                if (i != j && cost > 0) {
                    m_nodes[m_clusterNodes[cluster][i]].edges.push_back({m_clusterNodes[cluster][j], cost});
                }
            }
        }

        for (const std::vector<Border> *borders : {&m_eastBorders, &m_southBorders}) {
            for (const std::pair<int32_t, int32_t> &crossing : (*borders)[cluster].crossings) {
                const int a = nodeOf(crossing.first);
                const int b = nodeOf(crossing.second);
                if (a < 0 || b < 0) {
                    continue;
                }
                m_nodes[a].edges.push_back({b, StraightCost});
                m_nodes[b].edges.push_back({a, StraightCost});
            }
        }
    }
}

SearchResult HierarchicalGraph::find(GridAStar &search, const SearchRules &rules, const SearchRequest &request) noexcept
{
    const bool windowed = request.windowX1 >= request.windowX0 && request.windowY1 >= request.windowY0;
    if (windowed || !rules.map.cells) {
        return search.find(rules, request);
    }

    // Most of the time the plain search gets there quicker than going
    // through the graph; it's for when it gives up before finding the way
    SearchResult plain = search.find(rules, request);
    if (plain.reachedGoal || plain.expanded < request.maxNodes) {
        return plain; // got there, or there is no way
    }

    const int startX = ObstacleCells::cellOf(request.start.x);
    const int startY = ObstacleCells::cellOf(request.start.y);
    const int goalX = ObstacleCells::cellOf(request.goal.x);
    const int goalY = ObstacleCells::cellOf(request.goal.y);
    const std::shared_ptr<const HierarchicalGraph> graph = forRules(rules);
    if (!graph || startX < 0 || startY < 0 || startX >= graph->m_width || startY >= graph->m_height || !graph->passable(goalX, goalY)) {
        return plain;
    }

    // The abstract path: the start, crossings, the goal
    const int startCluster = graph->clusterOf(startX, startY);
    const int goalCluster = graph->clusterOf(goalX, goalY);
    const int32_t startCell = startY * graph->m_width + startX;
    const int32_t goalCell = goalY * graph->m_width + goalX;

    std::vector<int32_t> startCosts, goalCosts;
    graph->costsInCluster(startCluster, startCell, startCosts);
    graph->costsInCluster(goalCluster, goalCell, goalCosts);
    const auto costInCluster = [&](const std::vector<int32_t> &costs, const int cluster, const int32_t cell) {
        const Bounds bounds = graph->clusterBounds(cluster);
        const int width = bounds.x1 - bounds.x0 + 1;
        return costs[size_t(cell / graph->m_width - bounds.y0) * width + (cell % graph->m_width - bounds.x0)];
    };

    const int32_t nodeCount = int32_t(graph->m_nodes.size());
    const int32_t startNode = nodeCount;
    const int32_t goalNode = nodeCount + 1;
    std::vector<int32_t> costs(size_t(nodeCount) + 2, INT32_MAX);
    std::vector<int32_t> parents(size_t(nodeCount) + 2, -1);
    std::vector<uint8_t> closed(size_t(nodeCount) + 2, 0);

    const auto cellOfNode = [&](const int32_t node) {
        if (node == startNode) {
            return startCell;
        }
        if (node == goalNode) {
            return goalCell;
        }
        return graph->m_nodes[node].cell;
    };
    const auto heuristic = [&](const int32_t node) {
        const int32_t cell = cellOfNode(node);
        return octile(cell % graph->m_width - goalX, cell / graph->m_width - goalY);
    };

    struct Entry {
        int32_t priority, cost, node;
    };
    const auto later = [](const Entry &a, const Entry &b) {
        if (a.priority != b.priority) {
            return a.priority > b.priority;
        }
        if (a.cost != b.cost) {
            return a.cost < b.cost;
        }
        return a.node > b.node;
    };
    std::vector<Entry> heap;
    const auto relax = [&](const int32_t node, const int32_t cost, const int32_t parent) {
        if (closed[node] || cost >= costs[node]) {
            return;
        }
        costs[node] = cost;
        parents[node] = parent;
        heap.push_back({cost + heuristic(node), cost, node});
        std::push_heap(heap.begin(), heap.end(), later);
    };

    costs[startNode] = 0;
    heap.push_back({heuristic(startNode), 0, startNode});
    bool found = false;
    size_t expanded = 0;
    while (!heap.empty()) {
        std::pop_heap(heap.begin(), heap.end(), later);
        const Entry entry = heap.back();
        heap.pop_back();
        if (closed[entry.node] || entry.cost > costs[entry.node]) {
            continue;
        }
        if (entry.node == goalNode) {
            found = true;
            break;
        }
        closed[entry.node] = 1;
        expanded++;

        if (entry.node == startNode) {
            for (const int32_t node : graph->m_clusterNodes[startCluster]) {
                const int32_t cost = costInCluster(startCosts, startCluster, graph->m_nodes[node].cell);
                if (cost >= 0) {
                    relax(node, cost, startNode);
                }
            }
            continue;
        }

        const Node &node = graph->m_nodes[entry.node];
        for (const Edge &edge : node.edges) {
            relax(edge.node, entry.cost + edge.cost, entry.node);
        }
        if (node.cluster == goalCluster) {
            const int32_t cost = costInCluster(goalCosts, goalCluster, node.cell);
            if (cost >= 0) {
                relax(goalNode, entry.cost + cost, entry.node);
            }
        }
    }

    if (!found) {
        // Walled in: as close as the plain search got
        return plain;
    }

    std::vector<int32_t> abstractPath;
    for (int32_t node = goalNode; node >= 0; node = parents[node]) {
        abstractPath.push_back(node);
    }
    std::reverse(abstractPath.begin(), abstractPath.end());

    // Cell by cell, each step only inside the clusters it goes through
    SearchResult result;
    result.expanded = plain.expanded + expanded;
    std::vector<MapPos> points;
    MapPos from = request.start;
    for (size_t i = 1; i < abstractPath.size(); i++) {
        const int32_t fromCell = cellOfNode(abstractPath[i - 1]);
        const int32_t toCell = cellOfNode(abstractPath[i]);
        const bool last = abstractPath[i] == goalNode;

        SearchRequest step;
        step.start = from;
        if (last) {
            step.goal = request.goal;
            step.goalHalfWidth = request.goalHalfWidth;
            step.goalHalfHeight = request.goalHalfHeight;
            step.goalRadius = request.goalRadius;
        } else {
            step.goal = MapPos(ObstacleCells::centerOf(toCell % graph->m_width), ObstacleCells::centerOf(toCell / graph->m_width));
        }
        const Bounds a = graph->clusterBounds(graph->clusterOf(fromCell % graph->m_width, fromCell / graph->m_width));
        const Bounds b = graph->clusterBounds(graph->clusterOf(toCell % graph->m_width, toCell / graph->m_width));
        step.windowX0 = std::min(a.x0, b.x0);
        step.windowY0 = std::min(a.y0, b.y0);
        step.windowX1 = std::max(a.x1, b.x1);
        step.windowY1 = std::max(a.y1, b.y1);
        step.maxNodes = size_t(step.windowX1 - step.windowX0 + 1) * (step.windowY1 - step.windowY0 + 1);
        step.closestIfUnreachable = false;
        step.smooth = false;

        if (fromCell == toCell) {
            continue;
        }
        const SearchResult part = search.find(rules, step);
        result.expanded += part.expanded;
        if (!part.reachedGoal || part.waypoints.empty()) {
            // A gate or a unit in the way that the graph doesn't know about
            return plain;
        }
        points.insert(points.end(), part.waypoints.begin(), part.waypoints.end());
        from = points.back();
    }

    result.reachedGoal = true;
    result.waypoints = request.smooth ? GridAStar::smooth(rules, request.start, points) : std::move(points);
    return result;
}

} // namespace pathfinding
