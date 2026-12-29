#pragma once

#include "GridAStar.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace pathfinding {

/// Clusters of 16 x 16 tiles, connected where their borders can be crossed,
/// with the cost of going from each crossing of a cluster to the others.
/// Searching that first and then only cell by cell inside the clusters on
/// the way keeps long searches small (hierarchical A*, HPA*).
///
/// A graph is for one kind of walker: a terrain restriction (land, water,
/// ...) and a size (how far it needs to stay from solid cells). It depends
/// on nothing but the map snapshot it is built from, so wherever and in
/// whatever order it is built, the same map gives the same graph.
class HierarchicalGraph
{
public:
    static constexpr int ClusterTiles = 16;
    static constexpr int ClusterCells = ClusterTiles * CellsPerTile;

    /// The graph for the walker of these rules and their map, built or
    /// updated if needed; shared between threads
    static std::shared_ptr<const HierarchicalGraph> forRules(const SearchRules &rules) noexcept;

    /// Builds it, reusing what didn't change since the previous one
    static std::shared_ptr<HierarchicalGraph> build(const MapSnapshot &map, const std::shared_ptr<const std::vector<float>> &terrainMultipliers,
                                                    const int requiredClearance, const HierarchicalGraph *previous) noexcept;

    /// The smallest clearance (in cells) a walker of this size needs
    static int requiredClearance(const float halfWidth, const float halfHeight) noexcept;

    /// A plain search first; when it runs out of nodes before getting
    /// there, through the graph and then the cells along the way
    static SearchResult find(GridAStar &search, const SearchRules &rules, const SearchRequest &request) noexcept;

    /// Whether a walker of this graph fits on the cell (terrain and solid
    /// things, no units or gates)
    bool passable(const int cellX, const int cellY) const noexcept;

    size_t nodeCount() const noexcept { return m_nodes.size(); }

    /// The same crossings and costs, for checking the updates
    bool sameAs(const HierarchicalGraph &other) const noexcept;
    int clustersX() const noexcept { return m_clustersX; }
    int clustersY() const noexcept { return m_clustersY; }

private:
    bool workOutPassable(const int cellX, const int cellY) const noexcept;

    struct Edge {
        int32_t node;
        int32_t cost;

        bool operator==(const Edge &other) const noexcept { return node == other.node && cost == other.cost; }
    };
    struct Node {
        int32_t cell;
        int32_t cluster;
        std::vector<Edge> edges;

        bool operator==(const Node &other) const noexcept { return cell == other.cell && cluster == other.cluster && edges == other.edges; }
    };

    /// The crossings of the border to the east or to the south of a
    /// cluster, as pairs of cells on either side
    struct Border {
        std::vector<std::pair<int32_t, int32_t>> crossings;
    };

    /// The cells of a cluster that are on a crossing, and the cost from
    /// each to each (-1 if it can't be walked inside the cluster)
    struct Cluster {
        std::vector<int32_t> cells;
        std::vector<int32_t> costs;
    };

    struct Bounds {
        int x0, y0, x1, y1;
    };

    Bounds clusterBounds(const int cluster) const noexcept;
    int clusterOf(const int cellX, const int cellY) const noexcept;

    void findCrossings(const int cluster, const bool east, Border &border) const noexcept;
    void connectCluster(const int cluster, Cluster &data) const noexcept;
    void assemble() noexcept;

    /// Costs from one cell to every cell of a cluster, walking inside it
    /// The cost from a cell to every cell of its cluster (-1 can't get
    /// there); given targets, only theirs are sure and it stops when it has
    /// them
    void costsInCluster(const int cluster, const int32_t fromCell, std::vector<int32_t> &costs,
                        const int32_t *targets = nullptr, const size_t targetCount = 0) const noexcept;

    MapSnapshot m_map;
    std::shared_ptr<const std::vector<float>> m_terrainMultipliers;
    int m_requiredClearance = 1;
    int m_width = 0;
    int m_height = 0;
    int m_clustersX = 0;
    int m_clustersY = 0;

    /// passable() for every cell, worked out once
    std::vector<uint8_t> m_open;

    std::vector<Border> m_eastBorders;  // by cluster
    std::vector<Border> m_southBorders; // by cluster
    std::vector<Cluster> m_clusters;

    std::vector<Node> m_nodes;
    std::vector<std::vector<int32_t>> m_clusterNodes; // node ids by cluster
};

} // namespace pathfinding
