#pragma once

#include "core/Constants.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

struct Unit;

namespace pathfinding {

/// A third of a tile: an odd number of cells per tile puts a cell center in
/// the middle of every tile, so a one tile gap has a cell right in its middle
constexpr int CellSize = 16;
constexpr int CellsPerTile = Constants::TILE_SIZE / CellSize;
static_assert(CellsPerTile * CellSize == Constants::TILE_SIZE, "cells have to tile the tiles");

/// How far (in cells) the clearance is tracked, further is all the same
constexpr int MaxClearance = 31;

/// The area a solid thing blocks, in pixels around its center
struct Footprint {
    float x = 0.f;
    float y = 0.f;
    float halfWidth = 0.f;
    float halfHeight = 0.f;

    /// Gates are walkable for the units of their owner
    bool gate = false;
    int owner = -1;

    bool operator==(const Footprint &other) const noexcept {
        return x == other.x && y == other.y && halfWidth == other.halfWidth && halfHeight == other.halfHeight && gate == other.gate && owner == other.owner;
    }
};

/// The solid cells and how far each cell is from the closest one; plain
/// data, so a copy can be read on another thread
class ObstacleCells
{
public:
    inline int width() const noexcept { return m_width; }
    inline int height() const noexcept { return m_height; }
    inline bool isInside(const int cellX, const int cellY) const noexcept {
        return cellX >= 0 && cellY >= 0 && cellX < m_width && cellY < m_height;
    }

    static inline int cellOf(const float pixel) noexcept { return int(pixel) / CellSize; }
    static inline float centerOf(const int cell) noexcept { return (cell + 0.5f) * CellSize; }

    /// Cells to the closest solid cell (Chebyshev), 0 if solid itself, at most MaxClearance
    inline uint8_t clearance(const int cellX, const int cellY) const noexcept {
        return isInside(cellX, cellY) ? m_clearance[index(cellX, cellY)] : uint8_t(MaxClearance);
    }

    /// Whether a unit with these half sizes can stand on the center of the cell
    bool cellFits(const int cellX, const int cellY, const float halfWidth, const float halfHeight) const noexcept;

    /// Whether a unit with these half sizes can stand at this pixel without
    /// overlapping anything solid, gates left out
    bool fits(const float x, const float y, const float halfWidth, const float halfHeight) const noexcept;

    /// Whether a unit of this player is kept out of here by a gate
    bool blockedByGate(const float x, const float y, const float halfWidth, const float halfHeight, const int playerId) const noexcept;

    const std::vector<Footprint> &gates() const noexcept { return m_gates; }

    uint64_t version() const noexcept { return m_version; }

private:
    friend class PassabilityGrid;

    inline size_t index(const int cellX, const int cellY) const noexcept { return size_t(cellY) * m_width + cellX; }

    int m_width = 0;
    int m_height = 0;
    uint64_t m_version = 0;
    std::vector<uint8_t> m_solid;
    std::vector<uint8_t> m_clearance;
    std::vector<Footprint> m_gates;
};

/// Where the solid things are (buildings, trees, mines, cliffs), in cells of
/// a third of a tile, and how far each cell is from the closest one.
/// Walking units move too often to be in here, and terrain depends on who
/// walks (land or water), so both are checked apart.
/// Changes are collected and applied on the next query.
class PassabilityGrid
{
public:
    /// The area a unit blocks, if it is solid (a gate: all of it, posts and door)
    static bool footprintOf(const Unit &unit, Footprint &footprint) noexcept;

    /// What a unit puts in the grid. Mostly its footprint, but a gate only its
    /// posts, solid for everybody: the door is an annex on the map with its
    /// own footprint, the only part its owner walks through
    static std::vector<Footprint> gridFootprintsOf(const Unit &unit);

    /// The parts of a unit that are kept in the grid
    static constexpr size_t MaxParts = 4;

    /// Empties the grid, for a map of this many tiles
    void reset(const int columns, const int rows) noexcept;

    void add(const size_t id, const Footprint &footprint) noexcept { add(id, std::vector<Footprint>{footprint}); }
    /// Replaces all that the unit with this id had in the grid
    void add(const size_t id, const std::vector<Footprint> &footprints) noexcept;
    void remove(const size_t id) noexcept;

    /// The cells, with all changes applied
    const ObstacleCells &cells() const noexcept { flush(); return m_cells; }

    inline int width() const noexcept { return m_cells.width(); }
    inline int height() const noexcept { return m_cells.height(); }
    inline uint8_t clearance(const int cellX, const int cellY) const noexcept { return cells().clearance(cellX, cellY); }
    inline bool cellFits(const int cellX, const int cellY, const float halfWidth, const float halfHeight) const noexcept {
        return cells().cellFits(cellX, cellY, halfWidth, halfHeight);
    }
    inline bool fits(const float x, const float y, const float halfWidth, const float halfHeight) const noexcept {
        return cells().fits(x, y, halfWidth, halfHeight);
    }
    inline bool blockedByGate(const float x, const float y, const float halfWidth, const float halfHeight, const int playerId) const noexcept {
        return m_cells.blockedByGate(x, y, halfWidth, halfHeight, playerId);
    }

    /// Goes up with every change, to tell when a path was found on older data
    uint64_t version() const noexcept { return m_cells.m_version; }

private:
    struct CellRect {
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0; // inclusive

        bool isEmpty() const noexcept { return x1 < x0 || y1 < y0; }
    };

    CellRect cellsOf(const Footprint &footprint) const noexcept;
    CellRect clipped(CellRect rect) const noexcept;

    void markDirty(const Footprint &footprint) noexcept;
    void addPart(const size_t key, const Footprint &footprint) noexcept;
    void removePart(const size_t key) noexcept;
    static size_t partKey(const size_t id, const size_t part) noexcept { return id * MaxParts + part; }
    void flush() const noexcept;
    void rasterize(const CellRect &rect) const noexcept;
    void updateClearance(const CellRect &rect) const noexcept;

    std::unordered_map<size_t, Footprint> m_obstacles;
    std::unordered_map<size_t, Footprint> m_gates;

    // Brought up to date lazily, by the const queries
    mutable ObstacleCells m_cells;
    mutable std::vector<CellRect> m_dirty;
    mutable bool m_needsRebuild = true;
};

/// What a search needs to know about the map, copied so it can be read away
/// from the main thread while the game goes on
struct MapSnapshot {
    std::shared_ptr<const ObstacleCells> cells;
    std::shared_ptr<const std::vector<uint16_t>> terrain; // by tile
    int columns = 0;
    int rows = 0;

    inline int terrainAt(const int tileX, const int tileY) const noexcept {
        if (tileX < 0 || tileY < 0 || tileX >= columns || tileY >= rows) {
            return -1;
        }
        return (*terrain)[size_t(tileY) * columns + tileX];
    }
};

} // namespace pathfinding
