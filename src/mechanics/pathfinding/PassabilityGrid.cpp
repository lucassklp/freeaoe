#include "PassabilityGrid.h"

#include "core/Logger.h"
#include "mechanics/Civilization.h"
#include "mechanics/Player.h"
#include "mechanics/Unit.h"

#include <genie/dat/Unit.h>

#include <algorithm>
#include <cmath>

namespace pathfinding {

namespace {

/// The door of a gate: has an open and a closed unit in the data. The posts
/// on its sides and the gate around it don't
bool isGateDoor(const genie::Unit &data) noexcept
{
    return data.Class == genie::Unit::Gate && data.Building.TransformUnit >= 0;
}

const Unit::Annex *doorAnnexOf(const Unit &unit) noexcept
{
    for (const Unit::Annex &annex : unit.annexes) {
        if (annex.unit && annex.unit->data() && isGateDoor(*annex.unit->data())) {
            return &annex;
        }
    }
    return nullptr;
}

} // namespace

bool PassabilityGrid::footprintOf(const Unit &unit, Footprint &footprint) noexcept
{
    const genie::Unit *data = unit.data();
    if (!data || unit.wasKilled()) {
        return false; // the dead take no room
    }

    int obstruction = data->ObstructionType;

    // A town center is a passable base unit with the solid parts as annexes
    // (which are not on the map), so the base has to block
    if (isGateDoor(*data)) {
        obstruction = genie::Unit::BuildingObstruction; // the open door is passable and flat in the data
    } else if (!unit.annexes.empty() && data->Type >= genie::Unit::BuildingType && data->Class != genie::Unit::Farm) {
        obstruction = genie::Unit::BuildingObstruction;
    } else if (data->Size.z == 0) {
        return false;
    }

    if (obstruction != genie::Unit::BuildingObstruction && obstruction != genie::Unit::MountainObstruction) {
        return false;
    }

    footprint.x = unit.position().x;
    footprint.y = unit.position().y;
    footprint.halfWidth = data->Size.x * Constants::TILE_SIZE_F;
    footprint.halfHeight = data->Size.y * Constants::TILE_SIZE_F;
    // Only the door lets the owner through; the posts are solid. The whole
    // gate (the head) counts as a door only when it has none
    footprint.gate = isGateDoor(*data) || (data->Class == genie::Unit::Gate && data->Building.HeadUnit < 0 && !doorAnnexOf(unit));
    footprint.owner = unit.playerId();
    return footprint.halfWidth > 0.f && footprint.halfHeight > 0.f;
}

std::vector<Footprint> PassabilityGrid::gridFootprintsOf(const Unit &unit)
{
    std::vector<Footprint> footprints;
    Footprint whole;
    if (!footprintOf(unit, whole)) {
        return footprints;
    }

    const genie::Unit *data = unit.data();
    const Unit::Annex *door = data->Class == genie::Unit::Gate ? doorAnnexOf(unit) : nullptr;
    const Player::Ptr owner = unit.player().lock();
    if (!door || !owner) {
        footprints.push_back(whole);
        return footprints;
    }

    // The posts are the annexes of the door (not units of their own)
    for (const genie::unit::BuildingAnnex &annex : door->unit->data()->Building.Annexes) {
        if (annex.UnitID < 0 || footprints.size() >= MaxParts) {
            continue;
        }
        const genie::Unit &post = owner->civilization.unitData(uint32_t(annex.UnitID));
        Footprint footprint;
        // Same as the annexes are placed, in UnitFactory
        footprint.x = unit.position().x + door->offset.x + annex.Misplacement.first * -Constants::TILE_SIZE_F;
        footprint.y = unit.position().y + door->offset.y + annex.Misplacement.second * -Constants::TILE_SIZE_F;
        footprint.halfWidth = post.Size.x * Constants::TILE_SIZE_F;
        footprint.halfHeight = post.Size.y * Constants::TILE_SIZE_F;
        footprint.gate = false;
        footprint.owner = unit.playerId();
        if (footprint.halfWidth > 0.f && footprint.halfHeight > 0.f) {
            footprints.push_back(footprint);
        }
    }
    return footprints;
}

void PassabilityGrid::reset(const int columns, const int rows) noexcept
{
    m_cells.m_width = std::max(columns, 0) * CellsPerTile;
    m_cells.m_height = std::max(rows, 0) * CellsPerTile;
    m_obstacles.clear();
    m_gates.clear();
    m_cells.m_gates.clear();
    m_cells.m_solid.assign(size_t(m_cells.m_width) * m_cells.m_height, 0);
    m_cells.m_clearance.assign(size_t(m_cells.m_width) * m_cells.m_height, MaxClearance);
    m_dirty.clear();
    m_needsRebuild = false;
    m_cells.m_version++;
}

void PassabilityGrid::add(const size_t id, const std::vector<Footprint> &footprints) noexcept
{
    for (size_t part = 0; part < MaxParts; part++) {
        if (part < footprints.size()) {
            addPart(partKey(id, part), footprints[part]);
        } else {
            removePart(partKey(id, part));
        }
    }
}

void PassabilityGrid::addPart(const size_t key, const Footprint &footprint) noexcept
{
    std::unordered_map<size_t, Footprint> &list = footprint.gate ? m_gates : m_obstacles;
    std::unordered_map<size_t, Footprint> &other = footprint.gate ? m_obstacles : m_gates;
    // The lists are changed before marking them dirty: a gate change rebuilds the gate list from m_gates
    std::unordered_map<size_t, Footprint>::iterator it = other.find(key);
    if (it != other.end()) {
        const Footprint removed = it->second;
        other.erase(it);
        markDirty(removed);
    }
    it = list.find(key);
    if (it != list.end()) {
        if (it->second == footprint) {
            return;
        }
        const Footprint previous = it->second;
        it->second = footprint;
        markDirty(previous);
    } else {
        list.emplace(key, footprint);
    }
    markDirty(footprint);
}

void PassabilityGrid::remove(const size_t id) noexcept
{
    for (size_t part = 0; part < MaxParts; part++) {
        removePart(partKey(id, part));
    }
}

void PassabilityGrid::removePart(const size_t key) noexcept
{
    for (std::unordered_map<size_t, Footprint> *list : { &m_obstacles, &m_gates }) {
        std::unordered_map<size_t, Footprint>::iterator it = list->find(key);
        if (it != list->end()) {
            const Footprint removed = it->second;
            list->erase(it);
            markDirty(removed);
        }
    }
}

void PassabilityGrid::markDirty(const Footprint &footprint) noexcept
{
    m_cells.m_version++;

    if (footprint.gate) {
        // Gates are not in the cells, just in the list
        m_cells.m_gates.clear();
        for (const std::pair<const size_t, Footprint> &gate : m_gates) {
            m_cells.m_gates.push_back(gate.second);
        }
        // The same order every time, whatever the hashing did
        std::sort(m_cells.m_gates.begin(), m_cells.m_gates.end(), [](const Footprint &a, const Footprint &b) {
            return a.y < b.y || (a.y == b.y && a.x < b.x);
        });
        return;
    }

    const CellRect rect = clipped(cellsOf(footprint));
    if (rect.isEmpty()) {
        return;
    }
    // A lot of changes at once (a map being filled) is cheaper in one go
    if (m_dirty.size() > 64) {
        m_needsRebuild = true;
        m_dirty.clear();
    }
    if (!m_needsRebuild) {
        m_dirty.push_back(rect);
    }
}

PassabilityGrid::CellRect PassabilityGrid::cellsOf(const Footprint &footprint) const noexcept
{
    CellRect rect;
    rect.x0 = int(std::floor((footprint.x - footprint.halfWidth) / CellSize));
    rect.y0 = int(std::floor((footprint.y - footprint.halfHeight) / CellSize));
    rect.x1 = int(std::floor((footprint.x + footprint.halfWidth) / CellSize));
    rect.y1 = int(std::floor((footprint.y + footprint.halfHeight) / CellSize));
    return rect;
}

PassabilityGrid::CellRect PassabilityGrid::clipped(CellRect rect) const noexcept
{
    rect.x0 = std::max(rect.x0, 0);
    rect.y0 = std::max(rect.y0, 0);
    rect.x1 = std::min(rect.x1, m_cells.m_width - 1);
    rect.y1 = std::min(rect.y1, m_cells.m_height - 1);
    return rect;
}

void PassabilityGrid::flush() const noexcept
{
    if (m_needsRebuild) {
        m_needsRebuild = false;
        m_dirty.clear();
        const CellRect all{0, 0, m_cells.m_width - 1, m_cells.m_height - 1};
        if (all.isEmpty()) {
            return;
        }
        rasterize(all);
        updateClearance(all);
        return;
    }

    if (m_dirty.empty()) {
        return;
    }

    // Moving the list out first, the updates read the cells
    std::vector<CellRect> dirty;
    dirty.swap(m_dirty);
    for (const CellRect &rect : dirty) {
        rasterize(rect);
    }
    for (const CellRect &rect : dirty) {
        updateClearance(rect);
    }
}

void PassabilityGrid::rasterize(const CellRect &rect) const noexcept
{
    for (int y = rect.y0; y <= rect.y1; y++) {
        std::fill(m_cells.m_solid.begin() + m_cells.index(rect.x0, y), m_cells.m_solid.begin() + m_cells.index(rect.x1, y) + 1, 0);
    }

    for (const std::pair<const size_t, Footprint> &obstacle : m_obstacles) {
        const Footprint &footprint = obstacle.second;
        CellRect cells = cellsOf(footprint);
        cells.x0 = std::max(cells.x0, rect.x0);
        cells.y0 = std::max(cells.y0, rect.y0);
        cells.x1 = std::min(cells.x1, rect.x1);
        cells.y1 = std::min(cells.y1, rect.y1);
        if (cells.isEmpty()) {
            continue;
        }

        // Solid when the center of the cell is inside
        for (int y = cells.y0; y <= cells.y1; y++) {
            if (std::abs(ObstacleCells::centerOf(y) - footprint.y) >= footprint.halfHeight) {
                continue;
            }
            for (int x = cells.x0; x <= cells.x1; x++) {
                if (std::abs(ObstacleCells::centerOf(x) - footprint.x) < footprint.halfWidth) {
                    m_cells.m_solid[m_cells.index(x, y)] = 1;
                }
            }
        }
    }
}

void PassabilityGrid::updateClearance(const CellRect &rect) const noexcept
{
    // What changed can change the clearance of everything up to MaxClearance
    // away, which in turn depends on solid cells up to MaxClearance further
    const CellRect target = clipped({rect.x0 - MaxClearance, rect.y0 - MaxClearance, rect.x1 + MaxClearance, rect.y1 + MaxClearance});
    const CellRect window = clipped({target.x0 - MaxClearance, target.y0 - MaxClearance, target.x1 + MaxClearance, target.y1 + MaxClearance});
    if (window.isEmpty()) {
        return;
    }

    const int width = window.x1 - window.x0 + 1;
    const int height = window.y1 - window.y0 + 1;

    // Two pass chessboard distance transform, capped at MaxClearance
    thread_local std::vector<uint8_t> distances;
    distances.resize(size_t(width) * height);
    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            distances[size_t(y) * width + x] = m_cells.m_solid[m_cells.index(window.x0 + x, window.y0 + y)] ? 0 : MaxClearance;
        }
    }

    const auto relax = [&](uint8_t &distance, const int x, const int y) {
        if (x < 0 || y < 0 || x >= width || y >= height) {
            return;
        }
        const int candidate = distances[size_t(y) * width + x] + 1;
        if (candidate < distance) {
            distance = uint8_t(candidate);
        }
    };

    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            uint8_t &distance = distances[size_t(y) * width + x];
            if (!distance) {
                continue;
            }
            relax(distance, x - 1, y);
            relax(distance, x - 1, y - 1);
            relax(distance, x, y - 1);
            relax(distance, x + 1, y - 1);
        }
    }
    for (int y = height - 1; y >= 0; y--) {
        for (int x = width - 1; x >= 0; x--) {
            uint8_t &distance = distances[size_t(y) * width + x];
            if (!distance) {
                continue;
            }
            relax(distance, x + 1, y);
            relax(distance, x + 1, y + 1);
            relax(distance, x, y + 1);
            relax(distance, x - 1, y + 1);
        }
    }

    for (int y = target.y0; y <= target.y1; y++) {
        for (int x = target.x0; x <= target.x1; x++) {
            m_cells.m_clearance[m_cells.index(x, y)] = distances[size_t(y - window.y0) * width + (x - window.x0)];
        }
    }
}

bool ObstacleCells::cellFits(const int cellX, const int cellY, const float halfWidth, const float halfHeight) const noexcept
{
    const uint8_t distance = clearance(cellX, cellY);
    if (distance >= MaxClearance) {
        return true;
    }
    // From the center of the cell to the edge of the closest solid cell
    return (distance - 0.5f) * CellSize >= std::max(halfWidth, halfHeight);
}

bool ObstacleCells::fits(const float x, const float y, const float halfWidth, const float halfHeight) const noexcept
{
    const int cellX = cellOf(x);
    const int cellY = cellOf(y);

    // Anywhere in the cell is at least a cell less from the closest solid one
    const uint8_t distance = clearance(cellX, cellY);
    if (distance >= MaxClearance || (distance - 1.f) * CellSize >= std::max(halfWidth, halfHeight)) {
        return true;
    }
    if (distance == 0) {
        return false;
    }

    // Close to something: check the cells we would overlap
    const int x0 = std::max(int(std::floor((x - halfWidth) / CellSize)), 0);
    const int y0 = std::max(int(std::floor((y - halfHeight) / CellSize)), 0);
    const int x1 = std::min(int(std::ceil((x + halfWidth) / CellSize)) - 1, m_width - 1);
    const int y1 = std::min(int(std::ceil((y + halfHeight) / CellSize)) - 1, m_height - 1);
    for (int cy = y0; cy <= y1; cy++) {
        for (int cx = x0; cx <= x1; cx++) {
            if (m_solid[index(cx, cy)]) {
                return false;
            }
        }
    }
    return true;
}

bool ObstacleCells::blockedByGate(const float x, const float y, const float halfWidth, const float halfHeight, const int playerId) const noexcept
{
    for (const Footprint &gate : m_gates) {
        if (gate.owner == playerId) {
            continue;
        }
        if (std::abs(x - gate.x) < gate.halfWidth + halfWidth && std::abs(y - gate.y) < gate.halfHeight + halfHeight) {
            return true;
        }
    }
    return false;
}

} // namespace pathfinding
